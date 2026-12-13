"""A corpus may declare which standards govern it.

The active binding belongs to the state directory, so every corpus of an
image shares it. Infrabase, a build system, shared the Arm architecture
manual with SO3: a question about which files an attach records was bound to
the manual by the word "record", and the answers that followed were withheld
for naming BitBake.
"""

from __future__ import annotations

import unittest
from types import SimpleNamespace
from unittest.mock import patch

from cli import session_workspace, standard_session

ARM = SimpleNamespace(standard_id="ARM-DDI0487", revision="M.c",
                      to_dict=lambda: {"standard_id": "ARM-DDI0487"})
QUESTION = "Which fields does the register record?"


class ACorpusDeclaresItsStandards(unittest.TestCase):
    def setUp(self):
        self.saved = (session_workspace.PROJECT_SPEC, session_workspace.PROJECT,
                      standard_session.STANDARD_ENGAGED_BEFORE)
        standard_session.STANDARD_ENGAGED_BEFORE = False
        session_workspace.PROJECT = "so3"
        patches = (
            patch.object(standard_session.STANDARD_OPERATOR, "active_binding",
                         return_value=ARM),
            patch.object(standard_session.STANDARD_OPERATOR, "companion_bindings",
                         return_value=[]),
            patch.object(standard_session.STANDARD_OPERATOR, "selected_this_session",
                         False),
            # A registered project: an unregistered tree is governed by no
            # standard unless the operator binds one (test_machine_standard).
            patch("cli.corpus_registry.load_projects", return_value={"so3": {}}),
        )

        for item in patches:
            item.start()
            self.addCleanup(item.stop)

    def tearDown(self):
        (session_workspace.PROJECT_SPEC, session_workspace.PROJECT,
         standard_session.STANDARD_ENGAGED_BEFORE) = self.saved

    def bound(self, spec):
        session_workspace.PROJECT_SPEC = spec

        return standard_session.standard_binding_for(QUESTION) is not None

    def test_without_the_key_the_active_standard_governs(self):
        self.assertTrue(self.bound({"path": "."}))

    def test_an_empty_list_governs_nothing(self):
        self.assertFalse(self.bound({"path": ".", "standards": []}))
        self.assertFalse(standard_session.STANDARD_ENGAGED_BEFORE)

    def test_a_listed_standard_still_governs(self):
        self.assertTrue(self.bound({"standards": ["ARM-DDI0487"]}))


if __name__ == "__main__":
    unittest.main()
