"""FPGA overlay tests: compiler + cycle model, the RTL (Verilator), and the
full UART path (host driver -> bridge -> overlay RTL over a pseudo-terminal).

RTL tests run when the simulators are built:  make -C fpga && make -C fpga uartsim
"""
import os
import re
import subprocess
import sys
import tempfile
import time
import unittest

ROOT = os.path.dirname(os.path.dirname(os.path.abspath(__file__)))
sys.path.insert(0, ROOT)

from strachey.elab import elaborate                                    # noqa: E402
from strachey.overlay import Config, compile_overlay, read_image       # noqa: E402
from strachey.overlay_sim import OverlayFail, OverlayModel             # noqa: E402
from strachey.ref import SystemSim                                     # noqa: E402

RTL_SIM = os.path.join(ROOT, "fpga", "build", "npe8_w64_aw10_iw10", "strachey_fpga")
UART_SIM = os.path.join(ROOT, "fpga", "build", "uartsim", "strachey_uart_sim")
EXAMPLES = ["counter", "traffic", "fir", "rns_mac"]
BAD = """proc p(x: Int[0..10]) -> (y: Int[0..5]) {
  reg r: Int[0..5] = 0
  reg n: Int[0..100] = 0
  next n = sat<Int[0..100]>(n + 1)
  next r = %s<Int[0..5]>(x)
  assert small: n < 50
  y = r
}"""


def example(name):
    with open(os.path.join(ROOT, "examples", name + ".strachey")) as f:
        return elaborate(f.read())


def ring(n, k):
    src = subprocess.run([sys.executable, os.path.join(ROOT, "examples", "gen_ring.py"),
                          str(n), str(k)], capture_output=True, text=True, check=True).stdout
    return elaborate(src)


class Model(unittest.TestCase):
    """Compiled schedules, executed by the cycle model, equal the reference.
    The model also rejects any schedule that reads a slot before it is
    written or double-books a write port or network register."""

    def test_examples_any_pe_count(self):
        for name in EXAMPLES:
            d = example(name)
            ref = SystemSim(d).run(80, 2, seed=11)
            for npe in (1, 2, 3, 8):
                with self.subTest(example=name, npe=npe):
                    img = read_image(compile_overlay(d, Config(npe=npe)).write())
                    self.assertEqual(ref, OverlayModel(img).run(80, 2, seed=11))

    def test_ring_scales(self):
        d = ring(8, 4)
        ref = SystemSim(d).run(20, 1, seed=2)
        lens = []
        for npe in (1, 2, 4, 8):
            img = compile_overlay(d, Config(npe=npe))
            self.assertEqual(ref, OverlayModel(img).run(20, 1, seed=2))
            lens.append(img.ticklen)
        self.assertTrue(all(a > b for a, b in zip(lens, lens[1:])), lens)
        self.assertLess(lens[-1] * 5, lens[0])

    def test_failures(self):
        for kind, expect in (("narrow", "narrow"), ("sat", "assert:u.small")):
            img = compile_overlay(elaborate(BAD % kind), Config(npe=2))
            with self.assertRaises(OverlayFail) as cm:
                OverlayModel(img).run(100)
            self.assertIn(expect, str(cm.exception))


@unittest.skipUnless(os.path.exists(RTL_SIM), "build the RTL simulator: make -C fpga")
class RTL(unittest.TestCase):
    def run_rtl(self, img, *args):
        with tempfile.NamedTemporaryFile("w", suffix=".sgo", delete=False) as f:
            f.write(img.write())
        try:
            return subprocess.run([RTL_SIM, f.name, *map(str, args)], capture_output=True,
                                  text=True, timeout=600)
        finally:
            os.unlink(f.name)

    def test_examples(self):
        for name in EXAMPLES:
            d = example(name)
            for npe in (1, 4, 8):
                with self.subTest(example=name, npe=npe):
                    img = compile_overlay(d, Config(npe=npe))
                    p = self.run_rtl(img, "--ticks", 120, "--lanes", 2, "--seed", 5)
                    m = re.search(r"checksum ([0-9a-f]{16})", p.stdout)
                    self.assertIsNotNone(m, p.stdout + p.stderr)
                    self.assertEqual(int(m.group(1), 16), SystemSim(d).run(120, 2, seed=5))
                    # the measured tick length is the compiler's plus fixed overhead
                    m2 = re.search(r"max (\d+), compiler (\d+)", p.stdout)
                    self.assertLessEqual(int(m2.group(1)) - int(m2.group(2)), 3)

    def test_ring(self):
        d = ring(8, 4)
        p = self.run_rtl(compile_overlay(d, Config(npe=8)), "--ticks", 50)
        self.assertIn(f"checksum {SystemSim(d).run(50):016x}", p.stdout)

    def test_failures(self):
        for kind, expect in (("narrow", "narrow"), ("sat", "assert:u.small failed at tick 50")):
            p = self.run_rtl(compile_overlay(elaborate(BAD % kind), Config(npe=2)), "--ticks", 100)
            self.assertEqual(p.returncode, 1)
            self.assertIn(expect, p.stdout)


@unittest.skipUnless(os.path.exists(UART_SIM), "build the UART simulator: make -C fpga uartsim")
class UartEndToEnd(unittest.TestCase):
    """The real host driver talks to the overlay + UART bridge RTL over a pty."""

    def test_driver(self):
        sim = subprocess.Popen([UART_SIM, "--max-seconds", "300"], stdout=subprocess.PIPE, text=True)
        try:
            pty = sim.stdout.readline().split()[1]
            time.sleep(0.2)
            from strachey.board import Overlay, UartBus
            ov = Overlay(UartBus(pty))
            for name, ticks in (("counter", 30), ("rns_mac", 20)):
                d = example(name)
                ov.load(compile_overlay(d, Config(ov.npe, ov.width, ov.aw, ov.iw)))
                r = ov.run(ticks, lanes=2, seed=3, trace=3)
                self.assertEqual(r["checksum"], SystemSim(d).run(ticks, 2, seed=3), name)
                self.assertEqual(len(r["trace"]), 3)
            ov.load(compile_overlay(elaborate(BAD % "narrow"), Config(ov.npe, ov.width, ov.aw, ov.iw)))
            self.assertIn("narrow", ov.run(10)["fail"])
        finally:
            sim.terminate()
            sim.wait()


if __name__ == "__main__":
    unittest.main()
