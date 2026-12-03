"""A SPEAR session driven over MCP, for an assistant that is not SPEAR.

ChatGPT (or any MCP client) starts spear-chat, sends it messages, answers its
questions and reads everything the turn did -- the console, every tool call
with its complete result, the conversation the model saw, the runtime trace --
without anyone copying text between the two.

The session is the real one. The bridge launches spear-chat.sh, the launcher an
operator types, with its stdin and stdout on pipes: the backend selection, the
move under the user manager, SpearHost, the bubblewrap sandbox and the command
policy all run exactly as they do at a terminal. The bridge itself runs outside
that sandbox, as the terminal does; it adds no path around it. What it reads
back is what SPEAR already records under SPEAR_STATE_DIR:

    audit/sessions/<id>/snapshot.json   conversation and trajectory, in full
    audit/tool-results/result_<sha>     the output a result was cut from

Transport: MCP over HTTP, the JSON response form of the streamable transport,
which is what a ChatGPT connector speaks. Unlike the corpus server (stdio only,
cli/corpus_mcp.py), this one must listen, so it binds to the loopback by
default and answers only a request that carries its token, either in the path
(/mcp/<token>, for a client that cannot set a header) or as a bearer
credential. Reaching it from ChatGPT takes an HTTPS tunnel the operator opens
to that port; the bridge never opens one.

What a client may pass to spear-chat is bounded by the operator: --spear-arg
flags are always given, and a client may add only the flags --allow-arg names
(by default the corpus and session flags, never a permission mode).

    spear-bridge [--port 8765] [--root DIR]... [--spear-arg ARG]...
                 [--allow-arg FLAG]...
"""

from __future__ import annotations

import argparse
import hmac
import json
import os
import re
import secrets
import signal
import subprocess
import sys
import threading
import time
import uuid
from http.server import BaseHTTPRequestHandler, ThreadingHTTPServer
from pathlib import Path

APP_DIR = Path(__file__).resolve().parent.parent

if str(APP_DIR) not in sys.path:
    sys.path.insert(0, str(APP_DIR))

SERVER_NAME = "spear-bridge"
PROTOCOL_VERSIONS = ("2025-06-18", "2025-03-26", "2024-11-05")

PARSE_ERROR = -32700
INVALID_REQUEST = -32600
METHOD_NOT_FOUND = -32601
INVALID_PARAMS = -32602

DEFAULT_PORT = 8765
MAX_BODY = 4 * 1024 * 1024

# A tool call that blocks longer than a client waits for is a lost answer, so
# a wait is cut into calls the client repeats.

DEFAULT_WAIT = 45
MAX_WAIT = 110
DEFAULT_CHARS = 40000
MAX_CHARS = 200000

# The flags a client may add when the operator names none: which corpus, and
# whether the stored conversation is used. A backend or permission flag is the
# operator's decision.

DEFAULT_ALLOWED = ("--fresh", "--here", "--single-root", "--corpus",
                   "--project", "--checkout", "--with", "--without")
TAKES_VALUE = {"--corpus", "--project", "--checkout", "--with", "--without",
               "--provider", "--model", "--pod-host", "--pod-port",
               "--record", "--replay"}

# What rag_chat prints when it waits for the next message (operator_input).

PROMPT_MARK = "\x01\x1b[1m\x02> \x01\x1b[0m\x02"
PASTE_START, PASTE_END = "\x1b[200~", "\x1b[201~"

_ANSI = re.compile(r"\x1b\[[0-?]*[ -/]*[@-~]|\x1b\][^\x07\x1b]*(?:\x07|\x1b\\)|[\x01\x02]")
_ID = re.compile(r"^[A-Za-z0-9_.-]{1,128}$")


class ToolError(Exception):
    pass


def clean(raw):
    """Console bytes as a reader sees them: no colour, a redrawn line once."""

    text = _ANSI.sub("", raw.replace("\r\n", "\n"))

    # A status line redrawn with \r leaves only its last state.

    return "\n".join(line.rsplit("\r", 1)[-1] for line in text.split("\n"))


def page(text, cursor, max_chars):
    """A slice of `text` from `cursor`, and where the next one starts."""

    cursor = max(0, min(int(cursor or 0), len(text)))
    end = min(len(text), cursor + max_chars)

    return text[cursor:end], end, end < len(text)


class SpearProcess:
    """One spear-chat run on pipes, its console kept whole."""

    def __init__(self, session_id, command, cwd, env, log_dir):
        self.session_id = session_id
        self.command = command
        self.cwd = str(cwd)
        self.started = time.time()
        self.log_dir = log_dir
        self.trace_file = log_dir / "trace.jsonl"
        self.turns_file = log_dir / "turns.jsonl"
        self.raw = ""
        self.prompts = 0
        self.sent = 0
        self.lock = threading.Condition()
        self.console = open(log_dir / "console.log", "a", encoding="utf-8")

        # Its own process group, so an interrupt reaches the whole turn as
        # Ctrl-C at a terminal does, and nothing of the bridge.

        self.process = subprocess.Popen(
            command, cwd=self.cwd, env=env, stdin=subprocess.PIPE,
            stdout=subprocess.PIPE, stderr=subprocess.STDOUT,
            start_new_session=True)
        self.reader = threading.Thread(target=self._read, daemon=True)
        self.reader.start()

    def _read(self):
        stream = self.process.stdout

        while True:
            chunk = os.read(stream.fileno(), 65536)

            if not chunk:
                break

            text = chunk.decode("utf-8", errors="replace")

            with self.lock:
                tail = self.raw[-len(PROMPT_MARK):]
                self.raw += text
                self.prompts += (tail + text).count(PROMPT_MARK) - tail.count(PROMPT_MARK)
                self.console.write(text)
                self.console.flush()
                self.lock.notify_all()

        self.process.wait()
        stream.close()

        with self.lock:
            self.console.close()
            self.lock.notify_all()

    @property
    def alive(self):
        return self.process.poll() is None

    def state(self):
        if not self.alive:
            return f"exited ({self.process.returncode})"

        # Every message is answered by a prompt once its turn is over; the
        # first prompt is the session being ready.

        return "idle" if self.prompts > self.sent else "running"

    def send(self, message):
        if not self.alive:
            raise ToolError(f"session {self.session_id} has exited")

        text = message.replace("\r\n", "\n").strip("\n")

        if "\n" in text:
            data = f"{PASTE_START}{text}{PASTE_END}\n"
        else:
            data = text + "\n"

        # An answer to a question asked mid-turn starts no turn of its own,
        # so it awaits no prompt of its own either.

        with self.lock:
            busy = self.state() == "running"

            if not busy:
                self.sent += 1

        self.process.stdin.write(data.encode("utf-8"))
        self.process.stdin.flush()

        return busy

    def wait(self, seconds):
        deadline = time.monotonic() + seconds

        with self.lock:
            while self.state() == "running":
                left = deadline - time.monotonic()

                if left <= 0:
                    break

                self.lock.wait(min(left, 1.0))

            return self.state()

    def text(self):
        with self.lock:
            return clean(self.raw)

    def interrupt(self):
        if self.alive:
            os.killpg(self.process.pid, signal.SIGINT)

    def stop(self, grace=10):
        if not self.alive:
            return

        try:
            self.process.stdin.write(b"exit\n")
            self.process.stdin.close()
        except OSError:
            pass

        try:
            self.process.wait(grace)
        except subprocess.TimeoutExpired:
            os.killpg(self.process.pid, signal.SIGTERM)

            try:
                self.process.wait(grace)
            except subprocess.TimeoutExpired:
                os.killpg(self.process.pid, signal.SIGKILL)

    def describe(self):
        return {"session": self.session_id, "state": self.state(),
                "cwd": self.cwd, "command": self.command,
                "started": time.strftime("%Y-%m-%dT%H:%M:%S",
                                         time.localtime(self.started)),
                "messages_sent": self.sent, "console_chars": len(self.text())}


class AuditReader:
    """What SPEAR recorded under its state directory, read and never written."""

    def __init__(self, state_dir):
        self.state_dir = Path(state_dir)
        self.sessions = self.state_dir / "audit" / "sessions"
        self.results = self.state_dir / "audit" / "tool-results"

    def _session_dir(self, audit_id):
        if not isinstance(audit_id, str) or not _ID.fullmatch(audit_id):
            raise ToolError("malformed audit session id")

        path = self.sessions / audit_id

        if not (path / "snapshot.json").is_file():
            raise ToolError(f"no recorded SPEAR session {audit_id}")

        return path

    def list(self, since=None, limit=20):
        """Recorded sessions, most recently written first."""

        if not self.sessions.is_dir():
            return []

        found = []

        for entry in self.sessions.iterdir():
            snapshot = entry / "snapshot.json"

            try:
                written = snapshot.stat().st_mtime
            except OSError:
                continue

            if since is not None and written < since:
                continue

            found.append((written, entry.name))

        found.sort(reverse=True)

        return [{"audit_session": name,
                 "written": time.strftime("%Y-%m-%dT%H:%M:%S", time.localtime(when))}
                for when, name in found[:limit]]

    def snapshot(self, audit_id):
        path = self._session_dir(audit_id) / "snapshot.json"

        try:
            return json.loads(path.read_text(encoding="utf-8"))
        except (OSError, ValueError) as exc:
            raise ToolError(f"unreadable snapshot of {audit_id}: {exc}")

    def result(self, reference):
        """The full bytes behind a result reference, checked against their hash."""

        from runtime.result_store import ResultStore, ResultStoreError

        if not self.results.is_dir():
            raise ToolError("no tool-result store")

        try:
            return ResultStore(self.results).get_text(reference)
        except KeyError:
            raise ToolError(f"no stored result {reference}")
        except ResultStoreError as exc:
            raise ToolError(str(exc))

    def tool_results(self, audit_id):
        """Every tool call of the session, its result in full."""

        snapshot = self.snapshot(audit_id)
        calls = []

        for index, step in enumerate(snapshot.get("trajectory") or ()):
            if not isinstance(step, dict):
                continue

            result = step.get("result")
            reference = step.get("result_reference")
            source = "trajectory"

            # The trajectory keeps what the model was shown; a reference names
            # the output it was cut from.

            if reference:
                try:
                    result = self.result(reference)
                    source = "result_store"
                except ToolError as exc:
                    source = f"trajectory ({exc})"

            calls.append({"index": index, "tool": step.get("tool"),
                          "arguments": step.get("arguments"),
                          "status": step.get("status"),
                          "action_id": step.get("action_id"),
                          "result_reference": reference,
                          "result_source": source, "result": result})

        return {"audit_session": audit_id, "task_id": snapshot.get("task_id"),
                "in_flight": snapshot.get("in_flight"), "calls": calls}


TOOLS = (
    {"name": "start_session",
     "description": (
         "Start a SPEAR chat session (spear-chat, the real launcher, sandbox "
         "included) in a working directory. Returns a session id and the "
         "console up to the first prompt."),
     "inputSchema": {"type": "object", "properties": {
         "cwd": {"type": "string", "description": "Working directory; must be "
                 "under a root the bridge serves. Default: the first root."},
         "args": {"type": "array", "items": {"type": "string"},
                  "description": "Extra spear-chat flags the operator allows."}},
         "additionalProperties": False}},
    {"name": "send",
     "description": (
         "Send a message to a SPEAR session: a request, an answer to a "
         "question it asked (an approval, a choice), or an operator command "
         "(/... or !...). Waits up to wait_seconds for the turn to finish and "
         "returns the console output it produced."),
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}, "message": {"type": "string"},
         "wait_seconds": {"type": "integer", "minimum": 0, "maximum": MAX_WAIT}},
         "required": ["session", "message"], "additionalProperties": False}},
    {"name": "wait",
     "description": "Wait for a running turn to finish; returns the new console output.",
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}, "cursor": {"type": "integer"},
         "wait_seconds": {"type": "integer", "minimum": 0, "maximum": MAX_WAIT}},
         "required": ["session"], "additionalProperties": False}},
    {"name": "read_output",
     "description": "The session console from a cursor (0 = from the start), paged.",
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}, "cursor": {"type": "integer"},
         "max_chars": {"type": "integer", "minimum": 1000, "maximum": MAX_CHARS}},
         "required": ["session"], "additionalProperties": False}},
    {"name": "interrupt",
     "description": "Interrupt the running turn, as Ctrl-C at the terminal.",
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}},
         "required": ["session"], "additionalProperties": False}},
    {"name": "stop_session",
     "description": "End a SPEAR session.",
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}},
         "required": ["session"], "additionalProperties": False}},
    {"name": "list_sessions",
     "description": ("The bridge's sessions, and SPEAR's recorded (audit) "
                     "sessions, newest first."),
     "inputSchema": {"type": "object", "properties": {},
                     "additionalProperties": False}},
    {"name": "tool_results",
     "description": (
         "Every tool call SPEAR made, with its arguments, status and COMPLETE "
         "result (full output from the result store when the model was shown "
         "a cut). Name a bridge session (its recorded sessions are used) or an "
         "audit_session. Paged by characters."),
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}, "audit_session": {"type": "string"},
         "cursor": {"type": "integer"},
         "max_chars": {"type": "integer", "minimum": 1000, "maximum": MAX_CHARS}},
         "additionalProperties": False}},
    {"name": "transcript",
     "description": (
         "The conversation exactly as SPEAR's model had it: system-side and "
         "user messages, the model's text and tool calls, and each tool result "
         "it was shown. Paged by characters."),
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}, "audit_session": {"type": "string"},
         "cursor": {"type": "integer"},
         "max_chars": {"type": "integer", "minimum": 1000, "maximum": MAX_CHARS}},
         "additionalProperties": False}},
    {"name": "result",
     "description": "The stored bytes of one result reference (result_<sha256>), paged.",
     "inputSchema": {"type": "object", "properties": {
         "reference": {"type": "string"}, "cursor": {"type": "integer"},
         "max_chars": {"type": "integer", "minimum": 1000, "maximum": MAX_CHARS}},
         "required": ["reference"], "additionalProperties": False}},
    {"name": "trace",
     "description": (
         "The runtime trace of a bridge session: model calls, tool calls, "
         "verification, budgets, guards, as JSONL events. Paged."),
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}, "cursor": {"type": "integer"},
         "max_chars": {"type": "integer", "minimum": 1000, "maximum": MAX_CHARS}},
         "required": ["session"], "additionalProperties": False}},
    {"name": "model_turns",
     "description": (
         "Every model response of a bridge session, in order: its text, the "
         "tool calls it made, stop reason and usage (JSONL). The file is a "
         "SPEAR --replay recording. Paged."),
     "inputSchema": {"type": "object", "properties": {
         "session": {"type": "string"}, "cursor": {"type": "integer"},
         "max_chars": {"type": "integer", "minimum": 1000, "maximum": MAX_CHARS}},
         "required": ["session"], "additionalProperties": False}},
)


class Bridge:
    """The tools, over the sessions this bridge started."""

    def __init__(self, *, launcher, roots, state_dir, log_root,
                 spear_args=(), allowed=DEFAULT_ALLOWED, env=None):
        self.launcher = str(launcher)
        self.roots = [Path(root).resolve() for root in roots]
        self.audit = AuditReader(state_dir)
        self.log_root = Path(log_root)
        self.spear_args = list(spear_args)
        self.allowed = set(allowed)
        self.env = dict(os.environ if env is None else env)
        self.sessions = {}
        self.lock = threading.Lock()

    def _session(self, arguments):
        name = arguments.get("session")

        with self.lock:
            found = self.sessions.get(name)

        if found is None:
            raise ToolError(f"no bridge session {name!r}; see list_sessions")

        return found

    def _cwd(self, requested):
        if not requested:
            return self.roots[0]

        path = Path(requested).expanduser().resolve()

        if not any(path == root or root in path.parents for root in self.roots):
            raise ToolError(f"{path} is under none of the served roots: "
                            + ", ".join(map(str, self.roots)))

        if not path.is_dir():
            raise ToolError(f"{path} is not a directory")

        return path

    def _args(self, requested):
        args = list(requested or ())
        index = 0

        while index < len(args):
            flag = args[index]

            if not isinstance(flag, str) or flag.split("=", 1)[0] not in self.allowed:
                raise ToolError(f"flag {flag!r} is not allowed by this bridge "
                                f"(allowed: {', '.join(sorted(self.allowed))})")

            if flag in TAKES_VALUE:
                index += 1

                if index >= len(args):
                    raise ToolError(f"{flag} needs a value")

            index += 1

        return args

    def _audit_ids(self, arguments):
        if arguments.get("audit_session"):
            return [arguments["audit_session"]]

        if not arguments.get("session"):
            raise ToolError("name a session or an audit_session")

        process = self._session(arguments)
        found = self.audit.list(since=process.started - 1, limit=1000)

        return [entry["audit_session"] for entry in reversed(found)]

    def _output(self, process, cursor, max_chars=DEFAULT_CHARS):
        text, end, more = page(process.text(), cursor, max_chars)

        return {"session": process.session_id, "state": process.state(),
                "output": text, "cursor": end, "more": more}

    # ── the tools ──

    def start_session(self, arguments):
        cwd = self._cwd(arguments.get("cwd"))
        command = [self.launcher, *self.spear_args, *self._args(arguments.get("args"))]
        session_id = uuid.uuid4().hex[:12]
        log_dir = self.log_root / session_id
        log_dir.mkdir(parents=True, mode=0o700)
        env = dict(self.env)

        # Unbuffered, or the console arrives a block late. The trace and the
        # turn recording only observe: the trace is metadata, the recording
        # is every model turn, which the snapshot does not keep, and is what
        # --replay later runs the harness against without the model.

        env.update({"PYTHONUNBUFFERED": "1", "SPEAR_TRACE": "1",
                    "SPEAR_TRACE_FILE": str(log_dir / "trace.jsonl"),
                    "SPEAR_RECORD_TURNS": str(log_dir / "turns.jsonl")})
        process = SpearProcess(session_id, command, cwd, env, log_dir)

        with self.lock:
            self.sessions[session_id] = process

        process.wait(arguments.get("wait_seconds", MAX_WAIT))

        return {**process.describe(), **self._output(process, 0)}

    def send(self, arguments):
        process = self._session(arguments)
        message = arguments.get("message")

        if not isinstance(message, str) or not message.strip():
            raise ToolError("message must be non-empty text")

        cursor = len(process.text())
        was_busy = process.send(message)
        time.sleep(0.2)
        process.wait(min(int(arguments.get("wait_seconds", DEFAULT_WAIT)), MAX_WAIT))
        result = self._output(process, cursor)

        if was_busy:
            result["note"] = ("sent while a turn was running: read as the "
                              "answer to the question it is asking")

        return result

    def wait(self, arguments):
        process = self._session(arguments)
        process.wait(min(int(arguments.get("wait_seconds", DEFAULT_WAIT)), MAX_WAIT))

        return self._output(process, arguments.get("cursor", 0))

    def read_output(self, arguments):
        process = self._session(arguments)

        return self._output(process, arguments.get("cursor", 0),
                            _limit(arguments))

    def interrupt(self, arguments):
        process = self._session(arguments)
        process.interrupt()
        process.wait(10)

        return {"session": process.session_id, "state": process.state()}

    def stop_session(self, arguments):
        process = self._session(arguments)
        process.stop()

        return {"session": process.session_id, "state": process.state()}

    def list_sessions(self, arguments):
        with self.lock:
            mine = [process.describe() for process in self.sessions.values()]

        return {"bridge_sessions": mine, "audit_sessions": self.audit.list()}

    def tool_results(self, arguments):
        recorded = [self.audit.tool_results(audit_id)
                    for audit_id in self._audit_ids(arguments)]

        return _paged_json(recorded, arguments)

    def transcript(self, arguments):
        out = []

        for audit_id in self._audit_ids(arguments):
            snapshot = self.audit.snapshot(audit_id)
            out.append({"audit_session": audit_id,
                        "task_id": snapshot.get("task_id"),
                        "conversation": snapshot.get("conversation") or []})

        return _paged_json(out, arguments)

    def result(self, arguments):
        text, end, more = page(self.audit.result(arguments.get("reference")),
                               arguments.get("cursor", 0), _limit(arguments))

        return {"result": text, "cursor": end, "more": more}

    def _session_file(self, arguments, attribute):
        process = self._session(arguments)
        path = getattr(process, attribute)

        try:
            text = path.read_text(encoding="utf-8")
        except FileNotFoundError:
            text = ""

        body, end, more = page(text, arguments.get("cursor", 0), _limit(arguments))

        return {"jsonl": body, "cursor": end, "more": more, "file": str(path)}

    def trace(self, arguments):
        return self._session_file(arguments, "trace_file")

    def model_turns(self, arguments):
        return self._session_file(arguments, "turns_file")

    def call(self, name, arguments):
        if name not in {tool["name"] for tool in TOOLS}:
            raise ToolError(f"unknown tool: {name}")

        if not isinstance(arguments, dict):
            raise ToolError("arguments must be an object")

        return getattr(self, name)(arguments)

    def close(self):
        with self.lock:
            running = list(self.sessions.values())

        for process in running:
            process.stop(grace=5)


def _limit(arguments):
    return max(1000, min(int(arguments.get("max_chars", DEFAULT_CHARS)), MAX_CHARS))


def _paged_json(value, arguments):
    """A large record as pages of its JSON text, so none is cut silently."""

    text = json.dumps(value, ensure_ascii=False, indent=1)
    body, end, more = page(text, arguments.get("cursor", 0), _limit(arguments))

    return {"json": body, "cursor": end, "total_chars": len(text), "more": more}


def handle(bridge, message):
    """The response to one JSON-RPC message, or None when it gets none."""

    if not isinstance(message, dict) or message.get("jsonrpc") != "2.0":
        return _error(None, INVALID_REQUEST, "not a JSON-RPC 2.0 message")

    method, ident = message.get("method"), message.get("id")
    params = message.get("params") or {}

    if ident is None or not isinstance(method, str):
        return None

    if not isinstance(params, dict):
        return _error(ident, INVALID_PARAMS, "params must be an object")

    if method == "initialize":
        asked = params.get("protocolVersion")
        version = asked if asked in PROTOCOL_VERSIONS else PROTOCOL_VERSIONS[0]

        return _result(ident, {
            "protocolVersion": version, "capabilities": {"tools": {}},
            "serverInfo": {"name": SERVER_NAME, "version": "1"},
            "instructions": (
                "Drives real SPEAR sessions. start_session, then send; poll "
                "wait while state is 'running'. A question SPEAR asks mid-turn "
                "is answered with send. tool_results, model_turns and transcript "
                "give every intermediate step in full; follow 'cursor' while "
                "'more'."),
        })

    if method == "ping":
        return _result(ident, {})

    if method == "tools/list":
        return _result(ident, {"tools": list(TOOLS)})

    if method == "tools/call":
        try:
            value = bridge.call(params.get("name"), params.get("arguments") or {})
        except ToolError as exc:
            return _result(ident, _content(str(exc), error=True))
        except Exception as exc:
            return _result(ident, _content(
                f"bridge failure: {type(exc).__name__}: {exc}", error=True))

        return _result(ident, _content(json.dumps(value, ensure_ascii=False, indent=1)))

    return _error(ident, METHOD_NOT_FOUND, f"method not found: {method}")


def _content(text, error=False):
    return {"content": [{"type": "text", "text": text}], "isError": error}


def _result(ident, result):
    return {"jsonrpc": "2.0", "id": ident, "result": result}


def _error(ident, code, text):
    return {"jsonrpc": "2.0", "id": ident, "error": {"code": code, "message": text}}


def make_handler(bridge, token):
    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_message(self, fmt, *args):
            # Never the path: it may carry the token.

            sys.stderr.write(f"[{SERVER_NAME}] {self.command} "
                             f"{args[1] if len(args) > 1 else ''}\n")

        def _authorised(self):
            path = self.path.split("?", 1)[0].rstrip("/")
            given = ""

            if path.startswith("/mcp/"):
                given = path[len("/mcp/"):]
            elif path == "/mcp":
                header = self.headers.get("Authorization", "")
                given = header[7:] if header.startswith("Bearer ") else ""
            else:
                return None

            return hmac.compare_digest(given.encode(), token.encode())

        def _send(self, status, body=b"", kind="application/json"):
            self.send_response(status)
            self.send_header("Content-Type", kind)
            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def do_GET(self):
            allowed = self._authorised()

            # No server-initiated stream: every answer is the response to a POST.

            self._send(404 if allowed is None else 401 if not allowed else 405)

        def do_DELETE(self):
            self.do_GET()

        def do_POST(self):
            allowed = self._authorised()

            if not allowed:
                self._send(404 if allowed is None else 401)

                return

            length = int(self.headers.get("Content-Length") or 0)

            if length > MAX_BODY:
                self._send(413)

                return

            try:
                message = json.loads(self.rfile.read(length))
            except ValueError:
                self._send(200, json.dumps(_error(None, PARSE_ERROR, "not JSON")).encode())

                return

            if isinstance(message, list):
                answers = [a for a in (handle(bridge, m) for m in message) if a]
            else:
                answers = handle(bridge, message)

            if not answers:
                self._send(202)
            else:
                self._send(200, json.dumps(answers, ensure_ascii=False).encode("utf-8"))

    return Handler


def load_token(path):
    """The bridge's secret, kept so a connector URL survives a restart."""

    try:
        token = path.read_text(encoding="utf-8").strip()
    except FileNotFoundError:
        token = ""

    if not token:
        path.parent.mkdir(parents=True, exist_ok=True, mode=0o700)
        token = secrets.token_urlsafe(32)
        fd = os.open(path, os.O_WRONLY | os.O_CREAT | os.O_TRUNC, 0o600)

        with os.fdopen(fd, "w") as stream:
            stream.write(token + "\n")

    return token


def main(argv=None):
    parser = argparse.ArgumentParser(prog="spear-bridge", description=__doc__.split("\n\n")[0])
    parser.add_argument("--host", default="127.0.0.1")
    parser.add_argument("--port", type=int, default=DEFAULT_PORT)
    parser.add_argument("--root", action="append", default=[],
                        help="a directory sessions may run in (repeatable; "
                             "default: the current directory)")
    parser.add_argument("--spear-arg", action="append", default=[],
                        help="a spear-chat argument given to every session")
    parser.add_argument("--allow-arg", action="append", default=None,
                        help="a spear-chat flag a client may add (repeatable)")
    parser.add_argument("--state-dir",
                        default=os.environ.get("SPEAR_STATE_DIR") or str(APP_DIR))
    parser.add_argument("--launcher", default=str(APP_DIR / "spear-chat.sh"))
    parser.add_argument("--new-token", action="store_true",
                        help="replace the stored token (invalidates the old URL)")
    options = parser.parse_args(argv)

    state_dir = Path(options.state_dir)
    token_file = state_dir / "bridge" / "token"

    if options.new_token and token_file.exists():
        token_file.unlink()

    token = os.environ.get("SPEAR_BRIDGE_TOKEN") or load_token(token_file)
    token_origin = ("SPEAR_BRIDGE_TOKEN" if os.environ.get("SPEAR_BRIDGE_TOKEN")
                    else token_file)
    bridge = Bridge(launcher=options.launcher, roots=options.root or [os.getcwd()],
                    state_dir=state_dir, log_root=state_dir / "bridge" / "sessions",
                    spear_args=options.spear_arg,
                    allowed=options.allow_arg if options.allow_arg is not None
                    else DEFAULT_ALLOWED)
    server = ThreadingHTTPServer((options.host, options.port), make_handler(bridge, token))
    server.daemon_threads = True

    print(f"{SERVER_NAME}: MCP on http://{options.host}:{options.port}/mcp/<token>")
    print(f"  token      : {token_origin}")
    print(f"  roots      : {', '.join(map(str, bridge.roots))}")
    print(f"  state      : {state_dir}")
    print("  For ChatGPT, expose this port through an HTTPS tunnel and add "
          "https://<tunnel>/mcp/<token> as a connector (no authentication).")
    sys.stdout.flush()

    # The sessions run in process groups of their own, so a signal to the
    # bridge does not reach them: it ends them itself rather than orphan them.

    def terminate(signum, frame):
        raise KeyboardInterrupt

    signal.signal(signal.SIGTERM, terminate)
    signal.signal(signal.SIGINT, terminate)

    try:
        server.serve_forever()
    except KeyboardInterrupt:
        pass
    finally:
        server.server_close()
        bridge.close()


if __name__ == "__main__":
    main()
