"""Cycle-level model of the FPGA overlay (fpga/rtl), executing a .sgo image.

This is the golden model for the RTL: same instruction semantics, same
timing (operands read in an instruction's first cycle, results written at the
end of its last cycle, network writes land one cycle after the SEND), same
tick phases (input generation, compute, output checksum).  It additionally
checks the compiler's static schedule: reading a slot that has not been
written in the current tick, or two network writes into one PE in one cycle,
is reported as a schedule error rather than silently producing garbage.
"""
from __future__ import annotations

from .overlay import Image, latency, occupancy
from .ref import M64, mix_output, splitmix64


class ScheduleError(Exception):
    pass


class OverlayFail(Exception):
    def __init__(self, name, tick, pe):
        super().__init__(f"{name} failed at tick {tick} (PE {pe})")
        self.name, self.tick, self.pe = name, tick, pe


def fdiv(a, b):
    return a // b


class OverlayModel:
    def __init__(self, img: Image, check_schedule=True):
        self.img = img
        self.W = img.cfg.width
        self.mask = (1 << self.W) - 1
        self.check = check_schedule
        n = 1 << img.cfg.aw
        self.rf = [[0] * n for _ in range(img.cfg.npe)]
        for pe, a, v in img.preload:
            self.rf[pe][a] = v
        self.static = [set() for _ in range(img.cfg.npe)]
        for pe, a, _ in img.preload:
            self.static[pe].add(a)
        for _, pe, a, _, _ in img.inputs:
            self.static[pe].add(a)
        self.banked = [set() for _ in range(img.cfg.npe)]
        for pe, a, _ in img.reginit:
            self.banked[pe].add(a)
        self.cycles = []

    def sx(self, v):
        v &= self.mask
        return v - (1 << self.W) if v >> (self.W - 1) else v

    def reset_state(self):
        for pe, a, v in self.img.reginit:
            self.rf[pe][a] = v
            self.rf[pe][a ^ 1] = 0

    def alu(self, ins, va, vb, vc, pe, tick):
        op = ins.op
        m = ins.imm
        if op == "MOV": return va
        if op == "ADD": return va + vb
        if op == "SUB": return va - vb
        if op == "MUL": return va * vb
        if op == "NEG": return -va
        if op == "ABS": return abs(va)
        if op == "MIN": return min(va, vb)
        if op == "MAX": return max(va, vb)
        if op == "EQ": return int(va == vb)
        if op == "NE": return int(va != vb)
        if op == "LT": return int(va < vb)
        if op == "LE": return int(va <= vb)
        if op == "AND": return va & vb
        if op == "OR": return va | vb
        if op == "XOR": return va ^ vb
        if op == "NOT": return va ^ 1
        if op == "MUX": return vb if va & 1 else vc
        if op == "MADD": s = va + vb; return s - m if s >= m else s
        if op == "MSUB": s = va - vb; return s + m if s < 0 else s
        if op == "MNEG": return m - va if va else 0
        if op == "ANDI": return va & m
        if op == "SRAI": return va >> m
        if op == "SAT": return vb if va < vb else m if va > m else va
        if op == "NARROW":
            if va < vc or va > m:
                if vb & 1:
                    raise OverlayFail(self.img.fails[ins.aux], tick, pe)
                return vc if va < vc else m
            return va
        if op in ("DIV", "MOD"):
            if abs(va) // abs(vb) >= (1 << ins.aux):
                raise ScheduleError(f"PE {pe}: divider sized for {ins.aux} quotient bits, "
                                    f"got {va}/{vb}")
            return va // vb if op == "DIV" else va % vb
        raise ScheduleError(f"no ALU semantics for {op}")

    USED = {"MOV": 1, "SEND": 1, "NEG": 1, "ABS": 1, "NOT": 1, "MNEG": 1, "ANDI": 1,
            "SRAI": 1, "ASSERT": 1, "SAT": 2, "MUX": 3, "NARROW": 3}

    def execute(self, ins, p, cyc, par, valid, tick, sched, nout):
        """Issue `ins` on PE p in slot cyc: sample operands, schedule writes."""
        img = self.img
        used = self.USED.get(ins.op, 2)
        vals = []
        for addr, f in ((ins.a, ins.af), (ins.b, ins.bf), (ins.c, ins.cf))[:used]:
            pa = addr ^ (f & par)
            if self.check and pa not in valid[p]:
                raise ScheduleError(f"tick {tick} slot {cyc}: PE {p} {ins.op} reads slot "
                                    f"{pa} before it is written")
            vals.append(self.sx(self.rf[p][pa]))
        vals += [0] * (3 - len(vals))
        va, vb, vc = vals

        def net(slot_out, slot_land, pe, addr, v):
            if self.check and slot_out in nout[p]:
                raise ScheduleError(f"slot {slot_out}: PE {p} sends twice")
            nout[p].add(slot_out)
            sched(slot_land, pe, addr, v)

        if ins.op == "SEND":
            net(cyc + 1, cyc + 2, ins.aux, ins.dst ^ (ins.dflag & (par ^ 1)), va)
            return
        if ins.op == "ASSERT":
            if va == 0:
                raise OverlayFail(img.fails[ins.aux], tick, p)
            return
        r = self.alu(ins, va, vb, vc, p, tick)
        lat = latency(ins.op, ins.aux)
        sched(cyc + lat, p, ins.dst ^ (ins.dflag & (par ^ 1)), r)
        if ins.ren:
            net(cyc + lat, cyc + lat + 1, ins.rpe, ins.raddr ^ (ins.rdf & (par ^ 1)), r)

    def run_tick(self, tick, seed, lane_inner_in):
        img = self.img
        par = tick & 1
        valid = [set(s) for s in self.static]
        for p in range(img.cfg.npe):
            valid[p] |= {a ^ par for a in self.banked[p]}
        # phase 1: inputs
        for e, (k, pe, a, lo, span) in enumerate(img.inputs):
            h = splitmix64((seed ^ splitmix64((tick ^ lane_inner_in[k]) & M64)) & M64)
            self.rf[pe][a] = lo + h % span
        # phase 2: compute, slot by slot (timing contract: see strachey/overlay.py)
        progs = img.programs
        npe = img.cfg.npe
        pc = [0] * npe
        step = [0] * npe
        running = [True] * npe
        pending = {}        # slot -> list of (pe, addr, value)
        nout = [set() for _ in range(npe)]
        cyc = 0

        def sched(slot, p, a, v):
            pending.setdefault(slot, []).append((p, a, v & self.mask))

        while any(running) or pending:
            writes = pending.pop(cyc, [])
            if self.check:
                tgt = [w[0] for w in writes]
                if len(set(tgt)) != len(tgt):
                    raise ScheduleError(f"slot {cyc}: two writes into one PE register file")
            for p, a, v in writes:
                self.rf[p][a] = v
                valid[p].add(a)
            for p in range(npe):
                if not running[p]:
                    continue
                ins = progs[p][pc[p]]
                if ins.op == "END":
                    running[p] = False
                    continue
                if step[p] == 0 and ins.op != "NOP":
                    self.execute(ins, p, cyc, par, valid, tick, sched, nout)
                if step[p] == occupancy(ins.op, ins.aux) - 1:
                    pc[p] += 1
                    step[p] = 0
                else:
                    step[p] += 1
            cyc += 1
        self.cycles.append(cyc)
        # phase 3: outputs
        outs = []
        for k, pe, a, f, name in img.outputs:
            outs.append(self.sx(self.rf[pe][a ^ (f & par)]))
        return outs

    def run(self, ticks, lanes=1, seed=1, trace=0, on_trace=None):
        csum = 0
        for lane in range(lanes):
            self.reset_state()
            inner = {k: splitmix64((k ^ splitmix64(lane)) & M64)
                     for k in {e[0] for e in self.img.inputs}}
            for t in range(ticks):
                outs = self.run_tick(t, seed, inner)
                for k, v in enumerate(outs):
                    csum = (csum + mix_output(t, k, lane, v)) & M64
                if lane == 0 and t < trace and on_trace:
                    on_trace(t, outs)
        return csum
