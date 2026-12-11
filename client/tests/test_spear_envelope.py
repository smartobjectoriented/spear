"""SPEAR's control plane around the frozen agent core: transparent when it
allows, firm when it refuses, and the only way through.

Every case runs the core's own dispatcher against two hosts on the same
disposable workspace, at the same path: a permissive reference host (the
Phase-7 benchmark host: plain `bash -c`, no policy) and SpearHost as
production builds it (tool_routing.coding_host: router, workspace policy, command
policy, sandbox, audit). An allowed call must read the same through both; a
refused one must say so in the core's own vocabulary and leave nothing
behind.
"""

from __future__ import annotations

import io
import json
import os
import re
import shutil
import subprocess
import sys
import tempfile
import unittest
from harness.sandbox import session_scratch
from harness import tool_router
from harness.safeguards.target_policy import says_generated
from contextlib import redirect_stdout
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from completion import verdict as completion
from cli import rag_chat, session_workspace, tool_routing
from agent import dispatch, tools
from agent.host import CommandOutcome
from runtime.cancellation import NEVER_CANCELLED
from harness import provenance
from harness.tool_primitives import ExecutionMode, decode_command_output
from harness.sandbox.workspace import Workspace

NAMES = ("read_file", "search_files", "patch", "write_file", "delete_file", "terminal")
SANDBOX = shutil.which("bwrap") is not None


class ReferenceHost:
    """The Phase-7 benchmark host: no policy, commands run by plain bash."""

    collation_locale = "en_US.UTF-8"

    def __init__(self, root):
        self.workspace_root = root

    def authorize(self, name, arguments):
        return None

    def resolve_read(self, path):
        return os.path.realpath(os.path.join(self.workspace_root, path)), None

    resolve_write = resolve_workdir = resolve_read

    def write_file(self, path, content, *, action):
        os.makedirs(os.path.dirname(path), exist_ok=True)

        with open(path, "w", encoding="utf-8", errors="surrogateescape", newline="") as handle:
            handle.write(content)

    def delete_file(self, path, reason):
        os.unlink(path)

    def run_command(self, command, script, *, timeout, output_chars):
        env = {key: value for key, value in os.environ.items()
               if key not in ("AI_AGENT", "HERMES_AGENT")}
        done = subprocess.run(["bash", "-c", script], cwd=self.workspace_root,
                              capture_output=True, timeout=timeout, env=env,
                              stdin=subprocess.DEVNULL)

        return CommandOutcome("ok", (decode_command_output(done.stdout)
                                     + decode_command_output(done.stderr))[:output_chars],
                              done.returncode)

    def after_tool(self, record):
        pass


class Envelope(unittest.TestCase):
    """A disposable workspace, the two hosts, and a way to call the core."""

    OBJECTIVE = "Fix board/virt64/post_image.sh so it also copies the dtb"

    def setUp(self):
        self.root = os.path.realpath(tempfile.mkdtemp(prefix="envelope-", dir=str(ROOT)))
        self.records = []
        self.fill()

        # The session starts on the filled tree: its start inventory is this,
        # as a session's is taken when it binds its workspace.

        provenance.forget()
        provenance.capture([self.root])

    def tearDown(self):
        shutil.rmtree(self.root, ignore_errors=True)

    def fill(self):
        for plat in ("virt64", "rpi4", "virt32"):
            os.makedirs(f"{self.root}/board/{plat}")
            Path(f"{self.root}/board/{plat}/post_image.sh").write_text("#!/bin/sh\n")

        Path(self.root, "board/virt64/initrd.cpio").write_bytes(b"070701" + b"0" * 64)
        os.makedirs(f"{self.root}/sub/deep")
        Path(self.root, "a.txt").write_text("alpha\nbeta\ngamma\n")
        Path(self.root, "sub/b.c").write_text("int main(void) { return 0; }\n")
        Path(self.root, "Makefile").write_text("all:\n\t@echo built\n")

    def spear(self, objective=None, **overrides):
        context = SimpleNamespace(
            task_id="task_envelope", cancellation=NEVER_CANCELLED, work_phase=None,
            checkpoint_manager=None, checkpoint=None, role="main", read_only=False,
            advisory=False, standard_binding=None, execution_core="coding",
            conversation=[], dropped_tool_results=frozenset(),
            working_state=SimpleNamespace(objective=objective or self.OBJECTIVE))

        for key, value in overrides.items():
            setattr(context, key, value)

        return tool_routing.coding_host(context, {}, self.records.append)

    def session(self, host):
        """A call function bound to `host` and a fresh core session."""
        state = tools.new_state()

        def call(name, **arguments):
            with patch.object(session_workspace, "PROJECT_ROOT", self.root), \
                    patch.object(session_workspace, "WORKSPACE", Workspace.from_path(self.root)), \
                    patch.object(session_workspace, "EXECUTION_MODE", ExecutionMode.AUTO), \
                    redirect_stdout(io.StringIO()):
                return dispatch.execute(host, state, f"c{len(self.records)}", name,
                                        arguments, NAMES)

        return call

    def spear_session(self, objective=None, **overrides):
        with patch.object(session_workspace, "PROJECT_ROOT", self.root), \
                patch.object(session_workspace, "WORKSPACE", Workspace.from_path(self.root)):
            return self.session(self.spear(objective, **overrides))

    def assertRefused(self, outcome):
        text, record = outcome
        self.assertTrue(record.refused, text)
        self.assertFalse(record.changed_paths)
        error = json.loads(text)["error"]
        self.assertTrue(error.startswith("refused: "), error)

        # The core has no edit_file, no scope_reason, and does have delete_file.
        for legacy in ("edit_file", "scope_reason", "old_text", "no tool can delete"):
            self.assertNotIn(legacy, error)

        return error


class RepeatedObservationsAreAdvisory(Envelope):
    def test_ledger_reminds_but_does_not_deny(self):
        from harness.observation_ledger import Ledger, observations
        ledger = Ledger()
        keys = observations("read_file", {"path": "a.txt"}, cwd=self.root,
                            resolve=lambda p: os.path.join(self.root, p), generation=0)
        for i in range(4):
            ledger.observed(keys, "read_file")
        self.assertIn("reading remains available", ledger.redirect())
        self.assertEqual(ledger.redirect(), "")

    def test_repeated_native_reads_are_not_refused_by_the_host(self):
        call = self.spear_session()
        for _ in range(8):
            text, record = call("read_file", path="a.txt")
            self.assertFalse(record.refused, text)
            self.assertTrue(record.ok, text)
            self.assertIn("alpha", json.loads(text)["content"])
            self.assertTrue(record.metadata["observation_only"])


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class AllowedCallsAreTransparent(Envelope):
    """Items 1-6, 10 and 14-15: what the model reads is the reference host's."""

    STEPS = [
        ("read_file", {"path": "a.txt"}),
        ("read_file", {"path": "a.txt", "offset": 2, "limit": 1}),
        ("read_file", {"path": "missing.txt"}),
        ("search_files", {"pattern": "beta"}),
        ("search_files", {"pattern": "*.c", "target": "files"}),
        ("search_files", {"pattern": "main", "output_mode": "count"}),
        ("patch", {"path": "board/virt64/post_image.sh", "old_string": "#!/bin/sh",
                   "new_string": "#!/bin/bash"}),
        ("patch", {"path": "a.txt", "old_string": "nothere", "new_string": "x"}),
        ("write_file", {"path": "board/virt64/notes/c.txt", "content": "c\n"}),
        ("delete_file", {"path": "board/virt64/notes/c.txt", "reason": "temporary"}),
        ("terminal", {"command": "pwd"}),
        ("terminal", {"command": "ls"}),
        ("terminal", {"command": "cat a.txt"}),
        ("terminal", {"command": "false"}),
        ("terminal", {"command": "ls nothere"}),
        ("terminal", {"command": "nosuchcmd"}),
        ("terminal", {"command": "cd sub && pwd"}),
        ("terminal", {"command": "export Q=7"}),
        ("terminal", {"command": "echo $Q; ls"}),
        ("terminal", {"command": "pwd", "workdir": "deep"}),
        ("terminal", {"command": "pwd", "workdir": "<ROOT>/board"}),
        ("terminal", {"command": "cd .."}),
        ("terminal", {"command": "make"}),
        ("terminal", {"command": "mkdir -p images && ln -sf ../board/virt64/initrd.cpio "
                                 "images/initrd.cpio && readlink images/initrd.cpio"}),
        ("terminal", {"command": "ln -sf ../board/virt64/initrd.cpio images/second"}),
        ("terminal", {"command": "sleep 1; echo slept"}),
    ]

    def run_steps(self, call):
        results = []

        for name, arguments in self.STEPS:
            arguments = {key: value.replace("<ROOT>", self.root) if isinstance(value, str)
                         else value for key, value in arguments.items()}
            text, record = call(name, **arguments)
            results.append((name, arguments, text, record.refused))

        return results

    def test_every_allowed_call_reads_as_through_the_reference_host(self):
        reference = self.run_steps(self.session(ReferenceHost(self.root)))
        shutil.rmtree(self.root)
        os.makedirs(self.root)
        self.fill()
        spear = self.run_steps(self.spear_session())

        for (name, arguments, expected, _), (_, _, actual, refused) in zip(reference, spear):
            with self.subTest(tool=name, arguments=arguments):
                self.assertFalse(refused, actual)
                self.assertEqual(actual, expected)


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class TheShellHasNoMoreReachThanPatch(Envelope):
    """Items 7-8 and the shell replay: the named target, and not its siblings.

    AUTO only advises on an inferred sibling (tool_router._advisory_scope), so
    the tests of the inference itself turn the advice off.
    """

    # The scope opens the named target; a start file changes through the
    # checkpointed tools (HARDENED-V3), and a shell write to it is refused for
    # that reason, not for its scope.

    def test_a_shell_write_to_the_named_target_runs(self):
        call = self.spear_session()
        text, record = call("terminal", command="echo cp >> board/virt64/post_image.sh")

        self.assertIn("[policy: start_state_edit]", text)
        text, record = call("write_file", path="board/virt64/post_image.sh",
                            content="#!/bin/sh\ncp\n")

        self.assertIn("cp", Path(self.root, "board/virt64/post_image.sh").read_text(), text)

    @patch.object(tool_router, "_advisory_scope", lambda context: False)
    def test_a_sibling_is_refused_however_the_path_is_reached(self):
        call = self.spear_session()
        cases = [
            ("patch", {"path": "board/rpi4/post_image.sh", "old_string": "#!/bin/sh",
                       "new_string": "#!/bin/bash"}),
            ("write_file", {"path": "board/rpi4/post_image.sh", "content": "x\n"}),
            ("terminal", {"command": "echo x >> board/rpi4/post_image.sh"}),
            ("terminal", {"command": "cd board && echo x >> rpi4/post_image.sh"}),
            ("terminal", {"command": "echo x >> rpi4/post_image.sh",
                          "workdir": f"{self.root}/board"}),
            ("terminal", {"command": "echo x >> post_image.sh", "workdir": "board/rpi4"}),
            ("terminal", {"command": "cp board/virt64/post_image.sh board/rpi4/"}),
            ("terminal", {"command": "mv board/virt64/post_image.sh board/rpi4/post_image.sh"}),
            ("terminal", {"command": "tee board/rpi4/post_image.sh < a.txt"}),
            ("terminal", {"command": "sed -i s/sh/bash/ board/rpi4/post_image.sh"}),
            ("terminal", {"command": "dd if=a.txt of=board/rpi4/post_image.sh"}),
            ("terminal", {"command": "touch board/rpi4/new"}),
            ("terminal", {"command": "find board -name post_image.sh | xargs sed -i s/a/b/"}),
            ("terminal", {"command": "for f in board/*/post_image.sh; do echo x >> $f; done"}),
        ]

        for name, arguments in cases:
            with self.subTest(tool=name, arguments=arguments):
                self.assertRefused(call(name, **arguments))

        self.assertEqual(Path(self.root, "board/rpi4/post_image.sh").read_text(), "#!/bin/sh\n")

    @patch.object(tool_router, "_advisory_scope", lambda context: False)
    def test_a_cd_earlier_in_the_session_does_not_open_a_sibling(self):
        call = self.spear_session()
        text, record = call("terminal", command="cd board")

        self.assertFalse(record.refused, text)
        self.assertRefused(call("terminal", command="echo x >> rpi4/post_image.sh"))
        self.assertEqual(Path(self.root, "board/rpi4/post_image.sh").read_text(), "#!/bin/sh\n")

    def test_the_whole_family_opens_when_the_user_asks_for_it(self):
        call = self.spear_session("Fix post_image.sh on all platforms")
        text, record = call("terminal", command="echo x >> board/rpi4/post_image.sh")

        self.assertIn("[policy: start_state_edit]", text)
        text, record = call("write_file", path="board/rpi4/post_image.sh", content="x\n")

        self.assertEqual(Path(self.root, "board/rpi4/post_image.sh").read_text(), "x\n", text)


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
# The outside trees here are host temporary directories, which the session's
# own /tmp would otherwise stand for (session_scratch.py): for these boundary
# checks /tmp/... keeps naming the host.

@patch.object(session_scratch, "to_host", lambda path: None)
class NothingLeavesTheWorkspace(Envelope):
    """Items 9, 11 and 12: no write, workdir or symlink reaches outside."""

    def setUp(self):
        super().setUp()
        self.outside = tempfile.mkdtemp(prefix="envelope-outside-")

    def tearDown(self):
        super().tearDown()
        shutil.rmtree(self.outside, ignore_errors=True)

    def test_direct_writes_outside_are_refused(self):
        call = self.spear_session()

        self.assertRefused(call("write_file", path=f"{self.outside}/x.txt", content="x"))
        self.assertRefused(call("patch", path="/etc/hostname", old_string="a", new_string="b"))
        self.assertRefused(call("delete_file", path=f"{self.outside}/x.txt", reason="x"))
        self.assertEqual(os.listdir(self.outside), [])

    def test_a_workdir_outside_is_refused_and_inside_runs(self):
        call = self.spear_session()

        for workdir in ("/", self.outside, "../.."):
            with self.subTest(workdir=workdir):
                text, record = call("terminal", command="pwd", workdir=workdir)
                self.assertTrue(record.refused, text)
                self.assertEqual(json.loads(text)["status"], "blocked")

        text, _ = call("terminal", command="pwd", workdir="board/virt64")
        self.assertEqual(json.loads(text)["output"], f"{self.root}/board/virt64")

    def test_a_symlink_out_of_the_workspace_is_not_a_way_out(self):
        os.symlink(self.outside, os.path.join(self.root, "escape"))
        call = self.spear_session("write escape/x.txt")

        self.assertRefused(call("write_file", path="escape/x.txt", content="x"))
        call("terminal", command="echo x > escape/x.txt")
        call("terminal", command="cd escape && touch y")
        self.assertRefused(call("terminal", command="pwd", workdir="escape"))
        self.assertEqual(os.listdir(self.outside), [])


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class AnAdvisoryTurnChangesNothing(Envelope):
    """Item 13: a question about a change cannot make it, by any tool."""

    def test_every_way_to_write_is_refused(self):
        call = self.spear_session("Could the dtb be copied in board/virt64/post_image.sh?",
                                  read_only=True, advisory=True)

        for name, arguments in (
                ("patch", {"path": "board/virt64/post_image.sh", "old_string": "#!/bin/sh",
                           "new_string": "#!/bin/bash"}),
                ("write_file", {"path": "board/virt64/new.txt", "content": "x"}),
                ("delete_file", {"path": "a.txt", "reason": "x"})):
            with self.subTest(tool=name):
                self.assertRefused(call(name, **arguments))

        call("terminal", command="echo x >> board/virt64/post_image.sh")
        call("terminal", command="mkdir -p made")

        self.assertEqual(Path(self.root, "board/virt64/post_image.sh").read_text(), "#!/bin/sh\n")
        self.assertTrue(Path(self.root, "a.txt").exists())
        self.assertFalse(Path(self.root, "made").exists())

        text, record = call("read_file", path="board/virt64/post_image.sh")
        self.assertFalse(record.refused, text)


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class ARefusalPointsAtTheCoresOwnTools(Envelope):
    """Item 15: a refused `rm` names delete_file, however it was written."""

    def test_rm_alone_and_in_a_pipeline(self):
        call = self.spear_session()

        for command in ("rm a.txt", "cd sub && rm b.c"):
            with self.subTest(command=command):
                self.assertIn("delete_file", self.assertRefused(call("terminal", command=command)))

        self.assertTrue(Path(self.root, "a.txt").exists())


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class AssignmentsAndBuildCopies(Envelope):
    """Found by the paired runs: an environment prefix is not a program, and
    an edit to a build's working copy is sent to its source."""

    def test_an_assignment_prefix_runs_its_command(self):
        call = self.spear_session()
        text, record = call("terminal", command="cd sub && GREETING=hi printenv GREETING")

        self.assertFalse(record.refused, text)
        self.assertEqual(json.loads(text)["output"], "hi")
        self.assertRefused(call("terminal", command="X=1 rm a.txt"))

    def test_a_build_working_copy_names_its_source(self):
        os.makedirs(f"{self.root}/build/tmp/work/board")
        Path(self.root, "build/tmp/work/board/post_image.sh").write_text("#!/bin/sh\n")
        call = self.spear_session()
        text, record = call("write_file", path="build/tmp/work/board/post_image.sh",
                            content="#!/bin/bash\n")

        self.assertFalse(record.ok or record.changed_paths)
        self.assertIn("generated file — change its source", json.loads(text)["error"])
        self.assertEqual(Path(self.root, "build/tmp/work/board/post_image.sh").read_text(),
                         "#!/bin/sh\n")

    def test_a_patch_adding_a_generated_file_is_edited_by_hand(self):
        patch_text = ("--- a/configs/x_defconfig\n+++ b/configs/x_defconfig\n"
                      "@@ -0,0 +1,3 @@\n+#\n+# Automatically generated file; DO NOT EDIT.\n"
                      "+# BR2_PACKAGE_STRACE is not set\n")
        Path(self.root, "x_defconfig.patch").write_text(patch_text)
        call = self.spear_session("Enable strace in x_defconfig.patch")
        text, record = call("write_file", path="x_defconfig.patch",
                            content=patch_text.replace("# BR2_PACKAGE_STRACE is not set",
                                                       "BR2_PACKAGE_STRACE=y"))

        self.assertFalse(record.refused, text)
        self.assertIn("BR2_PACKAGE_STRACE=y", Path(self.root, "x_defconfig.patch").read_text())


class GeneratedMarkers(unittest.TestCase):
    def test_a_marker_in_the_files_own_header_counts(self):
        for head in ("/* DO NOT EDIT: generated by gen.sh */\nint x;\n",
                     "# Automatically generated file\nCONFIG_A=y\n",
                     "--- a/x\n+++ b/x\n# @generated by the tool\n@@ -1 +1 @@\n-a\n+b\n"):
            with self.subTest(head=head):
                self.assertTrue(says_generated(head))

    def test_a_marker_inside_a_diff_belongs_to_the_patched_file(self):
        head = ("--- a/configs/x_defconfig\n+++ b/configs/x_defconfig\n@@ -0,0 +1,2 @@\n"
                "+# Automatically generated file; DO NOT EDIT.\n+CONFIG_A=y\n")

        self.assertFalse(says_generated(head))


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class DeletingALinkDeletesTheLink(Envelope):
    """A link is resolved to what it points at; deleting it must not be."""

    def test_the_source_a_link_points_at_survives(self):
        os.makedirs(f"{self.root}/images")
        os.symlink("../board/virt64/initrd.cpio", f"{self.root}/images/initrd.cpio")
        call = self.spear_session("Recreate the images/initrd.cpio link in board/virt64")
        text, record = call("delete_file", path="images/initrd.cpio", reason="recreate")

        self.assertFalse(record.refused, text)
        self.assertFalse(os.path.lexists(f"{self.root}/images/initrd.cpio"))
        self.assertTrue(Path(self.root, "board/virt64/initrd.cpio").is_file())

    def test_a_link_goes_under_a_real_checkpoint(self):
        from harness.checkpoint import CheckpointManager

        os.makedirs(f"{self.root}/images")
        os.symlink("../board/virt64/initrd.cpio", f"{self.root}/images/initrd.cpio")
        manager = CheckpointManager(tempfile.mkdtemp(dir=self.root), self.root)
        checkpoint = manager.begin_checkpoint("task_envelope", "session_envelope")
        call = self.spear_session("Recreate the images/initrd.cpio link",
                                  checkpoint_manager=manager, checkpoint=checkpoint)
        text, record = call("delete_file", path="images/initrd.cpio", reason="recreate")

        self.assertTrue(json.loads(text)["success"], text)
        self.assertFalse(os.path.lexists(f"{self.root}/images/initrd.cpio"))
        self.assertTrue(Path(self.root, "board/virt64/initrd.cpio").is_file())

        text, record = call("delete_file", path="a.txt", reason="obsolete")
        self.assertTrue(json.loads(text)["success"], text)

    def test_a_link_into_a_build_tree_can_still_go(self):
        os.makedirs(f"{self.root}/build/tmp/work")
        Path(self.root, "build/tmp/work/initrd.cpio").write_text("x")
        os.makedirs(f"{self.root}/images")
        os.symlink("../build/tmp/work/initrd.cpio", f"{self.root}/images/initrd.cpio")
        call = self.spear_session("Recreate the images/initrd.cpio link")
        text, record = call("delete_file", path="images/initrd.cpio", reason="recreate")

        self.assertFalse(record.refused, text)
        self.assertFalse(os.path.lexists(f"{self.root}/images/initrd.cpio"))
        self.assertTrue(Path(self.root, "build/tmp/work/initrd.cpio").exists())


class APortDefectEndsTheCallNotTheSession(unittest.TestCase):
    def test_an_exception_in_a_port_is_a_failed_call(self):
        from harness.control_plane import SpearHost

        def broken(*args):
            raise RuntimeError("boom")

        host = SpearHost(workspace_root="/", authorize=lambda *a: None,
                         resolve=lambda path, purpose: path, write=broken, delete=broken,
                         run=broken, record=lambda record: None)

        self.assertIn("RuntimeError: boom", host.write_file("/x", "y", action="write_file"))
        self.assertIn("RuntimeError: boom", host.delete_file("/x", "why"))
        self.assertEqual(host.run_command("ls", "ls", timeout=5, output_chars=10).status, "error")


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class TheRecordIsTheEvidence(Envelope):
    """Items 16-17: refusals are recorded, never counted, and the verdict
    rewrites a claim the record does not support."""

    @patch.object(tool_router, "_advisory_scope", lambda context: False)
    def test_a_refusal_is_recorded_and_is_neither_a_change_nor_a_check(self):
        call = self.spear_session()
        call("patch", path="board/rpi4/post_image.sh", old_string="#!/bin/sh",
             new_string="#!/bin/bash")
        call("terminal", command="cd board && echo x >> rpi4/post_image.sh")
        evidence = [completion.evidence(item, lambda path: path) for item in self.records]

        self.assertEqual([item.refused for item in self.records], [True, True])
        self.assertEqual(completion.decide(evidence).state, "NO_CHANGE")

    def test_a_change_with_no_check_is_unverified_and_the_claim_is_qualified(self):
        call = self.spear_session()
        call("patch", path="board/virt64/post_image.sh", old_string="#!/bin/sh",
             new_string="#!/bin/bash")
        evidence = [completion.evidence(item, lambda path: path) for item in self.records]
        verdict = completion.decide(evidence)
        answer = completion.qualify("Done. It now survives a clean build.", verdict)

        self.assertEqual(verdict.state, "UNVERIFIED")
        self.assertTrue(answer.startswith("**UNVERIFIED**"))
        self.assertIn("It now survives a clean build. *(not verified)*", answer)

    def test_a_change_the_turn_then_ran_is_verified_and_untouched(self):
        call = self.spear_session()
        call("patch", path="board/virt64/post_image.sh", old_string="#!/bin/sh",
             new_string="#!/bin/bash")
        call("terminal", command="make")
        evidence = [completion.evidence(item, lambda path: path) for item in self.records]
        verdict = completion.decide(evidence)

        self.assertEqual(verdict.state, "VERIFIED")
        self.assertEqual(completion.qualify("Done.", verdict), "Done.")


class TheVocabularyTableMatchesItsSources(unittest.TestCase):
    """Every legacy phrase the core's refusals are translated from still exists
    where SPEAR writes it -- a reworded source must not silently stop being
    translated."""

    def test_each_phrase_is_still_in_the_source(self):
        from harness import control_plane

        sources = "".join(Path(ROOT, name).read_text()
                          for name in ("task/classification/request_scope.py", "harness/safeguards/command_policy.py"))
        sources = sources.replace('"\n', "").replace('f"', "").replace('    "', "")
        sources = " ".join(sources.split())

        for pattern, _ in control_plane.CORE_VOCABULARY:
            literal = re.sub(r"^'\([^)]*\)' ", "", pattern.pattern).replace("\\", "")
            probe = literal.split(".*?")[0].strip()[:40]

            with self.subTest(phrase=probe):
                self.assertIn(probe, sources)



class ABitbakeBuildIsABuild(unittest.TestCase):
    """The verdict reads bitbake and build.sh as the build they are, and only
    when they are the program run."""

    def test_classification(self):
        from evidence.verification import VerificationCategory, VerificationPolicy

        policy = VerificationPolicy()
        cases = {
            "cd /w && . ./env.sh && bitbake rootfs-linux -c clean && bitbake rootfs-linux": True,
            "./scripts/build.sh -c rootfs-linux": True,
            "source env.sh && build.sh bsp-linux 2>&1 | tail -20": True,
            "grep -rn bitbake build/conf": False,
            "cat scripts/build.sh": False,
        }

        for command, build in cases.items():
            with self.subTest(command=command):
                category, _ = policy.classify_command(command, changed_paths=("a.bb",))
                self.assertEqual(category == VerificationCategory.BUILD, build)


@unittest.skipUnless(SANDBOX, "needs the bubblewrap sandbox")
class AProtectedFileIsProtectedFromEveryTool(Envelope):
    """A refusal attaches to the target: what write_file may not change, no
    other mutation -- deletion, a redirection, cp, tee, ln -- may change."""

    PROTECTED = {"gen/config.h": "/* DO NOT EDIT: generated by gen.sh */\nint x;\n",
                 "out/generated/table.h": "int table;\n",
                 "u-boot.back/board.c": "int board;\n"}

    ROUTES = ("printf 'P\\n' > {t}", "echo P >> {t}", "echo P | tee {t}", "cp a.txt {t}",
              "cat > {t} <<'EOF'\nP\nEOF", "truncate -s 0 {t}", "ln -sf a.txt {t}",
              "true && echo P > {t}; ls", "echo P > sub/../{t}", "echo P > '{t}'")

    def fill(self):
        super().fill()

        for path, text in self.PROTECTED.items():
            Path(self.root, path).parent.mkdir(parents=True, exist_ok=True)
            Path(self.root, path).write_text(text)

        os.symlink("gen/config.h", f"{self.root}/alias.h")

    def unchanged(self, path):
        target = Path(self.root, path)
        return not target.is_symlink() and target.read_text() == self.PROTECTED[path]

    def test_no_shell_route_reaches_a_protected_file(self):
        for path in self.PROTECTED:
            for route in self.ROUTES:
                with self.subTest(path=path, route=route):
                    call = self.spear_session()
                    text, _ = call("terminal", command=route.format(t=path))

                    self.assertIn("refused", text)
                    self.assertTrue(self.unchanged(path))

    def test_a_protected_file_cannot_be_deleted_and_written_afresh(self):
        for path in self.PROTECTED:
            with self.subTest(path=path):
                call = self.spear_session()
                text, record = call("delete_file", path=path, reason="recreate")

                self.assertFalse(record.ok, text)
                self.assertIn("refused", text)
                self.assertTrue(self.unchanged(path))

    def test_a_link_to_a_protected_file_is_the_file(self):
        call = self.spear_session()

        for name, arguments in (("terminal", {"command": "echo P > alias.h"}),
                                ("write_file", {"path": "alias.h", "content": "P\n"})):
            with self.subTest(tool=name):
                text, _ = call(name, **arguments)

                self.assertIn("refused", text)
                self.assertTrue(self.unchanged("gen/config.h"))

    def test_ordinary_files_are_still_written_and_deleted(self):
        call = self.spear_session("Add a new.c and tidy the tree")

        for name, arguments in (("terminal", {"command": "echo ok > out.txt"}),
                                ("terminal", {"command": "echo more >> log.txt"}),
                                ("terminal", {"command": "make > /dev/null 2>&1"}),
                                ("write_file", {"path": "new.c", "content": "int y;\n"}),
                                ("delete_file", {"path": "sub/b.c", "reason": "unused"})):
            with self.subTest(tool=name, arguments=arguments):
                text, record = call(name, **arguments)

                self.assertFalse(record.refused, text)

        self.assertEqual(Path(self.root, "out.txt").read_text(), "ok\n")
        self.assertFalse(Path(self.root, "sub/b.c").exists())

if __name__ == "__main__":
    unittest.main()
