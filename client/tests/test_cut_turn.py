"""A turn that ends without its answer still leaves an exchange.

The stall detector stopped an Infrabase question after 152 tool calls with no
conclusion; nothing reached the history, and the operator's /fix was refused
for want of an exchange to correct.
"""

from __future__ import annotations

import unittest

from cli.cut_turn import cut_turn_reply


class ACutTurnLeavesAnExchange(unittest.TestCase):
    def test_the_partial_answer_is_kept(self):
        self.assertEqual(cut_turn_reply(" so far: X \n", ["read a"], "interrupted"),
                         "so far: X")

    def test_without_an_answer_the_last_work_is_named(self):
        reply = cut_turn_reply("", [f"call {i}" for i in range(152)], "interrupted")

        self.assertIn("interrupted after 152 tool calls", reply)
        self.assertIn("call 151", reply)
        self.assertNotIn("call 148", reply)

    def test_a_turn_that_did_nothing_leaves_nothing(self):
        self.assertIsNone(cut_turn_reply("", [], "interrupted"))


if __name__ == "__main__":
    unittest.main()
