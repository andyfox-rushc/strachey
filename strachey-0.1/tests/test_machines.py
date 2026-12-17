"""M2 symbolic entry: `machine` (states and transitions, or a state table) and `case`.

Each form must mean exactly what the hand-written process means: same checksums under the
reference semantics, and the model checker proves the same asserts.
"""
import os
import sys
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from strachey.check import model_check                     # noqa: E402
from strachey.elab import elaborate                        # noqa: E402
from strachey.ref import SystemSim                         # noqa: E402
from strachey.types import StracheyError                   # noqa: E402

SYSTEM = """
system top(go: Bool, rst: Bool) -> (q: Int[0..2], busy: Bool) {
  inst u = m(go, rst)
  q = u.q
  busy = u.busy
}
"""

HAND = """
enum St { Idle, Run, Done }
proc m(go: Bool, rst: Bool) -> (q: Int[0..2], busy: Bool) {
  reg s: St = St.Idle
  next s = if rst then St.Idle
           else if s == St.Idle then (if go then St.Run else St.Idle)
           else if s == St.Run then (if go then St.Run else St.Done)
           else St.Done
  q = if s == St.Idle then 0 else if s == St.Run then 1 else 2
  busy = s == St.Run
}
""" + SYSTEM

TRANSITIONS = """
machine m(go: Bool, rst: Bool) -> (q: Int[0..2], busy: Bool) {
  state Idle, Run, Done
  _    -> Idle when rst
  Idle -> Run  when go
  Run  -> Done when not go
  q = case state of { Idle -> 0, Run -> 1, _ -> 2 }
  busy = state == Run
}
""" + SYSTEM

TABLE = """
machine m(go: Bool, rst: Bool) -> (q: Int[0..2], busy: Bool) {
  state Idle, Run, Done
  -- columns: (go, rst) = (f,f) (t,f) (f,t) (t,t), the first input fastest
  table (go, rst) {
    Idle: Idle, Run,  Idle, Idle
    Run:  Done, Run,  Idle, Idle
    Done: Done, Done, Idle, Idle
  }
  q = case state of { Idle -> 0, Run -> 1, Done -> 2 }
  busy = state == Run
}
""" + SYSTEM


def checksum(src, ticks=500, lanes=3, seed=5):
    return SystemSim(elaborate(src)).run(ticks, lanes, seed=seed)


class Machines(unittest.TestCase):
    def test_forms_mean_the_same(self):
        ref = checksum(HAND)
        self.assertEqual(checksum(TRANSITIONS), ref)
        self.assertEqual(checksum(TABLE), ref)

    def test_example_proved(self):
        with open(os.path.join(ROOT, "..", "examples", "machines.strachey")) as f:
            r = model_check(elaborate(f.read()))
        self.assertTrue(r.proved, r.reason)

    def test_assert_over_states(self):
        bad = TRANSITIONS.replace("busy = state == Run",
                                  "busy = state == Run\n  assert never_done: state != Done")
        r = model_check(elaborate(bad))
        self.assertFalse(r.proved)
        self.assertIn("never_done", r.reason)

    def test_state_is_a_name(self):
        # a register or variable called `state`, `table` or `case` elsewhere still works
        src = HAND.replace("reg s: St", "reg state: St").replace("s ==", "state ==") \
                  .replace("next s =", "next state =")
        self.assertEqual(checksum(src), checksum(HAND))

    def test_errors(self):
        cases = {
            "unknown state": TRANSITIONS.replace("Run  -> Done", "Run  -> Finished"),
            "row length": TABLE.replace("Idle: Idle, Run,  Idle, Idle", "Idle: Idle, Run"),
            "missing row": TABLE.replace("    Done: Done, Done, Idle, Idle\n", ""),
            "both forms": TABLE.replace("  busy = state == Run", "  Idle -> Run when go\n  busy = state == Run"),
            "no states": TRANSITIONS.replace("  state Idle, Run, Done\n", ""),
            "default not last": TRANSITIONS.replace("{ Idle -> 0, Run -> 1, _ -> 2 }", "{ _ -> 2, Idle -> 0 }"),
        }
        for what, src in cases.items():
            with self.subTest(what=what):
                with self.assertRaises(StracheyError):
                    elaborate(src)


if __name__ == "__main__":
    unittest.main()
