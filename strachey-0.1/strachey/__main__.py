"""strachey command line.

  python3 -m strachey compile  design.strachey [--top T] [-o out.sg]   elaborate to a graph
  python3 -m strachey sim      design.strachey|graph.sg [--ticks N] [--lanes L] [--seed S] [--trace K]
  python3 -m strachey check    design.strachey|graph.sg [--max-states N]  prove asserts/narrows
  python3 -m strachey stats    design.strachey|graph.sg [--pes P]     size, depth, FPGA cost estimate
  python3 -m strachey overlay  design.strachey|graph.sg [--npe N] -o out.sgo  compile for the FPGA overlay
  python3 -m strachey ovsim    image.sgo [--ticks N] [--lanes L] [--seed S] [--trace K]
                           cycle-level model of the overlay running an image
  python3 -m strachey fpga     image.sgo|design.strachey --port COM4 [--baud B] [--ticks N] ...
                           load and run on the FPGA board (AC701) over its USB-UART
"""
from __future__ import annotations

import argparse
import sys
import time

from .check import format_trace, model_check
from .elab import elaborate
from .graph import read_design, stats, write_design
from .ref import Failure, SystemSim
from .types import StracheyError, format_value


def load(path, top=None):
    src = open(path).read()
    if path.endswith(".sg"):
        return read_design(src)
    return elaborate(src, top)


def main(argv=None):
    ap = argparse.ArgumentParser(prog="strachey")
    sub = ap.add_subparsers(dest="cmd", required=True)
    for name in ("compile", "sim", "check", "stats", "overlay", "ovsim", "fpga"):
        p = sub.add_parser(name)
        p.add_argument("file")
        p.add_argument("--top")
        if name == "compile":
            p.add_argument("-o", "--output")
        if name == "overlay":
            p.add_argument("-o", "--output")
            p.add_argument("--npe", type=int, default=8)
            p.add_argument("--width", type=int, default=64)
            p.add_argument("--aw", type=int, default=10)
            p.add_argument("--iw", type=int, default=10)
        if name == "fpga":
            p.add_argument("--port", required=True, help="serial port, e.g. COM4 or /dev/ttyUSB0")
            p.add_argument("--baud", type=int, default=115200)
            p.add_argument("--fmhz", type=float, default=100.0, help="overlay clock (MHz)")
            p.add_argument("--check", action="store_true",
                           help="also run the reference interpreter and compare checksums")
        if name in ("sim", "ovsim", "fpga"):
            p.add_argument("--ticks", type=int, default=1000)
            p.add_argument("--lanes", type=int, default=1)
            p.add_argument("--seed", type=int, default=1)
            p.add_argument("--trace", type=int, default=0)
        if name == "check":
            p.add_argument("--max-states", type=int, default=1_000_000)
        if name == "stats":
            p.add_argument("--pes", type=int, default=16,
                           help="processing elements per process (FPGA cost model)")
            p.add_argument("--fpe", type=float, default=400.0, help="PE clock, MHz")
            p.add_argument("--hop", type=int, default=2,
                           help="extra PE cycles per dependent level (operand transport)")
    a = ap.parse_args(argv)
    try:
        if a.cmd == "ovsim":
            return ovsim(a)
        if a.cmd == "fpga":
            return fpga(a)
        d = load(a.file, a.top)
        if a.cmd == "compile":
            text = write_design(d)
            if a.output:
                open(a.output, "w").write(text)
                print(f"wrote {a.output}: {len(d.system.insts)} instance(s), "
                      f"{sum(len(p.nodes) for p in d.procs.values())} nodes")
            else:
                sys.stdout.write(text)
        elif a.cmd == "sim":
            sim = SystemSim(d)
            names = [n for n, _ in d.system.inputs]
            onames = [n for n, _, _ in d.system.outputs]
            otys = [d.out_type(k) for k in range(len(onames))]
            ityps = [t for _, t in d.system.inputs]

            def show(t, ins, outs):
                i = " ".join(f"{n}={format_value(ty, v)}" for n, ty, v in zip(names, ityps, ins))
                o = " ".join(f"{n}={format_value(ty, v)}" for n, ty, v in zip(onames, otys, outs))
                print(f"t={t:<5} {i:40s} | {o}")
            t0 = time.perf_counter()
            try:
                csum = sim.run(a.ticks, a.lanes, a.seed, a.trace, show)
            except Failure as f:
                print(f"FAIL: {f}")
                return 1
            dt = time.perf_counter() - t0
            print(f"checksum {csum:016x}  ticks={a.ticks} lanes={a.lanes} seed={a.seed}  "
                  f"[reference interpreter, {a.ticks * a.lanes / dt:,.0f} cycles/s]")
        elif a.cmd == "check":
            t0 = time.perf_counter()
            r = model_check(d, a.max_states)
            dt = time.perf_counter() - t0
            nprops = sum(len(p.asserts) for p in d.procs.values())
            nnarrow = sum(1 for p in d.procs.values() for n in p.nodes if n.op == "narrow")
            if r.proved:
                print(f"PROVED: {nprops} assert(s) and {nnarrow} narrow obligation(s) hold "
                      f"in all {r.states} reachable states ({r.transitions} transitions, "
                      f"{dt:.2f}s)")
            elif r.complete:
                print(f"COUNTEREXAMPLE: {r.reason}")
                print(format_trace(d, r))
                return 1
            else:
                print(f"INCONCLUSIVE: {r.reason}")
                return 2
        elif a.cmd == "overlay":
            from .overlay import Config, compile_overlay
            img = compile_overlay(d, Config(a.npe, a.width, a.aw, a.iw))
            text = img.write()
            out = a.output or (a.file.rsplit(".", 1)[0] + ".sgo")
            open(out, "w").write(text)
            st = img.stats
            print(f"wrote {out}: {a.npe} PEs, {img.ticklen} cycles/tick (compute), "
                  f"{st['micro_ops']} micro-ops, {st['sends']} sends + {st['piggyback']} piggybacked transfers, "
                  f"utilisation {st['utilisation']}, max {st['instrs_max']} instrs / "
                  f"{st['slots_max']} slots per PE")
        elif a.cmd == "stats":
            print(f"system {d.system.name}: {len(d.system.insts)} instance(s)")
            for iname, pname in d.system.insts:
                s = stats(d.procs[pname])
                # list-scheduled cycles per design tick on P PEs (spec 7.4)
                cyc = sum(-(-w // a.pes) for w in s["levels"].values()) + a.hop * s["depth"]
                print(f"  {iname:12s} {pname:14s} nodes={s['nodes']:<5} ops={s['ops']:<5} "
                      f"regs={s['regs']:<4} depth={s['depth']:<3} "
                      f"overlay: ~{cyc} PE cycles/tick -> ~{a.fpe / max(cyc, 1):.1f} MHz "
                      f"design clock @ {a.pes} PEs, {a.fpe:.0f} MHz")
    except StracheyError as e:
        print(f"error: {e}", file=sys.stderr)
        return 1
    return 0


def fpga(a):
    from .board import Overlay, UartBus
    from .overlay import Config, compile_overlay, read_image
    bus = UartBus(a.port, a.baud)
    ov = Overlay(bus)
    print(f"connected: Strachey overlay, {ov.describe()}")
    d = None
    if a.file.endswith(".sgo"):
        img = read_image(open(a.file).read())
    else:
        d = load(a.file, a.top)
        img = compile_overlay(d, Config(ov.npe, ov.width, ov.aw, ov.iw))
        print(f"compiled for the board: {img.ticklen} cycles/tick on {ov.npe} PEs")
    t0 = __import__("time").perf_counter()
    ov.load(img)
    print(f"loaded in {__import__('time').perf_counter() - t0:.2f}s")
    r = ov.run(a.ticks, a.lanes, a.seed, a.trace)
    if "fail" in r:
        print(f"FAIL: {r['fail']}")
        return 1
    names = [o[4] for o in img.outputs]
    for t, outs in enumerate(r["trace"]):
        print(f"t={t:<5} " + " ".join(f"{n}={v}" for n, v in zip(names, outs)))
    n = a.ticks * a.lanes
    print(f"checksum {r['checksum']:016x}  ticks={a.ticks} lanes={a.lanes} seed={a.seed}  "
          f"[FPGA, {ov.npe} PEs]")
    print(f"per tick: {r['cyc_compute'] / n:.1f} compute cycles, {r['cyc_total'] / n:.1f} with "
          f"on-chip I/O -> {a.fmhz / (r['cyc_compute'] / n):.2f} MHz design clock at "
          f"{a.fmhz:.0f} MHz ({r['wall']:.2f}s wall incl. UART)")
    if a.check:
        if d is None:
            print("--check needs the .strachey/.sg source, not an image")
            return 2
        ref = SystemSim(d).run(a.ticks, a.lanes, a.seed)
        ok = ref == r["checksum"]
        print(f"reference checksum {ref:016x}: {'MATCH' if ok else 'MISMATCH'}")
        return 0 if ok else 1
    bus.close()
    return 0


def ovsim(a):
    from .overlay import read_image
    from .overlay_sim import OverlayFail, OverlayModel, ScheduleError
    img = read_image(open(a.file).read())
    m = OverlayModel(img)
    names = [o[4] for o in img.outputs]

    def show(t, outs):
        print(f"t={t:<5} " + " ".join(f"{n}={v}" for n, v in zip(names, outs)))
    try:
        csum = m.run(a.ticks, a.lanes, a.seed, a.trace, show)
    except OverlayFail as f:
        print(f"FAIL: {f}")
        return 1
    except ScheduleError as e:
        print(f"SCHEDULE ERROR: {e}")
        return 3
    print(f"checksum {csum:016x}  ticks={a.ticks} lanes={a.lanes} seed={a.seed}  "
          f"[overlay model, {img.cfg.npe} PEs, {max(m.cycles)} compute cycles/tick]")
    return 0


if __name__ == "__main__":
    sys.exit(main())
