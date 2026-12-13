"""The concrete tool handlers the registry routes to, and their bookkeeping."""

import os
import shutil
import re
import sys
import shlex
import hashlib
from pathlib import Path
from exploration import progress_monitor
from task import work_phase
from harness import tool_registry, tool_router
from harness.web import web_fetch, web_search as web_search_provider
from harness.tool_primitives import CommandClassification, ExecutionMode, PathPolicyError
from state.tracing import EventStatus, EventType
from harness.tool_router import (
    ToolHandlerResult, ToolResultStatus, invalidates_reads,
)
from cli import session_workspace
from cli.corpus_search import archive_search, search_corpus
from cli.knowledge_commands import propose_knowledge, skill_save
from cli.session_workspace import (
    COMMAND_POLICY, _capture_checkpoint_path, _forget_cached_reads,
    _record_mutation, apply_unified_diff, audit_denied_mutation,
    audit_mutation_result, audit_rejected_mutation, authorize_mutation,
    command_result_text, edit_file, find_file,
    preserve_third_party_header, resolve_path, run_cmd_result,
    safe_mode_refusal, verify_change, verify_delete, verify_write,
)
from harness.safeguards.mutation_boundary import MutationEffect, MutationOutcome
from cli.standard_session import standard_url_refusal
from cli.terminal_ui import (
    C_ACCENT, C_BOLD, C_DIM, C_ERR, C_OK, C_RST, C_TOOL, Spinner,
    looks_like_diff, render_diff, show_diff, show_web_sources, tool_result,
    tool_use,
)


def web_search(query, max_results=6):
    """Web search via the harness provider adapter (ddgs package, no API key).

    Delegates to harness.web.web_search for bounded backend attempts, URL
    validation and deduplication, then formats for display. The returned
    layout is a contract with show_web_sources, which parses the numbered
    lines to render the source list.
    """

    try:
        results = web_search_provider.search_web(query, max_results=max_results)
    except web_search_provider.SearchProviderError as e:
        return f"ERROR web search: {e}"

    if not results:
        return "(no results)"

    return web_search_provider.format_results(results)


# Reserved key in the per-turn cache, holding the set of files whose CONTENT
# the model has actually seen this turn. An object() cannot collide with a
# command string, which is what every other key in that dict is.

READ_PATHS = object()

# Set once the sandbox has been found unavailable this turn. It does not come
# back: bwrap is missing, or the kernel refuses it, and every later command
# fails the same way. What followed was worse than the failure -- the model ran
# eight commands, got eight refusals, then edited a file nine times on the
# strength of retrieved context alone, unable to compile or even read what it
# was changing. An edit that cannot be verified is not worth making.

SANDBOX_DOWN = object()

# The commands the policy refused this turn. Distinct from the result cache,
# because a refusal never ran: replaying it under "already executed" told a
# model its denied `sed -i` had worked.

DENIED_COMMANDS = object()

#: Blocks of source this turn has already been shown, and the mutation
#: generation they were read at. Reading a file in overlapping windows is the
#: single largest cost a governed turn pays: measured across four runs of one
#: two-turn workflow, 54% to 62% of every windowed read landed entirely on
#: lines the turn had already seen. The router's cache cannot catch those --
#: `sed -n '590,720p'` and `sed -n '600,700p'` are different arguments and the
#: same evidence.
REGIONS_READ = object()


def _already_in_evidence(context, command):
    """The note to return instead of re-reading lines already shown.

    Empty when the command is not a windowed read, when any of its blocks are
    new, or when something has been written since they were read -- a file
    that changed is a file worth reading again, and that is the whole reason
    the generation is part of the key.
    """
    blocks = progress_monitor.read_evidence(command)

    if not blocks:
        return ""

    seen = context.cache.setdefault(REGIONS_READ, {})
    generation = _mutation_generation(context)

    # Each block remembers the call that showed it, so "already above" is
    # said only while that result is still in what the model is sent. A
    # compaction that folded it away makes the block new again.

    def still_shown(block):
        record = seen.get(block)

        if not record or record[0] != generation:
            return False

        shown_by = record[1]
        available = getattr(context, "evidence_available", None)

        if shown_by is None or available is None:
            return True

        try:
            return bool(available(shown_by))
        except Exception:
            return True

    fresh = [block for block in blocks if not still_shown(block)]

    if fresh:
        shown_by = (getattr(context, "metadata", None) or {}).get("tool_call_id")

        for block in blocks:
            seen[block] = (generation, shown_by)

        return ""

    where = sorted({block.split("#", 1)[0] for block in blocks})

    return ("(ALREADY IN EVIDENCE this turn — these lines of "
            + ", ".join(where)
            + " are already above in this conversation, and nothing has been "
              "written since. Read them there. Widen the range, open a "
              "different file, or move on.)\n")


def _forget_unshown_read(context, command, result, status):
    """Unmark the blocks a read marked, when the model was not shown them.

    The blocks are marked before the command runs, from the window it asks
    for. A result longer than the bash result policy allows reaches the model
    as a preview of its first characters: `sed -n '1,320p'` of a bbclass put
    some forty lines in front of the model, and the narrower read that
    followed was refused as already in evidence, three times, until the turn
    was declared stalled. A refused or failed command showed nothing at all.
    """
    blocks = progress_monitor.read_evidence(command)

    if not blocks:
        return

    policy = _bash_result_policy()
    shown_whole = (status == "ok" and len(result) <= policy.model_context_chars
                   and not result.startswith(("ERROR", "CANCELLED")))

    if shown_whole:
        return

    seen = context.cache.get(REGIONS_READ, {})

    for block in blocks:
        seen.pop(block, None)


_BASH_POLICY = []


def _bash_result_policy():
    """The result policy the router applies to bash, looked up once."""
    if not _BASH_POLICY:
        spec = next((spec for spec in tool_registry.native_tool_specs()
                     if spec.name == "bash"), None)
        _BASH_POLICY.append(spec.result_policy if spec is not None
                            else tool_registry.ToolResultPolicy())

    return _BASH_POLICY[0]


def _mutation_generation(context):
    """The router's own write counter, which is what makes a read stale."""
    ledger = context.cache.get(tool_router._REPEAT_KEY)

    return ledger.get("generation", 0) if isinstance(ledger, dict) else 0
SANDBOX_DOWN_MSG = (
    "REFUSED: the sandbox is unavailable, so nothing you write can be read "
    "back, compiled or run. Editing from retrieved context alone produces "
    "changes nobody can check. Stop and report that the sandbox is down — "
    "that IS the answer to give the user.")

# Commands that put a file's content in front of the model. `ls` and `stat`
# are deliberately absent: knowing a file exists is not knowing what is in it,
# and that is the whole point of the guard below.

CONTENT_READING_BINS = {"cat", "sed", "head", "tail", "grep", "egrep", "fgrep",
                        "nl", "awk", "less", "more", "strings", "diff", "rg"}


def _note_files_read(cache, cmd):
    """Record the files a bash command showed the model."""

    try:
        argv = shlex.split(cmd)
    except ValueError:
        return

    if not argv or os.path.basename(argv[0]) not in CONTENT_READING_BINS:
        return

    seen = cache.setdefault(READ_PATHS, set())

    for tok in argv[1:]:
        if tok.startswith("-"):
            continue

        try:
            fp = resolve_path(tok)
        except Exception:
            continue

        if os.path.isfile(fp):
            seen.add(os.path.realpath(fp))


def _was_read_this_turn(cache, fpath):
    return os.path.realpath(fpath) in cache.get(READ_PATHS, set())


def _effect_metadata(outcome: MutationOutcome) -> dict:
    """The observed effect of one mutation, as structured metadata.

    The router, the recorder and the evidence plane read these instead of
    the text: `mutation_effect` is the verdict (changed / noop / partial /
    unverified / failed), `mutation_observed` whether the file was seen to
    change, `mutation_recovery_failed` whether the checkpoint could not
    record an observed change. A NOOP carries no affected path: nothing was
    observed to change, so nothing is counted as changed.
    """
    meta = {"mutation_effect": outcome.effect.value,
            "mutation_path": outcome.path,
            "mutation_observed": outcome.observed,
            "mutation_recovery_failed": outcome.recovery_failed}

    if outcome.detail:
        meta["mutation_detail"] = outcome.detail[:240]

    return meta


def _observed_paths(fpath, ok: bool, outcome: MutationOutcome | None) -> tuple[str, ...]:
    """The paths one mutation's OBSERVED effect names, for the handler result.

    Only a verified change names a path. A NOOP names none -- the file held
    exactly what it held before, and the evidence plane must not count it as
    changed. A partial, unverified or recovery-failed mutation that was seen
    to change the file still names it: the tree moved, recovery and the
    evidence have to know, and the verdict metadata says what the movement
    was. A failure with nothing observed names nothing.
    """
    if outcome is None:
        return (_workspace_label(fpath),) if (ok and fpath is not None) else ()

    if outcome.effect == MutationEffect.CHANGED and not outcome.recovery_failed:
        return (_workspace_label(outcome.path),)

    if outcome.observed:
        return (_workspace_label(outcome.path),)

    return ()


def _classified_handler_result(
    text, *, mutation=False, affected_paths=(), read_paths=(), metadata=None,
    status=None, exit_code=None,
):
    # A JSON result says how it went in its own fields, so the caller that
    # built it states the status rather than this function guessing it from
    # the first word of the text.
    if status is not None:
        failed = status not in {ToolResultStatus.OK, ToolResultStatus.CACHED}

        return ToolHandlerResult(
            text=text, status=status, exit_code=exit_code,
            metadata=metadata or {}, mutation=mutation and not failed,
            affected_paths=tuple(affected_paths) if not failed else (),
            read_paths=tuple(read_paths) if not failed else (),
            error_category=status.value if failed else None,
            error_summary=text.splitlines()[0][:240] if failed else None,
        )

    exit_match = re.search(r"\(exit\s+(-?\d+)\)", text)
    exit_code = int(exit_match.group(1)) if exit_match else None

    if text.startswith("CANCELLED"):
        status = ToolResultStatus.CANCELLED
    elif text.startswith("ERROR"):
        status = (ToolResultStatus.TIMEOUT if "timed out" in text.lower()
                  else ToolResultStatus.FAILED)
    elif exit_code not in (None, 0):
        status = ToolResultStatus.FAILED
    elif text.startswith("(ALREADY EXECUTED"):
        status = ToolResultStatus.CACHED
    else:
        status = ToolResultStatus.OK

    failed = status not in {ToolResultStatus.OK, ToolResultStatus.CACHED}

    return ToolHandlerResult(
        text=text,
        status=status,
        exit_code=exit_code,
        metadata=metadata or {},
        mutation=mutation and not failed,
        affected_paths=tuple(affected_paths) if not failed else (),
        read_paths=tuple(read_paths) if not failed else (),
        error_category=status.value if failed else None,
        error_summary=text.splitlines()[0][:240] if failed else None,
    )


def _workspace_label(path):
    try:
        return str(session_workspace.WORKSPACE.relative(path)
                   if session_workspace.WORKSPACE is not None else path)
    except (PathPolicyError, OSError, TypeError):
        return "[workspace-path]"


def _registered_command(context, command):
    """The only registered command boundary; run_cmd retains all enforcement."""
    cmd = command.strip()
    print()
    tool_use("Bash", cmd)

    if cmd in context.cache:
        # A refusal is not an execution. Replaying one as "already executed"
        # is how a model concluded its denied `sed -i` had worked and moved on
        # believing the file was edited.

        refused = cmd in context.cache.get(DENIED_COMMANDS, ())
        tool_result("(refused before — same refusal)" if refused
                    else "(cached — already executed this turn)")
        print()

        if refused:
            # A replayed refusal is a refusal, not a success. Classified as
            # OK it cleared the router's failure tally for that command, so
            # the same refused command could be asked for indefinitely.

            return ToolHandlerResult(
                "REFUSED ALREADY this turn — it did not run, and repeating it "
                "will not change that. Take the other route named below.\n"
                + context.cache[cmd][:1500],
                ToolResultStatus.DENIED,
                error_category="repeated_denied_command",
                error_summary="command already refused this turn",
            )

        # The output is not repeated while the model can still see it. The
        # router decides that -- it knows which result block this command
        # produced and asks the caller whether that block survived compaction
        # -- and it puts the original content back when the answer is no. So
        # this pointer is only ever delivered alongside evidence that is
        # genuinely still in the conversation.

        return _classified_handler_result(
            "(ALREADY EXECUTED this turn — its output is already above in this "
            "conversation. Read it there. DO NOT run this command again.)\n"
        )

    # Lines this turn has already been shown, in whatever window it asked for
    # them. Checked before the command runs, because the cost being saved is
    # the round, not the disk.

    settled = _already_in_evidence(context, cmd)

    if settled:
        tool_result(settled.splitlines()[0])
        print()

        return _classified_handler_result(settled)

    reads_before = set(context.cache.get(READ_PATHS, set()))
    restriction = turn_restriction(context)

    # The command's observed writes are measured here too, by the same watch
    # the coding core's terminal port runs: a named destination whose state
    # changed is an observed effect, and a named destination whose state did
    # not is a truthful zero -- the conservative "potentially mutating" guess
    # below stands only for what could not be named.

    effects: dict = {}
    command_result = run_cmd_result(
        cmd, need_confirm=False, cancellation=context.cancellation,
        restriction=restriction, effects=effects,
        # The read-only roles have always run this way. A turn the USER told
        # not to change anything now does too: dropping the write tools from
        # the view is not enough on its own, because bash can write with
        # `sed -i`, `cp`, or a redirection. SAFE takes workspace:write away
        # for the whole turn, and the sandbox mounts the tree read-only.
        # ...and a turn whose write gate has not opened yet runs the same
        # way. Dropping edit_file from the model's reach is not enough on its
        # own: a turn refused an edit reached for `sed -i` within two rounds,
        # which is the same write through a different door. SAFE closes the
        # door rather than the doorway.
        execution_mode=ExecutionMode.SAFE if restriction[0] else None,
    )

    result = command_result_text(command_result)

    # The command guessed does not exist. The next guess is how a turn ended
    # up searching the home directory for somebody else's build.sh: say where
    # this project keeps its own, and what was found there.

    if getattr(context, "scope", None) is not None:
        from task.classification import request_scope

        result += request_scope.missing_command_hint(
            cmd, (command_result.stdout or "") + (command_result.stderr or ""),
            command_result.exit_code, context.scope)

    # A command that reports the sandbox missing is the only way this is
    # learned; every mutation after it in the same turn is refused.

    if "sandbox unavailable" in result or "bubblewrap sandbox" in result:
        context.cache[SANDBOX_DOWN] = True

    # A refusal that is about SCOPE, not about permissions. The turn was told
    # not to change anything; saying only "command denied" invites the next
    # spelling of the same intent, and a run spent thirty-five steps finding
    # them -- `sed -i`, a redirection, python. Say what the refusal is for,
    # and what to do instead.

    # Same shape, different reason. A command refused because the gate is
    # still shut is refused temporarily, and saying only "denied" invites the
    # next spelling of the same write instead of the investigation that would
    # open it.

    if (not context.read_only and command_result.status == "denied"
            and _write_gate_closed(context)
            and COMMAND_POLICY.classify(cmd).classification
            != CommandClassification.READ_ONLY):
        gate = context.write_gate("")
        result = result.rstrip() + "\n" + getattr(gate, "message", "")
        context.trace.emit(
            EventType.TOOL_CALL_FAILED, context.task_id,
            status=EventStatus.DETECTED, tool_name="bash",
            action_id=context.action_id,
            metadata={"reason": getattr(gate, "reason", "investigation_incomplete"),
                      "arguments_recorded": False},
        )

    if (context.read_only and command_result.status == "denied"
            and COMMAND_POLICY.classify(cmd).classification
            != CommandClassification.READ_ONLY):
        violations = context.cache.get(READ_ONLY_VIOLATIONS, 0) + 1
        context.cache[READ_ONLY_VIOLATIONS] = violations
        result = result.rstrip() + "\n" + (
            ADVISORY_REFUSAL if getattr(context, "advisory", False)
            else READ_ONLY_REFUSAL)
        context.trace.emit(
            EventType.READ_ONLY_VIOLATION, context.task_id,
            status=EventStatus.DETECTED, tool_name="bash",
            action_id=context.action_id,
            metadata={"attempt": violations,
                      "classification": COMMAND_POLICY.classify(cmd).classification.value,
                      "arguments_recorded": False},
        )

    tool_result("interrupted" if result.startswith("CANCELLED") else result)
    print()
    context.cache[cmd] = result

    if command_result.status == "denied":
        context.cache.setdefault(DENIED_COMMANDS, set()).add(cmd)

    _forget_unshown_read(context, cmd, result, command_result.status)

    if not result.startswith(("ERROR", "CANCELLED")):
        _note_files_read(context.cache, cmd)

    reads_after = set(context.cache.get(READ_PATHS, set()))
    status = {
        "ok": ToolResultStatus.OK,
        "cancelled": ToolResultStatus.CANCELLED,
        "denied": ToolResultStatus.DENIED,
        "timeout": ToolResultStatus.TIMEOUT,
    }.get(command_result.status, ToolResultStatus.FAILED)

    # A shell command that is not read-only may have written any file in the
    # workspace, and the mutations that mangled user_space.rst were exactly
    # that -- `head ... > /tmp/x && cat /tmp/x > target`, not an edit tool. So
    # the invalidation cannot live only in the mutation handlers. The command
    # itself stays cached: re-running a write is worse than re-reading.
    #
    # Where the watch could name the command's destinations, its observation
    # is the measurement: an identical write to a named file is a truthful
    # zero, and the observed writes travel with the result. Where it could
    # not -- no workspace watch, or destinations the parse could not name --
    # a non-read-only command that RAN is still declared potentially
    # mutating and treated as though it had written, whatever its exit code.
    # A read-only one is measured: the classifier is the measurement, and its
    # count is a truthful zero.
    #
    # The decision itself is `invalidates_reads`, which the router also uses
    # for its generation counter. One function, one answer: there is no state
    # where this cache considers its reads stale and the router considers
    # them current.

    mutating = (COMMAND_POLICY.classify(cmd).classification
                != CommandClassification.READ_ONLY)

    # What the watch saw is the measurement; what it could not name keeps the
    # conservative treatment. Named destinations whose state did not change
    # are a truthful zero, and the observed writes are reported so the router
    # and the read cache answer from the same fact.

    seen = effects.get("written")
    measured = seen is not None

    metadata = {
        "execution_status": command_result.status,
        **({"potentially_mutating": True} if mutating and not measured
           else {"mutation_count": len(seen or ())} if mutating
           else {"mutation_count": 0}),
        **({"observed_writes": [[stage, _workspace_label(path)]
                                for stage, path in seen]} if seen else {}),
        **({"read_only_violations": context.cache[READ_ONLY_VIOLATIONS]}
           if context.cache.get(READ_ONLY_VIOLATIONS) else {}),
    }

    if invalidates_reads(status, False, metadata):
        _forget_cached_reads(context, keep=cmd)

    return ToolHandlerResult(
        text=result,
        status=status,
        exit_code=command_result.exit_code,
        stdout=command_result.stdout,
        stderr=command_result.stderr,
        metadata=metadata,
        read_paths=tuple(_workspace_label(path)
                         for path in sorted(reads_after - reads_before)),
        error_category=None if status == ToolResultStatus.OK else status.value,
        error_summary=None if status == ToolResultStatus.OK else command_result.summary,
    )


def _sandbox_down_result(label, path):
    """Refuse a mutation while the sandbox is down, in the router's shape.

    Ported from the monolithic execute_tool the registry replaced: without the
    sandbox nothing written can be read back, compiled or run, so an edit made
    from retrieved context alone is a change nobody can check. DENIED and not
    FAILED -- the tool did not break, it declined.
    """
    tool_use(label, path, color=C_ERR)
    tool_result(SANDBOX_DOWN_MSG)
    print()

    return ToolHandlerResult(
        text=SANDBOX_DOWN_MSG,
        status=ToolResultStatus.DENIED,
        error_category=ToolResultStatus.DENIED.value,
        error_summary="sandbox unavailable",
    )


def _protected_result(action, path, fpath, *, follow=True, deleting=False):
    """The target policy's refusal of `fpath`, shown and audited, or None.

    The same question the coding core's write and delete ports ask: a file
    one tool may not change, no tool may.
    """
    from harness.safeguards import target_policy

    refusal = target_policy.refusal(str(fpath), path, follow=follow, deleting=deleting)

    if not refusal:
        return None

    result = f"ERROR: {refusal}."
    audit_rejected_mutation(action, "protected target", paths=(fpath,))
    tool_result(result)
    print()

    return _classified_handler_result(result)


def _override_result(action, fpath, content, *, appending=False):
    """The refusal of a write that throws a guard's override switch, or None
    (control_overrides.py)."""
    from harness.safeguards import control_overrides

    try:
        with open(fpath, encoding="utf-8", errors="replace") as handle:
            before = handle.read()
    except OSError:
        before = ""

    # A diff adds its "+" lines to what is there.

    if looks_like_diff(content):
        content = "\n".join(line[1:] for line in content.splitlines()
                             if line.startswith("+") and not line.startswith("+++"))
        appending = True

    refusal = control_overrides.content_refusal(
        before, before + "\n" + content if appending else content)

    if not refusal:
        return None

    result = f"ERROR: {refusal}."
    audit_rejected_mutation(action, "control-plane override", paths=(fpath,))
    tool_result(result)
    print()

    return _classified_handler_result(result)


def _registered_edit_file(context, args):
    path = (args.get("path") or "").strip()

    if context.cache.get(SANDBOX_DOWN):
        return _sandbox_down_result("Update", path)

    old_text = args.get("old_text") or ""
    new_text = args.get("new_text") or ""
    diff = next((text for text in (new_text, args.get("content") or "")
                 if looks_like_diff(text)), "")

    refused = safe_mode_refusal("edit_file")

    if refused:
        audit_denied_mutation("edit_file", "safe mode", paths=(path,))
        tool_result(refused)
        print()

        return _classified_handler_result(refused)

    print()
    tool_use("Update", path, color=C_ACCENT)

    fpath = None
    ok, outcome = False, None

    if diff and not old_text:
        render_diff(diff)

        try:
            fpath = resolve_path(path)
        except PathPolicyError as exc:
            result = f"ERROR: {exc}"
            audit_rejected_mutation("apply_patch", str(exc), paths=(path,))
        else:
            protected = (_protected_result("apply_patch", path, fpath)
                         or _override_result("apply_patch", fpath, diff))

            if protected is not None:
                return protected

            blocked = authorize_mutation(
                f"Apply patch to {C_BOLD}{path}{C_RST} ?",
                action="apply_patch", paths=(fpath,),
            )

            if blocked is None:
                if not _capture_checkpoint_path(context, fpath):
                    audit_rejected_mutation("apply_patch", "checkpoint capture failed",
                                            paths=(fpath,))
                    result = (f"ERROR: the checkpoint could not capture {path} before "
                              f"the patch, so the change could not be made "
                              f"rollback-able; nothing was written")
                else:
                    def apply_diff():
                        # The applier's own ERROR text is the verdict; its OK
                        # line is not a failure, and the observed change -- not
                        # either string -- is what success rests on.
                        verdict = apply_unified_diff(fpath, diff)
                        return "" if verdict.startswith("OK") else verdict

                    result, ok, outcome = verify_change(
                        context, "apply_patch", str(fpath), apply_diff,
                        verb="patch",
                        success=f"OK: {path} patched (verified changed)")
            else:
                result = blocked.to_legacy_text()
    else:
        show_diff(old_text, new_text)
        result = edit_file(path, old_text, new_text, execution_context=context)
        ok = result.startswith("OK")

    tool_result(result)
    print()

    # The affected path follows the OBSERVED effect, not the text: only a
    # verified change names a file, a NOOP names none, and a failure that
    # changed the file anyway names it with the verdict beside it.
    affected = _observed_paths(fpath, ok, outcome)
    meta = _effect_metadata(outcome) if outcome is not None else {}

    return _classified_handler_result(result, mutation=ok, affected_paths=affected,
                                      metadata=meta)


def _registered_append_file(context, args):
    path = (args.get("path") or "").strip()

    if context.cache.get(SANDBOX_DOWN):
        return _sandbox_down_result("Append", path)

    content = (args.get("content") or "").strip("\n")

    refused = safe_mode_refusal("append_file")

    if refused:
        audit_denied_mutation("append_file", "safe mode", paths=(path,))
        tool_result(refused)
        print()

        return _classified_handler_result(refused)

    print()
    tool_use("Append", path, color=C_ACCENT)

    for index, line in enumerate(content.split("\n")[:8]):
        prefix = "⎿  " if index == 0 else "   "
        print(f"  {C_DIM}{prefix}{C_RST}{C_OK}+ {line[:150]}{C_RST}")

    try:
        resolve_path(path)
    except PathPolicyError as exc:
        result = f"ERROR: {exc}"
        audit_rejected_mutation("append_file", str(exc), paths=(path,))
        tool_result(result)
        print()

        return _classified_handler_result(result)

    fpath = find_file(path)

    if fpath and (protected := _protected_result("append_file", path, fpath)) is not None:
        return protected

    if fpath and (protected := _override_result("append_file", fpath, content,
                                                appending=True)) is not None:
        return protected

    if not fpath:
        result = f"ERROR: file not found: {path}"
    elif (blocked := authorize_mutation(
            f"Append to {C_BOLD}{path}{C_RST} ?", action="append_file",
            paths=(fpath,))) is None:
        if not _capture_checkpoint_path(context, fpath):
            audit_rejected_mutation("append_file", "checkpoint capture failed",
                                    paths=(fpath,))
            result = (f"ERROR: the checkpoint could not capture {path} before "
                      f"the append, so the change could not be made "
                      f"rollback-able; nothing was written")
        else:
            # The bytes the append should leave, read before it runs. A file
            # that cannot be read is still appended to -- the append is not
            # conditioned on the probe -- and the readback then compares
            # unequal to everything, so the outcome says UNVERIFIED rather than
            # claiming a change nobody observed.

            try:
                with open(fpath, "rb") as _probe:
                    intended = _probe.read() + ("\n" + content + "\n").encode("utf-8")
            except OSError:
                intended = None

            def append_lines():
                with open(fpath, "a", encoding="utf-8") as stream:
                    stream.write("\n" + content + "\n")

            result, ok, outcome = verify_write(
                context, "append_file", str(fpath), intended, append_lines,
                verb="append",
                success=f"OK: appended to {path} (verified)")
    else:
        result = blocked.to_legacy_text()
        ok, outcome = False, None

    tool_result(result)
    print()
    affected = _observed_paths(fpath, ok, outcome)
    meta = _effect_metadata(outcome) if outcome is not None else {}

    return _classified_handler_result(result, mutation=ok, affected_paths=affected,
                                      metadata=meta)


def named_link(path):
    """The symbolic link `path` names, inside the workspace, or None.

    Resolving a path follows its links, so deleting a link removed what it
    pointed to: a link to a tracked source took the source with it. The
    directory holding the link is what the workspace policy judges; the link
    itself is what goes.
    """
    path = str(path).strip().strip("'\"")

    if not path:
        return None

    candidate = (Path(path) if os.path.isabs(path)
                 else Path(session_workspace.WORKSPACE.root) / path)
    named = Path(resolve_path(str(candidate.parent))) / candidate.name

    return named if named.is_symlink() else None


def _delete_session_tree(context, path, fpath):
    """Remove a directory the session created, with everything in it.

    Only when the directory and every object under it were created in this
    session and none is protected (provenance.removal_refusal): a tree that
    holds one file from the start state is refused whole, never pruned.
    """
    from harness import provenance

    refusal = provenance.removal_refusal(str(fpath), path)

    if refusal:
        result = (f"ERROR: {path} is a directory, and delete_file removes one only when "
                  f"this session created it and everything in it: {refusal}. Nothing was "
                  f"deleted.")
        audit_rejected_mutation("delete_file", "not session-created", paths=(fpath,))
        tool_result(result)
        print()

        return _classified_handler_result(result)

    blocked = authorize_mutation(
        f"Delete the directory {C_BOLD}{path}{C_RST} ?", action="delete_file", paths=(fpath,))
    ok, outcome = False, None

    if blocked is not None:
        result = blocked.to_legacy_text()
    else:
        count = sum(len(subdirectories) + len(files)
                    for _, subdirectories, files in os.walk(fpath, followlinks=False))

        def remove_tree():
            shutil.rmtree(fpath)

        # The absence of the tree is the success; a removal that failed
        # partway is a PARTIAL, and the observed effect is still recorded.
        result, ok, outcome = verify_delete(
            context, "delete_file", str(fpath), remove_tree,
            verb="delete", tree=True, invalidate_only=True)

        if ok and result.startswith("OK: deleted"):
            result = (f"OK: deleted the directory {path} and the {count} objects "
                      f"this session created in it (verified absent)")

    tool_result(result)
    print()
    affected = _observed_paths(fpath, ok, outcome)
    meta = _effect_metadata(outcome) if outcome is not None else {}

    return _classified_handler_result(result, mutation=ok, affected_paths=affected,
                                      metadata=meta)


def _registered_delete_file(context, args):
    """Remove a file, having first captured it so /undo can bring it back.

    Deleting was the one file operation nothing could do. A model that had
    made a chapter redundant tried rm, `bash -c rm`, python3 -c os.remove and
    an empty write_file -- fifteen calls -- then emptied the file with
    edit_file, leaving a zero-byte document that Sphinx still complained
    about. The gap was real; this closes it, under the same checkpoint every
    other mutation gets.
    """
    path = (args.get("path") or "").strip()

    if context.cache.get(SANDBOX_DOWN):
        return _sandbox_down_result("Delete", path)

    reason = (args.get("reason") or "").strip()
    print()
    tool_use("Delete", path, color=C_ERR)

    if reason:
        print(f"  {C_DIM}⎿  {reason[:150]}{C_RST}")

    try:
        fpath = named_link(path) or resolve_path(path)
    except PathPolicyError as exc:
        result = f"ERROR: {exc}"
        audit_rejected_mutation("delete_file", str(exc), paths=(path,))
        tool_result(result)
        print()

        return _classified_handler_result(result)

    if os.path.isdir(fpath) and not os.path.islink(fpath):
        return _delete_session_tree(context, path, fpath)

    if not os.path.isfile(fpath) and not os.path.islink(fpath):
        result = f"ERROR: {path} is not an existing regular file. Nothing was deleted."
        tool_result(result)
        print()

        return _classified_handler_result(result)

    # A link is judged as itself: deleting it leaves what it names alone.

    protected = _protected_result("delete_file", path, fpath,
                                  follow=not os.path.islink(fpath), deleting=True)

    if protected is not None:
        return protected

    blocked = authorize_mutation(
        f"Delete {C_BOLD}{path}{C_RST} ?", action="delete_file", paths=(fpath,))

    if blocked is None:
        # Capture BEFORE unlinking: the checkpoint holds the only remaining
        # copy of the bytes, and it is what /undo restores from. A link has no
        # bytes of its own, and the checkpoint refuses links: what it pointed
        # at goes into the audit record instead, which is all a link is.

        link = os.readlink(fpath) if os.path.islink(fpath) else None

        if link is None and not _capture_checkpoint_path(context, fpath):
            # Without a captured original there is nothing for /undo to
            # restore, so the deletion is not made: a delete that cannot be
            # taken back is exactly what the checkpoint exists to prevent.
            audit_rejected_mutation("delete_file", "checkpoint capture failed",
                                    paths=(fpath,))
            result = (f"ERROR: the checkpoint could not capture {path} before "
                      f"the deletion, so it could not be made rollback-able; "
                      f"nothing was deleted")
        else:
            # The path's absence is the success -- verified from the filesystem,
            # never from the unlink call's silence.
            result, ok, outcome = verify_delete(
                context, "delete_file", str(fpath),
                lambda: os.remove(fpath), verb="delete",
                invalidate_only=link is not None)

            if (link is not None and ok and result.startswith("OK: deleted")
                    and "RECOVERY FAILED" not in result):
                result = f"OK: deleted the link {path} (it pointed to {link}) (verified absent)"
    else:
        result = blocked.to_legacy_text()
        ok, outcome = False, None

    tool_result(result)
    print()
    affected = _observed_paths(fpath, ok, outcome)
    meta = _effect_metadata(outcome) if outcome is not None else {}

    return _classified_handler_result(result, mutation=ok, affected_paths=affected,
                                      metadata=meta)


def _registered_write_file(context, args):
    path = (args.get("path") or "").strip()

    if context.cache.get(SANDBOX_DOWN):
        return _sandbox_down_result("Write", path)

    content = (args.get("content") or "").strip("\n")

    if not path:
        result = ("ERROR: no path given. Pass the file to write, e.g. "
                  "write_file(path='so3/usr/src/ping.c', content=...).")
        tool_result(result)
        print()

        return _classified_handler_result(result)

    try:
        fpath = resolve_path(path)
    except PathPolicyError as exc:
        result = f"ERROR: {exc}"
        audit_rejected_mutation("write_file", str(exc), paths=(path,))
        tool_result(result)
        print()

        return _classified_handler_result(result)

    if os.path.isdir(fpath):
        result = f"ERROR: '{path}' is a directory, not a file. Give the full file path."
        tool_result(result)
        print()

        return _classified_handler_result(result)

    # The mode, before any check on the CONTENT. A malformed or escaping
    # path is still reported as itself above -- that is a fact about the
    # request, not about permission -- but "this file is larger than your
    # proposed content, use edit_file" answers a question no one in a
    # read-only session can reach, and names a tool that is equally refused.

    refused = safe_mode_refusal("write_file")

    if refused:
        audit_denied_mutation("write_file", "safe mode", paths=(fpath,))
        tool_result(refused)
        print()

        return _classified_handler_result(refused)

    protected = _protected_result("write_file", path, fpath)

    if protected is not None:
        return protected

    if (protected := _override_result("write_file", fpath, content)) is not None:
        return protected

    if looks_like_diff(content) and os.path.isfile(fpath):
        print()
        tool_use("Update", path, color=C_ACCENT)
        render_diff(content)
        blocked = authorize_mutation(
            f"Apply patch to {C_BOLD}{path}{C_RST} ?",
            action="apply_patch", paths=(fpath,),
        )

        if blocked is None:
            if not _capture_checkpoint_path(context, fpath):
                audit_rejected_mutation("apply_patch", "checkpoint capture failed",
                                        paths=(fpath,))
                result = (f"ERROR: the checkpoint could not capture {path} before "
                          f"the patch, so the change could not be made "
                          f"rollback-able; nothing was written")
                ok, outcome = False, None
            else:
                def apply_diff():
                    verdict = apply_unified_diff(fpath, content)
                    return "" if verdict.startswith("OK") else verdict

                result, ok, outcome = verify_change(
                    context, "apply_patch", str(fpath), apply_diff,
                    verb="patch",
                    success=f"OK: {path} patched (verified changed)")
        else:
            result = blocked.to_legacy_text()
            ok, outcome = False, None

        tool_result(result)
        print()
        affected = _observed_paths(fpath, ok, outcome)
        meta = _effect_metadata(outcome) if outcome is not None else {}

        return _classified_handler_result(result, mutation=ok, affected_paths=affected,
                                          metadata=meta)

    exists = os.path.isfile(fpath)

    if exists:
        try:
            with open(fpath, "r", encoding="utf-8") as stream:
                content = preserve_third_party_header(stream.read(), content)
        except OSError:
            pass

    print()
    tool_use("Write", path, color=C_ACCENT)
    lines = content.count("\n") + 1

    for index, line in enumerate(content.split("\n")[:8]):
        prefix = "⎿  " if index == 0 else "   "
        print(f"  {C_DIM}{prefix}{C_RST}{C_OK}+ {line[:150]}{C_RST}")

    if lines > 8:
        print(f"  {C_DIM}   … +{lines - 8} lines{C_RST}")

    verb = "Overwrite" if exists else "Create"

    if exists and not _was_read_this_turn(context.cache, fpath):
        result = (f"ERROR: {path} already exists and you have not read it this "
                  f"turn. Overwrite refused. Read it first (bash: cat {path}), "
                  "or use edit_file for a targeted change — that is preferable "
                  "for an existing file.")
        audit_rejected_mutation(
            "write_file", "file not read this turn", paths=(fpath,))
        tool_result(result)
        print()

        return _classified_handler_result(result)

    if exists and os.path.getsize(fpath) > 2 * len(content):
        # An empty write is a delete in disguise, and it does not work: a model
        # that could not remove a redundant chapter emptied it instead, leaving
        # a zero-byte file that still warned "isn't included in any toctree".

        result = (f"ERROR: {path} exists and is much larger than your proposed "
                  f"content ({os.path.getsize(fpath)} bytes vs {len(content)}). "
                  "Overwrite refused — use edit_file for targeted changes or "
                  "append_file for additions."
                  + (" To DELETE it: no tool can, and emptying it leaves the "
                     "file behind. Say which file should go and why, and leave "
                     "it to the operator." if not content.strip() else ""))
        tool_result(result)
        print()

        return _classified_handler_result(result)

    blocked = authorize_mutation(
        f"{verb} {C_BOLD}{path}{C_RST} ?", action="write_file", paths=(fpath,))
    ok, outcome = False, None

    if blocked is None:
        if not _capture_checkpoint_path(context, fpath):
            audit_rejected_mutation("write_file", "checkpoint capture failed",
                                    paths=(fpath,))
            result = (f"ERROR: the checkpoint could not capture {path} before "
                      f"the write, so the change could not be made "
                      f"rollback-able; nothing was written")
        else:
            intended = content + "\n"

            def write_contents():
                os.makedirs(os.path.dirname(fpath) or ".", exist_ok=True)

                with open(fpath, "w", encoding="utf-8") as stream:
                    stream.write(intended)

            # Success rests on the readback: the exact intended bytes are
            # verified on disk before the model is told the file was written.
            result, ok, outcome = verify_write(
                context, "write_file", str(fpath), intended, write_contents,
                verb="write",
                success=f"OK: {path} written ({lines} lines, verified)")
    else:
        result = blocked.to_legacy_text()

    tool_result(result)
    print()

    # Only a verified write counts as an affected path: a NOOP or a refusal
    # names nothing the evidence plane should count as changed.
    affected = _observed_paths(fpath, ok, outcome)
    meta = _effect_metadata(outcome) if outcome is not None else {}
    metadata = {**meta, "created_paths": affected} if not exists and affected else meta

    return _classified_handler_result(
        result, mutation=ok, affected_paths=affected, metadata=metadata,
    )


def _registered_remember(context, args):
    note = (args.get("note") or "").strip()
    print()
    tool_use("Remember", note, color=C_ACCENT)

    if not note:
        result = "ERROR: empty note"
    elif (blocked := authorize_mutation(
            "Propose this as workspace knowledge?", action="remember")) is None:
        result = propose_knowledge(note)
        audit_mutation_result("remember", result)
    else:
        result = blocked.to_legacy_text()

    tool_result(result)
    print()

    return _classified_handler_result(result, mutation=True)


def _registered_save_skill(context, args):
    name = (args.get("name") or "").strip()
    content = (args.get("content") or "")[:2500]

    # One line saying what the procedure is for, kept out of the body and
    # embedded with it: a query resembles the purpose more than the steps.

    description = (args.get("description") or "").strip().replace("\n", " ")[:200]
    print()
    tool_use("Skill", name, color=C_ACCENT)

    for index, line in enumerate(content.split("\n")[:6]):
        prefix = "⎿  " if index == 0 else "   "
        print(f"  {C_DIM}{prefix}{line[:150]}{C_RST}")

    blocked = authorize_mutation(
        f"Save skill {C_BOLD}{name}{C_RST} to the library?", action="save_skill")

    if blocked is None:
        result = skill_save(name, content, description=description)
        audit_mutation_result("save_skill", result)
    else:
        result = blocked.to_legacy_text()

    tool_result(result)
    print()

    return _classified_handler_result(result, mutation=True)


def _registered_search_history(context, args):
    query = (args.get("query") or "").strip()
    print()
    tool_use("History", query, color=C_TOOL)
    result = archive_search(query)
    tool_result(result, max_lines=6)
    print()

    return _classified_handler_result(result)


#: Where the turn's lifecycle sits inside the per-call cache. A sentinel, for
#: the same reason the repeat ledger uses one: the cache's string keys are
#: cleared when a write makes the turn's reads stale, and the phase a turn has
#: reached is not made stale by writing.
WORK_PHASE = object()


def turn_restriction(context):
    """Why this turn's commands run without workspace write: (kind, reason).

    kind is "role", "request" or "gate", or "" when nothing restricts the
    turn and the session's own mode decides. The reason is what a refusal
    quotes, so that it never blames the launch mode for a turn's limit.
    """
    role = getattr(context, "role", "main")

    if role in {"explorer", "reviewer", "planning"}:
        return "role", f"the {role} role only reads"

    if getattr(context, "read_only", False):
        reason = (getattr(context, "metadata", None) or {}).get("read_only_reason")
        return "request", reason or "the request prohibits changes"

    if _write_gate_closed(context):
        return "gate", "the investigation gate has not opened yet"

    return "", ""


def _write_gate_closed(context):
    """Is the turn's lifecycle still holding the writes back?

    False whenever there is no gate at all, which is every turn that is not
    changing code to satisfy an authoritative source.
    """
    gate = getattr(context, "write_gate", None)

    if gate is None:
        return False

    # A shell command names no single file the gate could check, so it asks
    # the general question: is there any planned change ready to be made?
    decision = gate("")

    return decision is not None and not getattr(decision, "allowed", True)


def _registered_plan_change(context, args):
    """Record one planned change, and say plainly what was wrong with it.

    The ledger judges the entry against what the turn actually retrieved and
    read; that verdict goes straight back as the tool result. An item rejected
    in silence is an item the model will submit again in the same words.
    """
    ledger = context.cache.get(WORK_PHASE)
    item = {name: args.get(name) for name in work_phase.GapItem.FIELDS}
    item["disposition"] = args.get("disposition")

    print()
    tool_use("Plan", str(item.get("requirement") or "")[:60], color=C_TOOL)

    if ledger is None or not getattr(ledger, "engaged", False):
        # No lifecycle on this turn: nothing gates the writes, so recording a
        # plan changes nothing. Say so rather than pretending it was filed.
        tool_result("(no investigation gate on this turn)")
        print()

        return _classified_handler_result(
            "This turn has no investigation gate — the plan was not recorded "
            "and nothing was waiting for it. Proceed with the change.")

    outcome = ledger.record_plan(
        [item],
        supersedes=str(args.get("supersedes") or "").strip(),
        reason=str(args.get("reason") or "").strip(),
        new_evidence=str(args.get("new_evidence") or "").strip())

    outstanding = ledger.uncovered_requirements()

    if outcome.any_accepted and not outstanding:
        lines = [f"Recorded. {len(ledger.items)} planned change(s) now stand.",
                 "The write gate is open. Make this change, then run the "
                 "project's own build and tests."]
    elif outcome.any_accepted:
        lines = [f"Recorded. {len(ledger.items)} planned change(s) now stand.",
                 f"{len(outstanding)} carried requirement(s) still have no "
                 f"disposition, so the write gate stays shut: "
                 + ", ".join(found.key for found in outstanding[:8])]
    else:
        lines = ["Not recorded.", outcome.report(), work_phase.WRITE_BLOCKED]

    text = "\n".join(line for line in lines if line)
    tool_result(text.splitlines()[0])
    print()

    return _classified_handler_result(text)


def _registered_search_corpus(context, args):
    query = (args.get("query") or "").strip()
    print()
    tool_use("Search", query, color=C_TOOL)

    # Cached for the turn, exactly as bash is. The corpus does not change
    # mid-turn, so the same query gives the same passages; a session was
    # observed spending a round asking the same question twice and getting the
    # same file back. Saying "already searched" is what stops the third.

    key = ("search_corpus", query)

    if key in context.cache:
        tool_result("(cached — already searched this turn)")
        print()

        return _classified_handler_result(
            "(ALREADY SEARCHED this turn — same result repeated below. Use it, "
            "or search something else.)\n" + context.cache[key])

    with Spinner("Searching the corpus…"):
        result = search_corpus(query)

    context.cache[key] = result
    tool_result(result.split("\n")[0][:150] if result else "(no match)")
    print()

    return _classified_handler_result(result)


def _offline_refusal(tool):
    return (f"ERROR {tool}: the session was launched with --no-network. "
            f"Nothing here reaches the internet — say so instead of looking "
            f"for another route.")


# ── GitLab merge requests (harness.gitlab_mr) ─────────────────────────
#
# The typed model surface for the controller-side adapter. The model names
# an iid and nothing else: the project, the endpoint and the token come from
# operator configuration only, and never appear in these handlers' inputs,
# outputs or audit records.

#: The client cache, keyed on nothing (one configured project per session).
#: Built on first use; a configuration error is cached too, so a missing
#: token refuses every call instead of being retried against the network.
_GITLAB_CLIENT = []


def _gitlab_client():
    """The session's adapter, built from operator configuration once."""
    if _GITLAB_CLIENT:
        return _GITLAB_CLIENT[0]

    from harness.gitlab_mr import GitLabMRConfigError, GitLabMRClient

    try:
        _GITLAB_CLIENT.append(GitLabMRClient.from_env())
    except GitLabMRConfigError as exc:
        # The adapter's own message: fixed, sanitized, no token, no
        # raw response. It says what to configure, which is actionable.
        raise

    return _GITLAB_CLIENT[0]


#: Set by tests to inject a mocked client; an empty list means "build from
#: env". Kept separate from the cache so a test never mutates session state.
GITLAB_CLIENT_OVERRIDE = None


def _gitlab_operation(verb, *, no_network, run):
    """One adapter call with the session's gates applied, in order.

    Gates, in the order they refuse: the session's offline flag, the turn
    restriction (a read-only, planning or gate-held turn may not change
    anything, and a merge is the largest change here), the capability
    policy (which --no-network empties), and then the adapter's own
    mode/authorization check. Nothing is retried after a merge call, and no
    failure text carries anything but the adapter's sanitized messages.
    """
    if not NETWORK_ENABLED or no_network:
        return _classified_handler_result(
            _offline_refusal(f"gitlab_mr_{verb}"),
            status=ToolResultStatus.DENIED,
        )

    if GITLAB_CLIENT_OVERRIDE is not None:
        client = GITLAB_CLIENT_OVERRIDE
    else:
        try:
            client = _gitlab_client()
        except Exception as exc:
            # The adapter's own message is fixed and sanitized -- it names
            # what to configure, never the token. Anything else gets a fixed
            # fallback, because an unexpected exception could carry anything.
            text = (str(exc)
                    if type(exc).__name__.startswith("GitLabMR")
                    else "the GitLab configuration is not usable")

            return _classified_handler_result(
                f"ERROR gitlab_mr_{verb}: {text}",
                status=ToolResultStatus.DENIED,
            )

    try:
        return run(client)
    except Exception as exc:
        # Only the adapter's exceptions reach here; every one of them is
        # sanitized at its source. A type name that is not the adapter's
        # gets a fixed message, because an unexpected exception could carry
        # anything.
        if type(exc).__name__.startswith(("GitLabMRDenied", "GitLabMRBlocked",
                                          "GitLabMRAuthError",
                                          "GitLabMRConfigError",
                                          "GitLabMRError")):
            text = str(exc)
        else:
            text = f"the GitLab API call failed ({type(exc).__name__})"

        return _classified_handler_result(
            f"ERROR gitlab_mr_{verb}: {text}",
            status=(ToolResultStatus.DENIED
                    if type(exc).__name__ == "GitLabMRDenied"
                    else ToolResultStatus.FAILED),
        )


def _registered_gitlab_mr_status(context, args):
    iid = args.get("iid")
    print()
    tool_use("GitLab", f"status !{iid}", color=C_TOOL)

    # The session's capability policy, ASK/AUTO only: --no-network empties
    # every mode's grants, so an ASK/AUTO session without the network
    # capability refuses the read here, before any call. SAFE keeps its
    # existing web semantics -- the --no-network flag is what withholds the
    # web tools there (checked in `_gitlab_operation`), and the mode adds
    # nothing on top.
    mode = session_workspace.EXECUTION_MODE
    from harness.tool_primitives import Capability

    if mode is not ExecutionMode.SAFE and (
            Capability.NETWORK not in session_workspace.CAPABILITY_POLICY.for_mode(mode)):
        return _classified_handler_result(
            _offline_refusal("gitlab_mr_status"),
            status=ToolResultStatus.DENIED,
        )

    def run(client):
        view = client.status(iid, no_network=False)
        return _classified_handler_result(
            f"OK: merge request !{view['iid']} — " + _gitlab_view_text(view),
            metadata={"gitlab_mr": "status", "iid": view["iid"]},
        )

    result = _gitlab_operation("status", no_network=False, run=run)

    tool_result(result.text.splitlines()[0] if result.text else "")
    print()

    return result


def _gitlab_view_text(view):
    """The sanitized status view as one line of stable key: value pairs."""
    keys = ("state", "source_branch", "target_branch", "sha",
            "detailed_merge_status", "pipeline_status", "pipeline_sha",
            "merged_commit_sha", "web_url")

    return ", ".join(f"{key}={view.get(key)}" for key in keys)


def _operator_gitlab_checks(iid):
    def run(client):
        view = client.checks(iid)
        return _classified_handler_result(
            f"OK: merge request !{iid} checks: " +
            ", ".join(f"{key}={value}" for key, value in view.items()))
    return _gitlab_operation("checks", no_network=False, run=run)


def _registered_gitlab_mr_merge(context, args):
    return _gitlab_merge(context, args, skip_ci=False)


def _registered_gitlab_mr_merge_skip_ci(context, args, *, cancel_pending_pipeline_id=None):
    """Operator-only entry to the CI exception.

    A separate keyword and a separate handler -- never an argument the
    model's registry could carry -- so a `--skip-ci` flag reaching this
    function can only have been typed by the operator at `!gitlab`.
    Everything else is the ordinary merge: same capability check, same
    ask-mode confirmation, same audit, same adapter gates.
    """
    return _gitlab_merge(context, args, skip_ci=True,
                         cancel_pending_pipeline_id=cancel_pending_pipeline_id)


def _gitlab_merge(context, args, *, skip_ci, cancel_pending_pipeline_id=None):
    iid = args.get("iid")
    sha = args.get("expected_sha") or ""
    print()
    tool_use("GitLab", f"merge !{iid} {str(sha)[:12]}…", color=C_TOOL)

    # A read-only or gate-held turn does not merge. The router refuses this
    # for a mutating spec, and the handler is called directly by the
    # operator command and by the coding host too, so the turn's own
    # restriction is checked here as well: same answer, one door. A None
    # context -- the operator command, outside any turn -- carries no
    # restriction of its own; everything else it still crosses is checked.
    if context is not None:
        restriction = turn_restriction(context)

        if restriction[0]:
            return _classified_handler_result(
                f"ERROR gitlab_mr_merge: refused — {restriction[1]}",
                status=ToolResultStatus.DENIED,
            )

    # The session's own capability policy: what --no-network empties, and
    # what the mode grants. The adapter asks again for its own authorization;
    # this is the session's boundary, and it is the one that says no in safe
    # mode even before the adapter is reached.
    mode = session_workspace.EXECUTION_MODE
    granted = session_workspace.CAPABILITY_POLICY.for_mode(mode)
    from harness.tool_primitives import Capability

    if Capability.GITLAB_MERGE not in granted:
        audit_denied_mutation("gitlab_mr_merge", "gitlab:merge capability "
                              f"not granted in {mode} mode")

        return _classified_handler_result(
            f"ERROR gitlab_mr_merge: the gitlab:merge capability is not "
            f"granted in {mode} mode",
            status=ToolResultStatus.DENIED,
        )

    # ASK: the operator's confirmation, through the same authorization every
    # mutation here uses. `confirm()` is the session's own prompt, so the
    # approval is real and audited -- the handler never grants itself one.
    # The operator command does NOT set anything for its own call: typing
    # `!gitlab merge` is a request like any other, and in ask mode the prompt
    # comes here for both callers alike.
    confirmed = False

    if mode == "ask":
        prompt = (
            f"Merge GitLab merge request !{iid} at {sha[:12]}… into main "
            f"(all preconditions re-checked by the harness)"
        )

        if skip_ci:
            prompt = (
                f"CI EXCEPTION: merge GitLab merge request !{iid} at "
                f"{sha[:12]}… into main with the pipeline requirement "
                f"waived; the project's merge-if-pipeline-succeeds "
                f"setting is temporarily relaxed and always restored"
            )

        if cancel_pending_pipeline_id is not None:
            prompt += f"; cancel exact pending pipeline {cancel_pending_pipeline_id}"
        blocked = authorize_mutation(
            f"{prompt}?", action="gitlab_mr_merge", command=f"!{iid} {sha}")

        if blocked is not None:
            audit_denied_mutation("gitlab_mr_merge", blocked.summary)

            return _classified_handler_result(
                f"ERROR gitlab_mr_merge: {blocked.to_legacy_text()}",
                status=ToolResultStatus.DENIED,
            )

        confirmed = True

    def run(client):
        if skip_ci:
            result = client.merge_skip_ci(
                iid, sha, mode=mode, operator_confirmed=confirmed,
                capability=mode == ExecutionMode.AUTO, no_network=False,
                cancel_pending_pipeline_id=cancel_pending_pipeline_id,
            )
        else:
            result = client.merge(
                iid, sha, mode=mode, operator_confirmed=confirmed,
                capability=mode == ExecutionMode.AUTO, no_network=False,
            )

        text = (f"{'OK' if result.get('merged') else 'PENDING'}: "
                f"merge request !{iid} — {result.get('message')} "
                f"(state={result.get('state')}, "
                f"merged_commit_sha={result.get('merged_commit_sha')})")

        if skip_ci:
            text += (" (CI exception: --skip-ci; project CI setting restored and verified)"
                     if result.get("ci_setting_restored") else
                     " (CI exception: --skip-ci; project CI setting unchanged)")

        return _classified_handler_result(
            text, mutation=bool(result.get("merged")),
            metadata={"gitlab_mr": "merge_skip_ci" if skip_ci else "merge",
                      "iid": iid,
                      "merged": bool(result.get("merged"))},
        )

    result = _gitlab_operation("merge", no_network=False, run=run)

    # Every attempt that reached this point was authorized (the capability
    # and, in ask mode, the confirmation passed). The audit records them
    # too -- a merge that was blocked by a precondition, refused by the API
    # or failed on the network is exactly what the trail has to show, not
    # only the ones that worked. The text is the adapter's own sanitized
    # message: no response body, no headers, no token.
    session_workspace.audit_mutation_result(
        "gitlab_mr_merge", result.text,
        command=f"!{iid} {sha}" + (" --skip-ci" if skip_ci else "") +
        (f" --cancel-pending-ci={cancel_pending_pipeline_id}"
         if cancel_pending_pipeline_id is not None else ""))

    tool_result(result.text.splitlines()[0] if result.text else "")
    print()

    return result


def _registered_search_internet(context, args):
    if not NETWORK_ENABLED:
        return _classified_handler_result(_offline_refusal("search_internet"))

    query = (args.get("query") or "").strip()
    print()
    tool_use("Web", query, color=C_TOOL)

    with Spinner("Searching the web…"):
        result = web_search(query)

    show_web_sources(result)
    print()

    return _classified_handler_result(result)


def _fetch_url_to_disk(context, url, save_as):
    """Put the document on disk. A download, not a read.

    Reading a specification into the context window is not the same act as
    having the file: asked for the RS274/NGC PDF so it could be ingested as a
    standard, the assistant fetched it, was handed 60 of 121 pages of TEXT, and
    finished by telling the user to download it in a browser — because nothing
    it could call wrote a file. /standard ingest needs a path.

    Writing is a mutation, so it goes through the same authorization as
    write_file: refused in safe mode, confirmed in ask mode, and audited.
    """
    try:
        fpath = resolve_path(save_as)
    except PathPolicyError as exc:
        audit_rejected_mutation("fetch_url", str(exc), paths=(save_as,))

        return f"ERROR fetch_url: {exc}", False, None

    if os.path.isdir(fpath):
        return f"ERROR fetch_url: '{save_as}' is a directory.", False, None

    from harness.safeguards import target_policy

    protected = target_policy.refusal(str(fpath), save_as)

    if protected:
        audit_rejected_mutation("fetch_url", "protected target", paths=(fpath,))

        return f"ERROR fetch_url: {protected}.", False, None

    with Spinner("Downloading…"):
        data, content_type, final_url = web_fetch.download(url)

    blocked = authorize_mutation(
        f"Save {C_BOLD}{final_url}{C_RST} ({len(data) // 1024} KB, "
        f"{content_type}) to {C_BOLD}{save_as}{C_RST} ?",
        action="fetch_url", paths=(fpath,),
    )

    if blocked is not None:
        return blocked.to_legacy_text(), False, None

    if not _capture_checkpoint_path(context, fpath):
        audit_rejected_mutation("fetch_url", "checkpoint capture failed",
                                paths=(fpath,))
        return (f"ERROR: the checkpoint could not capture {save_as} before the "
                f"download was saved, so the change could not be made "
                f"rollback-able; nothing was written", False, None)

    def save_document():
        os.makedirs(os.path.dirname(fpath) or ".", exist_ok=True)

        with open(fpath, "wb") as handle:
            handle.write(data)

    # Success rests on the readback: the exact downloaded bytes are
    # verified on disk before anything claims the file was saved.
    result, ok, outcome = verify_write(
        context, "fetch_url", str(fpath), data, save_document,
        verb="save",
        success=f"OK: saved {len(data)} bytes to {save_as} (verified)")

    if result.startswith("OK:"):
        digest = hashlib.sha256(data).hexdigest()
        result = (f"{result}\n"
                  f"  {content_type} from {final_url}\n"
                  f"  sha256 {digest}")

    return result, ok, outcome


def _registered_fetch_url(context, args):
    if not NETWORK_ENABLED:
        return _classified_handler_result(_offline_refusal("fetch_url"))

    url = (args.get("url") or "").strip()
    save_as = (args.get("save_as") or "").strip()
    pages = (args.get("pages") or "").strip()

    # The bound standard has one canonical source, with a sha256 the binding
    # names, and four tools that serve it. A turn that fetched the web for it
    # instead read whatever a public page happened to say and edited five
    # source files against that -- so a URL naming the bound standard is
    # refused here, with the tools that do have it.

    refusal = standard_url_refusal(url)

    if refusal:
        tool_use("Web", url, color=C_TOOL)
        tool_result(refusal, max_lines=4)
        print()

        return _classified_handler_result(refusal)

    print()
    tool_use("Web", f"{url} → {save_as}" if save_as else url, color=C_TOOL)
    mutation, affected, meta = False, (), {}

    outcome = None

    try:
        if save_as:
            result, mutation, outcome = _fetch_url_to_disk(context, url, save_as)
            affected = _observed_paths(resolve_path(save_as), mutation, outcome)

            if outcome is not None:
                meta = _effect_metadata(outcome)
        else:
            with Spinner("Reading the page…"):
                result = web_fetch.fetch(url, pages=pages or None).render()
    except web_fetch.FetchRefused as exc:
        # A refusal the model can act on: it says which boundary was hit, and
        # every one of them names what to do instead. Returned as a result and
        # not raised, so the turn continues.

        result = f"ERROR fetch_url: {exc}"

    tool_result(result, max_lines=4)
    print()

    return _classified_handler_result(result, mutation=mutation,
                                      affected_paths=affected, metadata=meta)

# --no-network is a promise about the SESSION, not about the shell alone.
# search_internet and fetch_url reach the internet from this very process,
# outside the capability policy entirely, so a flag that only emptied
# `network` out of the execution modes would have left the two tools that
# actually browse working — the flag would have read as offline and not been.
NETWORK_ENABLED = "--no-network" not in sys.argv[1:]


#: Counted by CATEGORY, not by signature: `sed -i`, a redirection, a python
#: one-liner and the next idea are the same violation of the same scope, and
#: counting them separately is how a turn gets four tries at it.

READ_ONLY_VIOLATIONS = object()
READ_ONLY_REFUSAL = (
    "The user explicitly requested a read-only task. Do not try another way "
    "to modify the file. Answer the original question using the evidence "
    "already collected."
)

ADVISORY_REFUSAL = (
    "The user asked whether or how this could change, not for the change: "
    "this turn is read-only. Do not try another way to modify the tree. "
    "Answer with what would have to change, in which files, and why."
)
