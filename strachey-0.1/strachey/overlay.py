"""Overlay compiler: Strachey graph (.sg / Design) -> FPGA overlay image (.sgo).

The overlay (fpga/rtl) is an array of NPE sequential processing elements
(PEs).  Each PE has an instruction memory, a register file (RF) of W-bit
slots, a single-cycle ALU and an iterative divider.  PEs exchange values
through a crossbar with a fixed latency, and nothing is arbitrated at run
time: this compiler decides the exact cycle of every instruction and every
network transfer (a static schedule), so the hardware needs no hazard logic.

Pipeline
  1. flatten   system instances -> one global dataflow graph; links between
               instances become direct reads of the producer's register.
  2. lower     Strachey operators -> overlay micro-ops (spec section 7, table in
               docs/overlay.md); e.g. mmul -> MUL + MOD, wrap -> SUB/MOD/ADD,
               power-of-two division -> arithmetic shift.  Range types give
               each divide its exact iteration count.
  3. schedule  list scheduling by critical-path priority; each op goes to
               the PE where it finishes earliest, counting the transfers
               (SENDs) it needs; idle gaps are back-filled.
  4. commit    every Strachey register has a double-banked slot pair on each PE
               that reads it; next-state values are MOVed / SENT into the
               "next" half (bank = tick parity), exactly as in the host
               runtime, so no write-after-read ordering is needed.
  5. emit      per-PE programs (NOP-padded to the schedule), RF preload,
               I/O tables, failure-id table.

Timing contract (must match fpga/rtl/strachey_pe.v and strachey/overlay_sim.py).
Time is counted in "slots"; an instruction *issued* in slot s
  * occupies the issue stage for occ slots (1; NOP: aux; DIV/MOD: aux+2);
  * samples its operands as they stand at the end of slot s (all writes of
    slots <= s are visible);
  * writes its result in slot s+lat (1; MUL: 3, pipelined; DIV/MOD: aux+2),
    so a dependent instruction can issue in slot s+lat;
  * piggybacked transfer: the result is also written into the destination
    PE in slot s+lat+1;  SEND: written into the destination in slot s+2.
Each PE has ONE register-file write port (local results and incoming network
writes share it) and ONE network output register; the compiler guarantees at
most one write per PE per slot and one outgoing transfer per PE per slot, so
the hardware needs no arbitration.
"""
from __future__ import annotations

import bisect
from dataclasses import dataclass, field

from .graph import Design
from .types import TInt, TMod, TBool, TEnum, StracheyError

# opcodes: keep in sync with fpga/rtl/strachey_defs.vh and strachey/overlay_sim.py
OPS = ["NOP", "END", "MOV", "SEND", "ADD", "SUB", "MUL", "NEG", "ABS", "MIN",
       "MAX", "EQ", "NE", "LT", "LE", "AND", "OR", "XOR", "NOT", "MUX",
       "MADD", "MSUB", "MNEG", "ANDI", "SRAI", "SAT", "NARROW", "ASSERT",
       "DIV", "MOD"]
OPC = {n: i for i, n in enumerate(OPS)}
DIRECT = {"add": "ADD", "sub": "SUB", "mul": "MUL", "neg": "NEG", "abs": "ABS",
          "min": "MIN", "max": "MAX", "eq": "EQ", "ne": "NE", "lt": "LT",
          "le": "LE", "and": "AND", "or": "OR", "xor": "XOR", "not": "NOT",
          "mux": "MUX"}
MAX_NOP = 65535


MUL_LAT = 3


def occupancy(op, aux):
    """Issue slots an instruction blocks."""
    if op == "NOP":
        return aux
    if op in ("DIV", "MOD"):
        return aux + 2
    return 1


def latency(op, aux):
    """Slots from issue until the result is written (and readable)."""
    if op == "MUL":
        return MUL_LAT
    if op in ("DIV", "MOD"):
        return aux + 2
    return 1


@dataclass
class Config:
    npe: int = 8
    width: int = 64          # W: ALU / RF word width
    aw: int = 10             # RF address bits  (1024 slots per PE)
    iw: int = 10             # IMEM address bits (1024 instructions per PE)


@dataclass
class MicroOp:
    op: str
    srcs: list               # value ids (0..3)
    res: object = None       # value id or None (ASSERT)
    imm: int = 0
    aux: int = 0
    rng: tuple = (0, 0)      # result range (for width checks / divider sizing)
    inst: str = ""           # owning system instance (for PE-group partitioning)


@dataclass
class Instr:
    op: str
    dst: int = 0
    dflag: int = 0
    a: int = 0
    af: int = 0
    b: int = 0
    bf: int = 0
    c: int = 0
    cf: int = 0
    aux: int = 0
    imm: int = 0
    ren: int = 0       # also write the result to PE rpe, slot raddr (piggyback)
    rdf: int = 0       # ... into the 'next' bank of a register pair
    rpe: int = 0
    raddr: int = 0

    def fields(self):
        return [OPC[self.op], self.dst, self.dflag, self.a, self.af, self.b, self.bf,
                self.c, self.cf, self.aux, self.imm, self.ren, self.rdf, self.rpe, self.raddr]


@dataclass
class Image:
    cfg: Config
    ticklen: int = 0
    programs: list = field(default_factory=list)    # per PE: list[Instr]
    preload: list = field(default_factory=list)     # (pe, addr, value) constants
    reginit: list = field(default_factory=list)     # (pe, addr, value) reg bank 0
    inputs: list = field(default_factory=list)      # (k, pe, addr, lo, span)
    outputs: list = field(default_factory=list)     # (k, pe, addr, flag, name)
    fails: dict = field(default_factory=dict)       # id -> name
    stats: dict = field(default_factory=dict)

    def write(self) -> str:
        c = self.cfg
        out = ["strachey-overlay 1",
               f"config {c.npe} {c.width} {c.aw} {c.iw}",
               f"ticklen {self.ticklen}"]
        for k, v in sorted(self.stats.items()):
            out.append(f"stat {k} {v}")
        for i, n in sorted(self.fails.items()):
            out.append(f"fail {i} {n}")
        for k, pe, addr, lo, span in self.inputs:
            out.append(f"in {k} {pe} {addr} {lo} {span}")
        for k, pe, addr, flag, name in self.outputs:
            out.append(f"out {k} {pe} {addr} {flag} {name}")
        for pe, addr, v in self.preload:
            out.append(f"rf {pe} {addr} {v}")
        for pe, addr, v in self.reginit:
            out.append(f"reg {pe} {addr} {v}")
        for p, prog in enumerate(self.programs):
            out.append(f"pe {p} {len(prog)}")
            for ins in prog:
                out.append("i " + " ".join(str(x) for x in ins.fields()))
        return "\n".join(out) + "\n"


def pack_instr(ins: Instr, aw: int, width: int) -> int:
    """Instruction word as the RTL stores it (fpga/rtl/strachey_pe.v field layout)."""
    f = ins.fields()
    layout = [(0, 6), (6, aw), (6 + aw, 1), (7 + aw, aw), (7 + 2 * aw, 1),
              (8 + 2 * aw, aw), (8 + 3 * aw, 1), (9 + 3 * aw, aw), (9 + 4 * aw, 1),
              (10 + 4 * aw, 16), (26 + 4 * aw, width),
              (26 + 4 * aw + width, 1), (27 + 4 * aw + width, 1),
              (28 + 4 * aw + width, 8), (36 + 4 * aw + width, aw)]
    word = 0
    for v, (pos, w) in zip(f, layout):
        word |= (v & ((1 << w) - 1)) << pos
    return word


def read_image(text: str) -> Image:
    img = None
    cur = None
    for line in text.splitlines():
        t = line.split()
        if not t:
            continue
        k = t[0]
        if k == "strachey-overlay":
            continue
        if k == "config":
            img = Image(Config(*map(int, t[1:5])))
        elif k == "ticklen":
            img.ticklen = int(t[1])
        elif k == "stat":
            img.stats[t[1]] = t[2]
        elif k == "fail":
            img.fails[int(t[1])] = t[2]
        elif k == "in":
            img.inputs.append(tuple(map(int, t[1:6])))
        elif k == "out":
            img.outputs.append((*map(int, t[1:5]), t[5]))
        elif k == "rf":
            img.preload.append(tuple(map(int, t[1:4])))
        elif k == "reg":
            img.reginit.append(tuple(map(int, t[1:4])))
        elif k == "pe":
            cur = []
            img.programs.append(cur)
        elif k == "i":
            f = list(map(int, t[1:]))
            cur.append(Instr(OPS[f[0]], *f[1:]))
        else:
            raise StracheyError(f"bad overlay image line: {line}")
    return img


# --------------------------------------------------------------------------
# 1+2. flatten and lower
# --------------------------------------------------------------------------

class Lowering:
    """Builds the global micro-op DAG.

    Value ids:  ("c", v) constant v       ("in", k) system input k
                ("r", g) register g        ("t", n) result of micro-op n
    """

    def __init__(self, d: Design, cfg: Config):
        self.d, self.cfg = d, cfg
        self.ops: list[MicroOp] = []
        self.regs = {}          # g -> (init, next value id, type)
        self.fails = {}
        self.lim = 1 << (cfg.width - 1)
        self.vals = {}          # (inst, node) -> value id
        self.out_vals = []      # (k, value id, name)
        self.cur = ""

    def fits(self, lo, hi, what):
        if lo < -self.lim or hi >= self.lim:
            raise StracheyError(f"{what}: range [{lo}, {hi}] does not fit the overlay's "
                            f"{self.cfg.width}-bit word")

    def emit(self, op, srcs, rng, imm=0, aux=0, what=""):
        self.fits(*rng, what or op)
        self.ops.append(MicroOp(op, list(srcs), None, imm, aux, rng, self.cur))
        n = len(self.ops) - 1
        self.ops[n].res = ("t", n)
        return ("t", n)

    def const(self, v):
        self.fits(v, v, "constant")
        return ("c", v)

    @staticmethod
    def rng_of(ty):
        return (ty.lo, ty.hi)

    def mod_by(self, x, xr, m, what):
        """floor x mod m for a positive constant m (result in [0, m-1])."""
        if m & (m - 1) == 0:
            return self.emit("ANDI", [x], (0, m - 1), imm=m - 1, what=what)
        n = self.qbits(xr, (m, m))
        return self.emit("MOD", [x, self.const(m)], (0, m - 1), aux=n, what=what)

    @staticmethod
    def qbits(xr, dr):
        """Quotient bits needed: |x| // |d| < 2^n for all x in xr, d in dr."""
        maxx = max(abs(xr[0]), abs(xr[1]))
        mind = min(abs(dr[0]), abs(dr[1])) if dr[0] > 0 or dr[1] < 0 else 1
        return max(1, (maxx // mind).bit_length())

    def run(self):
        d = self.d
        insts = dict(d.system.insts)
        sys_in = {n: k for k, (n, _) in enumerate(d.system.inputs)}
        # registers first, so links can refer to them
        for iname, pname in d.system.insts:
            pg = d.procs[pname]
            for r in pg.regs:
                g = f"{iname}.{pg.nodes[r].name}"
                self.vals[(iname, r)] = ("r", g)
        for iname, pname in d.system.insts:
            pg = d.procs[pname]
            for port, nid in pg.inputs:
                src = d.system.binds[(iname, port)]
                if src[0] == "in":
                    self.vals[(iname, nid)] = ("in", sys_in[src[1]])
                else:
                    spg = d.procs[insts[src[1]]]
                    self.vals[(iname, nid)] = self.vals[(src[1], spg.output(src[2]))]
        for iname, pname in d.system.insts:
            pg = d.procs[pname]
            self.cur = iname
            for i, n in enumerate(pg.nodes):
                if n.op in ("input", "reg"):
                    continue
                self.vals[(iname, i)] = self.lower(iname, pg, i, n)
            for r in pg.regs:
                g = f"{iname}.{pg.nodes[r].name}"
                self.regs[g] = (pg.nodes[r].value, self.vals[(iname, pg.next_of(r))],
                                pg.nodes[r].ty)
                self.fits(pg.nodes[r].ty.lo, pg.nodes[r].ty.hi, g)
            for name, e in pg.asserts:
                fid = len(self.fails) + 1
                self.fails[fid] = f"assert:{iname}.{name}"
                self.ops.append(MicroOp("ASSERT", [self.vals[(iname, e)]], None, 0, fid,
                                        inst=iname))
        for k, (oname, si, sp) in enumerate(d.system.outputs):
            pg = d.procs[insts[si]]
            self.out_vals.append((k, self.vals[(si, pg.output(sp))], oname))
        return self

    def lower(self, iname, pg, i, n):
        ty = n.ty
        what = f"{iname} %{i} ({n.op})"
        if n.op == "const":
            return self.const(n.value)
        a = [self.vals[(iname, x)] for x in n.args]
        ar = [self.rng_of(pg.nodes[x].ty) for x in n.args]
        rng = self.rng_of(ty)
        op = n.op
        if op in DIRECT:
            return self.emit(DIRECT[op], a, rng, what=what)
        if op == "val":
            return a[0]
        if op in ("madd", "msub", "mneg"):
            m = ty.m
            self.fits(-m, 2 * m, what)
            return self.emit(op.upper(), a, rng, imm=m, what=what)
        if op == "mmul":
            m = ty.m
            p = self.emit("MUL", a, (0, (m - 1) ** 2), what=what + " product")
            return self.mod_by(p, (0, (m - 1) ** 2), m, what)
        if op in ("div", "mod"):
            dr = ar[1]
            if dr[0] == dr[1] and dr[0] > 0 and dr[0] & (dr[0] - 1) == 0:
                k = dr[0].bit_length() - 1
                if op == "div":    # arithmetic shift = floor division by 2^k
                    return self.emit("SRAI", [a[0]], rng, imm=k, what=what)
                return self.emit("ANDI", [a[0]], rng, imm=dr[0] - 1, what=what)
            return self.emit(op.upper(), a, rng, aux=self.qbits(ar[0], dr), what=what)
        if op == "wrap":
            if isinstance(ty, TMod):
                return self.mod_by(a[0], ar[0], ty.m, what)
            lo, span = ty.lo, ty.hi - ty.lo + 1
            x, xr = a[0], ar[0]
            if lo != 0:
                xr = (xr[0] - lo, xr[1] - lo)
                x = self.emit("SUB", [x, self.const(lo)], xr, what=what)
            r = self.mod_by(x, xr, span, what)
            if lo != 0:
                r = self.emit("ADD", [r, self.const(lo)], rng, what=what)
            return r
        if op == "sat":
            return self.emit("SAT", [a[0], self.const(ty.lo)], rng, imm=ty.hi, what=what)
        if op == "narrow":
            fid = len(self.fails) + 1
            self.fails[fid] = f"narrow:{iname}.%{i}"
            return self.emit("NARROW", [a[0], a[1], self.const(ty.lo)], rng, imm=ty.hi,
                             aux=fid, what=what)
        raise StracheyError(f"overlay: no lowering for {op}")


# --------------------------------------------------------------------------
# 3+4. schedule and commit
# --------------------------------------------------------------------------

class PE:
    def __init__(self, idx, slots):
        self.idx = idx
        self.wport = set()       # slots in which the RF write port is used
        self.nout = set()        # slots in which the network output register is used
        self.busy = []           # sorted (start, end) intervals, end exclusive
        self.instrs = []         # (start, Instr)
        self.next_slot = 0
        self.slots = slots
        self.work = 0

    def alloc(self, n=1, align=1):
        s = self.next_slot
        if s % align:
            s += align - s % align
        if s + n > self.slots:
            raise StracheyError(f"PE {self.idx}: register file full ({self.slots} slots); "
                            f"use more PEs or a larger --aw")
        self.next_slot = s + n
        return s

    def issue_slot(self, t, occ, write_after=None):
        """Earliest issue slot >= t with `occ` free issue slots and, if the
        instruction writes `write_after` slots after issue, a free write port."""
        while True:
            t = self.earliest(t, occ)
            if write_after is None or (t + write_after) not in self.wport:
                return t
            t += 1

    def earliest(self, t, length):
        """Earliest start >= t of an idle window of `length` cycles."""
        i = bisect.bisect_right(self.busy, (t, float("inf"))) - 1
        if i >= 0 and self.busy[i][1] > t:
            t = self.busy[i][1]
        i = max(i, 0)
        while i < len(self.busy):
            s, e = self.busy[i]
            if e <= t:
                i += 1
                continue
            if s >= t + length:
                return t
            t = max(t, e)
            i += 1
        return t

    def place(self, t, length, ins):
        bisect.insort(self.busy, (t, t + length))
        self.instrs.append((t, ins))
        self.work += length

    def end(self):
        return self.busy[-1][1] if self.busy else 0


class Scheduler:
    def __init__(self, low: Lowering, cfg: Config):
        self.low, self.cfg = low, cfg
        self.pes = [PE(p, 1 << cfg.aw) for p in range(cfg.npe)]
        self.loc = {}            # value id -> {pe: (addr, flag, ready)}
        self.home = {}           # computed value -> pe
        self.preload = []
        self.reginit = []
        self.inputs = []
        self.regcopies = {}      # reg g -> {pe: base addr}
        self.producer = {}       # computed value -> (Instr, finish cycle)
        self.group = {}          # instance -> list of PEs

    # ---- value placement ----
    def where(self, v):
        return self.loc.setdefault(v, {})

    def leaf_on(self, v, p):
        """Materialise a leaf value (const / input / reg) on PE p, at time 0."""
        L = self.where(v)
        if p in L:
            return L[p]
        pe = self.pes[p]
        kind = v[0]
        if kind == "c":
            a = pe.alloc()
            self.preload.append((p, a, v[1]))
            L[p] = (a, 0, 0)
        elif kind == "in":
            a = pe.alloc()
            ty = self.low.d.system.inputs[v[1]][1]
            self.inputs.append((v[1], p, a, ty.lo, ty.hi - ty.lo + 1))
            L[p] = (a, 0, 0)
        elif kind == "r":
            a = pe.alloc(2, align=2)
            self.reginit.append((p, a, self.low.regs[v[1]][0]))
            self.regcopies.setdefault(v[1], {})[p] = a
            L[p] = (a, 1, 0)
        else:
            raise AssertionError(v)
        return L[p]

    def is_leaf(self, v):
        return v[0] in ("c", "in", "r")

    def send_slot(self, h, p, ready):
        """Earliest slot >= ready at which PE h can SEND to PE p."""
        t = ready
        while True:
            t = self.pes[h].earliest(t, 1)
            if (t + 1) not in self.pes[h].nout and (t + 2) not in self.pes[p].wport:
                return t
            t += 1

    def piggyback(self, v, p):
        """Can the instruction producing v also write it to PE p?  Its result
        lands there one cycle after the local write (network register)."""
        ins, fin, h = self.producer.get(v, (None, 0, 0))
        if ins is not None and not ins.ren and fin not in self.pes[h].nout \
                and (fin + 1) not in self.pes[p].wport:
            return fin
        return None

    def transfer(self, v, p, dst, dflag):
        """Deliver computed value v into slot dst of PE p; returns ready cycle."""
        fin = self.piggyback(v, p)
        if fin is not None:
            ins, _, h = self.producer[v]
            ins.ren, ins.rdf, ins.rpe, ins.raddr = 1, dflag, p, dst
            self.pes[h].nout.add(fin)
            self.pes[p].wport.add(fin + 1)
            return fin + 1
        h = self.home[v]
        a_h, f_h, r_h = self.where(v)[h]
        t = self.send_slot(h, p, r_h)
        self.pes[h].place(t, 1, Instr("SEND", dst=dst, dflag=dflag, a=a_h, af=f_h, aux=p))
        self.pes[h].nout.add(t + 1)
        self.pes[p].wport.add(t + 2)
        return t + 2

    def operand_on(self, v, p, commit):
        """(addr, flag, ready) of value v on PE p; schedules a transfer if commit."""
        if self.is_leaf(v):
            if commit:
                return self.leaf_on(v, p)
            return (0, 0, 0)
        L = self.where(v)
        if p in L:
            return L[p]
        if not commit:
            fin = self.piggyback(v, p)
            if fin is not None:
                return (0, 0, fin + 1)
            return (0, 0, self.send_slot(self.home[v], p, L[self.home[v]][2]) + 2)
        dst = self.pes[p].alloc()
        L[p] = (dst, 0, self.transfer(v, p, dst, 0))
        return L[p]

    def make_groups(self, rank):
        """Give each system instance a group of PEs sized by its work.

        Instances interact only through registers (Theorem 4), so keeping an
        instance's operations inside its group keeps almost all transfers
        local; within a group the list scheduler spreads the work."""
        ops, npe = self.low.ops, self.cfg.npe
        work, cp = {}, {}
        for i, o in enumerate(ops):
            work[o.inst] = work.get(o.inst, 0) + occupancy(o.op, o.aux)
            cp[o.inst] = max(cp.get(o.inst, 0), rank[i])
        insts = sorted(work, key=lambda k: -work[k])
        if len(insts) >= npe:
            load = [0] * npe
            for k in insts:
                p = min(range(npe), key=lambda q: (load[q], q))
                self.group[k] = [p]
                load[p] += work[k]
            return
        size = {k: 1 for k in insts}
        useful = {k: max(1, -(-work[k] // max(cp[k], 1)) * 2) for k in insts}
        for _ in range(npe - len(insts)):
            cand = [k for k in insts if size[k] < useful[k]]
            if not cand:
                break
            k = max(cand, key=lambda k: work[k] / size[k])
            size[k] += 1
        p = 0
        for k in insts:
            self.group[k] = list(range(p, p + size[k]))
            p += size[k]

    def schedule(self):
        ops = self.low.ops
        # priority = longest latency path to any sink (critical path first)
        users = {i: [] for i in range(len(ops))}
        for i, o in enumerate(ops):
            for s in o.srcs:
                if s[0] == "t":
                    users[s[1]].append(i)
        rank = [0] * len(ops)
        for i in reversed(range(len(ops))):
            o = ops[i]
            rank[i] = latency(o.op, o.aux) + max((rank[u] for u in users[i]), default=0)
        self.make_groups(rank)
        indeg = [sum(1 for s in o.srcs if s[0] == "t") for o in ops]
        ready = [i for i in range(len(ops)) if indeg[i] == 0]
        import heapq
        heap = [(-rank[i], i) for i in ready]
        heapq.heapify(heap)
        while heap:
            _, i = heapq.heappop(heap)
            self.place_op(i, ops[i])
            for u in users[i]:
                indeg[u] -= 1
                if indeg[u] == 0:
                    heapq.heappush(heap, (-rank[u], u))
        self.commit()

    def place_op(self, i, o):
        lat = latency(o.op, o.aux)
        best = None
        occ = occupancy(o.op, o.aux)
        wa = lat if o.res is not None else None
        for p in self.group[o.inst]:
            r = max([self.operand_on(s, p, False)[2] for s in o.srcs], default=0)
            start = self.pes[p].issue_slot(r, occ, wa)
            nsend = sum(1 for s in o.srcs if not self.is_leaf(s) and p not in self.where(s))
            key = (start + lat, nsend, self.pes[p].work, p)
            if best is None or key < best[0]:
                best = (key, p)
        p = best[1]
        opnds = [self.operand_on(s, p, True) for s in o.srcs]
        r = max([x[2] for x in opnds], default=0)
        start = self.pes[p].issue_slot(r, occ, wa)
        ins = Instr(o.op, aux=o.aux, imm=o.imm)
        for (a, f, _), (fa, ff) in zip(opnds, [("a", "af"), ("b", "bf"), ("c", "cf")]):
            setattr(ins, fa, a)
            setattr(ins, ff, f)
        if o.res is not None:
            ins.dst = self.pes[p].alloc()
            self.where(o.res)[p] = (ins.dst, 0, start + lat)
            self.home[o.res] = p
            self.producer[o.res] = (ins, start + lat, p)
            self.pes[p].wport.add(start + lat)
        self.pes[p].place(start, occ, ins)

    def commit(self):
        """Deliver each register's next value into the 'next' bank of every copy."""
        low = self.low
        # registers read by nobody still need one copy (for outputs / state)
        for g in low.regs:
            if g not in self.regcopies:
                self.leaf_on(("r", g), 0)
        for k, v, _ in low.out_vals:
            if self.is_leaf(v):
                self.leaf_on(v, 0)
        done = set()
        while True:
            todo = [(g, p) for g, cp in self.regcopies.items() for p in cp if (g, p) not in done]
            if not todo:
                break
            for g, p in todo:
                done.add((g, p))
                base = self.regcopies[g][p]
                nv = low.regs[g][1]
                if self.is_leaf(nv) or p in self.where(nv):
                    a, f, r = self.operand_on(nv, p, True)
                    t = self.pes[p].issue_slot(r, 1, 1)
                    self.pes[p].place(t, 1, Instr("MOV", dst=base, dflag=1, a=a, af=f))
                    self.pes[p].wport.add(t + 1)
                else:
                    self.transfer(nv, p, base, 1)

    # ---- emit ----
    def image(self) -> Image:
        cfg = self.cfg
        img = Image(cfg)
        ticklen = 0
        for pe in self.pes:
            prog, t = [], 0
            for start, ins in sorted(pe.instrs, key=lambda x: x[0]):
                gap = start - t
                if gap < 0:
                    raise AssertionError("overlapping schedule")
                while gap > 0:
                    n = min(gap, MAX_NOP)
                    prog.append(Instr("NOP", aux=n))
                    gap -= n
                prog.append(ins)
                t = start + occupancy(ins.op, ins.aux)
            prog.append(Instr("END"))
            if len(prog) > (1 << cfg.iw):
                raise StracheyError(f"PE {pe.idx}: program has {len(prog)} instructions, "
                                f"IMEM holds {1 << cfg.iw}; use more PEs or a larger --iw")
            img.programs.append(prog)
            ticklen = max(ticklen, t, max(pe.wport, default=0) + 1)
        img.ticklen = ticklen
        img.preload = self.preload
        img.reginit = self.reginit
        img.inputs = self.inputs
        for k, v, name in self.low.out_vals:
            L = self.where(v)
            p = sorted(L)[0]
            a, f, _ = L[p]
            img.outputs.append((k, p, a, f, name))
        img.fails = self.low.fails
        nops = sum(1 for o in self.low.ops)
        sends = sum(1 for pe in self.pes for _, i in pe.instrs if i.op == "SEND")
        piggy = sum(1 for pe in self.pes for _, i in pe.instrs if i.ren)
        img.stats = {
            "micro_ops": nops, "sends": sends, "piggyback": piggy,
            "slots_max": max(pe.next_slot for pe in self.pes),
            "instrs_max": max(len(p) for p in img.programs),
            "utilisation": f"{sum(pe.work for pe in self.pes) / max(1, ticklen * cfg.npe):.2f}",
        }
        return img


def compile_overlay(d: Design, cfg: Config = Config()) -> Image:
    low = Lowering(d, cfg).run()
    s = Scheduler(low, cfg)
    s.schedule()
    return s.image()
