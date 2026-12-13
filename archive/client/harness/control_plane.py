"""SPEAR's control plane for the agent core: the Host the core runs against.

The core (agent/) asks to read, write and run; this decides whether it may,
and records what happened. Every operation crosses the same boundary
whichever tool the model used:

  authorize      the router's hard-policy gates -- read-only and advisory
                 turns, target and sibling write scope, project and shell
                 scope, the write gate, the session's mode, arguments.
  resolve_*      the workspace policy: reads, writes and a command's workdir
                 resolve inside the workspace or are refused.
  write/delete   the generated-file and snapshot-tree guards, the mode's
                 confirmation (--safe, --ask, --auto), the checkpoint that
                 makes /undo possible, the audit trail.
  run_command    the command policy (allowlist, write scope, network) and
                 the sandbox; the policy judges the model's command, never
                 the script that carries the session around it.
  after_tool     the evidence and audit record of every call.

The SPEAR operations behind these are passed in as `ports`, so this module
has no dependency on the chat client, and the core has none on this one.
"""

from __future__ import annotations

import json
import os
import re
from typing import Callable, Mapping

from agent.host import CommandOutcome, ToolRecord
from agent.tools import usable_dir
from harness import host_commands
from harness.sandbox import session_scratch

#: How a refusal reads to the model: what was refused and why, in a line.
REFUSED = "refused: {}"

#: SPEAR's refusals were written for its legacy tools (edit_file with
#: old_text/new_text, a scope_reason argument, no deletion tool). The core
#: offers none of those, so a refusal that pointed at them would send the
#: model after a tool or an argument it does not have. Each pair is the legacy
#: wording and what the core's tools make of it.
CORE_VOCABULARY = (
    (re.compile(r" If this file genuinely has to change .*? call again with "
                r"scope_reason saying exactly why\."), ""),
    (re.compile(re.escape("make the change with edit_file, on the requested "
                          "target, or give scope_reason there.")),
     "make the change on the requested target."),
    (re.compile(re.escape("use edit_file. To insert a line, pass the existing "
                          "surrounding line(s) as old_text and those same lines "
                          "plus the new one as new_text.")),
     "use patch. To insert a line, pass the existing surrounding line(s) as "
     "old_string and those same lines plus the new one as new_string."),
    (re.compile(re.escape("edit_file/write_file")), "patch/write_file"),
    (re.compile(re.escape(" — no tool can delete or rename a file. Nothing here "
                          "can do it: say which file should go and why, and leave "
                          "it to the operator. Emptying it instead leaves a file "
                          "behind.")),
     " — delete a file with delete_file; nothing renames one (write the new "
     "path with write_file, then delete_file the old one)."),
    (re.compile(r"'(rm|rmdir|unlink|shred|mv|rename)' is not allowlisted, so the "
                r"pipeline that contains it cannot run\."),
     r"'\1' is not allowlisted, so the pipeline that contains it cannot run: "
     r"delete a file with delete_file; nothing renames one (write the new path "
     r"with write_file, then delete_file the old one)."),
)


#: The policy class of a refusal, named after its reason so that the model
#: can tell a protected file from an interpreter or a boundary without
#: parsing prose. Generic on purpose: the class says what kind of rule
#: refused, never how the rule decides.
POLICY_CLASSES = (
    ("capability", re.compile(r"required capabilities are not allowed|"
                              r"commands are disabled in safe mode")),
    ("control_plane_override", re.compile(r"control-plane override|name is built at run time")),
    ("deletion_set", re.compile(r"deletion set holds protected or pre-existing content|"
                                r"git clean")),
    ("control_plane", re.compile(r"control-plane metadata")),
    ("start_state_edit", re.compile(r"a shell command does not overwrite it|"
                                    r"file named only at run time")),
    ("unreadable", re.compile(r"cannot be read here|quoting cannot be read|"
                              r"substitution is not closed")),
    ("protected_target", re.compile(r"generated file|snapshot copy|git metadata")),
    ("interpreter", re.compile(r"interpreter|running a script file|python3 -m unittest|"
                               r"awk program|test runner|script written in this session")),
    ("outside_workspace", re.compile(r"outside the workspace|escapes the workspace|"
                                     r"leaves the workspace|another tree|outside the project|"
                                     r"sandbox's own mounts")),
    ("scope", re.compile(r"member of the same family|requested target")),
    ("not_allowlisted", re.compile(r"not allowlisted|unapproved executable|mutating find "
                                   r"action|in-place sed|find -\w+ without")),
)


def policy_class(text: str) -> str:
    """The class of the rule behind a refusal, or "" for any other failure."""
    return next((name for name, pattern in POLICY_CLASSES if pattern.search(text)), "")


def core_vocabulary(text: str) -> str:
    """A SPEAR refusal in the coding core's tool vocabulary."""
    for pattern, replacement in CORE_VOCABULARY:
        text = pattern.sub(replacement, text)

    return text


class SpearHost:
    def __init__(self, *, workspace_root: str, authorize: Callable,
                 resolve: Callable, write: Callable, delete: Callable,
                 run: Callable, record: Callable, collation_locale: str | None = None,
                 capabilities=None, knowledge=None, authorization_state=None,
                 status=None, web=None, execute_tool=None):
        self.workspace_root = workspace_root
        # What decides whether a refused capability could be granted now: the
        # session's mode and the turn's own limit. The core stops a turn that
        # keeps asking for one while this stays the same (agent/loop.py).
        self._authorization_state = authorization_state
        # What this turn may reach beyond its tools, by the command that
        # addresses it (host_commands): its external capabilities
        # (capability_gateway.Gateway) and its workspace knowledge
        # (workspace_knowledge.Door). Such a command is answered here and
        # never reaches a shell.
        self.capabilities = capabilities
        self.knowledge = knowledge
        self.status = status
        # The locale the sandboxed commands run under (LANG/LC_ALL), so a
        # listing the core makes itself is ordered the way the model's own
        # `ls` in that sandbox would order it.
        self.collation_locale = collation_locale
        self._authorize = authorize
        self._resolve = resolve
        self._write = write
        self._delete = delete
        self._run = run
        self._record = record
        self._web = web
        # The optional execution port (agent.host.ToolExecutingHost): when
        # set, dispatch.execute delegates the whole call to it instead of the
        # authorize-then-handler path. Prepared seam only -- nothing wires it
        # to the router yet.
        self._execute_tool = execute_tool
        # The core's terminal session as its results show it (agent/tools.py
        # terminal_from_outcome): `cwd`, where a command without workdir
        # starts, and `last`, where the last command finished. A command's
        # relative paths are judged from where it runs, not from the root.
        self._session = {"cwd": None, "last": None}
        # The path the delete_file call being authorised asked for, as written.
        self._deleting = ""

    def authorization_state(self):
        return self._authorization_state() if self._authorization_state else None

    def execute_tool(self, host, state, call_id, name, arguments, available):
        """The prepared execution port (agent.host.ToolExecutingHost).

        The class-level method is only a sentinel: ``__getattribute__`` hides
        it whenever no port was supplied at construction, so ``getattr`` in
        ``dispatch.execute`` finds nothing and the legacy authorize-then-
        handler path keeps running. That is what makes the seam optional --
        and inert -- until the router migration supplies a callback.
        """
        if self._execute_tool is None:
            raise RuntimeError("no execution port configured on this host")

        return self._execute_tool(host, state, call_id, name, arguments, available)

    def __getattribute__(self, name):
        if name == "execute_tool" and \
                object.__getattribute__(self, "__dict__").get("_execute_tool") is None:
            raise AttributeError(
                f"{type(self).__name__!r} object has no attribute {name!r}")

        return object.__getattribute__(self, name)

    @staticmethod
    def _short(message: str) -> str:
        """The refusal line, without SPEAR's internal framing."""
        text = (message or "").strip()

        for prefix in ("ERROR: ", "REFUSED: "):
            if text.startswith(prefix):
                text = text[len(prefix):]

        line = core_vocabulary(text.split("\n", 1)[0])
        kind = policy_class(line)

        return REFUSED.format(f"{line} [policy: {kind}]" if kind else line)

    def command_cwd(self, arguments: Mapping[str, object]) -> str:
        """Where a terminal call runs: its workdir, the session's, or the root."""
        workdir = str(arguments.get("workdir") or "")

        if workdir:
            start = usable_dir(self._session["last"] or self.workspace_root)
            return os.path.normpath(os.path.join(start, os.path.expanduser(workdir)))

        return self._session["cwd"] or self.workspace_root

    def authorize(self, name: str, arguments: Mapping[str, object]) -> str | None:
        # The core's search runs ripgrep on the path as written, which for
        # /tmp would be the host's. The call is pointed at the session's
        # scratch instead, the /tmp every other tool sees.
        if name == "search_files" and isinstance(arguments, dict):
            where = str(arguments.get("path") or "")

            if where.startswith(session_scratch.SANDBOX_TMP):
                resolved, _ = self._resolved(where, "read")

                if resolved and session_scratch.contains(resolved):
                    arguments["path"] = str(resolved)

        # scope_reason is the legacy tools' way past a scope refusal. The
        # core's schemas do not offer it, so it opens nothing here.
        arguments = {key: value for key, value in arguments.items()
                     if key != "scope_reason"}
        cwd = self.command_cwd(arguments) if name == "terminal" else None

        if name == "terminal" and host_commands.recognised(arguments.get("command")):
            return None                     # answered by SPEAR, never run

        if name == "delete_file":
            self._deleting = str(arguments.get("path") or "")

        refusal = self._authorize(name, arguments, cwd)
        return self._short(refusal) if refusal else None

    def _resolved(self, path: str, purpose: str):
        try:
            return self._resolve(path or ".", purpose), None
        except Exception as exc:          # the workspace policy's refusal
            return None, self._short(str(exc))

    def resolve_read(self, path: str):
        return self._resolved(path, "read")

    def resolve_write(self, path: str):
        return self._resolved(path, "write")

    def resolve_workdir(self, path: str):
        return self._resolved(path, "workdir")

    @staticmethod
    def _failed(exc: Exception) -> str:
        """An operation SPEAR could not complete, as the model reads it.

        A defect in a port must end the call, not the session: a checkpoint
        that refused a symbolic link once took the whole CLI down mid-turn.
        """
        return f"refused: the operation failed inside SPEAR ({type(exc).__name__}: {exc})"

    def write_file(self, path: str, content: str, *, action: str) -> str | None:
        try:
            failure = self._write(path, content, action)
        except Exception as exc:                    # noqa: BLE001
            return self._failed(exc)

        return self._short(failure) if failure else None

    def delete_file(self, path: str, reason: str) -> str | None:
        # The core resolved the path, following a link to what it points at.
        # When the path asked for names a link, the link is what is deleted,
        # and the delete port judges it as one.
        requested = self._deleting

        try:
            failure = self._delete(requested if self._names_link(requested) else path, reason)
        except Exception as exc:                    # noqa: BLE001
            return self._failed(exc)

        return self._short(failure) if failure else None

    def _names_link(self, path: str) -> bool:
        if not path:
            return False

        candidate = path if os.path.isabs(path) else os.path.join(self.workspace_root, path)
        directory, refusal = self._resolved(os.path.dirname(candidate), "write")

        return not refusal and os.path.islink(os.path.join(directory, os.path.basename(candidate)))

    def web(self, name: str, arguments: Mapping[str, object]) -> tuple[str, str]:
        allowed = {"search_internet": {"query"}, "fetch_url": {"url", "pages"}}
        if name not in allowed or set(arguments) - allowed[name]:
            return "ERROR: unsupported read-only web arguments", "denied"
        if self._web is None:
            return "ERROR: web access is unavailable in this host", "denied"
        try:
            return self._web(name, arguments)
        except Exception as exc:
            return f"ERROR: web operation failed ({type(exc).__name__})", "failed"

    def run_command(self, command: str, script: str, *, timeout: int,
                    output_chars: int) -> CommandOutcome:
        if host_commands.recognised(command):
            return self._answer(command)

        try:
            outcome = self._run(command, script, timeout, output_chars)
        except Exception as exc:                    # noqa: BLE001
            return CommandOutcome("error", "", -1, self._failed(exc))

        if outcome.status == "denied":
            return CommandOutcome("denied", "", -1, self._short(outcome.summary))

        return outcome

    def _answer(self, command: str) -> CommandOutcome:
        """A host command's answer, whatever is wrong with it."""
        name = host_commands.recognised(command)
        door = {"spear-capability": self.capabilities, "spear-knowledge": self.knowledge,
                "spear-status": self.status}[name]

        if door is None:
            code, text = 1, {"spear-capability": "No external capability is available "
                                                 "in this workspace.",
                             "spear-knowledge": "No workspace knowledge is available "
                                                "to this turn.",
                             "spear-status": "The runtime status is not available "
                                             "to this turn."}[name]
        else:
            try:
                code, text = door.run(command)
            except Exception as exc:                # noqa: BLE001
                code, text = 1, self._failed(exc)

        return host_commands.session_outcome(code, text)

    def after_tool(self, record: ToolRecord) -> None:
        if record.name == "terminal" and not record.refused and not record.timed_out:
            self._follow(record)

        self._record(record)

    def _follow(self, record: ToolRecord) -> None:
        """Move the session mirror as the core moved its session."""
        try:
            result = json.loads(record.result)
        except ValueError:
            return

        workdir = str(record.arguments.get("workdir") or "")
        entered = not (record.exit_code == 126 and "cd: " in str(result.get("output", "")))
        observed = result.get("cwd") or (
            self.command_cwd(record.arguments) if entered else None)

        if observed:
            self._session["last"] = observed

            if not workdir:
                self._session["cwd"] = observed
