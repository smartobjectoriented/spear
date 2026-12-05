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
which is what a ChatGPT connector speaks. Both protocol eras are served on the
one endpoint: a 2026-07-28 client (server/discover, its version on every
request) and an earlier one (an initialize handshake). Unlike the corpus
server (stdio only, cli/corpus_mcp.py), this one must listen, so it binds to
the loopback by default and answers only a request that carries its token,
either in the path
(/mcp/<token>, for a client that cannot set a header) or as a bearer
credential. Reaching it from ChatGPT takes an HTTPS tunnel the operator opens
to that port; the bridge never opens one.

What a client may pass to spear-chat is bounded by the operator: --spear-arg
flags are always given, and a client may add only the flags --allow-arg names
(by default the corpus and session flags, never a permission mode).

How long the model may think is the operator's too: --thinking and
--thinking-budget (else SPEAR_THINKING and SPEAR_THINKING_BUDGET) are checked
when the bridge starts, and every session it launches gets that profile
stated in its environment, never inherited by accident. A client cannot
change it: --thinking is not a flag it may pass.

    spear-bridge [--port 8765] [--root DIR]... [--spear-arg ARG]...
                 [--allow-arg FLAG]... [--thinking PROFILE [--thinking-budget N]]
"""

from __future__ import annotations

import argparse
import base64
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

from models.thinking import PROFILES, ThinkingConfigurationError, ThinkingPolicy  # noqa: E402

SERVER_NAME = "spear-bridge"
SERVER_INFO = {"name": SERVER_NAME, "version": "2"}

# Modern revisions carry their version on every request; legacy ones open a
# session with initialize. The bridge serves both on the same endpoint.

MODERN_VERSIONS = ("2026-07-28",)
LEGACY_VERSIONS = ("2025-11-25", "2025-06-18", "2025-03-26", "2024-11-05")
SUPPORTED_VERSIONS = MODERN_VERSIONS + LEGACY_VERSIONS

META_VERSION = "io.modelcontextprotocol/protocolVersion"
META_CLIENT = "io.modelcontextprotocol/clientInfo"
META_SERVER = "io.modelcontextprotocol/serverInfo"

LIST_TTL_MS = 300000

# A request that names an Origin is refused unless it is one of these: no
# page in a browser drives the bridge. --allow-origin adds to them.

DEFAULT_ORIGINS = ("https://chatgpt.com", "https://chat.openai.com")

PARSE_ERROR = -32700
INVALID_REQUEST = -32600
METHOD_NOT_FOUND = -32601
INVALID_PARAMS = -32602
HEADER_MISMATCH = -32020
UNSUPPORTED_VERSION = -32022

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
        # What was sent, as sent: the console of a piped session never echoes
        # it, and an operator following the session (spear-connect watch)
        # needs the question beside its answer.
        self.inputs_file = log_dir / "inputs.jsonl"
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

            with open(self.inputs_file, "a", encoding="utf-8") as record:
                record.write(json.dumps({
                    "time": time.strftime("%Y-%m-%dT%H:%M:%S%z"), "text": text,
                    "mid_turn": busy, "console_chars": len(clean(self.raw))},
                    ensure_ascii=False) + "\n")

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
         "included) in a working directory. Waits up to wait_seconds for its "
         "first prompt and returns a session id and the console; while state "
         "is 'running' it is still starting: poll wait."),
     "inputSchema": {"type": "object", "properties": {
         "cwd": {"type": "string", "description": "Working directory; must be "
                 "under a root the bridge serves. Default: the first root."},
         "args": {"type": "array", "items": {"type": "string"},
                  "description": "Extra spear-chat flags the operator allows."},
         "wait_seconds": {"type": "integer", "minimum": 0, "maximum": MAX_WAIT}},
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


# What each tool does to the world, for a client deciding whether to ask
# first. A turn started by send runs SPEAR's own tools: it can edit and delete
# files, run commands, and search and fetch from the public web; an answer
# sent mid-turn can be the approval that lets it. Every reader only reads
# what SPEAR recorded on this machine.

_READER = {"readOnlyHint": True, "destructiveHint": False,
           "idempotentHint": True, "openWorldHint": False}
ANNOTATIONS = {
    "start_session": ("Start SPEAR session", {
        "readOnlyHint": False, "destructiveHint": False,
        "idempotentHint": False, "openWorldHint": False}),
    "send": ("Send to SPEAR session", {
        "readOnlyHint": False, "destructiveHint": True,
        "idempotentHint": False, "openWorldHint": True}),
    "wait": ("Wait for SPEAR turn", _READER),
    "read_output": ("Read SPEAR console", _READER),
    "interrupt": ("Interrupt SPEAR turn", {
        "readOnlyHint": False, "destructiveHint": True,
        "idempotentHint": True, "openWorldHint": False}),
    "stop_session": ("Stop SPEAR session", {
        "readOnlyHint": False, "destructiveHint": True,
        "idempotentHint": True, "openWorldHint": False}),
    "list_sessions": ("List SPEAR sessions", _READER),
    "tool_results": ("SPEAR tool results", _READER),
    "transcript": ("SPEAR transcript", _READER),
    "result": ("SPEAR stored result", _READER),
    "trace": ("SPEAR runtime trace", _READER),
    "model_turns": ("SPEAR model turns", _READER),
}
TOOLS = tuple({**tool, "title": ANNOTATIONS[tool["name"]][0],
               "annotations": dict(ANNOTATIONS[tool["name"]][1])}
              for tool in TOOLS)
TOOL_NAMES = frozenset(tool["name"] for tool in TOOLS)


class Bridge:
    """The tools, over the sessions this bridge started."""

    def __init__(self, *, launcher, roots, state_dir, log_root,
                 spear_args=(), allowed=DEFAULT_ALLOWED, env=None, thinking=None):
        self.launcher = str(launcher)
        self.thinking = thinking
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
        env.update(self._thinking_env(env))
        process = SpearProcess(session_id, command, cwd, env, log_dir)

        with self.lock:
            self.sessions[session_id] = process

        process.wait(min(int(arguments.get("wait_seconds", DEFAULT_WAIT)), MAX_WAIT))

        return {**process.describe(), **self._thinking_field(),
                **self._output(process, 0)}

    def _thinking_env(self, env):
        """The profile the operator gave the bridge, stated for the session."""
        if self.thinking is None:
            return {}

        env.pop("SPEAR_THINKING_BUDGET", None)
        stated = {"SPEAR_THINKING": self.thinking.profile}

        if self.thinking.budget is not None:
            stated["SPEAR_THINKING_BUDGET"] = str(self.thinking.budget)

        return stated

    def _thinking_field(self):
        return {"thinking": self.thinking.describe()} if self.thinking is not None else {}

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
        if name not in TOOL_NAMES:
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


INSTRUCTIONS = (
    "Drives real SPEAR sessions. start_session, then send; poll wait while "
    "state is 'running'. A question SPEAR asks mid-turn is answered with send. "
    "tool_results, model_turns and transcript give every intermediate step in "
    "full; follow 'cursor' while 'more'.")


class Reply:
    """What one POST is answered with, and what is logged about it."""

    def __init__(self, status, body=None, **log):
        self.status = status
        self.body = body
        self.log = log


def _printable(value, limit=64):
    text = "".join(c for c in str(value) if c.isprintable() and c != " ")

    return text[:limit] or "-"


def _client_name(info):
    if not isinstance(info, dict):
        return None

    return _printable(f"{info.get('name', '?')}/{info.get('version', '?')}")


def _header_value(value):
    """An Mcp-Name value, Base64 sentinel decoded; None when malformed."""

    if value.startswith("=?base64?") and value.endswith("?="):
        try:
            return base64.b64decode(value[9:-2], validate=True).decode("utf-8")
        except (ValueError, UnicodeDecodeError):
            return None

    return value


def _era(method, header_version, meta_version):
    """'legacy' or 'modern', and the version the request is served at.

    An initialize opens a legacy session whatever else it carries. Any other
    request is modern when its _meta names a version, or when its header names
    one no handshake revision has; without either it is a legacy request, and
    a missing header means 2025-03-26, as the earlier revisions allow.
    """

    if method == "initialize":
        return "legacy", None

    if meta_version is not None:
        return "modern", meta_version

    if header_version is None:
        return "legacy", "2025-03-26"

    if header_version in LEGACY_VERSIONS:
        return "legacy", header_version

    return "modern", header_version


def respond(bridge, message, headers):
    """The Reply to one JSON-RPC message posted with `headers` (lower-cased)."""

    if not isinstance(message, dict) or message.get("jsonrpc") != "2.0":
        return Reply(400, _error(None, INVALID_REQUEST, "not a JSON-RPC 2.0 message"),
                     rpc="invalid")

    method, ident = message.get("method"), message.get("id")

    # A notification, or a response from a client: accepted with no body.

    if not isinstance(method, str) or "id" not in message:
        return Reply(202, None, method=_printable(method), rpc="notification")

    params = message.get("params")

    if params is None:
        params = {}

    if not isinstance(params, dict):
        return Reply(400, _error(ident, INVALID_PARAMS, "params must be an object"),
                     method=_printable(method), rpc=INVALID_PARAMS)

    meta = params.get("_meta") if isinstance(params.get("_meta"), dict) else {}
    meta_version = meta.get(META_VERSION)
    header_version = headers.get("mcp-protocol-version")
    era, version = _era(method, header_version, meta_version)
    log = {"era": era, "method": _printable(method), "version": version,
           "client": _client_name(meta.get(META_CLIENT) or params.get("clientInfo"))}

    if era == "modern":
        failure = _modern_failure(method, params, headers, header_version, meta_version)

        if failure:
            return Reply(400, _error(ident, *failure), rpc=failure[0], **log)

        # What a strict server would refuse but a client in the field may
        # leave out is served, and named in the log.

        missing = [name for name, absent in (
            ("_meta", not meta), ("Mcp-Method", "mcp-method" not in headers))
            if absent]
        log["lenient"] = ",".join(missing) or None

    reply = _dispatch(bridge, method, ident, params, era == "modern", log)
    code = reply.get("error", {}).get("code") if "error" in reply else None

    if code is None:
        return Reply(200, reply, **log)

    log["rpc"] = code

    # A modern server answers an unknown method 404 with its JSON-RPC body,
    # so a client tells it apart from a server that hosts no MCP endpoint.

    return Reply(404 if era == "modern" and code == METHOD_NOT_FOUND else 200,
                 reply, **log)


def _modern_failure(method, params, headers, header_version, meta_version):
    """The (code, message, data) a modern request is refused with, or None."""

    version = meta_version or header_version

    if header_version is not None and meta_version is not None \
            and header_version != meta_version:
        return (HEADER_MISMATCH, "Header mismatch: MCP-Protocol-Version header "
                f"'{_printable(header_version)}' does not match body "
                f"'{_printable(meta_version)}'")

    if version not in MODERN_VERSIONS:
        return (UNSUPPORTED_VERSION, "Unsupported protocol version",
                {"supported": list(SUPPORTED_VERSIONS),
                 "requested": version if isinstance(version, str) else None})

    sent = headers.get("mcp-method")

    if sent is not None and sent != method:
        return (HEADER_MISMATCH, "Header mismatch: Mcp-Method header does not "
                "match the body method")

    named = headers.get("mcp-name")

    if named is not None and method == "tools/call" \
            and _header_value(named) != params.get("name"):
        return (HEADER_MISMATCH, "Header mismatch: Mcp-Name header does not "
                "match the body name")

    return None


def _dispatch(bridge, method, ident, params, modern, log):
    if method == "initialize":
        asked = params.get("protocolVersion")
        version = asked if asked in LEGACY_VERSIONS else LEGACY_VERSIONS[0]
        log["version"] = version

        return _result(ident, {
            "protocolVersion": version, "capabilities": {"tools": {}},
            "serverInfo": SERVER_INFO, "instructions": INSTRUCTIONS}, False)

    if method == "server/discover":
        return _result(ident, {
            "supportedVersions": list(SUPPORTED_VERSIONS),
            "capabilities": {"tools": {}}, "instructions": INSTRUCTIONS,
            "ttlMs": LIST_TTL_MS, "cacheScope": "public"}, True)

    if method == "ping":
        return _result(ident, {}, modern)

    if method == "tools/list":
        log["tools"] = len(TOOLS)
        listed = {"tools": list(TOOLS)}

        if modern:
            listed.update(ttlMs=LIST_TTL_MS, cacheScope="public")

        return _result(ident, listed, modern)

    if method == "tools/call":
        name, arguments = params.get("name"), params.get("arguments")
        log["tool"] = _printable(name)

        if name not in TOOL_NAMES:
            return _error(ident, INVALID_PARAMS, f"Unknown tool: {_printable(name)}")

        if arguments is not None and not isinstance(arguments, dict):
            return _error(ident, INVALID_PARAMS, "arguments must be an object")

        try:
            value = bridge.call(name, arguments or {})
        except ToolError as exc:
            log["tool_error"] = True

            return _result(ident, _content(str(exc), error=True), modern)
        except Exception as exc:
            log["tool_error"] = True

            return _result(ident, _content(
                f"bridge failure: {type(exc).__name__}: {exc}", error=True), modern)

        return _result(ident, _content(json.dumps(value, ensure_ascii=False, indent=1)),
                       modern)

    return _error(ident, METHOD_NOT_FOUND, f"Method not found: {_printable(method)}")


def _content(text, error=False):
    return {"content": [{"type": "text", "text": text}], "isError": error}


def _result(ident, result, modern):
    """A JSON-RPC result; a modern one carries resultType and the server's name."""

    if modern:
        result = {**result, "resultType": "complete",
                  "_meta": {META_SERVER: SERVER_INFO}}

    return {"jsonrpc": "2.0", "id": ident, "result": result}


def _error(ident, code, text, data=None):
    error = {"code": code, "message": text}

    if data is not None:
        error["data"] = data

    return {"jsonrpc": "2.0", "id": ident, "error": error}


def log_exchange(reply, started):
    """One line per POST: never a header, the token, arguments or a result."""

    fields = {"http": reply.status, **reply.log}
    fields.setdefault("rpc", "ok")
    fields["ms"] = int((time.monotonic() - started) * 1000)
    text = " ".join(f"{key}={value}" for key, value in fields.items()
                    if value is not None)
    sys.stderr.write(f"[{SERVER_NAME}] mcp {text}\n")
    sys.stderr.flush()


def _accepts_json(headers):
    accept = headers.get("accept")

    if accept is None:
        return True

    kinds = {part.split(";", 1)[0].strip().lower() for part in accept.split(",")}

    return bool(kinds & {"application/json", "application/*", "*/*"})


def make_handler(bridge, token, origins=DEFAULT_ORIGINS):
    allowed_origins = {origin.rstrip("/").lower() for origin in origins}

    class Handler(BaseHTTPRequestHandler):
        protocol_version = "HTTP/1.1"

        def log_request(self, code="-", size="-"):
            # Every POST gets its own line from log_exchange; the request line
            # holds the path, which may hold the token.

            pass

        def log_message(self, fmt, *args):
            sys.stderr.write(f"[{SERVER_NAME}] {self.command} "
                             f"{args[1] if len(args) > 1 else ''}\n")

        def _headers(self):
            return {key.lower(): value.strip() for key, value in self.headers.items()}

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

        def _origin_refused(self):
            origin = self.headers.get("Origin")

            if origin is None or origin.rstrip("/").lower() in allowed_origins:
                return False

            reply = Reply(403, _error(None, INVALID_REQUEST, "Origin not allowed"),
                          rpc="origin", origin=_printable(origin))
            self.close_connection = True
            self._answer(reply, time.monotonic())

            return True

        def _send(self, status, body=b"", kind="application/json", extra=()):
            self.send_response(status)

            if body:
                self.send_header("Content-Type", kind)

            for name, value in extra:
                self.send_header(name, value)

            self.send_header("Content-Length", str(len(body)))
            self.end_headers()
            self.wfile.write(body)

        def _answer(self, reply, started):
            body = b"" if reply.body is None else json.dumps(
                reply.body, ensure_ascii=False).encode("utf-8")
            self._send(reply.status, body)
            log_exchange(reply, started)

        def do_GET(self):
            allowed = self._authorised()

            if allowed and self._origin_refused():
                return

            # No server-initiated stream and no session to end: every answer
            # is the response to a POST.

            if allowed:
                self._send(405, extra=(("Allow", "POST"),))
            else:
                self._send(404 if allowed is None else 401)

        def do_DELETE(self):
            self.do_GET()

        def do_POST(self):
            started = time.monotonic()
            allowed = self._authorised()

            # A refusal leaves the body unread: on a kept connection it would
            # be taken for the next request.

            if not allowed:
                self.close_connection = True
                self._send(404 if allowed is None else 401)

                return

            if self._origin_refused():
                return

            headers = self._headers()

            try:
                length = int(headers.get("content-length") or 0)
            except ValueError:
                length = -1

            if length < 0 or length > MAX_BODY:
                self._answer(Reply(413 if length > MAX_BODY else 400, None,
                                   rpc="body"), started)

                return

            raw = self.rfile.read(length)
            kind = headers.get("content-type", "application/json")

            if "json" not in kind.split(";", 1)[0].lower():
                self._answer(Reply(415, None, rpc="content-type"), started)

                return

            if not _accepts_json(headers):
                self._answer(Reply(406, None, rpc="accept"), started)

                return

            try:
                message = json.loads(raw)
            except ValueError:
                self._answer(Reply(400, _error(None, PARSE_ERROR, "Parse error"),
                                   rpc=PARSE_ERROR), started)

                return

            if isinstance(message, list):
                self._answer(self._batch(message, headers), started)
            else:
                self._answer(respond(bridge, message, headers), started)

        def _batch(self, messages, headers):
            # Only 2025-03-26 allowed a batch; a later version is one message
            # per POST.

            if not messages or headers.get("mcp-protocol-version", "2025-03-26") \
                    not in ("2025-03-26", "2024-11-05"):
                return Reply(400, _error(None, INVALID_REQUEST,
                                         "a batch is not allowed at this version"),
                             rpc=INVALID_REQUEST, method="batch")

            replies = [respond(bridge, m, headers) for m in messages]
            bodies = [r.body for r in replies if r.status != 202 and r.body]

            return Reply(200 if bodies else 202, bodies or None, era="legacy",
                         method="batch", size=len(messages))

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


def operator_thinking(profile, budget, environ=None):
    """The profile the bridge gives its sessions: the flags, else the
    environment, else unrestricted. One that does not hold raises."""
    if profile or budget is not None:
        return ThinkingPolicy(profile or "unrestricted", budget)

    return ThinkingPolicy.from_env(environ)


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
    parser.add_argument("--allow-origin", action="append", default=[],
                        help="an Origin a request may carry besides ChatGPT's "
                             "(repeatable)")
    parser.add_argument("--launcher", default=str(APP_DIR / "spear-chat.sh"))
    parser.add_argument("--thinking", choices=PROFILES,
                        help="the thinking profile of every session (default: "
                             "SPEAR_THINKING, else unrestricted)")
    parser.add_argument("--thinking-budget", type=int,
                        help="reasoning tokens per model call, with --thinking bounded")
    parser.add_argument("--new-token", action="store_true",
                        help="replace the stored token (invalidates the old URL)")
    options = parser.parse_args(argv)

    try:
        thinking = operator_thinking(options.thinking, options.thinking_budget)
    except ThinkingConfigurationError as exc:
        parser.error(str(exc))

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
                    else DEFAULT_ALLOWED, thinking=thinking)
    server = ThreadingHTTPServer((options.host, options.port), make_handler(
        bridge, token, DEFAULT_ORIGINS + tuple(options.allow_origin)))
    server.daemon_threads = True

    print(f"{SERVER_NAME}: MCP on http://{options.host}:{options.port}/mcp/<token>")
    print(f"  protocol   : {', '.join(SUPPORTED_VERSIONS)}")
    print(f"  token      : {token_origin}")
    print(f"  roots      : {', '.join(map(str, bridge.roots))}")
    print(f"  state      : {state_dir}")
    print(f"  thinking   : {thinking.describe()}")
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
