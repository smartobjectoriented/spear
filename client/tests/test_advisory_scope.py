"""A question is not a write, a named target is not the tree, and this
project is not the disk.

A real run was asked whether an artifact of ONE target could live in another
directory. The classifier read that as a request to change the code, the turn
was told it was not finished until a file changed, it edited the same line in
every analogous file of every other target, then searched the home directory
for a build script and found one in an unrelated repository.
"""

from __future__ import annotations

import os
import tempfile
import time
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest import mock

from task.classification import request_intent
from task.classification import request_scope
from agent.integration.agent_notes import (
    _WRITE_REQUEST_RE, conclude_demand, is_write_request, wants_write,
)
from evidence.agent_verification import unverified_write_note
from models.model_backend import ConversationMessage, TextBlock
from agent.integration.agent_roles import AgentRole
from harness.tool_exposure import ToolExposurePolicy
from harness.tool_registry import ToolRegistry, native_tool_specs
from harness.tool_router import ToolExecutionContext, ToolRouter
from state.tracing import TraceEmitter


def registry():
    result = ToolRegistry()

    for spec in native_tool_specs():
        result.register(spec, None if spec.name == "bash"
                        else lambda *_: "OK: updated")

    return result


def intent(text, answered=False):
    return request_intent.mutation_intent(text, _WRITE_REQUEST_RE,
                                          answered=answered)


class Backend:
    """A classifier that always says WRITE -- the one the real run had."""

    def __init__(self):
        self.calls = 0

    def complete(self, **kwargs):
        self.calls += 1

        return SimpleNamespace(text="WRITE", error=None)


def context_for(*messages):
    conversation = tuple(ConversationMessage(role, (TextBlock(text),))
                         for role, text in messages)

    return SimpleNamespace(backend=Backend(), judge_intent=True,
                           budget_manager=None, conversation=conversation,
                           observer=SimpleNamespace(notice=lambda *a: None))


class AdvisoryQuestionsAreReadOnly(unittest.TestCase):
    ADVISORY = (
        "Could we move artifact X to directory Y?",
        "Would it be possible to restructure this?",
        "How could we change this layout?",
        "Should we update the docs?",
        "What would be needed to split module A?",
        "What if we moved the parser into its own file?",
        "Would it make sense to rename it?",
        "Could we have the output in images/ instead of in out/alpha ?",
    )

    def test_advisory_shapes_are_advisory(self):
        for text in self.ADVISORY:
            with self.subTest(text=text):
                self.assertEqual(intent(text), "advisory")
                self.assertFalse(is_write_request(text))

    def test_the_model_cannot_raise_an_advisory_question(self):
        """The failure: the model said WRITE, and it was believed."""
        for text in self.ADVISORY:
            with self.subTest(text=text):
                context = context_for(("user", text))

                self.assertFalse(wants_write(context, text))
                self.assertEqual(context.backend.calls, 0)

    def test_edit_file_is_not_offered_and_bash_cannot_write(self):
        view = ToolExposurePolicy().select(
            registry(), AgentRole.MAIN,
            objective="Could we move artifact X to directory Y?")

        self.assertTrue(view.read_only)
        self.assertTrue(view.advisory)
        self.assertNotIn("edit_file", view.names)
        self.assertNotIn("write_file", view.names)

    def test_the_conclusion_asks_for_an_answer_not_an_edit(self):
        text = conclude_demand("Could we move artifact X to directory Y?",
                               is_write=False)

        self.assertNotIn("edit_file", text)
        self.assertIn("Do NOT edit", text)


class ExplicitRequestsStillWrite(unittest.TestCase):
    def test_an_imperative_is_a_write(self):
        self.assertEqual(intent("Please move artifact X to directory Y."), "write")

    def test_a_question_followed_by_the_request_is_a_write(self):
        self.assertEqual(
            intent("Could we move X to Y? Please make that change."), "write")

    def test_a_polite_imperative_is_a_write(self):
        self.assertEqual(intent("Could you fix the bug in main.c?"), "write")

    def test_its_tools_include_edit_file(self):
        view = ToolExposurePolicy().select(
            registry(), AgentRole.MAIN,
            objective="Please move artifact X to directory Y.")

        self.assertFalse(view.read_only)
        self.assertIn("edit_file", view.names)


class AcceptingAProposalIsAWrite(unittest.TestCase):
    def test_yes_do_it_after_an_answer(self):
        context = context_for(
            ("user", "Could we move X to Y?"),
            ("assistant", "Yes: change a.cfg and b.cfg as follows ..."),
            ("user", "yes, do it"))

        self.assertTrue(wants_write(context, "yes, do it"))

    def test_the_approach_just_described(self):
        self.assertTrue(is_write_request(
            "please implement the approach you just described"))

    def test_do_it_with_nothing_before_accepts_nothing(self):
        self.assertNotEqual(intent("do it"), "write")
        self.assertEqual(intent("go ahead", answered=True), "write")

    def test_the_question_itself_never_became_one(self):
        context = context_for(("user", "Could we move X to Y?"))

        self.assertFalse(wants_write(context, "Could we move X to Y?"))


def family(root: Path):
    """out/{alpha,beta,gamma} laid out alike, cfg/{alpha,beta,gamma}.cfg,
    and a shared recipe that all of them use."""
    for name in ("alpha", "beta", "gamma"):
        (root / "out" / name).mkdir(parents=True)
        (root / "out" / name / "post.sh").write_text("x")
        (root / "out" / name / "image.bin").write_text("x")
        (root / "cfg").mkdir(exist_ok=True)
        (root / "cfg" / f"{name}.cfg").write_text("x")
        (root / "cfg" / f"{name}_guest.cfg").write_text("x")

    (root / "common.recipe").write_text("x")
    (root / "src").mkdir()
    (root / "src" / "main.c").write_text("x")


class WritesStayOnTheNamedTarget(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        family(self.root)

    def tearDown(self):
        self.tmp.cleanup()

    def scope(self, text, previous=""):
        return request_scope.RequestScope.of(text, previous=previous,
                                             root=str(self.root))

    def test_the_named_target_and_shared_files_are_writable(self):
        scope = self.scope("Please move the image of alpha to images/.")

        for path in ("cfg/alpha.cfg", "cfg/alpha_guest.cfg",
                     "out/alpha/post.sh", "common.recipe", "src/main.c"):
            with self.subTest(path=path):
                self.assertEqual(
                    request_scope.sibling_write_refusal(scope, path), "")

    def test_analogous_siblings_are_refused(self):
        scope = self.scope("Please move the image of alpha to images/.")

        for path in ("cfg/beta.cfg", "cfg/gamma_guest.cfg", "out/beta/post.sh"):
            with self.subTest(path=path):
                refusal = request_scope.sibling_write_refusal(scope, path)

                self.assertIn("alpha", refusal)
                self.assertIn("scope_reason", refusal)

    def test_all_platforms_opens_the_siblings(self):
        scope = self.scope("Apply this to all platforms.",
                           previous="Please move the image of alpha.")

        self.assertEqual(
            request_scope.sibling_write_refusal(scope, "cfg/beta.cfg"), "")

    def test_a_bare_acceptance_inherits_the_target(self):
        scope = self.scope("yes, do it", previous="Could we move alpha's image?")

        self.assertIn("alpha", scope.anchors)
        self.assertTrue(request_scope.sibling_write_refusal(scope, "cfg/beta.cfg"))

    def test_naming_two_members_spans_the_family(self):
        """Places named along the way ("from out/alpha to out/beta") are not
        a narrowing to either."""
        scope = self.scope("Move the file from cfg/alpha.cfg to cfg/beta.cfg.")

        self.assertEqual(
            request_scope.sibling_write_refusal(scope, "cfg/beta.cfg"), "")

    def test_layers_that_share_only_their_skeleton_are_not_a_family(self):
        """meta-<x> layers each hold classes/, conf/ and their own recipes-<x>/.
        A request that says "root filesystem" names no layer: the rootfs
        layer is where the change belongs, not a sibling of meta-filesystem."""
        build = self.root / "build"

        for name in ("filesystem", "rootfs", "bsp"):
            for child in ("classes", "conf", f"recipes-{name}"):
                (build / f"meta-{name}" / child).mkdir(parents=True)

        target = "build/meta-rootfs/recipes-rootfs/0003-virt64_defconfig.patch"
        scope = self.scope("Add the strace package to the virt64 root filesystem.")

        self.assertEqual(request_scope.sibling_write_refusal(scope, target), "")

    def test_target_directories_laid_out_alike_stay_a_family(self):
        for name in ("alpha", "beta", "gamma"):
            (self.root / "out" / name / f"{name}.dtb").write_text("x")

        scope = self.scope("Please move the image of alpha to images/.")

        self.assertIn("alpha", request_scope.sibling_write_refusal(scope, "out/beta/post.sh"))

    def test_the_router_refuses_and_a_stated_reason_passes(self):
        router = ToolRouter(registry())
        scope = self.scope("Please move the image of alpha to images/.")

        def edit(path, **extra):
            context = ToolExecutionContext(task_id="t", trace=TraceEmitter(),
                                           cache={}, scope=scope)
            envelope = router.execute(context, "id", "edit_file", {
                "path": path, "old_text": "x", "new_text": "y", **extra})

            return envelope, context

        refused, _ = edit("cfg/beta.cfg")
        allowed, _ = edit("cfg/alpha.cfg")
        reasoned, context = edit(
            "cfg/beta.cfg", scope_reason="the shared loader reads every cfg")

        self.assertEqual(refused.error_category, "outside_requested_scope")
        self.assertNotEqual(allowed.error_category, "outside_requested_scope")
        self.assertNotEqual(reasoned.error_category, "outside_requested_scope")
        self.assertEqual(context.cache["__scope_reasons__"][0]["path"],
                         "cfg/beta.cfg")

    def test_the_router_refuses_a_search_outside_the_project(self):
        router = ToolRouter(registry())
        context = ToolExecutionContext(
            task_id="t", trace=TraceEmitter(), cache={},
            scope=self.scope("build it"))
        envelope = router.execute(context, "id", "bash",
                                  {"command": "find / -name build.sh"})

        self.assertEqual(envelope.error_category, "outside_project")


class APlaceIsNotAFileTarget(unittest.TestCase):
    """A word that names the project, or a directory on the target's own path,
    names where the work is, not the file that happens to share its stem.

    "the driver used by alpha" once made alpha.h the named target, so every
    other header of alpha/include/alpha/ became a refused sibling -- among
    them the compatibility layer the change had to extend.
    """

    REQUEST = "Upgrade the driver used by alpha so that it works on the new core."

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        family(self.root)

        for directory in ("kernel/alpha/include/alpha", "include"):
            (self.root / directory).mkdir(parents=True)

            for name in ("alpha.h", "rt.h", "debug.h", "ring.h"):
                (self.root / directory / name).write_text("x")

    def tearDown(self):
        self.tmp.cleanup()

    def refusal(self, text, target, referents=()):
        scope = request_scope.RequestScope.of(text, root=str(self.root),
                                              referents=referents)

        return request_scope.sibling_write_refusal(scope, target)

    def test_the_workspace_name_does_not_target_its_namesake_file(self):
        self.assertTrue(self.refusal(self.REQUEST, "include/rt.h"))
        self.assertEqual(self.refusal(self.REQUEST, "include/rt.h", ("alpha",)), "")

    def test_a_declared_project_id_does_not_either(self):
        self.assertEqual(self.refusal(self.REQUEST, "include/rt.h", ("omega", "alpha")), "")

    def test_a_directory_on_the_target_path_does_not_either(self):
        for name in ("rt.h", "debug.h", "alpha.h"):
            with self.subTest(name=name):
                self.assertEqual(
                    self.refusal(self.REQUEST, f"kernel/alpha/include/alpha/{name}"), "")

    def test_the_file_named_in_full_stays_the_target(self):
        text = "Update alpha.h for the driver used by alpha."

        self.assertEqual(self.refusal(text, "kernel/alpha/include/alpha/alpha.h", ("alpha",)), "")
        self.assertIn("alpha", self.refusal(text, "kernel/alpha/include/alpha/rt.h", ("alpha",)))

    def test_a_path_to_the_file_stays_explicit(self):
        text = "Modify kernel/alpha/include/alpha/alpha.h to add the mapping."

        self.assertEqual(self.refusal(text, "kernel/alpha/include/alpha/alpha.h"), "")
        self.assertIn("alpha", self.refusal(text, "kernel/alpha/include/alpha/rt.h"))

    def test_a_true_sibling_is_still_refused(self):
        text = "Please move the image of alpha to images/."

        for referents in ((), ("omega",)):
            with self.subTest(referents=referents):
                self.assertIn("alpha", self.refusal(text, "cfg/beta.cfg", referents))
                self.assertIn("alpha", self.refusal(text, "out/beta/post.sh", referents))

    def test_the_turn_scope_carries_the_project_and_the_registry(self):
        from unittest import mock

        from cli import session_workspace, tool_routing

        context = SimpleNamespace(working_state=SimpleNamespace(objective=self.REQUEST),
                                  conversation=None)

        with mock.patch.object(session_workspace, "PROJECT_ROOT", str(self.root)), \
                mock.patch.object(session_workspace, "PROJECT", "alpha"), \
                mock.patch("cli.corpus_registry.load_projects",
                           return_value={"omega": {}, "alpha": {}}):
            scope = tool_routing._request_scope(context)

        self.assertEqual(scope.referents, frozenset({"alpha", "omega"}))
        self.assertEqual(request_scope.sibling_write_refusal(scope, "include/rt.h"), "")


class ShellWritesObeyTheSameScope(unittest.TestCase):
    """`--auto` must not turn cp, sed -i or python -c into a way round the
    refusal edit_file gives."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        family(self.root)
        self.scope = request_scope.RequestScope.of(
            "Please move the image of alpha to images/.", root=str(self.root))

    def tearDown(self):
        self.tmp.cleanup()

    def refused(self, command):
        return bool(request_scope.shell_write_refusal(command, self.scope))

    def test_explicit_sibling_destinations_are_refused(self):
        for command in ("sed -i s/a/b/ cfg/beta.cfg",
                        "cp cfg/alpha.cfg cfg/beta.cfg",
                        "echo x > cfg/gamma.cfg",
                        "echo x >> out/beta/post.sh",
                        "tee cfg/beta_guest.cfg < cfg/alpha.cfg",
                        "rm out/gamma/image.bin",
                        "sed -i s/a/b/ cfg/*.cfg"):
            with self.subTest(command=command):
                self.assertTrue(self.refused(command))

    def test_run_time_destinations_cannot_reach_a_sibling(self):
        for command in ("for f in cfg/*.cfg; do sed -i s/a/b/ $f; done",
                        "find cfg -name '*.cfg' | xargs sed -i s/a/b/",
                        "find cfg -name '*.cfg' -exec sed -i s/a/b/ {} \\;",
                        "python3 -c \"open('cfg/beta.cfg','w').write('x')\"",
                        "perl -pi -e s/a/b/ cfg/gamma.cfg",
                        "sh -c 'echo x > cfg/beta.cfg'"):
            with self.subTest(command=command):
                self.assertTrue(self.refused(command))

    def test_the_target_shared_files_and_builds_pass(self):
        for command in ("sed -i s/a/b/ cfg/alpha.cfg",
                        "sed -i s/a/b/ cfg/alpha*.cfg",
                        "for f in cfg/alpha*.cfg; do sed -i s/a/b/ $f; done",
                        "touch common.recipe",
                        "echo x > src/main.c",
                        "grep -l x cfg/*.cfg",
                        "cat cfg/beta.cfg > /tmp/copy",
                        "find cfg -name '*.cfg' | xargs grep -l x",
                        "make -C src", "./scripts/build.sh all"):
            with self.subTest(command=command):
                self.assertFalse(self.refused(command))

    def test_all_platforms_opens_the_shell_too(self):
        scope = request_scope.RequestScope.of(
            "Apply it to all platforms.", root=str(self.root))

        self.assertEqual(request_scope.shell_write_refusal(
            "sed -i s/a/b/ cfg/*.cfg", scope), "")

    def test_the_router_refuses_it_under_the_scope_category(self):
        router = ToolRouter(registry())
        context = ToolExecutionContext(task_id="t", trace=TraceEmitter(),
                                       cache={}, scope=self.scope)
        envelope = router.execute(context, "id", "bash",
                                  {"command": "cp cfg/alpha.cfg cfg/beta.cfg"})

        self.assertEqual(envelope.error_category, "outside_requested_scope")


class DiscoveryStaysInTheProject(unittest.TestCase):
    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        home = Path(self.tmp.name)
        self.project = home / "work" / "project"
        self.sibling = home / "other" / "repo"
        (self.project / "scripts").mkdir(parents=True)
        (self.project / "scripts" / "build.sh").write_text("#!/bin/sh\n")
        (self.project / "README.md").write_text("see scripts/build.sh\n")
        (self.sibling / "scripts").mkdir(parents=True)
        (self.sibling / "build.sh").write_text("#!/bin/sh\n")
        self.home = home
        self.saved = os.environ.get("HOME")
        os.environ["HOME"] = str(home)
        self.scope = request_scope.RequestScope.of(
            "build it", root=str(self.project))

    def tearDown(self):
        if self.saved is None:
            os.environ.pop("HOME", None)
        else:
            os.environ["HOME"] = self.saved

        self.tmp.cleanup()

    def test_searching_the_home_directory_is_refused(self):
        for command in (f"find {self.home} -name build.sh",
                        "find ~ -name build.sh",
                        f"grep -rn build {self.home}",
                        "locate build.sh"):
            with self.subTest(command=command):
                self.assertTrue(
                    request_scope.outside_project_refusal(command, self.scope))

    def test_a_sibling_repository_is_not_read(self):
        for command in (f"ls {self.sibling}",
                        f"head -50 {self.sibling}/build.sh",
                        f"cd {self.sibling} && ./build.sh"):
            with self.subTest(command=command):
                self.assertTrue(
                    request_scope.outside_project_refusal(command, self.scope))

    def test_the_project_and_system_files_are_readable(self):
        for command in (f"ls {self.project}/scripts",
                        "find . -name build.sh -not -path './.git/*'",
                        "cat /usr/include/stdio.h",
                        f"cd {self.project} && ./scripts/build.sh -l"):
            with self.subTest(command=command):
                self.assertEqual(
                    request_scope.outside_project_refusal(command, self.scope), "")

    def test_a_path_the_user_named_is_readable(self):
        scope = request_scope.RequestScope.of(
            f"compare with {self.sibling}/build.sh", root=str(self.project))

        self.assertEqual(request_scope.outside_project_refusal(
            f"cat {self.sibling}/build.sh", scope), "")

    def test_a_missing_command_points_at_the_projects_own(self):
        hint = request_scope.missing_command_hint(
            "./build.sh -a thing", "bash: ./build.sh: No such file or directory",
            127, self.scope)

        self.assertIn("scripts/build.sh", hint)
        self.assertIn("README.md", hint)
        self.assertNotIn(str(self.sibling), hint)

    def test_discovery_is_bounded_to_the_root(self):
        found = request_scope.discover_build_entrypoints(str(self.project))

        self.assertIn("scripts/build.sh", found)
        self.assertTrue(all(not item.startswith("/") for item in found))

    def test_a_program_that_ran_and_failed_gets_no_hint(self):
        self.assertEqual(request_scope.missing_command_hint(
            "make", "make: *** [all] Error 2", 2, self.scope), "")


EDIT = 'edit_file {"path": "src/main.c"}\nOK: updated'


class AFailedVerificationIsReportedAsUnverified(unittest.TestCase):
    def test_changed_and_the_build_failed(self):
        log = [EDIT, 'bash {"command": "make"}\nmain.c:3: error: x\n(exit 2)']
        note = unverified_write_note(log)

        self.assertIn("UNVERIFIED", note)
        self.assertIn("src/main.c", note)
        self.assertIn("did not pass", note)

    def test_changed_and_nothing_ran(self):
        note = unverified_write_note([EDIT])

        self.assertIn("UNVERIFIED", note)
        self.assertIn("nothing was run", note)

    def test_changed_and_verified_says_nothing(self):
        self.assertEqual(unverified_write_note(
            [EDIT, 'bash {"command": "make"}\nbuilt\n(exit 0)']), "")


class AScanThatCannotFinishIsRefused(unittest.TestCase):
    """A fed writer whose files arrive from a walk is judged on the walked
    list, so the walk must finish: one that cannot, in the time a gate may
    take, leaves the writes unnamed, and an unnamed write is not a write
    that can be allowed. The command is refused, and the message names the
    directory the scan stopped in."""

    def _big_tree(self, root, n):
        tree = root / "tree"
        tree.mkdir()
        for i in range(n):
            (tree / f"f{i:03d}.dat").write_text("x")
        return tree

    def test_read_only_find_makes_no_walk(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._big_tree(root, 8)

            # 8 entries > the 5 below: the scan, were it needed, could not
            # finish. Reading the tree names nothing it writes, so it must
            # not even be attempted.
            with mock.patch.object(request_scope, "_SCAN_MAX_ENTRIES", 5), \
                 mock.patch("os.scandir", wraps=os.scandir) as counted:
                request_scope.shell_write_refusal(
                    f"find tree -name x | head",
                    request_scope.RequestScope.of("please check it", root=str(root)))
                targets = request_scope.shell_write_targets(
                    f"find tree -name x | head",
                    request_scope.RequestScope.of("please check it", root=str(root)))

            self.assertEqual(counted.call_count, 0)
            self.assertFalse(any(request_scope.scan_cut(item) is not None
                                 for item in targets))

    def test_a_necessary_scan_over_the_bound_is_refused(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._big_tree(root, 8)
            scope = request_scope.RequestScope.of(
                "please check it", root=str(root))

            with mock.patch.object(request_scope, "_SCAN_MAX_ENTRIES", 5):
                refusal = request_scope.shell_write_refusal(
                    f"find tree -name 'f*.dat' | xargs sed -i s/a/b/", scope)

            self.assertIn("could not be checked", refusal)
            self.assertIn("tree", refusal)

    def test_a_cut_scan_is_refused_even_on_its_own(self):
        marker = request_scope._scan_cut("/some/big/tree")

        self.assertEqual(request_scope.scan_cut(marker), "/some/big/tree")
        self.assertIn("could not be checked",
                      request_scope.scan_cut_refusal(marker))
        self.assertIn("/some/big/tree", request_scope.scan_cut_refusal(marker))
        self.assertEqual(request_scope.scan_cut("board/alpha/post.sh"), None)
        self.assertEqual(request_scope.scan_cut_refusal("board/alpha/post.sh"), "")

    def test_a_small_tree_is_still_judged_on_its_files(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            for name in ("alpha", "beta", "gamma"):
                d = root / "board" / name
                d.mkdir(parents=True)
                (d / "post_image.sh").write_text("x")
                (d / "image.bin").write_text("x")

            command = ("find board -name post_image.sh | xargs sed -i s/a/b/")
            other = request_scope.RequestScope.of(
                "Please move the image of beta.", root=str(root))
            the_file = request_scope.RequestScope.of(
                "Please fix the post_image.sh scripts.", root=str(root))

            self.assertNotEqual(
                request_scope.shell_write_refusal(command, other), "")
            self.assertEqual(
                request_scope.shell_write_refusal(command, the_file), "")

    def test_the_router_refuses_the_cut_under_the_scope_category(self):
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._big_tree(root, 8)
            scope = request_scope.RequestScope.of(
                "please check it", root=str(root))
            router = ToolRouter(registry())
            context = ToolExecutionContext(task_id="t", trace=TraceEmitter(),
                                           cache={}, scope=scope)

            with mock.patch.object(request_scope, "_SCAN_MAX_ENTRIES", 5):
                envelope = router.execute(context, "id", "bash",
                                          {"command":
                                           "find tree -name 'f*.dat' | xargs sed -i s/a/b/"})

            self.assertEqual(envelope.error_category, "outside_requested_scope")

    def test_the_bound_cuts_midway_through_one_huge_directory(self):
        """The scan is incremental: one directory of any size is cut
        mid-listing, not listed in full and then measured against the
        bound. An eager os.walk buffers the whole directory first, so the
        bound never stops it. An instrumented scandir counts the entries
        actually consumed: the scan must stop at the bound plus at most
        the one entry that trips it -- never the whole listing."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = root / "tree"
            tree.mkdir()

            for i in range(50):
                (tree / f"f{i:03d}.dat").write_text("x")

            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))

            # 5 < 50: an eager enumeration would list all 50 before the
            # bound is consulted; the incremental one stops at the 6th.
            # The result carries the cut marker plus the writes named
            # before it; what matters is that the marker is there and the
            # full listing is not.
            #
            # Each scandir opened on the tree gets its own counter: the
            # pipeline also globs the tree (a full 50-entry listing), so a
            # shared count would mix the two. The scan's listing is the
            # last one opened, and it is the one that must stop at the
            # bound plus at most one entry.
            opened = []
            real_scandir = os.scandir

            class CountingScan:
                """Wraps a real scandir and counts the entries the scan
                actually pulls out of it -- entries the iterator yields,
                not entries that merely exist."""

                def __init__(self, inner, counter):
                    self._inner = inner
                    self._counter = counter

                def __enter__(self):
                    return self

                def __iter__(self):
                    for entry in self._inner:
                        self._counter[0] += 1
                        yield entry

                def __exit__(self, *exc):
                    self._inner.close()

            def instrumented(path):
                if str(path) == str(tree):
                    counter = [0]
                    opened.append(counter)

                    return CountingScan(real_scandir(path), counter)

                return real_scandir(path)

            with mock.patch.object(request_scope, "_SCAN_MAX_ENTRIES", 5), \
                 mock.patch("os.scandir", instrumented):
                targets = request_scope.shell_write_targets(
                    "find tree -name 'f*.dat' | xargs sed -i s/a/b/", scope)

            self.assertIn(request_scope._scan_cut(os.path.join(str(root), "tree")),
                          targets)
            self.assertLess(len(targets), 50)
            # The scan's listing of the tree is the one counted here, and
            # the 6th entry is the one that trips the bound of 5 -- the 7th
            # is never pulled: the scan stops at the bound plus at most one
            # entry, not at the 50 the directory holds.
            self.assertLessEqual(opened[-1][0], 6)
            self.assertNotEqual(opened[-1][0], 50)

    def test_an_enumeration_error_cuts_rather_than_shortens(self):
        """A directory that cannot be listed leaves the writes under it
        unnamed: the scan comes back cut, never an incomplete list."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = self._big_tree(root, 8)
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))
            cmd = "find tree -name 'f*.dat' | xargs sed -i s/a/b/"
            real_scandir = os.scandir

            def failing(path):
                if str(path) == str(tree):
                    raise PermissionError(13, "Permission denied", str(path))

                return real_scandir(path)

            with mock.patch("os.scandir", failing):
                targets = request_scope.shell_write_targets(cmd, scope)
                refusal = request_scope.shell_write_refusal(cmd, scope)

            self.assertIn(request_scope._scan_cut(str(tree)), targets)
            self.assertIn("could not be checked", refusal)

    def test_a_stat_error_on_the_starting_directory_cuts(self):
        """An unexpected error before the first entry -- permission, an
        I/O fault -- leaves the list under the directory unknown, and an
        unknown list is a cut, never an empty one that quietly passes.
        os.path.isdir hides such errors as False; the classification here
        is explicit."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = self._big_tree(root, 3)
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))
            cmd = "find tree -name 'f*.dat' | xargs sed -i s/a/b/"

            real_stat = os.stat

            def refusing_stat(path, **kwargs):
                # The scan's own classification of the start directory is
                # the stat intercepted here; a PermissionError on it must
                # reach the cut, not hide as an empty listing.
                if str(path) == str(tree):
                    raise PermissionError(13, "Permission denied",
                                          str(path))

                return real_stat(path, **kwargs)

            with mock.patch("os.stat", refusing_stat):
                targets = request_scope.shell_write_targets(cmd, scope)
                refusal = request_scope.shell_write_refusal(cmd, scope)

            self.assertIn(request_scope._scan_cut(str(tree)), targets)
            self.assertIn("could not be checked", refusal)

    def test_an_absent_or_non_directory_target_is_nothing_to_walk(self):
        """A genuinely absent path, or an ordinary non-directory where a
        walk was asked for, is an empty expansion as before -- the explicit
        classification separates these from the errors above."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._big_tree(root, 3)
            (root / "plain.txt").write_text("x")
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))

            self.assertEqual(
                request_scope._children_matching(
                    scope, "gone", ["f*.dat"]),
                [])
            self.assertEqual(
                request_scope._children_matching(
                    scope, "plain.txt", []),
                [])

    def test_a_broken_starting_link_cuts_rather_than_returns_empty(self):
        """os.stat also raises FileNotFoundError for a link whose target is
        absent, so the plain absent-path branch hid the broken link as an
        empty listing. A link is classified before it is followed: the
        genuinely absent path keeps the empty expansion, the link whose
        target cannot be known marks the scan cut."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = root / "board"
            tree.mkdir()
            (root / "board" / "broken").symlink_to(root / "nowhere")
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))

            # The plain absent path is still the empty expansion.
            self.assertEqual(
                request_scope._children_matching(scope, "gone", []),
                [])

            # The broken link is not: its target is unknown, so the scan
            # is cut, never a quiet empty list.
            cut = request_scope._children_matching(scope, "board/broken",
                                                    ["*.sh"])

            self.assertEqual(cut, [request_scope._scan_cut(
                os.path.join(str(root), "board", "broken"))])

    def test_a_starting_link_outside_the_roots_is_refused(self):
        """A start link is opened only where the scan is allowed to look:
        its canonical destination must sit in an authorised root. A link
        pointing outside marks the scan cut -- the write it feeds cannot be
        named, and a destination the roots do not hold is refused, never
        followed silently."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp) / "project"
            root.mkdir()
            outside = Path(tmp) / "elsewhere"
            outside.mkdir()
            (outside / "secret.sh").write_text("x")
            (root / "link").symlink_to(outside)
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))

            cut = request_scope._children_matching(scope, "link", ["*.sh"])

            self.assertEqual(cut, [request_scope._scan_cut(
                os.path.join(str(root), "link"))])
            # Nothing under the target is named: the cut is the whole
            # answer, not a partial list beside it.
            self.assertNotIn(os.path.join(str(outside), "secret.sh"),
                             cut)

    def test_a_starting_link_is_walked_through_to_its_target(self):
        """A start directory named through a symlink: os.walk opened its
        root through the link, so the entries under the target take part
        in the decision. Classifying the start with the link un-followed
        returned an empty list and let the target's files pass without
        ever being named."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = root / "board" / "alpha"
            tree.mkdir(parents=True)
            (tree / "post_image.sh").write_text("x")
            (tree / "image.bin").write_text("x")
            (root / "board" / "link").symlink_to(tree)
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))

            # The target's entries reach the decision through the link:
            # the walk names them, so the writer fed by the walk is judged
            # on them instead of passing over an empty listing.
            found = {os.path.basename(path)
                     for path in request_scope._children_matching(
                         scope, "board/link", ["post_image.sh", "image.bin"])}

            self.assertEqual(found, {"post_image.sh", "image.bin"})

            # Same through the pipeline: the scanned list carries the
            # target's files under the link's own name.
            targets = request_scope.shell_write_targets(
                "find board/link -name '*.sh' | xargs sed -i s/a/b/", scope)

            self.assertIn(os.path.join(str(root), "board", "link",
                                       "post_image.sh"),
                          targets)

    def test_an_ordinary_file_under_the_root_is_still_not_a_directory(self):
        """The link rule holds for directories the root names. A symlink
        to an ordinary file is still an empty expansion, and a link met
        under the start root is not followed recursively: the scan stops
        where os.walk's own rule stops."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            tree = root / "board"
            tree.mkdir()
            (tree / "one.sh").write_text("x")
            (tree / "two.sh").write_text("x")
            (root / "plain.txt").write_text("x")
            (root / "file_link").symlink_to(root / "plain.txt")
            (tree / "dir_link").symlink_to(tree)
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))

            # A start link to an ordinary file: nothing to walk, as before.
            self.assertEqual(
                request_scope._children_matching(scope, "file_link", []),
                [])

            # A directory link met under the start is listed as a name,
            # never entered: following it would loop the walk -- the
            # target's entries appear once, from the real directory, and
            # no path is repeated. The old os.walk pruned such links
            # without descending, and the bounded scan stops where it
            # stopped.
            found = [path for path in request_scope._children_matching(
                scope, "board", ["*"])]
            names = [os.path.basename(path) for path in found]

            self.assertIn("one.sh", names)
            self.assertIn("two.sh", names)
            self.assertIn("dir_link", names)
            self.assertEqual(len(names), len(set(found)),
                             f"entries repeated by a followed link: {found}")

    def test_a_cut_scan_is_refused_even_when_the_scope_is_wide(self):
        """A broadened or anchorless scope skips the sibling judgement,
        never the scan: an unfinished scan leaves the writes unnamed, and
        unnamed writes cannot be allowed for anyone."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            self._big_tree(root, 8)
            command = "find tree -name 'f*.dat' | xargs sed -i s/a/b/"

            for text in ("apply it to all platforms", "hmm"):
                with self.subTest(text=text):
                    scope = request_scope.RequestScope.of(text, root=str(root))

                    with mock.patch.object(request_scope,
                                           "_SCAN_MAX_ENTRIES", 5):
                        refusal = request_scope.shell_write_refusal(command,
                                                                    scope)

                    self.assertIn("could not be checked", refusal)

    def test_a_read_only_search_of_the_real_filesystem_is_quick(self):
        with tempfile.TemporaryDirectory() as tmp:
            scope = request_scope.RequestScope.of(
                "please check it", root=tmp)

            # No writer stage, so no walk: the gate must come back on the
            # order of milliseconds, never the minutes the unbounded scan
            # once took.
            start = time.monotonic()
            request_scope.shell_write_refusal(
                "find / -name zz_never -type d | head", scope)
            elapsed = time.monotonic() - start

            self.assertLess(elapsed, 2.0)

    def test_the_gate_shapes_of_the_observed_run_finish_in_time(self):
        """The four command shapes the run that motivated the scan used,
        measured through the policy functions themselves -- never by
        running them. Each policy call must come back in under a second:
        the read-only shapes make no scan at all, and the compound one
        scans only the project it is given."""
        with tempfile.TemporaryDirectory() as tmp:
            root = Path(tmp)
            family(root)
            scope = request_scope.RequestScope.of("please check it",
                                                  root=str(root))
            shapes = (
                "find / -name httpx -maxdepth 6 -type d 2>/dev/null | head",
                "ls /",
                "grep -r x /usr",
                'python3 -c "import httpx"; pip list | grep httpx; '
                "find / -name httpx -maxdepth 6 -type d 2>/dev/null | head",
            )

            for command in shapes:
                for policy in (request_scope.shell_write_targets,
                               request_scope.shell_write_refusal):
                    with self.subTest(command=command, policy=policy.__name__):
                        start = time.monotonic()
                        result = policy(command, scope)
                        elapsed = time.monotonic() - start

                        self.assertLess(elapsed, 1.0)

                        if policy is request_scope.shell_write_targets:
                            # A read-only shape names no scan: the cut is
                            # what a finished-or-refused scan leaves behind,
                            # and none of these may carry one.
                            self.assertFalse(
                                any(request_scope.scan_cut(item) is not None
                                    for item in result))


class ADesignatedPathOutranksTheInference(unittest.TestCase):
    """A file the operator wrote out and asked to change is the target, even
    when an incidental word of the request is the distinguishing part of a
    neighbour's name: "task" made test_advisory_scope.py the analogue of
    test_task_scope.py, "events" made bridge_subscriptions.py the analogue of
    bridge_events.py. The path authorises itself, never its family."""

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)

        for name in ("events", "stats", "subscriptions", "webhooks"):
            (self.root / "client" / "cli").mkdir(parents=True, exist_ok=True)
            (self.root / "client" / "cli" / f"bridge_{name}.py").write_text("x")

        for name in ("advisory", "answer", "rule", "standard", "task"):
            (self.root / "client" / "tests").mkdir(parents=True, exist_ok=True)
            (self.root / "client" / "tests" / f"test_{name}_scope.py").write_text("x")

    def tearDown(self):
        self.tmp.cleanup()

    def scope(self, text, previous=""):
        return request_scope.RequestScope.of(text, previous=previous,
                                             root=str(self.root))

    def refusal(self, text, target):
        return request_scope.sibling_write_refusal(self.scope(text), target)

    def test_the_observed_false_positives_pass(self):
        cases = (
            ("Fix client/tests/test_advisory_scope.py: the test of the task "
             "follow-up fails since the rebase.",
             "client/tests/test_advisory_scope.py"),
            ("Modify client/bridge/bridge_subscriptions.py so that events of an "
             "unknown type are dropped.",
             "client/bridge/bridge_subscriptions.py"),
            ("In `client/bridge/bridge_subscriptions.py`, add a filter: only the "
             "events the subscriber asked for are delivered.",
             "client/bridge/bridge_subscriptions.py"),
        )

        for text, target in cases:
            with self.subTest(text=text):
                self.assertEqual(self.refusal(text, target), "")

    def test_without_a_path_the_incidental_word_still_refuses(self):
        """The inference is unchanged where the operator named no path."""
        self.assertIn("events", self.refusal(
            "Filter the events by type.", "client/bridge/bridge_stats.py"))

    def test_relative_absolute_and_dotted_spellings_meet(self):
        target = "client/bridge/bridge_subscriptions.py"

        for spelling in (target, f"./{target}", f"{self.root}/{target}",
                         f"client/tests/../bridge/bridge_subscriptions.py"):
            with self.subTest(spelling=spelling):
                text = f"Update {spelling} so that events are filtered."

                self.assertEqual(self.refusal(text, target), "")
                self.assertEqual(self.refusal(text, str(self.root / target)), "")

    def test_several_designated_files_pass_and_their_family_does_not(self):
        text = ("Fix client/bridge/bridge_subscriptions.py and "
                "client/bridge/bridge_stats.py so that events are counted once.")

        self.assertEqual(self.refusal(text, "client/bridge/bridge_subscriptions.py"), "")
        self.assertEqual(self.refusal(text, "client/bridge/bridge_stats.py"), "")

        for sibling in ("client/bridge/bridge_events.py", "client/bridge/bridge_webhooks.py"):
            with self.subTest(sibling=sibling):
                self.assertTrue(self.refusal(text, sibling))

    def test_two_family_words_no_longer_span_a_designated_request(self):
        """Without a path, "stats" and "events" name two members and open the
        family; once the operator wrote out the file, they narrow nothing."""
        loose = "Fix the stats so that events are counted once."
        narrow = "Fix client/bridge/bridge_stats.py so that events are counted once."

        self.assertEqual(self.refusal(loose, "client/bridge/bridge_webhooks.py"), "")
        self.assertTrue(self.refusal(narrow, "client/bridge/bridge_webhooks.py"))
        self.assertTrue(self.refusal(narrow, "client/bridge/bridge_events.py"))

    def test_a_designated_file_does_not_close_its_directory(self):
        (self.root / "src").mkdir()

        for name in ("main.c", "parser.c", "lexer.c"):
            (self.root / "src" / name).write_text("x")

        self.assertEqual(self.refusal("Fix src/main.c so it parses events.",
                                      "src/parser.c"), "")

    def test_a_designated_target_directory_keeps_its_siblings_closed(self):
        for name in ("alpha", "beta", "gamma"):
            (self.root / "board" / name).mkdir(parents=True)
            (self.root / "board" / name / "post.sh").write_text("x")
            (self.root / "board" / name / "genimage.cfg").write_text("x")

        text = "Fix board/alpha/post.sh so the image is copied."

        self.assertEqual(self.refusal(text, "board/alpha/post.sh"), "")
        self.assertEqual(self.refusal(text, "board/alpha/genimage.cfg"), "")
        self.assertIn("'alpha'", self.refusal(text, "board/beta/post.sh"))

    def test_a_reference_only_mention_authorises_nothing(self):
        for text in (
                "Fix client/bridge/bridge_subscriptions.py; see "
                "client/bridge/bridge_events.py for how events are parsed.",
                "Update client/bridge/bridge_subscriptions.py like "
                "client/bridge/bridge_events.py does for events.",
                "Read client/bridge/bridge_events.py, then fix "
                "client/bridge/bridge_subscriptions.py so events are filtered.",
                "Compare client/bridge/bridge_events.py with the events spec."):
            with self.subTest(text=text):
                scope = self.scope(text)

                self.assertFalse(any(key.endswith("bridge_events.py")
                                     for key in scope.designated))

                if scope.designated:
                    self.assertTrue(request_scope.sibling_write_refusal(
                        scope, "client/bridge/bridge_events.py"))

    def test_an_explicit_exclusion_is_refused_whatever_the_wording(self):
        cases = (
            "Fix client/bridge/bridge_subscriptions.py but do not touch "
            "client/bridge/bridge_events.py.",
            "Fix client/bridge/bridge_subscriptions.py, not client/bridge/bridge_events.py.",
            "Fix client/bridge/bridge_subscriptions.py and leave "
            "client/bridge/bridge_events.py unchanged.",
            "Modify client/bridge/bridge_events.py. Actually, don't modify "
            "client/bridge/bridge_events.py at all.",
            "Corrige client/bridge/bridge_subscriptions.py, mais ne touche pas à "
            "client/bridge/bridge_events.py.",
            "Update all files except client/bridge/bridge_events.py.",
        )

        for text in cases:
            with self.subTest(text=text):
                scope = self.scope(text)

                self.assertTrue(request_scope.prohibited_write_refusal(
                    scope, "client/bridge/bridge_events.py"))
                self.assertTrue(request_scope.shell_write_refusal(
                    "sed -i s/a/b/ client/bridge/bridge_events.py", scope))
                self.assertEqual(request_scope.prohibited_write_refusal(
                    scope, "client/bridge/bridge_subscriptions.py"), "")

    def test_an_exclusion_holds_through_a_link(self):
        link = self.root / "client" / "cli" / "events_link.py"
        link.symlink_to(self.root / "client" / "cli" / "bridge_events.py")
        scope = self.scope("Fix client/bridge/bridge_subscriptions.py; do not "
                           "change client/bridge/bridge_events.py.")

        self.assertTrue(request_scope.prohibited_write_refusal(
            scope, "client/cli/events_link.py"))

    def test_a_link_designates_nothing(self):
        link = self.root / "client" / "cli" / "bridge_alias.py"
        link.symlink_to(self.root / "client" / "cli" / "bridge_events.py")
        scope = self.scope("Fix client/cli/bridge_alias.py so stats are kept.")

        self.assertEqual(scope.designated, frozenset())

    def test_negated_phrasings_that_are_not_prohibitions(self):
        for text in ("Do not hesitate to fix client/bridge/bridge_stats.py.",
                     "No, fix client/bridge/bridge_stats.py instead.",
                     "Fix client/bridge/bridge_stats.py so it does not crash when "
                     "events arrive late."):
            with self.subTest(text=text):
                scope = self.scope(text)

                self.assertEqual(scope.prohibited, frozenset())
                self.assertEqual(request_scope.sibling_write_refusal(
                    scope, "client/bridge/bridge_stats.py"), "")

    def test_a_path_ahead_of_its_verb_is_designated(self):
        self.assertEqual(self.refusal(
            "client/bridge/bridge_stats.py needs fixing: events are counted twice.",
            "client/bridge/bridge_stats.py"), "")

    def test_paths_outside_the_project_or_in_shell_syntax_designate_nothing(self):
        for text in ("Fix /etc/bridge/events.conf and the stats.",
                     "Fix ../outside/bridge_stats.py and the events.",
                     "Fix client/cli/bridge_*.py so that events are kept.",
                     "Fix $ROOT/client/bridge/bridge_events.py for the stats.",
                     "Fix ~/client/bridge/bridge_events.py for the stats."):
            with self.subTest(text=text):
                self.assertEqual(self.scope(text).designated, frozenset())

    def test_a_bare_file_name_designates_nothing(self):
        """bridge_events.py could be any member's file of that name; only a
        path with its directory is exact."""
        self.assertEqual(
            self.scope("Fix bridge_events.py for the stats.").designated,
            frozenset())

    def test_a_path_in_tool_output_is_not_an_authorisation(self):
        text = ("Fix the stats so they are correct.\n"
                "[Tools executed during this turn]\n"
                "edit client/bridge/bridge_events.py: modify client/bridge/bridge_events.py")

        self.assertEqual(self.scope(text).designated, frozenset())
        self.assertTrue(self.refusal(text, "client/bridge/bridge_events.py"))

    def test_a_bare_acceptance_carries_the_designation(self):
        scope = self.scope("yes, do it", previous=(
            "Could you fix client/bridge/bridge_subscriptions.py so that events "
            "are filtered?"))

        self.assertEqual(request_scope.sibling_write_refusal(
            scope, "client/bridge/bridge_subscriptions.py"), "")
        self.assertTrue(request_scope.sibling_write_refusal(
            scope, "client/bridge/bridge_events.py"))

    def test_shell_writes_obey_the_designation(self):
        scope = self.scope("Modify client/bridge/bridge_subscriptions.py so that "
                           "events of an unknown type are dropped.")

        for command in ("sed -i s/a/b/ client/bridge/bridge_subscriptions.py",
                        "echo x >> client/bridge/bridge_subscriptions.py",
                        f"sed -i s/a/b/ {self.root}/client/bridge/bridge_subscriptions.py"):
            with self.subTest(command=command):
                self.assertEqual(request_scope.shell_write_refusal(command, scope), "")

        for command in ("sed -i s/a/b/ client/bridge/bridge_events.py",
                        "cp client/bridge/bridge_subscriptions.py client/bridge/bridge_events.py",
                        "sed -i s/a/b/ client/cli/bridge_*.py"):
            with self.subTest(command=command):
                self.assertTrue(request_scope.shell_write_refusal(command, scope))

    def test_the_router_lets_the_designated_file_through(self):
        router = ToolRouter(registry())
        scope = self.scope("Modify client/bridge/bridge_subscriptions.py so that "
                           "events of an unknown type are dropped; do not "
                           "change client/bridge/bridge_stats.py.")

        def edit(path, **extra):
            context = ToolExecutionContext(task_id="t", trace=TraceEmitter(),
                                           cache={}, scope=scope)

            return router.execute(context, "id", "edit_file", {
                "path": path, "old_text": "x", "new_text": "y", **extra})

        self.assertNotEqual(edit("client/bridge/bridge_subscriptions.py").error_category,
                            "outside_requested_scope")
        self.assertEqual(edit("client/bridge/bridge_events.py").error_category,
                         "outside_requested_scope")

        # A stated reason opens a sibling, never a file the operator forbade.
        self.assertNotEqual(edit("client/bridge/bridge_events.py",
                                 scope_reason="shared parser").error_category,
                            "outside_requested_scope")
        self.assertEqual(edit("client/bridge/bridge_stats.py",
                              scope_reason="shared counter").error_category,
                         "outside_requested_scope")



# The operator's request of the SE-08C turn, as the bridge recorded it.
_SE08C = (
    "SE-08C — Trace et plafond effectif du coding core. Écris avec l’outil "
    "d’édition standard dans exactement client/state/session_replay.py, "
    "client/agent/integration/agent_core_turn.py et client/tests/test_session_replay.py. "
    "Si une nécessité CLI subsiste, identifie le chemin et le défaut concret "
    "pour la supervision. Les autres chemins sont en lecture seule.\n\n"
    "SE-08B est validé (31 tests replay, cœur gelé, diff --check). "
    "ReplayBackend fournit context_window, response_cap, thinking et "
    "thinking_label à partir de l’en-tête validé. Le point à corriger est "
    "connu : agent_core_turn.py utilise context.context_limit pour window et "
    "min(max_tokens, RESPONSE_MAX_TOKENS) à deux endroits dans model().")


class AnAuthorisationInAnyPhrasingDesignates(unittest.TestCase):
    """SE-08C named client/agent/integration/agent_core_turn.py among the files to
    write ("Écris ... dans exactement a, b et c"), yet every edit of it was
    refused as the analogue of agent_model_turn.py: "écris" was no write
    verb, so the list was not designated and "model" from model() ruled. A
    list of authorised paths -- in a sentence, after a heading, as items --
    designates each path it holds, and only those."""

    RUNTIME = ("agent_context", "agent_core_turn", "agent_finalization",
               "agent_model_turn", "agent_notes", "agent_recording",
               "agent_roles", "agent_runtime", "agent_verification",
               "session_replay", "session_store", "tracing")
    CORE = "client/agent/integration/agent_core_turn.py"
    MODEL = "client/agent/integration/agent_model_turn.py"
    REPLAY = "client/state/session_replay.py"

    def setUp(self):
        self.tmp = tempfile.TemporaryDirectory()
        self.root = Path(self.tmp.name)
        (self.root / "client" / "runtime").mkdir(parents=True)
        (self.root / "client" / "tests").mkdir(parents=True)

        for name in self.RUNTIME:
            (self.root / "client" / "runtime" / f"{name}.py").write_text("x")

        for name in ("session_replay", "turn_liveness", "spear_connect"):
            (self.root / "client" / "tests" / f"test_{name}.py").write_text("x")

    def tearDown(self):
        self.tmp.cleanup()

    def scope(self, text):
        return request_scope.RequestScope.of(text, root=str(self.root))

    def refusal(self, text, target):
        return request_scope.sibling_write_refusal(self.scope(text), target)

    def designated(self, text):
        return {os.path.relpath(key, os.path.realpath(self.root))
                for key in self.scope(text).designated}

    def test_the_se08c_target_is_writable(self):
        self.assertEqual(self.designated(_SE08C), {
            self.REPLAY, self.CORE, "client/tests/test_session_replay.py"})
        self.assertEqual(self.refusal(_SE08C, self.CORE), "")
        self.assertEqual(request_scope.shell_write_refusal(
            f"sed -i s/a/b/ {self.CORE}", self.scope(_SE08C)), "")

    def test_its_sibling_stays_refused(self):
        refusal = self.refusal(_SE08C, self.MODEL)

        self.assertIn("'agent_core_turn.py'", refusal)
        self.assertIn("another member of its family", refusal)

        # Without a designation, the incidental word still rules.
        self.assertIn("analogue", self.refusal(
            "Corrige le plafond dans model().", self.CORE))

    def test_the_sibling_passes_once_named_too(self):
        text = _SE08C.replace("et client/tests/test_session_replay.py",
                              f"{self.MODEL} et client/tests/test_session_replay.py")

        self.assertEqual(self.refusal(text, self.MODEL), "")

    def test_a_reading_mention_authorises_nothing(self):
        for text in (
                f"Lis {self.CORE}, puis corrige {self.REPLAY} pour model().",
                f"Integrate the existing {self.CORE} into {self.REPLAY} and "
                f"add the cap of model().",
                f"Inspect {self.CORE} and fix {self.REPLAY} for model().",
                f"Authorised files:\n- {self.REPLAY}\n- {self.CORE} (read-only)\n"
                f"Fix the cap in model().",
                f"## Files to inspect\n\n- {self.CORE}\n\n## Task\n\n"
                f"Fix {self.REPLAY} for model().",
                f"Fix {self.REPLAY} for model(). If the cap is computed in "
                f"{self.CORE} and a change there is needed, explain it before "
                f"touching that file.",
                f"Les chemins autorisés limitent ce lot à {self.REPLAY} : si "
                f"le plafond dépend de {self.CORE}, établis le point de "
                f"passage pour model().",
                f"Si le plafond est calculé dans {self.CORE} et qu'une "
                f"modification est indispensable, explique le besoin avant de "
                f"toucher ce fichier. Corrige {self.REPLAY} pour model()."):
            with self.subTest(text=text):
                self.assertNotIn(self.CORE, self.designated(text))
                self.assertIn(self.REPLAY, self.designated(text))
                self.assertTrue(self.refusal(text, self.CORE))

    def test_a_prohibition_outranks_the_authorisation(self):
        for text in (
                _SE08C + f" Ne modifie pas {self.CORE}.",
                f"Authorised files:\n- {self.REPLAY}\n- {self.CORE}\n\n"
                f"Forbidden:\n- {self.CORE}",
                f"Les chemins autorisés sont {self.REPLAY} et {self.CORE}, "
                f"mais {self.CORE} ne doit pas être modifié.",
                f"Modify {self.REPLAY}. {self.CORE} is not authorised.",
                f"{self.REPLAY} and {self.CORE} must not be modified."):
            with self.subTest(text=text):
                scope = self.scope(text)

                self.assertNotIn(self.CORE, self.designated(text))
                self.assertTrue(request_scope.prohibited_write_refusal(
                    scope, self.CORE))

    def test_several_authorised_paths_in_any_layout(self):
        paths = (self.REPLAY, self.CORE, "client/tests/test_session_replay.py")

        for text in (
                "Les seuls chemins autorisés pour SE-08 sont {}, {} et {}.",
                "{}, {} and {} are writable; everything else is read-only.",
                "Authorised files:\n- `{}`\n- `{}`\n- `{}`\n\nFix model().",
                "Fichiers à modifier :\n\n1. {}\n2. {}\n3. {}\n",
                "Je t'autorise à modifier {}, {} et {}."):
            text = text.format(*paths)

            with self.subTest(text=text):
                self.assertEqual(self.designated(text), set(paths))
                self.assertEqual(self.refusal(text + " model()", self.CORE), "")
                self.assertTrue(self.refusal(text + " model()", self.MODEL))

    def test_an_item_does_not_carry_the_cue_of_the_one_before(self):
        text = (f"Constraints:\n- Do not modify {self.MODEL}.\n"
                f"- {self.CORE} is the analogue to compare with.\n"
                f"Fix {self.REPLAY} for model().")

        self.assertEqual(self.designated(text), {self.REPLAY})
        self.assertTrue(request_scope.prohibited_write_refusal(
            self.scope(text), self.MODEL))
        self.assertEqual(request_scope.prohibited_write_refusal(
            self.scope(text), self.CORE), "")

    def test_the_router_lets_the_se08c_target_through(self):
        router = ToolRouter(registry())
        scope = self.scope(_SE08C)

        def edit(path):
            context = ToolExecutionContext(task_id="t", trace=TraceEmitter(),
                                           cache={}, scope=scope)

            return router.execute(context, "id", "edit_file", {
                "path": path, "old_text": "x", "new_text": "y"})

        self.assertNotEqual(edit(self.CORE).error_category,
                            "outside_requested_scope")
        self.assertEqual(edit(self.MODEL).error_category,
                         "outside_requested_scope")


if __name__ == "__main__":
    unittest.main()
