"""The machine's binding governs registered projects, not every tree.

The image carries the build host's binding (ARM-DDI0487 M.c + ARM-IHI0069
H.b), and every session inherited it: SPEAR working on its own Python harness
was checked against, and searched, the Arm architecture manual.
"""

from __future__ import annotations

import sys
import tempfile
import unittest
from pathlib import Path
from types import SimpleNamespace
from unittest.mock import patch

ROOT = Path(__file__).resolve().parent.parent
sys.path.insert(0, str(ROOT))

from cli import session_workspace, standard_session  # noqa: E402


class MachineStandard(unittest.TestCase):
    """The machine's binding governs registered projects, not every tree."""

    def setUp(self):
        saved = (session_workspace.PROJECT, session_workspace.PROJECT_SPEC,
                 standard_session.STANDARD_OPERATOR.selected_this_session)

        def restore():
            (session_workspace.PROJECT, session_workspace.PROJECT_SPEC,
             standard_session.STANDARD_OPERATOR.selected_this_session) = saved

        self.addCleanup(restore)
        standard_session.STANDARD_OPERATOR.selected_this_session = False
        self.arm = SimpleNamespace(standard_id="ARM-DDI0487", revision="M.c")

    def project(self, name, spec, registered):
        session_workspace.PROJECT = name
        session_workspace.PROJECT_SPEC = spec

        return patch("cli.corpus_registry.load_projects",
                     return_value={name: spec} if registered else {})

    def test_an_unregistered_tree_is_not_governed(self):
        with self.project("adhoc:spear", {}, registered=False):
            self.assertFalse(standard_session.machine_binding_applies())
            self.assertFalse(standard_session.governs_this_corpus(self.arm))
            self.assertIsNone(standard_session.standard_binding_for(
                "check ARM-DDI0487 for the exception level rules"))

    def test_a_registered_project_still_is(self):
        with self.project("so3", {"kind": "generic"}, registered=True):
            self.assertTrue(standard_session.machine_binding_applies())
            self.assertTrue(standard_session.governs_this_corpus(self.arm))

    def test_a_project_s_declared_standards_still_decide(self):
        with self.project("infrabase", {"standards": ["NIST-RS274NGC"]}, registered=True):
            self.assertFalse(standard_session.governs_this_corpus(self.arm))

    def test_an_operator_selection_binds_an_unregistered_tree(self):
        with self.project("adhoc:spear", {}, registered=False):
            standard_session.STANDARD_OPERATOR.selected_this_session = True

            self.assertTrue(standard_session.machine_binding_applies())
            self.assertTrue(standard_session.governs_this_corpus(self.arm))

    def test_use_and_add_mark_the_session_s_own_selection(self):
        from standard.standard_commands import StandardOperator

        binding = SimpleNamespace(standard_id="X", revision="1")
        store = SimpleNamespace(root=Path(tempfile.gettempdir()),
                                binding=lambda *args, **kwargs: binding)
        operator = StandardOperator(store)

        with patch.object(operator, "_write_active"), \
                patch.object(operator, "_register_profile"):
            self.assertFalse(operator.selected_this_session)
            operator.use("X", "1")

        self.assertTrue(operator.selected_this_session)

    def test_the_banner_does_not_verify_a_binding_that_does_not_apply(self):
        from cli import startup_banner

        operator = standard_session.STANDARD_OPERATOR

        with self.project("adhoc:spear", {}, registered=False), \
                patch.object(startup_banner.STANDARD_STORE, "list_standards",
                             return_value=[("ARM-DDI0487", "M.c")]), \
                patch.object(operator, "bound_names",
                             return_value=[("ARM-DDI0487", "M.c"), ("ARM-IHI0069", "H.b")]), \
                patch.object(operator, "active_binding") as verify:
            row = startup_banner.standard_row()

        verify.assert_not_called()
        self.assertIn("none here", row)
        self.assertIn("ARM-DDI0487 M.c + ARM-IHI0069 H.b", row)


if __name__ == "__main__":
    unittest.main()
