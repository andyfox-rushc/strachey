"""End-to-end tests: front end, reference semantics, model checker, C runtime.

Run from the project root:  make test   (or python3 -m unittest discover -s tests)
"""
import os
import re
import subprocess
import sys
import tempfile
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from strachey.check import model_check                     # noqa: E402
from strachey.elab import elaborate                        # noqa: E402
from strachey.graph import read_design, write_design       # noqa: E402
from strachey.ref import Failure, SystemSim                # noqa: E402
from strachey.types import StracheyError                       # noqa: E402

RUNTIME = os.path.join(ROOT, "runtime", "stracheyrun")
EXAMPLES = ["counter", "rns_mac", "traffic", "fir"]


def example(name):
    with open(os.path.join(ROOT, "examples", name + ".strachey")) as f:
        return f.read()


def run_c(design, *args):
    with tempfile.NamedTemporaryFile("w", suffix=".sg", delete=False) as f:
        f.write(design if isinstance(design, str) else write_design(design))
        path = f.name
    try:
        p = subprocess.run([RUNTIME, path, *map(str, args)], capture_output=True, text=True)
    finally:
        os.unlink(path)
    return p


def c_checksum(design, ticks, lanes, threads, seed=1):
    p = run_c(design, "--ticks", ticks, "--lanes", lanes, "-j", threads, "--seed", seed,
              "--check-types")
    m = re.search(r"checksum ([0-9a-f]{16})", p.stdout)
    if not m:
        raise AssertionError(f"runtime failed: {p.stdout}{p.stderr}")
    return int(m.group(1), 16)


@unittest.skipUnless(os.path.exists(RUNTIME), "build runtime/stracheyrun first (make)")
class CrossCheck(unittest.TestCase):
    """The C host runtime must agree bit for bit with the reference semantics,
    for every lane count and every thread count."""

    def test_examples(self):
        for name in EXAMPLES:
            d = elaborate(example(name))
            for lanes, threads in [(1, 1), (3, 1), (3, 4)]:
                with self.subTest(example=name, lanes=lanes, threads=threads):
                    ref = SystemSim(d).run(400, lanes, seed=7)
                    self.assertEqual(ref, c_checksum(d, 400, lanes, threads, seed=7))

    def test_ring_any_thread_count(self):
        src = subprocess.run([sys.executable, os.path.join(ROOT, "examples", "gen_ring.py"),
                              "12", "6"], capture_output=True, text=True, check=True).stdout
        d = elaborate(src)
        ref = SystemSim(d).run(60, 2, seed=3)
        for threads in (1, 2, 5, 12):
            self.assertEqual(ref, c_checksum(d, 60, 2, threads, seed=3))

    def test_narrow_failure_reported_by_both(self):
        d = elaborate("""
            proc p(x: Int[0..10]) -> (y: Int[0..5]) {
              reg r: Int[0..5] = 0
              next r = narrow<Int[0..5]>(x)
              y = r
            }""")
        with self.assertRaises(Failure):
            SystemSim(d).run(50)
        p = run_c(d, "--ticks", 50)
        self.assertEqual(p.returncode, 1)
        self.assertIn("narrow obligation", p.stdout)

    def test_loader_rejects_unsound_types(self):
        good = write_design(elaborate(example("fir")))
        # claim the 3*x product fits in a narrower range than it does
        bad = good.replace("%6 = mul int[-384,381]", "%6 = mul int[-100,100]")
        self.assertNotEqual(good, bad)
        p = run_c(bad, "--ticks", 1)
        self.assertEqual(p.returncode, 2)
        self.assertIn("narrower", p.stderr)

    def test_loader_rejects_forward_reference(self):
        bad = write_design(elaborate(example("fir"))).replace("%9 = add int[-1024,1016] %6 %8",
                                                             "%9 = add int[-1024,1016] %6 %11")
        p = run_c(bad, "--ticks", 1)
        self.assertEqual(p.returncode, 2)
        self.assertIn("earlier node", p.stderr)

    def test_loader_rejects_unregistered_link(self):
        txt = write_design(elaborate(example("counter")))
        txt = txt.replace("  out carry %2", "  out carry %5")   # %5 is combinational
        p = run_c(txt, "--ticks", 1)
        self.assertEqual(p.returncode, 2)
        self.assertIn("registers", p.stderr)


class Proofs(unittest.TestCase):
    def test_examples_proved(self):
        for name in ["counter", "rns_mac", "traffic"]:
            with self.subTest(example=name):
                r = model_check(elaborate(example(name)))
                self.assertTrue(r.proved, r.reason)

    def test_counterexample_found(self):
        # bug: east-west shows amber while north-south is also amber
        buggy = example("traffic").replace("else if p == Phase.EwSlow then Light.Amber",
                                           "else if p == Phase.EwSlow or p == Phase.NsSlow then Light.Amber")
        self.assertNotEqual(buggy, example("traffic"))
        r = model_check(elaborate(buggy))
        self.assertFalse(r.proved)
        self.assertTrue(r.complete)
        self.assertIn("one_side_red", r.reason)
        self.assertIsNotNone(r.trace)

    def test_unguarded_narrow_is_caught(self):
        # the narrow sits in a `let`, so it is evaluated (and obliged) every cycle
        src = example("counter").replace(
            "next d = if inc then (if d == 9 then 0 else narrow<Digit>(d + 1)) else d",
            "let up = narrow<Digit>(d + 1)\n  next d = if inc then (if d == 9 then 0 else up) else d")
        r = model_check(elaborate(src))
        self.assertFalse(r.proved)
        self.assertIn("narrow", r.reason)


class FrontEnd(unittest.TestCase):
    def assertRejects(self, src, fragment):
        with self.assertRaises(StracheyError) as cm:
            elaborate(src)
        self.assertIn(fragment, str(cm.exception))

    def test_round_trip(self):
        for name in EXAMPLES:
            text = write_design(elaborate(example(name)))
            self.assertEqual(text, write_design(read_design(text)))

    def test_equations_are_order_independent(self):
        a = elaborate("""proc p(x: Int[0..3]) -> (y: Int[0..12]) {
              let u = x + 1
              let v = u * 3
              y = v - 3 }""")
        b = elaborate("""proc p(x: Int[0..3]) -> (y: Int[0..12]) {
              y = v - 3
              let v = u * 3
              let u = x + 1 }""")
        self.assertEqual(write_design(a), write_design(b))

    def test_combinational_cycle(self):
        self.assertRejects("""proc p(x: Bool) -> (y: Bool) {
              let a = b or x
              let b = not a
              y = a }""", "combinational cycle")

    def test_cycle_through_register_is_fine(self):
        elaborate("""proc p(x: Bool) -> (y: Bool) {
              reg r: Bool = false
              next r = not r xor x
              y = r }""")

    def test_implicit_narrowing_rejected(self):
        self.assertRejects("""proc p(x: Int[0..9]) -> (y: Int[0..9]) {
              y = x + 1 }""", "does not fit")

    def test_division_by_maybe_zero(self):
        self.assertRejects("""proc p(x: Int[0..9], z: Int[0..3]) -> (y: Int[0..9]) {
              y = x / z }""", "may be 0")

    def test_mod_has_no_order(self):
        self.assertRejects("""proc p(x: Mod[7]) -> (y: Bool) {
              y = x < 3 }""", "no order")

    def test_wrap_needs_dividing_modulus(self):
        self.assertRejects("""proc p(x: Mod[10]) -> (y: Mod[4]) {
              y = wrap<Mod[4]>(x) }""", "dividing")
        elaborate("""proc p(x: Mod[12]) -> (y: Mod[4]) {
              y = wrap<Mod[4]>(x) }""")

    def test_system_needs_registered_links(self):
        self.assertRejects("""
            proc a(x: Bool) -> (y: Bool) { y = not x }
            proc b(x: Bool) -> (y: Bool) { reg r: Bool = false
                                           next r = x
                                           y = r }
            system s(i: Bool) -> (o: Bool) {
              inst u = a(i)
              inst v = b(u.y)
              o = v.y }""", "not a registered output")

    def test_range_inference(self):
        d = elaborate(example("fir"))
        pg = d.procs["fir4"]
        acc = [n for n in pg.nodes if n.op == "add"][-1]
        self.assertEqual((acc.ty.lo, acc.ty.hi), (-2048, 2032))


if __name__ == "__main__":
    unittest.main()
