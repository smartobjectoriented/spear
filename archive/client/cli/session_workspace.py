"""The session's workspace: bound project, mode, policy, file primitives."""

import os
import re
import sys
import hashlib
import readline
import subprocess
from dataclasses import replace
from pathlib import Path
from task import work_phase
from harness.safeguards.command_policy import AuthorizationResult, CommandPolicy, ToolPolicy
from harness.sandbox.resource_control import ExecutionProfile
from harness.sandbox import BubblewrapSandbox
from harness.tool_primitives import (
    Capability, CommandClassification, DEFAULT_CAPABILITY_POLICY, ExecutionMode, PathPolicyError, ToolResult, shell_argv,
)
from harness.sandbox.tool_runtime import CommandRunner
from harness.sandbox.workspace import SandboxSpec, Workspace, effective_mount_root
from harness import attach_control, provenance
from harness.safeguards import target_policy, write_protection
from harness.safeguards.mutation_boundary import (
    MutationEffect, MutationOutcome, delete_and_verify, observe_change,
    write_and_verify,
)
from state.tracing import EventStatus, EventType, new_action_id
from cli.chat_settings import AUDIT_LOGGER, STATE_DIR
from cli import conversation_sessions
from cli.corpus_registry import load_projects
from cli.terminal_ui import C_ACCENT, C_BOLD, C_DIM, C_RST, tool_result


def sandbox_mount():
    """Where the sandbox shows the current workspace to a bash command.

    Normally the tree's own host path, so what the prompt tells the model and
    what bash sees are literally the same string. Computed by the sandbox's own
    function rather than hardcoded so the two can never disagree.
    """

    if WORKSPACE is None:
        return SandboxSpec().workspace_mount

    return effective_mount_root(WORKSPACE.root)

# Bound by set_project(); named here so helpers can be called before it.

WORKSPACE = None


def extra_roots_note():
    """Name the other writable trees and the ONE way to address them.

    When each tree keeps its own host path there is nothing to translate and
    the note simply lists them. Under the legacy /workspace mount the rule is
    uniform — every extra root is at /workspaces/<name> — so the prompt states
    the rule plus the names rather than a table of paths: a dozen host paths
    repeated every turn would cost more than they inform.
    """

    if WORKSPACE is None or not WORKSPACE.extra_roots:
        return ""

    mount = sandbox_mount()
    mounts = WORKSPACE.mount_map(mount, identity=mount != SandboxSpec().workspace_mount)

    if mount != SandboxSpec().workspace_mount:
        paths = ", ".join(f"`{mounts[str(root)]}`"
                          for root in WORKSPACE.extra_roots)
        return (f" Other declared trees are writable too, at their own paths: "
                f"{paths}. Those paths work in bash AND in "
                f"edit_file/write_file. Relative paths never reach them.")

    names = ", ".join(sorted(mounts[str(root)].rsplit("/", 1)[-1]
                             for root in WORKSPACE.extra_roots))

    return (f" Other declared trees are writable too, each mounted at "
            f"`{mount}s/<name>`: {names}. That path works in bash AND "
            f"in edit_file/write_file — use it, never the host path. Relative "
            f"paths never reach them.")


def enclosing_build_tree(start):
    """The build tree the cwd sits in, if any.

    A component is not buildable on its own: `build.sh usr-so3` lives in the
    umbrella above -- with env.sh, the meta-* layers and the toolchains that
    build/tmp holds -- while the corpus, and therefore the workspace root, is
    the component. Without this the build ran read-only and bitbake died on
    "[Errno 30] Read-only file system: 'pyshtables.py'", which names neither
    the tree nor the reason.

    Recognised by its own entry points rather than by name, so a checkout
    called anything works and a directory that merely happens to sit above the
    cwd does not.
    """
    current = os.path.realpath(start)

    while True:
        if (os.path.isfile(os.path.join(current, "env.sh"))
                and os.path.isfile(os.path.join(current, "scripts", "build.sh"))):
            return current

        parent = os.path.dirname(current)

        if parent == current or current == os.path.expanduser("~"):
            return None

        current = parent


def corpus_roots():
    """The registered corpora, as additional writable roots.

    Deliberately the corpus registry and not an arbitrary list: these are the
    trees the user has already declared as theirs. A stale entry whose tree has
    gone is dropped by the workspace, not fatal here.
    """
    return tuple(spec["path"] for spec in load_projects().values())


def set_project(spec):
    """Bind all corpus-dependent globals. `spec` is a dict
    {"name","path","kind"} -- see the Projects section for the behavioural keys.

    Two distinct roots:
    - CORPUS_ROOT: the registered tree the RAG index/history/memories belong
      to (identity).
    - PROJECT_ROOT: where the TOOLS run = the real current directory. Tools
      always operate on the current tree the user launched in, so an
      edit/bash can never touch the wrong checkout."""
    global PROJECT, PROJECT_ROOT, CORPUS_ROOT, PROJECT_KIND, WORKSPACE
    global COLLECTION_NAME, HISTORY_FILE, DEFAULT_HISTORY_FILE, MEMORIES_FILE
    global PROJECT_SPEC

    # The resolved spec, kept because it is not always IN projects.json: an
    # umbrella session is synthesised from what sits under the cwd, and looking
    # its federation up by name found nothing, so the eight corpora it had just
    # announced were never attached.

    PROJECT_SPEC = dict(spec)
    PROJECT = spec["name"]
    CORPUS_ROOT = os.path.realpath(spec["path"])
    PROJECT_ROOT = os.path.realpath(os.getcwd())   # tools run in the cwd

    # Workspace boundary. The launch directory is the PRIMARY root: relative
    # paths resolve there and nowhere else. The registered corpora are declared
    # as additional roots so a file in another tree can be edited without
    # relaunching — by absolute path, which keeps the intent explicit in the
    # audit trail. --single-root restores the launch-directory-only boundary.

    WORKSPACE = Workspace.from_path(
        PROJECT_ROOT,
        allow_absolute_paths="--allow-absolute-paths" in sys.argv[1:],
        extra_roots=() if "--single-root" in sys.argv[1:]
        else corpus_roots() + tuple(
            t for t in (enclosing_build_tree(PROJECT_ROOT),) if t),
    )

    # The command classifier accepts absolute paths only inside the workspace,
    # and the sandbox now exposes each tree at its own host path: tell it where
    # this project's trees live, or every such path reads as an escape.

    if "COMMAND_POLICY" in globals():
        COMMAND_POLICY.bind_workspace(WORKSPACE)

    # What the trees hold now is what the session did not create: only the
    # rest is its to clean up (provenance.py). Taken beside the startup: the
    # declared trees are every registered corpus.

    provenance.capture(WORKSPACE.roots, background=True,
                       then=attach_control.pin_pristine)

    PROJECT_KIND = spec["kind"]

    # Corpus identity (index/history/memories) is keyed by the CORPUS root,
    # not the cwd -- so subdirs of the same corpus share them. The tag keys
    # history and memories off the corpus IDENTITY, which is the tree; only
    # the collection may be named explicitly, because it is the one thing
    # that can travel separately from the tree.
    #
    # One rule for every corpus. A kind used to select a second one, which
    # gave two corpora a hand-written collection name and hand-written
    # history filenames -- and left `kind` deciding, invisibly, four other
    # things as well. What a corpus does is now what its registry entry says.

    tag = hashlib.md5(CORPUS_ROOT.encode()).hexdigest()[:8]
    COLLECTION_NAME = spec.get("collection") or f"adhoc_{tag}"
    DEFAULT_HISTORY_FILE = f"{STATE_DIR}/history-adhoc-{tag}.json"
    HISTORY_FILE = conversation_sessions.history_file(DEFAULT_HISTORY_FILE,
                                                      CONVERSATION)
    MEMORIES_FILE = f"{STATE_DIR}/memories-adhoc-{tag}.md"

    # One explicit memory store, named. The benchmark needs to hand a run its
    # own memories without writing them into the workspace it is measuring --
    # a memory the model can simply `cat` tests nothing about memory.

    if os.environ.get("SPEAR_MEMORIES_FILE"):
        MEMORIES_FILE = os.environ["SPEAR_MEMORIES_FILE"]


PROJECT_SPEC = {}

# The conversation this process holds, None for the corpus's default one.

try:
    CONVERSATION = conversation_sessions.validate_name(
        os.environ.get("SPEAR_SESSION", "").strip() or None)
except conversation_sessions.ConversationError as exc:
    raise SystemExit(f"--session: {exc}") from None

# Bound at import for piped/module use; re-resolved in main() for the CLI.
# The current directory, because that is the one thing true of every
# deployment -- it used to be a named checkout that existed on one machine.

set_project({"name": "adhoc:" + (os.path.basename(os.getcwd().rstrip("/"))
                                 or "cwd"),
             "path": os.getcwd(), "kind": "generic"})

def execution_mode_from_argv(argv):
    """Map legacy permission flags onto the explicit Phase 1 modes."""
    mode = ExecutionMode.SAFE

    for arg in argv:
        if arg in ("--safe",):
            mode = ExecutionMode.SAFE
        elif arg in ("--ask", "--confirm", "--no-bypass"):
            mode = ExecutionMode.ASK
        elif arg in ("--auto", "--bypass-permissions", "--yolo", "-y"):
            mode = ExecutionMode.AUTO

    return mode


def capability_policy_from_argv(argv):
    """Apply the sole Phase 1c-6 capability restriction flag."""
    policy = DEFAULT_CAPABILITY_POLICY

    if "--no-network" in argv:
        policy = policy.without_network()

    return policy


# Safe is now the default.  Keep BYPASS_PERMISSIONS as a legacy display flag;
# policy decisions below use EXECUTION_MODE directly.

EXECUTION_MODE = execution_mode_from_argv(sys.argv[1:])
CAPABILITY_POLICY = capability_policy_from_argv(sys.argv[1:])
BYPASS_PERMISSIONS = EXECUTION_MODE == ExecutionMode.AUTO


# ── file / shell helpers ──────────────────────────────────────────────

def resolve_path(path):
    """Resolve a filesystem tool path inside the canonical workspace."""
    return WORKSPACE.resolve(str(path).strip().strip("'\""))


def outside_read(path):
    """The path a read beyond the declared trees reaches, or None.

    The terminal may read outside the trees by absolute path, vetted
    (CommandPolicy._outside_read_target); read_file and search_files reach
    the same paths under the same vetting. They read on this side of the
    sandbox, where no mask hides a credential, so a directory holding one is
    refused whole.
    """

    from harness.safeguards.command_policy import credential_paths

    value = os.path.expanduser(str(path).strip().strip("'\""))

    if not value.startswith("/"):
        return None

    literal = os.path.normpath(value)
    _, refusal = COMMAND_POLICY._outside_read_target(literal)

    if refusal:
        raise PathPolicyError(refusal)

    if any(secret.startswith(literal.rstrip("/") + "/") for secret in credential_paths()):
        raise PathPolicyError(
            f"{literal} holds credentials: name the file you need under it, or "
            f"search it with grep in the terminal, where they are masked.")

    return literal


def confirm(prompt):
    """Interactive approval callback used by the ask-mode policy."""

    if EXECUTION_MODE == ExecutionMode.AUTO:
        print(f"  {prompt} {C_DIM}— auto-accepted (bypass permissions){C_RST}")
        return True

    if EXECUTION_MODE == ExecutionMode.SAFE:
        return False

    print(f"  {prompt}")
    print(f"  {C_ACCENT}❯{C_RST} 1. Yes {C_DIM}(Enter){C_RST}")
    print(f"    2. No")

    try:
        answer = input(f"  ").strip().lower()
    except (EOFError, KeyboardInterrupt):
        print()
        return False

    # keep confirmation answers out of the arrow-key input history
    # (no-op when stdin is not a tty: readline records nothing there)

    n = readline.get_current_history_length()

    if answer and n > 0 and (readline.get_history_item(n) or "").strip().lower() == answer:
        readline.remove_history_item(n - 1)

    return answer in ("", "1", "o", "oui", "y", "yes")


def safe_mode_refusal(action):
    """The categorical refusal, before any check on the content.

    The content heuristics run first for a reason -- they are about the edit
    itself, and in --ask they run before the operator is asked to approve
    one. But in --safe no approval is coming, so a refusal that reports the
    CONTENT is answering a question nobody can reach: told "probe.c exists
    and is much larger than your proposed content -- use edit_file for
    targeted changes", the model was being pointed at a tool that safe mode
    also refuses.

    Returns the refusal text, or None when the mode permits mutation at all.
    It does not name a way around the mode: there is none inside a session.
    """
    if EXECUTION_MODE != ExecutionMode.SAFE:
        return None

    return (f"ERROR: {action} is refused -- this session runs in safe mode, "
            f"where nothing is written. No other tool or command can write "
            f"either. Say what the change would be, in full, and stop there.")


def mutation_permitted(agent_context=None):
    """May this turn change the tree at all -- before anything is proposed?

    Two independent permissions, and the harness needs BOTH before it turns
    model output into an action of its own:

      task    the user asked for an inspection and said not to modify
      policy  --safe forbids mutation whatever was asked

    Asked to inspect a file and told "Do not modify anything", under --safe,
    the harness took the model's printed listing, spent a model call asking
    it to re-express the rewrite as edit_file calls, and then executed a
    write_file the tool view had deliberately withheld. Nothing was written
    -- a size heuristic happened to refuse it, and safe mode would have
    refused after that -- but the turn had manufactured a mutation attempt
    out of a read-only request and advised the model to try another one.

    So this is asked FIRST, before any mutation-specific heuristic runs. A
    refusal that arrives after the proposal is built has already cost the
    round it was meant to save.
    """

    if getattr(agent_context, "read_only", False):
        return False

    return EXECUTION_MODE != ExecutionMode.SAFE


def authorize_mutation(prompt, *, action, paths=(), command=None):
    """Authorize a mutation and audit every rejected/cancelled attempt."""
    result = ToolPolicy(EXECUTION_MODE, approve=confirm).authorize_mutation(prompt)

    if result is not None:
        AUDIT_LOGGER.record_mutation(
            action=action, mode=EXECUTION_MODE, workspace=WORKSPACE,
            paths=paths, command=command,
            approved=False if result.status in ("denied", "cancelled") else None,
            result=result,
        )

    return result


def audit_mutation_result(action, result_text, *, paths=(), command=None):
    """Write metadata-only audit event for an authorized mutation attempt."""

    if result_text.startswith("OK:"):
        result = ToolResult("ok", result_text[3:].strip())
    elif result_text.startswith("CANCELLED"):
        result = ToolResult("cancelled", result_text)
    else:
        result = ToolResult("failed", result_text[:500])

    AUDIT_LOGGER.record_mutation(
        action=action, mode=EXECUTION_MODE, workspace=WORKSPACE,
        paths=paths, command=command, approved=True, result=result,
    )


def audit_rejected_mutation(action, summary, *, paths=()):
    """Record a mutation rejected before authorization (for example a bad path)."""
    AUDIT_LOGGER.record_mutation(
        action=action, mode=EXECUTION_MODE, workspace=WORKSPACE, paths=paths,
        approved=False, result=ToolResult("invalid_path", summary[:500]),
    )


#: Router refusals that are mutation denials and belong in the mutation trail.
#: Named here rather than inferred from the status: a DENIED envelope may be a
#: role refusal or a repeat suppression, which are not mutations at all.
_ROUTER_MUTATION_DENIALS = frozenset({
    "read_only_task", "execution_mode_denied", "outside_requested_scope",
    work_phase.NO_AUTHORITY, work_phase.NO_IMPLEMENTATION,
    work_phase.NO_PLAN, work_phase.REVIEW_IS_READ_ONLY,
})

#: What the operator is told when the router refuses a call, keyed by the
#: category it stamped on the envelope.
#:
#: These refusals happen BEFORE dispatch, so the handler that would normally
#: render the call never runs and the terminal shows nothing at all: watched
#: live, a session refused two edit_file calls in safe mode and the screen
#: went straight from the model's sentence to the next one. The model was
#: told; the person watching was not.
#:
#: Keyed on the category rather than on failure in general, because a handler
#: that fails has already printed its own result -- ``error_category`` there
#: is the generic "failed", and these names are the router's own.
#:
#: Each line says what happened and stops. None of them names another mode, a
#: flag, or a different tool: the refusal is not a menu, and a turn that reads
#: one as an invitation spends its remaining rounds proving it.
_ROUTER_REFUSAL_NOTICES = {
    "read_only_task": "the task is read-only",
    "outside_requested_scope": "outside the target the request named",
    "outside_project": "outside this project",
    # Not permanent, unlike the one above, and the line says so: the turn has
    # not finished working out what it is changing.
    work_phase.NO_AUTHORITY: "the authoritative source has not been read yet",
    work_phase.NO_IMPLEMENTATION: "the implementation has not been read yet",
    work_phase.NO_PLAN: "no evidence-backed plan has been recorded yet",
    work_phase.REVIEW_IS_READ_ONLY: "the normative review is read-only",
    "execution_mode_denied": "unavailable in {mode} mode",
    "permission_denied": "not available to this role",
    "failed_action_repeated": "this call already failed this turn",
    "cached_action_repeated": "this call was already answered this turn",
    "interrupted": "interrupted before it ran",
}


def announce_router_refusal(name, envelope):
    """One line for a call the router refused before any handler saw it.

    Returns True when something was printed, so the caller can be held to
    exactly one notice per refused call.
    """
    phrase = _ROUTER_REFUSAL_NOTICES.get(envelope.error_category)

    if phrase is None:
        return False

    tool_result(f"{name} refused: {phrase.format(mode=EXECUTION_MODE)}")

    return True


def audit_denied_mutation(action, summary, *, paths=()):
    """Record a mutation the POLICY refused, before it was ever proposed.

    Not `audit_rejected_mutation`: that one records a malformed request and
    files it as `invalid_path`. A mutation stopped because the session may
    not write is denied, and the trail has to say which of the two happened
    -- they call for different responses from whoever reads it.
    """
    AUDIT_LOGGER.record_mutation(
        action=action, mode=EXECUTION_MODE, workspace=WORKSPACE, paths=paths,
        approved=False, result=ToolResult("denied", summary[:500]),
    )


def find_file(name):
    """Resolve a filename or partial path to a full path, relative to the
    current workspace. Falls back to a recursive workspace walk (was build/-only;
    now generic so it works in any corpus)."""

    try:
        fpath = resolve_path(name)
    except PathPolicyError:
        return None

    if fpath.is_file():
        return fpath

    basename = Path(str(name)).name
    candidates = []

    for root, dirs, files in os.walk(WORKSPACE.root, followlinks=False):
        dirs[:] = [d for d in dirs if d not in {".git", "tmp"}]

        if basename in files:
            # Feed the resolver a workspace-relative path: it rejects absolute
            # ones unless --allow-absolute-paths, so handing it `root/basename`
            # dropped every candidate and made this whole walk dead code.  The
            # resolver stays the containment authority; only the form changes.

            candidate = Path(root) / basename

            try:
                relative = candidate.relative_to(WORKSPACE.root)
            except ValueError:
                continue

            try:
                candidates.append(WORKSPACE.resolve(relative))
            except PathPolicyError:
                continue

    if len(candidates) == 1:
        return candidates[0]

    if len(candidates) > 1:
        for candidate in candidates:
            if str(name).replace("/", "") in candidate.relative_to(WORKSPACE.root).as_posix().replace("/", ""):
                return candidate

        return candidates[0]

    return None


def read_file(path):
    try:
        resolve_path(path)
    except PathPolicyError as e:
        audit_rejected_mutation("edit_file", str(e), paths=(path,))
        return f"ERROR: {e}"

    fpath = find_file(path)

    if not fpath:
        return f"ERROR: file not found: {path}"

    relpath = os.path.relpath(fpath, PROJECT_ROOT)

    with fpath.open("r", encoding="utf-8", errors="replace") as f:
        content = f.read()

    header = f"[file: {relpath}]\n"

    if len(content) > 15000:
        content = content[:15000] + f"\n... (truncated, {len(content)} chars total)"

    return header + content


# 128 + SIGPIPE. With pipefail on, `find . | head -5` reports 141 because head
# closes the pipe and find dies on it -- which is exactly what `| head` is FOR.
# Reporting it as a failure would have the model chase a phantom error on one
# of its most common idioms, so this one code stays silent. `make | tail` is
# unaffected: tail drains its input, so make's real exit status propagates.

SIGPIPE_EXIT = 141


# What the carried-over session may export that would steer git, or a
# program git runs, while it writes its records.

_STEERING_EXPORT = re.compile(r"^(?:GIT_(?!PAGER$)\w+|XDG_\w+|LD_\w+|BASH_ENV|ENV|EDITOR|VISUAL)$")


def _session_exports(script):
    """{name: value} that a terminal session script restores before its command."""
    found = {}

    for line in (script or "").splitlines():
        match = re.match(r'declare -x ([A-Za-z_]\w*)(?:="((?:[^"\\]|\\.)*)")?$', line)

        if match:
            found[match.group(1)] = re.sub(r"\\(.)", r"\1", match.group(2) or "")

    return found


def _git_is_steered(cmd, script, aliases):
    """Whether the session around `cmd` makes its git something else.

    An export that redirects git or loads code into it, a HOME other than
    the sandbox's, or a writable directory ahead of the system's git on PATH
    that holds a `git`, or could by the time a second git command runs.
    """
    spec = SandboxSpec()
    exports = _session_exports(script)

    if any(_STEERING_EXPORT.match(name) for name in exports):
        return True

    if exports.get("HOME", spec.home) != spec.home:
        return True

    writable = [str(root) for root in WORKSPACE.roots] + [spec.home] + list(aliases.values())
    several = sum(argv[0] == "git" for argv in COMMAND_POLICY.stage_argvs(cmd)) > 1

    for entry in exports.get("PATH", spec.path).split(":"):
        if entry in ("/usr/bin", "/bin"):
            return False

        if not entry.startswith("/"):
            return True

        host = next((path + entry[len(inside):] for inside, path in aliases.items()
                     if entry == inside or entry.startswith(inside.rstrip("/") + "/")), entry)

        if write_protection.within(os.path.realpath(host), writable) and (
                several or os.path.lexists(os.path.join(host, "git"))):
            return True

    return False


def _host_paths():
    """A function from a path as the sandbox names it to the host's."""
    mount = effective_mount_root(WORKSPACE.root)
    aliases = {inside: host for host, inside in WORKSPACE.mount_map(
        mount, identity=mount != SandboxSpec().workspace_mount).items() if inside != host}

    def host(path):
        for inside, outside in aliases.items():
            if path == inside or path.startswith(inside.rstrip("/") + "/"):
                return outside + path[len(inside):]

        return path

    return host


_UNREAD_WORD = re.compile(r"[$`*?\[\]{}~]")


def _stages_where(cmd, cwd, host):
    """(directory, argv) for each stage of `cmd`, its `cd`s followed.

    The directory is None once a `cd` names a place that cannot be read.
    """
    directory = host(cwd)

    for argv in COMMAND_POLICY.stage_argvs(cmd):
        if argv[0] == "cd":
            operands = [word for word in argv[1:] if word not in ("-P", "-L", "--")]

            if directory is None or len(operands) != 1 or _UNREAD_WORD.search(operands[0]):
                directory = None
            else:
                directory = os.path.normpath(os.path.join(directory, host(operands[0])))

            continue

        yield directory, argv


def _git_clean_targets(cmd, cwd):
    """(objects, refusal) for the `git clean` stages of `cmd`.

    What git clean removes is listed first by the same command with -n, and
    each object is judged as delete_file would judge it (provenance.py): the
    session's own objects may go; one from the start state, a protected one
    or one in a tree whose start state is unknown stops the command. A clean
    whose deletion set cannot be listed does not run.
    """
    host = _host_paths()
    targets = []

    for directory, argv in _stages_where(cmd, cwd, host):
        if argv[0] != "git":
            continue

        parsed = COMMAND_POLICY.git_command(argv)

        if parsed is None or parsed[0] != "clean":
            if parsed is None and "clean" in argv:
                return (), "git clean with these options cannot be read here, so it cannot run"

            continue

        if (directory is None or COMMAND_POLICY.steers_git(cmd)
                or any(_UNREAD_WORD.search(word) for word in argv)):
            return (), "what this git clean would remove cannot be read here, so it cannot run"

        for word in parsed[1]:
            directory = os.path.normpath(os.path.join(directory, host(word)))

        options = []
        arguments = argv[argv.index("clean") + 1:]

        # A dry run removes nothing.

        if any(word in ("-n", "--dry-run") or (re.fullmatch(r"-[a-zA-Z]+", word) and "n" in word)
               for word in arguments if word != "--"):
            continue

        for word in arguments:
            if word in ("-i", "--interactive") or (
                    re.fullmatch(r"-[a-zA-Z]+", word) and "i" in word):
                return (), "an interactive git clean cannot run here"

            if word in ("-q", "--quiet"):
                continue

            options.append(word.replace("q", "") if re.fullmatch(r"-[a-zA-Z]+", word) else word)

        try:
            listing = subprocess.run(
                ["git", "-c", "core.fsmonitor=false", "clean", "-n",
                 *options],
                cwd=directory, capture_output=True, text=True, timeout=60,
                env={key: value for key, value in os.environ.items()
                     if not key.startswith("GIT_")})
        except (OSError, subprocess.TimeoutExpired):
            return (), "what this git clean would remove could not be listed, so it cannot run"

        if listing.returncode != 0:
            return (), "what this git clean would remove could not be listed, so it cannot run"

        for line in listing.stdout.splitlines():
            if not line.startswith("Would remove "):
                continue

            name = line[len("Would remove "):]
            path = os.path.normpath(os.path.join(directory, name))

            if not provenance.known(path):
                return (), (f"git clean would remove {name}, in a tree whose start state is "
                            f"not known, so it cannot run")

            refusal = provenance.removal_refusal(path, name.rstrip("/"))

            if refusal:
                return (), (f"git clean: {target_policy.deletion_set_refusal(refusal)}. "
                            f"git clean removes only what this session created")

            targets.append(os.path.join(os.path.realpath(os.path.dirname(path)),
                                        os.path.basename(path)))

    return tuple(targets), ""


def _session_cleanup(cmd, cwd):
    """(objects, refusal) for a command that only removes named objects.

    ((), "") when the command is not such a command; the objects, as host
    paths, when every one was created in this session; a refusal naming the
    first that was not.
    """
    plan = COMMAND_POLICY.cleanup_plan(cmd)

    if plan is None:
        return (), ""

    host = _host_paths()
    directory, targets = host(cwd), []

    for kind, words, _ in plan:
        if kind == "cd":
            directory = os.path.normpath(os.path.join(directory, host(words[0])))
            continue

        for word in words:
            path = os.path.normpath(os.path.join(directory, host(word)))

            if not os.path.lexists(path):
                continue

            # With no start state for the tree, nothing is the session's: the
            # command keeps the refusal it had.

            if not provenance.known(path):
                return (), ""

            refusal = provenance.removal_refusal(path, word)

            if refusal:
                return (), (f"{refusal}. A command removes only what this session created; "
                            f"a file from the start state is deleted with delete_file.")

            targets.append(os.path.join(os.path.realpath(os.path.dirname(path)),
                                        os.path.basename(path)))

    return tuple(targets), ""


def _restricted_refusal(result, missing, restriction):
    """A refusal that names the turn's limit, not the session's launch mode.

    The capability hint offers --ask or --auto, which a session launched
    --auto already has: the model was told to ask for a mode it was in, and
    the operator saw a banner that contradicted the refusal.
    """
    kind, reason = restriction
    names = ", ".join(sorted(capability.value for capability in missing))
    advice = {
        "request": ("Do not try another spelling of the change: answer with "
                    "what you found and what you would change. A command "
                    "that needs only the workspace still runs, with the trees "
                    "read-only. A later request that does not prohibit changes "
                    "can make them."),
        "gate": ("Writes open once the planned change is recorded and its "
                 "sources read; continue the investigation first."),
        "role": "Report what you found to the main agent instead.",
    }.get(kind, "")

    return replace(result, summary=(
        f"required capabilities are not allowed: {names} for this turn, "
        f"because {reason}. The session's {EXECUTION_MODE.value} mode does not "
        f"lift a limit the turn itself set. {advice}").rstrip())


_SESSION_CD = re.compile(r"^builtin cd -- (.+) \|\| exit 126$", re.M)


def session_start(cwd):
    """(where a terminal command starts, a path to bind for it, why it moved).

    The session's directory is carried from one command to the next, but the
    sandbox is built anew for each, binding outside the trees only what the
    command names. A directory outside them that an earlier command entered
    is bound read-only like a named one; a directory that is gone, or that
    no read may reach, gives way to the workspace root rather than failing
    every later command with exit 126.
    """

    root = effective_mount_root(WORKSPACE.root) if WORKSPACE is not None else None

    if not cwd or root is None or os.path.normpath(cwd) == os.path.normpath(root):
        return cwd, None, ""

    if COMMAND_POLICY._inside_sandbox(cwd):
        try:
            reachable = resolve_path(cwd).is_dir()
        except Exception:                   # noqa: BLE001
            reachable = False

        return (cwd, None, "") if reachable else (root, None, "it no longer exists")

    target, refusal = COMMAND_POLICY._outside_read_target(cwd)

    if target is not None and os.path.isdir(target):
        return cwd, target, ""

    return root, None, (refusal.rstrip(".") if refusal else "it no longer exists")


def _start_elsewhere(script, cwd, start, reason):
    """The session script, entering `start` where it would have failed on `cwd`."""

    import shlex

    notice = (f"spear: the session directory {cwd} is not reachable ({reason}); "
              f"this command runs in {start}")
    line = (f"{{ printf '%s\\n' {shlex.quote(notice)} >&2; "
            f"builtin cd -- {shlex.quote(start)}; }} || exit 126")

    return _SESSION_CD.sub(lambda _: line, script, count=1)


def run_cmd_result(cmd, need_confirm=True, cancellation=None, execution_mode=None,
                   exec_cmd=None, timeout=None, output_chars=None, cwd=None,
                   restriction=("", ""), effects=None):
    """Return the security substrate's structured command result.

    `cmd` is what is classified and authorised. `exec_cmd`, when given, is
    what runs in its place: the same command inside a harness-built script
    (the terminal's carried-over session), never anything the policy did not
    judge -- and judged as the script it runs in. `timeout` replaces the
    sandbox's default for this call. `cwd` is where the command starts, for
    reading the relative paths it names. `restriction` is the turn's own
    limit, (kind, reason) from tool_handlers.turn_restriction, when
    `execution_mode` narrows the session's mode for it. `effects`, a dict
    when given, receives under "written" the (stage, file) pairs of the
    files the command names as written that it did change, when they could
    all be named and looked at.
    """
    # The coding core's control plane answers gateway commands before they
    # get here. One that arrives anyway came from a runtime that has no
    # gateway, and no shell ever runs it.
    from harness import host_commands

    if host_commands.recognised(cmd):
        return ToolResult("denied", f"{host_commands.recognised(cmd)} is not available on "
                                    f"this runtime; nothing was run")

    mode = execution_mode or EXECUTION_MODE
    start_bind = None

    if exec_cmd and cwd:
        start, start_bind, moved = session_start(cwd)

        if moved:
            exec_cmd = _start_elsewhere(exec_cmd, cwd, start, moved)

        cwd = start

    assessment = (COMMAND_POLICY.classify_script(cmd) if exec_cmd
                  else COMMAND_POLICY.classify(cmd))

    if start_bind and start_bind not in assessment.host_read_paths:
        assessment = COMMAND_POLICY._with_host_reads(
            assessment, (*assessment.host_read_paths, start_bind))

    authorization = COMMAND_POLICY.authorize(assessment, mode,
                                               approve=confirm)
    missing = (assessment.required_capabilities
               - COMMAND_POLICY.available_capabilities(mode))
    read_only_test = False

    # A turn told not to change anything may still run what it needs to look
    # with -- a test, a script, a `sleep` -- under the session's own mode,
    # with the trees mounted read-only: the mount, not a guess at what the
    # command might write, keeps the prohibition.

    if (not authorization.allowed and restriction[0] == "request"
            and EXECUTION_MODE != ExecutionMode.SAFE
            and missing <= {Capability.WORKSPACE_WRITE}):
        widened = COMMAND_POLICY.authorize(assessment, EXECUTION_MODE, approve=confirm)

        if widened.allowed:
            authorization, read_only_test = widened, True

    # A command that only removes what this session created gets the
    # authority delete_file has, no more (provenance.py): every object it
    # names must have been created in this session.

    cleanup = ()

    if assessment.classification == CommandClassification.DANGEROUS and WORKSPACE is not None:
        cleanup, refusal = _session_cleanup(cmd, cwd or str(WORKSPACE.root))

        if refusal:
            authorization = AuthorizationResult(ToolResult("denied", f"command denied: {refusal}"))
        elif cleanup:
            assessment = replace(
                assessment, classification=CommandClassification.WORKSPACE_MUTATING,
                reason="session cleanup", required_capabilities=frozenset({
                    Capability.FILESYSTEM_READ, Capability.WORKSPACE_WRITE,
                    Capability.SHELL_COMPLEX}))
            authorization = COMMAND_POLICY.authorize(assessment, mode, approve=confirm)

    # The other route to a deletion: git clean removes only what this
    # session created.

    if authorization.allowed and WORKSPACE is not None:
        cleaned, refusal = _git_clean_targets(cmd, cwd or str(WORKSPACE.root))

        if refusal:
            authorization = AuthorizationResult(ToolResult("denied", f"command denied: {refusal}"))
        else:
            cleanup = tuple(cleanup) + cleaned

    if authorization.result is not None:
        if (assessment.classification != CommandClassification.READ_ONLY
                or assessment.required_capabilities):
            AUDIT_LOGGER.record_mutation(
                action="command", mode=mode, workspace=WORKSPACE,
                command=cmd, approved=False, result=authorization.result,
                required_capabilities=assessment.required_capabilities,
                granted_capabilities=authorization.granted_capabilities)

        if (restriction[0] and missing and authorization.result.status == "denied"
                and assessment.classification != CommandClassification.DANGEROUS
                and missing <= COMMAND_POLICY.available_capabilities(EXECUTION_MODE)):
            return _restricted_refusal(authorization.result, missing, restriction)

        return authorization.result

    granted_capabilities = authorization.granted_capabilities

    if read_only_test:
        granted_capabilities = granted_capabilities - {Capability.WORKSPACE_WRITE}

    # SPEAR_SANDBOX_NETWORK=all: the operator gives every command the
    # sandbox's network, not only the clients the policy knows (curl, git
    # clone); --no-network still closes it.

    if (os.environ.get("SPEAR_SANDBOX_NETWORK", "").strip().lower() == "all"
            and Capability.NETWORK in COMMAND_POLICY.available_capabilities(mode)):
        granted_capabilities = granted_capabilities | {Capability.NETWORK}

    builds = COMMAND_POLICY.builds(cmd)
    protected = ()
    git_dirs = ()

    # What the command names that no tool may change is bound read-only
    # under it, whatever program would write it (write_protection.py).

    if Capability.WORKSPACE_WRITE in granted_capabilities and WORKSPACE is not None:
        mount = effective_mount_root(WORKSPACE.root)
        aliases = {inside: host for host, inside in WORKSPACE.mount_map(
            mount, identity=mount != SandboxSpec().workspace_mount).items() if inside != host}
        tmpdir = getattr(COMMAND_RUNNER.sandbox, "session_tmpdir", None)

        if tmpdir:
            aliases[SandboxSpec().tmpdir] = tmpdir

        protected = write_protection.command_files(
            cmd, WORKSPACE.roots, cwd=cwd or str(WORKSPACE.root), build=builds,
            aliases=aliases)
        protected = tuple(path for path in protected
                          if not any(path == target or path.startswith(target + "/")
                                     for target in cleanup))

        # A git command keeps its own repository's records, and only when the
        # command is git's alone, run as itself (CommandPolicy.git_writes).

        steps = COMMAND_POLICY.git_writes(cmd)

        if steps and not _git_is_steered(cmd, exec_cmd, aliases):
            git_dirs = write_protection.git_dirs(steps, WORKSPACE.roots,
                                                 cwd=cwd or str(WORKSPACE.root), aliases=aliases)

    profile = ExecutionProfile.from_capabilities(
        granted_capabilities,
        assessment.host_read_paths if Capability.HOST_READ in granted_capabilities else (),
        git_dirs=git_dirs, guard_outputs=not builds, protected_paths=protected,
        cleanup_paths=cleanup,
    )
    sandboxed = False

    # Every authorized external command crosses the same execution boundary.
    # Classification controls only argv shape; ExecutionProfile controls the
    # sandbox mounts and network backend.

    availability = COMMAND_RUNNER.ensure_sandbox(WORKSPACE, profile)

    if availability.ok:
        argv = (shell_argv(exec_cmd) if exec_cmd
                else list(assessment.argv) if assessment.classification
                != CommandClassification.SHELL_COMPLEX
                else shell_argv(cmd))
        sandbox = COMMAND_RUNNER.sandbox
        default_timeout = getattr(sandbox, "timeout_seconds", None)
        default_chars = getattr(sandbox, "max_output_chars", None)

        # The attach state is the attach's own, and what a build removes from
        # the start state must be its own output (attach_control.py).

        watched = Capability.WORKSPACE_WRITE in granted_capabilities and WORKSPACE is not None
        attach_before = attach_control.snapshot() if watched else {}
        objects_before = attach_control.present_start_objects() if watched and builds else []
        pristine_before = attach_control.pristine_state() if watched and builds else {}
        started = attach_control.now()
        named = _watched_writes(cmd, cwd) if effects is not None else None
        states = {path: _file_state(path) for _, path in named or ()}

        try:
            if timeout and default_timeout is not None:
                sandbox.timeout_seconds = timeout

            if output_chars and default_chars is not None:
                sandbox.max_output_chars = max(default_chars, output_chars)

            result = COMMAND_RUNNER.run_sandboxed(
                WORKSPACE, argv, profile, availability=availability,
                cancellation=cancellation,
            )
        finally:
            if default_timeout is not None:
                sandbox.timeout_seconds = default_timeout

            if default_chars is not None:
                sandbox.max_output_chars = default_chars

        if named is not None:
            effects["written"] = _seen_writes(named, states)

        if watched:
            result = _attach_and_build_effects(cmd, result, mode, attach_before, objects_before,
                                               pristine_before, started, builds)

        # A clone adds a repository, and a build a generated tree, that the
        # next command must find protected.

        if builds or COMMAND_POLICY.writes_git(cmd):
            write_protection.forget()

        sandboxed = True
    else:
        result = availability

        if effects is not None:
            effects["written"] = ()

    # A read that left the declared trees is recorded even though it is
    # read-only: what the assistant looked at outside the workspace is exactly
    # what the audit trail exists to answer.

    if (assessment.classification != CommandClassification.READ_ONLY
            or assessment.required_capabilities & {Capability.NETWORK,
                                                   Capability.HOST_READ}):
            AUDIT_LOGGER.record_mutation(
                action="command", mode=mode, workspace=WORKSPACE,
            command=cmd, approved=True, result=result, sandboxed=sandboxed,
            required_capabilities=assessment.required_capabilities,
            granted_capabilities=granted_capabilities,
            execution_profile=profile.audit_metadata())

    if result.status == "timeout":
        # Actionable message so the model self-corrects instead of re-running
        # the same blind command. A bare `find` over this workspace walks the
        # huge generated/third-party trees and never returns in time.

        hint = ""

        if cmd.lstrip().startswith("find "):
            hint = (" — a find over the whole tree is too slow here. Restrict "
                    "the start path (e.g. so3/usr/src, so3/so3, avz, build/"
                    "meta-*), and/or prune heavy dirs: "
                    "find <dir> -name '<pat>' -not -path '*/build/tmp/*' "
                    "-not -path '*/.git/*'. Or grep -rn '<sym>' <subdir>.")

        return ToolResult("timeout", f"timed out ({timeout or 45}s){hint}")

    return result


def _watched_writes(cmd, cwd):
    """(stage, host path) for each file `cmd` names as written inside the
    workspace, or None when they cannot all be named. One outside the
    workspace is left out: a write there changes no delivered source."""
    from completion import verdict as completion

    if WORKSPACE is None:
        return None

    targets = completion.write_targets(cmd, str(cwd or WORKSPACE.root))

    if targets is None:
        return None

    found = []

    for stage, path in targets:
        host, _ = WORKSPACE._from_mount_path(Path(path))

        if WORKSPACE._containing_root(host) is not None:
            found.append((stage, str(host)))

    return tuple(found)


def _file_state(path):
    """What tells one state of a file from the next; a file that cannot be
    looked at compares unequal to everything, so it counts as changed."""
    try:
        state = os.stat(path)
    except FileNotFoundError:
        return None
    except OSError:
        return object()

    return (state.st_mode, state.st_size, state.st_mtime_ns, state.st_ctime_ns, state.st_ino)


def _seen_writes(named, states):
    """The named files whose state is no longer the one recorded before.

    A directory's own state stays the same when a file in it is
    overwritten, so a directory named as a destination counts as changed.
    """
    return tuple((stage, path) for stage, path in named
                 if os.path.isdir(path) or _file_state(path) != states[path])


def _attach_and_build_effects(cmd, result, mode, attach_before, objects_before, pristine_before,
                              started, builds):
    """Undo what a command did to the attach state, report what a build
    removed that it did not own, and, after a successful updiff, record the
    attached tree as the state its series reproduces."""
    notes = []
    restored = attach_control.enforce(attach_before, build=builds)

    if restored:
        notes.append(f"policy: the attach state is control-plane metadata; restored "
                     f"{', '.join(_label(path) for path in restored[:5])}")
        AUDIT_LOGGER.record_mutation(
            action="attach_metadata_restored", mode=mode, workspace=WORKSPACE,
            paths=restored, command=cmd, approved=False,
            result=ToolResult("denied", "attach metadata changed by a command, restored"))

    if builds:
        attach_control.pin_pristine(pristine_before)
        bad = attach_control.violations(attach_control.removed_by(objects_before))

        if bad:
            notes.append(f"policy violation: the build removed {len(bad)} object(s) of the start "
                         f"state it does not own (sources, not build output): "
                         f"{', '.join(_label(path) for path in bad[:5])}")
            AUDIT_LOGGER.record_mutation(
                action="build_effect_violation", mode=mode, workspace=WORKSPACE,
                paths=bad[:200], command=cmd, approved=False,
                result=ToolResult("denied", f"build removed {len(bad)} start-state source objects"))

        if result.status == "ok" and result.exit_code in (None, 0):
            for recipe in attach_control.updiff_recipes(COMMAND_POLICY.stage_argvs(cmd)):
                written, why, check = attach_control.refresh(recipe, started)

                if check is not None:
                    AUDIT_LOGGER.record_mutation(
                        action="persistence_verification", mode=mode, workspace=WORKSPACE,
                        paths=(), command=cmd, approved=check.verified,
                        result=ToolResult("ok" if check.verified else "denied", check.summary()))

                    if not check.verified:
                        shown = "; ".join(check.differences[:5])
                        notes.append(f"SPEAR did not record the attached tree of {recipe}: {why}"
                                     f"{f' ({shown})' if shown else ''}. The updiff captured what "
                                     f"it could, the attach guard stays in force, and a re-attach "
                                     f"will refuse until the series reproduces the tree")

                if written:
                    notes.append(f"SPEAR recorded the attached tree of {recipe} as the state its "
                                 f"patch series now reproduces ({_label(written)}): the next "
                                 f"attach re-attaches from the series")
                    AUDIT_LOGGER.record_mutation(
                        action="attach_state_refresh", mode=mode, workspace=WORKSPACE,
                        paths=(written,), command=cmd, approved=True,
                        result=ToolResult("ok", f"trusted attach-state refresh after updiff of {recipe}"))
                else:
                    AUDIT_LOGGER.record_mutation(
                        action="attach_state_refresh", mode=mode, workspace=WORKSPACE,
                        paths=(), command=cmd, approved=False,
                        result=ToolResult("denied", f"no refresh after updiff of {recipe}: {why}"))

    if not notes:
        return result

    return replace(result, stderr=(result.stderr + "\n" if result.stderr else "") + "\n".join(notes))


def _label(path):
    try:
        return WORKSPACE.relative(path)
    except Exception:
        return path


def command_result_text(result):
    """Preserve the historical command text at the UI/model boundary."""

    if result.status == "timeout":
        return f"ERROR: {result.summary}"

    out = result.stdout

    if result.stderr:
        out += ("\n" if out else "") + result.stderr

    if result.exit_code not in (None, 0, SIGPIPE_EXIT):
        out += f"\n(exit {result.exit_code})"

    if result.status == "ok":
        return out or "(empty)"

    return out or result.to_legacy_text()


def run_cmd(cmd, need_confirm=True):
    """Compatibility renderer around the structured command boundary."""
    return command_result_text(run_cmd_result(cmd, need_confirm=need_confirm))


def _detect_space_unit(lines):
    """Smallest positive leading-space count among lines = the indent unit
    (so 4-space model output maps to one tab per 4 spaces)."""
    units = [len(l) - len(l.lstrip(" ")) for l in lines
             if l[:1] == " " and l.strip()]
    units = [u for u in units if u]

    return min(units) if units else 4


def _reindent_to_tabs(text, space_unit):
    """Convert each line's leading spaces to tabs at `space_unit` per tab —
    used when the model emits space indentation for a tab-indented file."""
    out = []

    for line in text.split("\n"):
        stripped = line.lstrip(" ")
        nlead = len(line) - len(stripped)

        if nlead and "\t" not in line[:nlead]:
            out.append("\t" * (nlead // space_unit)
                       + " " * (nlead % space_unit) + stripped)
        else:
            out.append(line)

    return "\n".join(out)


def _fuzzy_replace(content, old_text, new_text):
    """Exact replace; on miss, a whitespace-tolerant line-window match so a
    model that emits spaces can still edit a tab-indented file (the #1 reason
    small edits fail on SO3). new_text is re-indented to the file's style.
    Returns (new_content, mode) — mode 'exact'|'fuzzy', or (None, reason)."""
    c = content.count(old_text)

    if c == 1:
        return content.replace(old_text, new_text, 1), "exact"

    if c > 1:
        return None, "ambiguous"

    flines = content.split("\n")
    olines = old_text.rstrip("\n").split("\n")
    n = len(olines)

    if not n:
        return None, "empty"

    canon = lambda s: re.sub(r"[ \t]+", " ", s.strip())
    ocanon = [canon(l) for l in olines]
    hits = [i for i in range(len(flines) - n + 1)
            if [canon(flines[i + k]) for k in range(n)] == ocanon]

    if len(hits) != 1:
        return None, "notfound" if not hits else "ambiguous"

    i = hits[0]
    file_is_tab = any(
        "\t" in flines[i + k][:len(flines[i + k]) - len(flines[i + k].lstrip())]
        for k in range(n))
    nt = _reindent_to_tabs(new_text, _detect_space_unit(olines)) \
        if file_is_tab else new_text
    flines[i:i + n] = nt.split("\n")

    return "\n".join(flines), "fuzzy"


def edit_file(path, old_text, new_text, *, execution_context=None):
    if not path.strip():
        return ("ERROR: no path given. Pass the file path, e.g. "
                "edit_file(path='so3/usr/src/ping.c', old_text=..., "
                "new_text=...).")

    if not old_text:
        return ("ERROR: old_text is empty. edit_file needs the EXACT existing "
                "text to replace (a few unique lines). For a brand-new file "
                "use write_file; to add at the end use append_file.")

    try:
        resolve_path(path)
    except PathPolicyError as e:
        return f"ERROR: {e}"

    fpath = find_file(path)

    if not fpath:
        return f"ERROR: file not found: {path}"

    # A bad or incomplete path can fuzzy-resolve to a snapshot copy, generated
    # output or git metadata. The same policy every other mutation asks.

    from harness.safeguards import target_policy

    protected = target_policy.refusal(str(fpath), path)

    if protected:
        return f"ERROR: {protected}."

    with fpath.open("r", encoding="utf-8") as f:
        content = f.read()

    # guard: a no-op edit changes nothing but reports success — the model then
    # believes it acted. The comparison is EXACT. It used to normalise
    # whitespace, which made every whitespace-only edit impossible: inserting a
    # blank line, fixing an indent, converting tabs. A model asked to add the
    # blank line reStructuredText needs before a paragraph sent the same edit
    # nine times, each rejected as "identical", with `sed -i` refused on the
    # other side — a closed loop with no exit. A genuine no-op is still caught
    # after the replacement, where it can be seen rather than guessed.

    if old_text == new_text:
        return ("ERROR: old_text and new_text are identical — this edit would "
                "change nothing. To INSERT text, old_text must be the existing "
                "line(s) at the insertion point and new_text those SAME lines "
                "with the new content added — not the new content alone.")

    new_content, mode = _fuzzy_replace(content, old_text, new_text)

    if new_content is not None and new_content == content:
        return ("ERROR: this edit produces no change to the file (no-op). "
                "If you meant to INSERT, include the surrounding line(s) in "
                "both old_text and new_text so the difference is the addition. "
                "Otherwise skip it, or edit the lines that actually need "
                "changing.")

    if new_content is None:
        if mode == "ambiguous":
            return ("ERROR: old_text is not unique (matches several places). "
                    "Add a few more surrounding lines so it identifies ONE "
                    "spot.")

        # ground the model: show the real end of the file so a retry can
        # anchor on actual text — and remind it APPEND exists for additions

        tail = content[-1200:]

        return (f"ERROR: text not found in {path}. The OLD block does not "
                f"exist in the file — do NOT guess content. The file "
                f"actually ends with:\n...\n{tail}\n"
                f"If you are ADDING a new section, use APPEND:{path} "
                f"instead of EDIT.")

    relpath = os.path.relpath(fpath, PROJECT_ROOT)
    blocked = authorize_mutation(f"Modify {C_BOLD}{relpath}{C_RST} ?",
                                 action="edit_file", paths=(fpath,))

    if blocked is not None:
        return blocked.to_legacy_text()

    if not _capture_checkpoint_path(execution_context, fpath):
        audit_rejected_mutation("edit_file", "checkpoint capture failed",
                                paths=(fpath,))
        return (f"ERROR: the checkpoint could not capture {path} before the "
                f"edit, so the change could not be made rollback-able; "
                f"nothing was written")

    note = " (matched ignoring indentation)" if mode == "fuzzy" else ""

    def apply_edit():
        with fpath.open("w", encoding="utf-8") as f:
            f.write(new_content)

    # Success rests on the readback, not on the write call: the intended
    # bytes are verified on disk before the model is told the file changed.
    result, _ok, _outcome = verify_write(
        execution_context, "edit_file", str(fpath), new_content, apply_edit,
        verb="edit",
        success=f"OK: {relpath} updated{note} (verified)",
    )

    return result


_EMAIL_DOMAIN_RE = re.compile(r"[\w.+-]+@([\w.-]+)")


def _leading_comment(text):
    """The file's leading /* ... */ block comment (verbatim), or '' if the
    file does not start with one."""
    m = re.match(r"\s*/\*.*?\*/\s*", text or "", re.DOTALL)

    return m.group(0) if m else ""


#: Whose copyright headers this deployment may rewrite. A header naming
#: anyone else is third-party and is spliced back after a full rewrite.
#: Comma-separated names or email domains; unset means every existing
#: copyright header is treated as third-party, which is the safe default for
#: a platform that does not know whose code it is editing.
COPYRIGHT_OWNERS = tuple(
    part.strip().lower()
    for part in os.environ.get("SPEAR_COPYRIGHT_OWNERS", "").split(",")
    if part.strip())


def preserve_third_party_header(old, new):
    """A pre-existing THIRD-PARTY copyright header must NOT be rewritten; only
    a header belonging to this deployment gets a year bump. If a full rewrite
    replaced a third-party header, splice the original back. Returns adjusted
    `new`.

    Who "we" are used to be one organisation's name, compiled in. A platform
    that edits somebody else's tree cannot know that from a constant, and the
    conservative answer when nobody has said -- leave every existing header
    alone -- is also the correct one."""
    old_hdr = _leading_comment(old)

    if not old_hdr or "copyright" not in old_hdr.lower():
        return new

    domains = _EMAIL_DOMAIN_RE.findall(old_hdr)
    lowered = old_hdr.lower()
    is_ours = any(owner in lowered or any(d.endswith(owner) for d in domains)
                  for owner in COPYRIGHT_OWNERS)

    if is_ours:
        return new                       # ours: a rewrite may legitimately touch it

    new_hdr = _leading_comment(new)

    if new_hdr.strip() == old_hdr.strip():
        return new                       # already preserved

    return old_hdr + (new[len(new_hdr):] if new_hdr else new)


# ── native tool calling ──────────────────────────────────────────────
# Tools are declared via the OpenAI tools API; llama-server (--jinja)
# renders them into the Qwen3 chat template and parses the model's native
# tool-call output — no homemade RUN:/EDIT: text blocks anymore.

# Read-only commands are auto-approved (no confirmation), Claude Code style.

READONLY_BINS = {
    "cat", "ls", "grep", "egrep", "fgrep", "find", "head", "tail", "wc",
    "stat", "file", "pwd", "tree", "du", "df", "which", "type", "readlink",
    "basename", "dirname", "md5sum", "sha256sum", "diff", "sort", "uniq",
    "cut", "awk", "sed",
}
GIT_READONLY = {"status", "log", "diff", "show", "branch", "ls-files",
                "blame", "describe", "rev-parse", "reflog", "stash"}
COMMAND_POLICY = CommandPolicy(CAPABILITY_POLICY)
COMMAND_RUNNER = CommandRunner(sandbox=BubblewrapSandbox())


def is_readonly_cmd(cmd):
    """True if every pipeline stage is a known read-only command with no
    redirection. sed/awk are only allowed inside pipes (no -i / no file
    rewrite via redirection, which the > check already blocks)."""

    if re.search(r"[><]|\$\(|`", cmd):
        return False

    if re.search(r"\bsed\b[^|;&]*-i", cmd):
        return False

    for seg in re.split(r"\||&&|;", cmd):
        tok = seg.strip().split()

        if not tok:
            continue

        if tok[0] == "cd":
            continue

        if tok[0] == "git":
            if len(tok) > 1 and tok[1] in GIT_READONLY and tok[1] != "stash":
                continue

            return False

        if tok[0] not in READONLY_BINS:
            return False

    return True


def _dedent_diff(diff_text):
    """Models sometimes emit the diff indented (it sat inside an XML/markdown
    block). Unified-diff lines must begin with ' ', '+', '-', '@' or '\\'. If
    EVERY non-empty line shares a leading-whitespace prefix, strip it so the
    diff markers land in column 0."""
    lines = diff_text.split("\n")
    nonempty = [l for l in lines if l.strip()]

    if not nonempty:
        return diff_text

    # well-formed: a hunk/file header sits in column 0

    if any(l.startswith(("@@ ", "--- ", "+++ ")) for l in lines):
        return diff_text

    # otherwise the whole diff is probably indented — strip the common
    # leading whitespace so the markers land in column 0

    common = os.path.commonprefix([l[:len(l) - len(l.lstrip())]
                                   for l in nonempty])

    if common:
        return "\n".join(l[len(common):] if l.strip() else l for l in lines)

    return diff_text


def apply_unified_diff(fpath, diff_text):
    """Apply a unified diff to fpath. Models naturally emit diffs for
    'improve X' tasks, so we accept them. Tolerant: de-indents a wrapped
    diff, tries `patch` with fuzz, then `git apply --recount` (which fixes
    wrong hunk line numbers) as a fallback."""

    try:
        fpath = WORKSPACE.resolve(fpath, must_exist=True)
    except PathPolicyError as e:
        return f"ERROR: {e}"

    if not fpath.is_file():
        return f"ERROR: file not found: {fpath}"

    diff_text = _dedent_diff(diff_text)

    if not diff_text.endswith("\n"):
        diff_text += "\n"

    relpath = os.path.relpath(fpath, PROJECT_ROOT)
    errs = []

    # 1) patch: ignores the diff's path headers (explicit target file), fuzz
    #    tolerates small line-number drift, -l ignores whitespace.

    try:
        r = subprocess.run(
            ["patch", "--fuzz=3", "-l", "-N", "-r", "/dev/null", str(fpath)],
            input=diff_text, capture_output=True, text=True,
            cwd=PROJECT_ROOT, timeout=20)

        if r.returncode == 0:
            return f"OK: {relpath} patched"

        errs.append("patch: " + (r.stderr or r.stdout).strip()[:200])
    except (OSError, subprocess.TimeoutExpired) as e:
        errs.append(f"patch: {e}")

    # 2) git apply --recount: recomputes hunk line counts (handles a model
    #    that got the @@ numbers wrong) — works even outside a git repo.

    try:
        r = subprocess.run(
            ["git", "apply", "--recount", "--unidiff-zero",
             "--ignore-whitespace", "-p0", "--directory", str(fpath.parent)],
            input=diff_text, capture_output=True, text=True,
            cwd=PROJECT_ROOT, timeout=20)

        if r.returncode == 0:
            return f"OK: {relpath} patched (git apply)"

        errs.append("git: " + (r.stderr or r.stdout).strip()[:200])
    except (OSError, subprocess.TimeoutExpired) as e:
        errs.append(f"git: {e}")

    return (f"ERROR: could not apply the diff to {relpath} ({' | '.join(errs)}). "
            f"Make a SMALL edit_file (exact old_text/new_text) instead, or "
            f"write_file with the full new content.")


def is_excluded_path(p):
    """Snapshot copies we must NEVER auto-write into."""
    from harness.safeguards import target_policy

    return target_policy.is_snapshot(str(p))


def _capture_checkpoint_path(context, path) -> bool:
    """Capture only after mutation authorization and immediately before I/O.

    False when the capture failed: the caller must NOT mutate, because a
    change without a captured original is a change /undo cannot take back.
    """

    if context is None or context.checkpoint_manager is None or context.checkpoint is None:
        return True

    try:
        item = context.checkpoint_manager.capture(context.checkpoint, path)
    except Exception:
        context.trace.emit(
            EventType.CHECKPOINT_PATH_CAPTURED, context.task_id,
            status=EventStatus.FAILED, action_id=context.action_id,
            metadata={"capture_failed": True, "path": str(path)},
        )
        return False

    context.trace.emit(
        EventType.CHECKPOINT_PATH_CAPTURED, context.task_id,
        status=EventStatus.OK, action_id=context.action_id,
        metadata={"checkpoint_id": context.checkpoint.checkpoint_id,
                  "path": item.relative_path,
                  "original_exists": item.original_exists},
    )

    return True


def _forget_cached_reads(context, keep=None):
    """Drop this turn's cached command output after something wrote a file.

    The cache exists so a model that re-runs `cat x` gets told it already has
    the answer. After a mutation that answer is a LIE, and the model has no way
    to know: it re-ran `sed -n '1,20p' user_space.rst` after each of three
    splices, was handed the pre-edit text every time, concluded each write had
    failed, and spliced again — ending with three toctrees, a duplicated
    paragraph and a lost line. A stale read is worse than no cache.

    Only the command results go. The sentinels stay: the sandbox does not come
    back, a refusal is still a refusal, and the read-path set is cumulative.
    """

    if context is None:
        return

    for key in [key for key in context.cache
                if isinstance(key, str) and key != keep]:
        del context.cache[key]


def _record_mutation(context, path) -> bool:
    """One hook for "a file just changed": checkpoint it, and forget stale reads.

    False when the checkpoint refused to record an observed effect. That is a
    recovery failure -- /undo no longer holds what the file held before -- and
    the caller must surface it as one, never leave it to a trace line.
    """
    _forget_cached_reads(context)

    if context is None or context.checkpoint_manager is None or context.checkpoint is None:
        return True

    try:
        context.checkpoint_manager.record_mutation(
            context.checkpoint, path, context.action_id or new_action_id("mutation"),
        )
    except Exception:
        # A checkpoint that refuses (a link, an uncaptured path, interference
        # with the session's records) must not mask the observed effect: the
        # write already landed and was verified, and the trail says so. The
        # turn loses /undo for this path, and says so, rather than the model
        # being told a false failure.
        context.trace.emit(
            EventType.CHECKPOINT_PATH_CAPTURED, context.task_id,
            status=EventStatus.FAILED, action_id=context.action_id,
            metadata={"record_failed": True, "path": str(path)},
        )
        return False

    return True


# ---------------------------------------------------------------------
# The effect boundary's integration: one place where an observed effect
# becomes a verdict for the model, a line in the audit trail, and a step of
# the checkpoint/cache bookkeeping. Every file mutation -- the registry's
# handlers and the coding core's host ports -- goes through it, so "the
# write succeeded" means the same observed fact everywhere.

#: What the model reads when the filesystem did not do what was asked.
VERIFICATION_REFUSAL = ("ERROR: {verb} could not be verified on disk ({detail}). "
                        "Nothing may be reported as changed that was not observed.")


def _audit_observed_effect(action, outcome: MutationOutcome, path):
    """The audit record of what was OBSERVED, not of what was asked.

    A mutation whose effect could not be verified is recorded as failed
    under that verdict's own name; a partial one says so in the summary,
    because the trail is what tells whoever reads it the file may hold
    half of a change.
    """
    statuses = {
        MutationEffect.CHANGED: ("ok", f"{outcome.path}: {outcome.detail or 'observed'}"),
        MutationEffect.NOOP: ("ok", "no change observed: " + outcome.detail),
        MutationEffect.FAILED: ("failed", outcome.detail),
        MutationEffect.PARTIAL: ("failed", "PARTIAL mutation: " + outcome.detail),
        MutationEffect.UNVERIFIED: ("failed", "verification failed: " + outcome.detail),
    }
    status, summary = statuses[outcome.effect]

    AUDIT_LOGGER.record_mutation(
        action=action, mode=EXECUTION_MODE, workspace=WORKSPACE, paths=(path,),
        approved=True, result=ToolResult(status, summary[:500]),
    )


def record_effect(context, action, path, outcome: MutationOutcome, *,
                  invalidate_only: bool = False) -> MutationOutcome:
    """Record an observed effect of `action` on `path`; the outcome comes back.

    A CHANGED or NOOP outcome is a success the model may read as one; every
    other is a failure, and the refusal names the verdict. The checkpoint and
    the read caches follow the OBSERVATION, not the verdict: a partial or
    unverified mutation that was seen to change the file still invalidates
    the turn's reads and still lands in the checkpoint, so /undo and the
    recovery path work from what actually happened. `invalidate_only` is for
    a target the checkpoint does not hold (a session-created tree, a
    symbolic link): its observation still empties the turn's stale reads,
    but there is no captured original to record against.

    A checkpoint that refuses to record an OBSERVED effect is a recovery
    failure: the outcome carries it (recovery_failed), /undo no longer holds
    the pre-mutation state, and nothing may promise it does. A NOOP needs no
    recording -- there is no change to recover from -- so it stays a success
    even when the checkpoint refused.
    """
    _audit_observed_effect(action, outcome, path)

    recorded = True

    if outcome.observed:
        if invalidate_only:
            _forget_cached_reads(context)
        else:
            recorded = _record_mutation(context, path)

    if outcome.observed and not recorded:
        return replace(outcome, recovery_failed=True,
                       detail=(outcome.detail + " -- and the checkpoint could not record "
                               "the change, so /undo does not hold what the file held "
                               "before").strip(" -"))

    return outcome


RECOVERY_REFUSAL = (
    "ERROR: {verb} landed on disk ({detail}), but the checkpoint could not "
    "record it: /undo does NOT hold the file's previous content. The change "
    "cannot be reported as a verified completion.")


def mutation_text(outcome: MutationOutcome, *, verb: str,
                  success: str) -> tuple[str, bool]:
    """(what the model reads, whether it counts as success) for one outcome.

    `success` is the OK line for a CHANGED effect; a NOOP says plainly that
    nothing was observed to change, and every failure says the effect was
    not verified -- with the observed effect kept visible when there was one,
    and a recovery failure saying so in as many words.
    """
    if outcome.effect == MutationEffect.CHANGED:
        if outcome.recovery_failed:
            return (RECOVERY_REFUSAL.format(verb=verb, detail=outcome.detail
                                            or "content changed")
                    + " Inspect the file before trusting it.", False)
        return success, True

    if outcome.effect == MutationEffect.NOOP:
        return (f"OK (no change): {verb} left the file exactly as it was -- "
                f"{outcome.detail}."), True

    observed = (" The file WAS observed to change; /undo restores what it "
                "held before." if outcome.observed else "")

    return VERIFICATION_REFUSAL.format(verb=verb, detail=outcome.detail) + observed, False


def verify_write(context, action, path, intended, raw_write, *, verb="write",
                 success=None) -> tuple[str, bool, MutationOutcome]:
    """The boundary for one file write: verify the intended bytes on disk,
    then record and audit the effect. `intended` is the exact text the file
    must hold (or None when only observation counts); `raw_write` performs
    the real I/O. Returns (the text for the model, success, the outcome)."""
    outcome = write_and_verify(path, intended, raw_write=raw_write)
    outcome = record_effect(context, action, path, outcome)
    text, ok = mutation_text(outcome, verb=verb,
                             success=success or f"OK: {action} on {path} (verified)")

    return text, ok, outcome


def verify_delete(context, action, path, raw_delete, *, verb="delete", tree=False,
                  invalidate_only: bool = False) -> tuple[str, bool, MutationOutcome]:
    """The boundary for one deletion: verify the path's absence on disk,
    then record and audit the effect. `invalidate_only` marks a target the
    checkpoint does not hold (a symbolic link, a session-created tree)."""
    outcome = delete_and_verify(path, raw_delete=raw_delete, tree=tree)
    outcome = record_effect(context, action, path, outcome,
                            invalidate_only=invalidate_only)

    if outcome.effect == MutationEffect.CHANGED:
        if outcome.recovery_failed:
            return (f"OK but RECOVERY FAILED: {path} is verified absent, and the "
                    f"checkpoint could not record the deletion -- /undo does NOT "
                    f"hold the content that was there. The deletion is not a "
                    f"verified completion.", False, outcome)
        return f"OK: {verb}d {path} (verified absent)", True, outcome

    if outcome.effect == MutationEffect.NOOP:
        return (f"OK (no change): {path} was already absent; nothing was "
                f"observed to change."), True, outcome

    observed = (" Part of the tree may still be gone; /undo restores what "
                "was captured before." if outcome.observed else "")

    return (VERIFICATION_REFUSAL.format(verb=verb, detail=outcome.detail) + observed,
            False, outcome)


def verify_change(context, action, path, raw, *, verb="apply",
                  success=None) -> tuple[str, bool, MutationOutcome]:
    """The boundary for a mutation whose intended bytes are unknown (a diff
    another program applied): the observed change is the only claim success
    may rest on, and a claim of success without it is refused."""
    outcome = observe_change(path, raw)
    outcome = record_effect(context, action, path, outcome)

    if outcome.effect == MutationEffect.CHANGED:
        if outcome.recovery_failed:
            return ((success or f"OK: {verb} applied (verified changed)")
                    + "\n" + RECOVERY_REFUSAL.format(verb=verb, detail=outcome.detail),
                    False, outcome)
        return success or f"OK: {verb} applied (verified changed)", True, outcome

    if outcome.effect == MutationEffect.NOOP:
        return (f"OK (no change): {path} was observed unchanged; nothing was "
                f"applied."), True, outcome

    return (VERIFICATION_REFUSAL.format(verb=verb, detail=outcome.detail),
            False, outcome)
