"""SPEAR's evidence plane for coding turns, and the routing around the core."""

from __future__ import annotations

import json
import os
import sys
import tempfile
import unittest
from unittest import mock
from pathlib import Path
from types import SimpleNamespace

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from completion import verdict as completion
from evidence import project_build
from cli import tool_routing
from state import session_replay
from agent.host import ToolRecord
from agent.integration.agent_roles import AgentRole
from models.model_backend import OpenAICompatibleBackend
from harness.tool_exposure import ToolExposurePolicy
from harness.tool_registry import CODING_TOOL_NAMES


def record(name, arguments, result, **kwargs):
    kwargs.setdefault("ok", True)
    return ToolRecord("c", name, arguments, result, **kwargs)


def log(*records):
    return [completion.evidence(item) for item in records]


PATCH = record("patch", {"path": "src/a.sh"}, json.dumps({"success": True}),
               changed_paths=("src/a.sh",))


def terminal_record(command, output, code, **kwargs):
    return record("terminal", {"command": command},
                  json.dumps({"output": output, "exit_code": code, "error": None}),
                  ok=code == 0, command=command, exit_code=code, **kwargs)


class Verdict(unittest.TestCase):
    def test_no_change(self):
        self.assertEqual(completion.decide(log(terminal_record("ls", "x", 0))).state, "NO_CHANGE")

    def test_a_change_with_nothing_run_is_unverified(self):
        self.assertEqual(completion.decide(log(PATCH)).state, "UNVERIFIED")

    def test_a_passing_build_after_the_change_verifies(self):
        verdict = completion.decide(log(PATCH, terminal_record("make", "[100%] Built target a", 0)))

        self.assertEqual(verdict.state, "VERIFIED")

    def test_a_failing_build_does_not(self):
        self.assertEqual(completion.decide(log(PATCH, terminal_record("make", "error", 2))).state,
                         "UNVERIFIED")

    def test_a_timeout_is_not_a_pass(self):
        timed = terminal_record("make", "partial", 124, timed_out=True)

        self.assertEqual(completion.decide(log(PATCH, timed)).state, "UNVERIFIED")

    def test_a_backgrounded_build_proves_nothing(self):
        """`make &` returns at once with the shell's 0, whatever make does."""
        for command in ("make fs/vfs.o 2>&1 &", "make &", "make && ./run_tests &",
                        "make & sleep 1"):
            with self.subTest(command=command):
                verdict = completion.decide(log(PATCH, terminal_record(command, "", 0)))

                self.assertEqual(verdict.state, "UNVERIFIED")

    def test_a_redirection_is_not_a_background(self):
        for command in ("make 2>&1", "make >build.log 2>&1", "make &>build.log"):
            with self.subTest(command=command):
                verdict = completion.decide(log(PATCH, terminal_record(command, "", 0)))

                self.assertEqual(verdict.state, "VERIFIED")

    def test_a_refused_command_proves_nothing(self):
        refused = record("terminal", {"command": "python3 -m py_compile src/a.sh"},
                         json.dumps({"error": "refused: not allowed"}), ok=False, refused=True)

        self.assertEqual(completion.decide(log(PATCH, refused)).state, "UNVERIFIED")


class StructuredEvidence(unittest.TestCase):
    """What changed and what ran are read from the records, never from the
    compact text: that text cuts its head at 200 characters, and a model that
    sends a long old_string before the path once turned a changed turn into
    NO_CHANGE -- no UNVERIFIED on an answer that had edited two files."""

    LONG = "\t# keep the board working copy\n" * 20

    def patch_with_path(self, where):
        fields = [("old_string", self.LONG), ("new_string", self.LONG + "x")]
        fields.insert({"first": 0, "middle": 1, "last": 2}[where], ("path", "src/a.bb"))

        return record("patch", dict(fields), json.dumps({"success": True}),
                      changed_paths=("src/a.bb",))

    def test_the_path_position_does_not_change_the_verdict(self):
        for after in ((), (terminal_record("make", "ok", 0),),
                      (terminal_record("make", "error", 2),)):
            verdicts = {}

            for where in ("first", "middle", "last"):
                verdicts[where] = completion.decide(log(self.patch_with_path(where), *after))

            with self.subTest(after=[item.command for item in after]):
                self.assertEqual(len(set(verdicts.values())), 1, verdicts)
                self.assertEqual(verdicts["last"].changed, ("src/a.bb",))
                self.assertNotEqual(verdicts["last"].state, "NO_CHANGE")

    def test_the_compact_text_is_a_display_only(self):
        entry = completion.canonical_entry(self.patch_with_path("last"))

        self.assertNotIn('"path"', entry.partition("\n")[0])
        self.assertEqual(completion.changed_files(log(self.patch_with_path("last"))),
                         ("src/a.bb",))

    def test_a_long_verification_command_still_counts(self):
        command = "make " + " ".join(f"TARGET_{index}=1" for index in range(60))

        self.assertEqual(completion.decide(log(PATCH, terminal_record(command, "ok", 0))).state,
                         "VERIFIED")

    def test_a_refused_write_changed_nothing(self):
        refused = record("patch", {"path": "src/a.sh"}, json.dumps({"error": "refused"}),
                         ok=False, refused=True)

        self.assertEqual(completion.decide(log(refused)).state, "NO_CHANGE")


def seen(command, code, written, **kwargs):
    """A terminal call whose named destinations the harness looked at."""
    item = terminal_record(command, "", code, **kwargs)
    item.metadata["written"] = [list(pair) for pair in written]

    return item


class AShellWriteCountsWhereItLanded(unittest.TestCase):
    """A redirection names a file; only the file system says it changed."""

    def test_a_refused_write_changes_nothing(self):
        refused = record("terminal", {"command": "cat > f <<'EOF'\nx\nEOF"},
                         json.dumps({"error": "refused"}), ok=False, refused=True,
                         command="cat > f <<'EOF'\nx\nEOF", exit_code=-1)

        self.assertEqual(completion.decide(log(refused)).state, "NO_CHANGE")

    def test_a_failed_write_that_left_no_file_changes_nothing(self):
        self.assertEqual(completion.decide(log(seen("cat > f", 1, ()))).state, "NO_CHANGE")

    def test_a_write_that_landed_counts_whatever_the_exit_status(self):
        verdict = completion.decide(log(seen("echo x > f; false", 1, [(0, "f")])))

        self.assertEqual((verdict.state, verdict.changed), ("UNVERIFIED", ("f",)))

    def test_a_stage_skipped_after_a_failed_and_changes_nothing(self):
        self.assertEqual(completion.decide(log(seen("false && echo x > f", 1, ()))).state,
                         "NO_CHANGE")

    def test_a_write_the_read_only_sandbox_kept_off_the_tree(self):
        command = "cat > test_probe.py <<'EOF'\nimport unittest\nEOF\npython3 -m unittest test_probe"

        self.assertEqual(completion.decide(log(seen(command, 1, ()))).state, "NO_CHANGE")

    def test_a_write_outside_the_workspace(self):
        self.assertEqual(completion.decide(log(seen("cd /tmp && cat > f <<'EOF'\nx\nEOF", 0,
                                                    ()))).state, "NO_CHANGE")

    def test_an_edit_the_same_command_then_builds_is_validated(self):
        verdict = completion.decide(log(seen("sed -i s/a/b/ a.c && make", 0, [(0, "a.c")])))

        self.assertEqual(verdict.state, "VERIFIED")

    def test_an_edit_skipped_after_a_failed_build_changes_nothing(self):
        self.assertEqual(completion.decide(log(seen("make && sed -i s/a/b/ a.c", 2, ()))).state,
                         "NO_CHANGE")

    def test_an_edit_after_the_build_in_one_command_is_stale(self):
        verdict = completion.decide(log(seen("make && sed -i s/a/b/ a.c", 0, [(1, "a.c")])))

        self.assertEqual(verdict.state, "UNVERIFIED")
        self.assertIn("not revalidated", verdict.reason)

    def test_unseen_writes_still_count_as_the_words_say(self):
        verdict = completion.decide(log(terminal_record("cat > f", "", 1)))

        self.assertEqual((verdict.state, verdict.changed), ("UNVERIFIED", ("f",)))

    def test_a_here_document_body_is_not_commands(self):
        command = "cat > notes.txt <<'EOF'\nmake\nif a > b\nEOF"
        verdict = completion.decide(log(seen(command, 0, [(0, "notes.txt")])))

        self.assertEqual((verdict.state, verdict.changed), ("UNVERIFIED", ("notes.txt",)))
        self.assertIn("nothing was run afterwards", verdict.reason)
        self.assertEqual(completion.write_targets(command, "/w"), ((0, "/w/notes.txt"),))


class TheCdTheParseCannotResolve(unittest.TestCase):
    """The two cd shapes whose directory the text does not say: one inside
    a conditional, whose entry the shell decides at run time, and one whose
    operand walks `..` through a symlink, which the kernel resolves against
    the link's target. Both leave the observation inconclusive (None), never
    a name at a directory the shell never entered."""

    def setUp(self):
        self.root = Path(tempfile.mkdtemp()).resolve()
        Path(self.root, "sub").mkdir()

    def test_a_conditional_cd_makes_the_observation_inconclusive(self):
        for command in ("if true; then cd sub; fi; echo x > f",
                        "if [ -d sub ]; then cd sub; fi && echo x > f",
                        "while false; do cd sub; done; echo x > f",
                        "for d in sub; do cd $d; done; echo x > f",
                        "case x in x) cd sub;; esac; echo x > f"):
            with self.subTest(command=command):
                self.assertIsNone(completion.write_targets(command, str(self.root)))

    def test_a_plain_cd_is_still_followed(self):
        self.assertEqual(completion.write_targets("cd sub && echo x > f", str(self.root)),
                         ((1, str(self.root / "sub" / "f")),))

    def test_a_cd_through_a_symlink_makes_the_observation_inconclusive(self):
        """`cd link/..` lands at the parent of the link's target, not the
        parent the text names; the two answers differ, so the directory is
        unknown and the observation goes inconclusive."""
        outside = Path(tempfile.mkdtemp())
        os.symlink(outside, self.root / "link")

        self.assertIsNone(completion.write_targets("cd link/.. && echo x > f",
                                                   str(self.root)))

    def test_a_cd_that_stays_inside_the_tree_is_still_followed(self):
        """`sub/..` without a symlink resolves the same way in text and in
        the kernel: the observation stays conclusive."""
        self.assertEqual(completion.write_targets("cd sub/.. && echo x > f",
                                                  str(self.root)),
                         ((1, str(self.root / "f")),))


class VerificationRunsReadTheSameCommands(unittest.TestCase):
    """verification_runs classifies a command as timeline does: a
    here-document body is data, not a build."""

    def test_a_here_document_body_is_not_a_build(self):
        body = terminal_record("cat > notes.txt <<'EOF'\nmake\nEOF", "", 0)
        build = terminal_record("cat > notes.txt <<'EOF'\nx\nEOF\nmake", "", 0)

        self.assertEqual(completion.verification_runs(log(PATCH, body)), [])
        self.assertEqual(len(completion.verification_runs(log(PATCH, build))), 1)


class TheT2OffR2Replay(unittest.TestCase):
    """Benchmark run t2-off-r2: the tree was read-only to the shell, every
    `cat > _t2debug.py` was refused or failed to land, and the verdict still
    named _t2debug.py as changed and the write as the last verification."""

    FIXTURE = json.loads(Path(ROOT, "tests", "fixtures",
                              "t2_off_r2_terminal_calls.json").read_text())
    ANSWER = "I now have a complete, verified diagnosis."

    def records(self, observed):
        found = []

        for call in self.FIXTURE["calls"]:
            command = call["command"]

            if call.get("refused"):
                found.append(record("terminal", {"command": command},
                                    json.dumps({"error": "refused"}), ok=False,
                                    refused=True, command=command, exit_code=-1))
            elif observed:
                found.append(seen(command, call["exit_code"], ()))
            else:
                found.append(terminal_record(command, "", call["exit_code"]))

        return log(*found)

    def decide(self, observed):
        return completion.decide(self.records(observed), answer=self.ANSWER,
                                 root=self.FIXTURE["root"])

    def test_the_writes_that_never_landed_change_nothing(self):
        verdict = self.decide(observed=True)

        self.assertEqual((verdict.state, verdict.changed), ("NO_CHANGE", ()))

    def test_unseen_the_failure_is_named_by_the_stage_that_failed(self):
        verdict = self.decide(observed=False)

        self.assertEqual(verdict.changed, ("_t2debug.py",))
        self.assertIn("`python3 -m unittest _t2debug -v 2>&1`", verdict.reason)
        self.assertNotIn("cat >", verdict.reason)

    def test_the_destinations_resolve_where_each_stage_runs(self):
        root = self.FIXTURE["root"]
        commands = [call["command"] for call in self.FIXTURE["calls"]]

        self.assertEqual(completion.write_targets(commands[16], "/elsewhere"),
                         ((1, f"{root}/_t2debug.py"),))
        self.assertEqual(completion.write_targets(commands[17], root),
                         ((1, "/tmp/_t2debug.py"),))


class TheHarnessLooksAtTheNamedFiles(unittest.TestCase):
    """The CLI's before/after look (session_workspace) on a real tree, and
    its way into the record (tool_routing)."""

    def setUp(self):
        from cli import session_workspace
        from harness.sandbox.workspace import Workspace

        self.session_workspace = session_workspace
        self.saved = session_workspace.WORKSPACE
        self.root = Path(tempfile.mkdtemp()).resolve()
        session_workspace.WORKSPACE = Workspace.from_path(self.root)

    def tearDown(self):
        os.chmod(self.root, 0o755)
        self.session_workspace.WORKSPACE = self.saved

    def run_seen(self, command):
        import subprocess

        workspace = self.session_workspace
        named = workspace._watched_writes(command, str(self.root))
        states = {path: workspace._file_state(path) for _, path in named or ()}
        subprocess.run(["sh", "-c", command], cwd=self.root, capture_output=True)

        return [(stage, os.path.relpath(path, self.root))
                for stage, path in workspace._seen_writes(named, states)]

    def test_what_each_command_was_seen_to_write(self):
        Path(self.root, "a.c").write_text("a\n")
        outside = tempfile.mkdtemp()

        for command, expected in (
                ("cat > missing/f <<'EOF'\nx\nEOF", []),
                ("echo x > f; false", [(0, "f")]),
                ("false && echo x > g", []),
                ("sed -i s/a/b/ a.c && true", [(0, "a.c")]),
                ("false && sed -i s/a/b/ a.c", []),
                (f"cd {outside} && echo x > h", []),
                ("mkdir -p sub && cd sub && echo x > k", [(0, "sub"), (2, "sub/k")]),
                ("echo x > r; echo y >> r; true", [(1, "r")]),
                ("rm r", [(0, "r")]),
                ("rm absent", []),
                ("printf 'b\\n' > a.tmp && mv a.tmp a.c", [(1, "a.c")]),
                ("ln -s a.c link && echo x >> link", [(1, "link")])):
            with self.subTest(command=command):
                self.assertEqual(self.run_seen(command), expected)

    def test_a_tree_the_command_cannot_write(self):
        os.chmod(self.root, 0o555)

        self.assertEqual(self.run_seen("cat > _t2debug.py <<'EOF'\nx\nEOF\nls -la"), [])

    def test_a_directory_it_cannot_follow_is_not_looked_at(self):
        for command in ("cd \"$HOME\" && echo x > f", "(cd sub && echo x > f)",
                        "cd sub; echo x > f", "echo x > *.c"):
            with self.subTest(command=command):
                self.assertIsNone(self.session_workspace._watched_writes(command,
                                                                         str(self.root)))

    def test_what_was_seen_reaches_the_record(self):
        recorded = []

        def run_cmd_result(command, **kwargs):
            kwargs["effects"]["written"] = ((0, str(self.root / "f")),)
            return SimpleNamespace(status="failed", stdout="", stderr="", exit_code=1,
                                   summary="")

        with mock.patch.object(tool_routing, "run_cmd_result", run_cmd_result), \
                mock.patch.object(tool_routing, "_execution_context",
                                  lambda *a, **k: SimpleNamespace(cancellation=None)), \
                mock.patch.object(tool_routing, "turn_restriction", lambda ctx: ("", "")), \
                mock.patch.object(tool_routing, "tool_step_result", lambda *a, **k: None):
            host = tool_routing.coding_host(SimpleNamespace(), {}, recorded.append)
            host._run("echo x > f; false", "script", 10, 100)
            item = terminal_record("echo x > f; false", "", 1)
            host._record(item)
            other = terminal_record("echo x > f; false", "", 1)
            host._record(other)

        self.assertEqual(recorded[0].metadata["written"], [[0, str(self.root / "f")]])
        self.assertNotIn("written", recorded[1].metadata)


class Qualify(unittest.TestCase):
    VERDICT = completion.Verdict("UNVERIFIED", ("src/a.sh",), "nothing ran afterwards")

    def test_unconditional_claims_are_marked_where_they_stand(self):
        answer = ("I changed the recipe. The implementation is complete and correct.\n"
                  "1. The link is created on every build ✓\n"
                  "It should survive a clean, but I could not run bitbake.")
        text = completion.qualify(answer, self.VERDICT)

        self.assertTrue(text.startswith("**UNVERIFIED**"))
        self.assertIn("complete and correct. *(not verified)*", text)
        self.assertIn("every build *(not verified)*", text)
        self.assertNotIn("✓", text)
        self.assertIn("It should survive a clean, but I could not run bitbake.", text)

    def test_a_verified_answer_is_untouched(self):
        verdict = completion.Verdict("VERIFIED", ("src/a.sh",))

        self.assertEqual(completion.qualify("It works.", verdict), "It works.")


class TheToolsetFollowsTheTaskType(unittest.TestCase):
    REQUEST = ("Can you create a symlink in out/links to data.bin and make "
               "sure it's always there after a clean and build")

    def select(self, objective, **kwargs):
        return ToolExposurePolicy().select(tool_routing.TOOL_REGISTRY, AgentRole.MAIN,
                                           objective=objective, **kwargs).names

    def test_implementation_gets_the_coding_vocabulary(self):
        names = self.select(self.REQUEST, toolset="coding", retrieval_available=False)

        self.assertEqual(set(names), {"read_file", "search_files", "patch",
                                      "terminal", "write_file", "delete_file"})

    def test_a_read_only_request_keeps_reading_only(self):
        names = self.select("which file defines add, without editing files",
                            toolset="coding", retrieval_available=False)

        self.assertEqual(set(names), {"read_file", "search_files", "terminal"})

    def test_an_index_adds_nothing_the_core_cannot_run(self):
        from agent import dispatch

        names = self.select(self.REQUEST, toolset="coding")

        self.assertNotIn("search_corpus", names)
        self.assertTrue(set(names) <= set(dispatch.HANDLERS))

    def test_other_views_never_see_the_coding_tools(self):
        names = self.select(self.REQUEST)

        self.assertFalse(set(names) & set(CODING_TOOL_NAMES))
        self.assertIn("bash", names)



class TheCoreStatesNoSampling(unittest.TestCase):
    """The agent core's request is Hermes': no temperature, top_p or penalties."""

    def test_the_raw_request(self):
        from models.model_backend import complete_raw_messages

        sent = {}

        class Completions:
            def create(self, **kwargs):
                sent.update(kwargs)
                return iter(())

        client = SimpleNamespace(chat=SimpleNamespace(completions=Completions()))
        complete_raw_messages(client, model="qwen3", messages=[{"role": "user", "content": "x"}],
                              tools=[], max_tokens=65536)

        # The one addition asks llama.cpp for its token counts; it samples nothing.

        self.assertEqual({"timings_per_token": True}, sent.pop("extra_body"))
        self.assertEqual(set(sent), {"model", "messages", "max_tokens", "stream",
                                     "stream_options", "timeout"})
        self.assertEqual(sent["max_tokens"], 65536)
        self.assertEqual(sent["timeout"], 1800.0)

        sent.clear()

        with mock.patch.dict(os.environ, {"SPEAR_TOKEN_TIMINGS": "0"}):
            complete_raw_messages(client, model="qwen3", messages=[{"role": "user",
                                                                    "content": "x"}],
                                  tools=[], max_tokens=65536)

        self.assertEqual(set(sent), {"model", "messages", "max_tokens", "stream",
                                     "stream_options", "timeout"})

    def test_a_stream_cut_mid_answer_fails_the_turn(self):
        import httpx
        from models.model_backend import complete_raw_messages

        def cut():
            yield SimpleNamespace(usage=None, choices=[])
            raise httpx.RemoteProtocolError("peer closed connection")

        class Completions:
            calls = 0

            def create(self, **kwargs):
                Completions.calls += 1
                return cut()

        client = SimpleNamespace(chat=SimpleNamespace(completions=Completions()))
        turn = complete_raw_messages(client, model="qwen3",
                                     messages=[{"role": "user", "content": "x"}],
                                     tools=[], max_tokens=64, sleep=lambda _: None)

        self.assertIn("RemoteProtocolError", turn.error)
        self.assertEqual(Completions.calls, 3)

    def test_reasoning_counts_as_a_sign_of_life(self):
        from models.model_backend import complete_raw_messages

        def thinking():
            for _ in range(3):
                delta = SimpleNamespace(content=None, tool_calls=None,
                                        reasoning_content="hm")
                yield SimpleNamespace(usage=None, choices=[
                    SimpleNamespace(finish_reason=None, delta=delta)])

        class Completions:
            def create(self, **kwargs):
                return thinking()

        ticks = []
        client = SimpleNamespace(chat=SimpleNamespace(completions=Completions()))
        turn = complete_raw_messages(client, model="qwen3",
                                     messages=[{"role": "user", "content": "x"}],
                                     tools=[], max_tokens=64,
                                     on_token=lambda: ticks.append(1))

        self.assertEqual(turn.reasoning, "hmhmhm")
        self.assertEqual(len(ticks), 3)


class AProbedMakefileIsNotAPromiseOfTests(unittest.TestCase):
    def probe(self, makefile):
        root = tempfile.mkdtemp()
        Path(root, "Makefile").write_text(makefile)

        return project_build.probe(root)

    def test_no_test_target_no_test_command(self):
        self.assertEqual(self.probe("all:\n\ttrue\n").test, "")

    def test_a_declared_target_is_used(self):
        self.assertEqual(self.probe("all:\n\ttrue\ntest:\n\ttrue\n").test, "make test")
        self.assertEqual(self.probe("check: all\n").test, "make check")




if __name__ == "__main__":
    unittest.main()
