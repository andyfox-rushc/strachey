"""Reference interpreter: the executable form of the semantics in spec section 5.

Deliberately simple and unoptimised.  It evaluates each process graph node by
node in id order (a topological order), with exact Python integers, and checks
at *every* node that the value lies in the node's type: a dynamic check of the
type-soundness theorem.  The fast runtimes (C host runtime, FPGA overlay) are
validated by comparing their output checksums against this interpreter.

Stimulus and checksums use the same splitmix64-based functions as
runtime/stracheyrun.c, so the two produce identical results.
"""
from __future__ import annotations

from . import prims
from .graph import Design, ProcGraph

M64 = (1 << 64) - 1


def splitmix64(x: int) -> int:
    x = (x + 0x9E3779B97F4A7C15) & M64
    z = x
    z = ((z ^ (z >> 30)) * 0xBF58476D1CE4E5B9) & M64
    z = ((z ^ (z >> 27)) * 0x94D049BB133111EB) & M64
    return z ^ (z >> 31)


def stim(seed: int, tick: int, idx: int, lane: int, ty) -> int:
    """Deterministic pseudo-random value of system input `idx` at `tick`."""
    h = splitmix64((seed ^ splitmix64((tick ^ splitmix64((idx ^ splitmix64(lane)) & M64)) & M64)) & M64)
    return ty.lo + h % ty.card()


def mix_output(tick: int, k: int, lane: int, v: int) -> int:
    return splitmix64(((v & M64) ^ splitmix64(tick ^ splitmix64(k ^ splitmix64(lane ^ 0x5157)))) & M64)


class Failure(Exception):
    def __init__(self, kind, where, tick, lane, detail=""):
        super().__init__(f"{kind} {where} failed at tick {tick}, lane {lane} {detail}".strip())
        self.kind, self.where, self.tick, self.lane = kind, where, tick, lane


class InternalTypeError(Exception):
    """A node produced a value outside its type: a type-system bug."""


def step(pg: ProcGraph, state: list, inputs: list, check_types=True, narrow_log=None):
    """One synchronous cycle of one process: (state, inputs) -> values.

    `state` lists register values in pg.regs order and `inputs` lists input
    values in pg.inputs order.  The return value lists every node's value; the
    next state is [vals[pg.next_of(r)] for r in pg.regs].
    Raises prims.NarrowViolation if a narrow<> obligation fails, unless
    `narrow_log` is a list: then the failure is appended to it and evaluation
    continues with the unchecked value (used by the model checker so that
    assumptions can still be evaluated).
    """
    vals = [0] * len(pg.nodes)
    ii = ri = 0
    for i, n in enumerate(pg.nodes):
        if n.op == "input":
            v = inputs[ii]; ii += 1
        elif n.op == "reg":
            v = state[ri]; ri += 1
        elif n.op == "const":
            v = n.value
        else:
            try:
                v = prims.evaluate(n.op, n.ty, [vals[a] for a in n.args])
            except prims.NarrowViolation as e:
                if narrow_log is None:
                    raise
                narrow_log.append(f"{pg.name} %{i}: {e}")
                v = e.value
        if check_types and not narrow_log and not n.ty.contains(v):
            raise InternalTypeError(f"{pg.name} %{i} ({n.op}) = {v} not in {n.ty.pretty()}")
        vals[i] = v
    return vals


def next_state(pg: ProcGraph, vals: list) -> list:
    return [vals[pg.next_of(r)] for r in pg.regs]


def initial_state(pg: ProcGraph) -> list:
    return [pg.nodes[r].value for r in pg.regs]


class SystemSim:
    """Lock-step execution of a system: all instances advance one cycle per tick.

    Because instances read each other only through registers (bound to the
    *current* state), the order in which instances are stepped within a tick
    does not matter: this is the parallel-equals-sequential theorem (spec 5.6).
    """

    def __init__(self, d: Design):
        self.d = d
        self.insts = [(n, d.procs[p]) for n, p in d.system.insts]
        self.sys_in = {name: (k, ty) for k, (name, ty) in enumerate(d.system.inputs)}
        # resolve bindings once
        self.plan = []
        idx = {n: k for k, (n, _) in enumerate(self.insts)}
        for n, pg in self.insts:
            srcs = []
            for port, _ in pg.inputs:
                src = d.system.binds[(n, port)]
                if src[0] == "in":
                    srcs.append(("in", self.sys_in[src[1]][0]))
                else:
                    spg = d.procs[dict(d.system.insts)[src[1]]]
                    srcs.append(("reg", idx[src[1]], spg.regs.index(spg.output(src[2]))))
            self.plan.append(srcs)
        self.outs = [(idx[si], d.procs[dict(d.system.insts)[si]].output(sp))
                     for _, si, sp in d.system.outputs]

    def initial(self):
        return tuple(tuple(initial_state(pg)) for _, pg in self.insts)

    def tick(self, state, sys_inputs, check_types=True, narrow_log=None):
        """Returns (values per instance, next state). May raise NarrowViolation."""
        allvals, nxt = [], []
        for k, (n, pg) in enumerate(self.insts):
            ins = [sys_inputs[s[1]] if s[0] == "in" else state[s[1]][s[2]]
                   for s in self.plan[k]]
            vals = step(pg, list(state[k]), ins, check_types, narrow_log)
            allvals.append(vals)
            nxt.append(tuple(next_state(pg, vals)))
        return allvals, tuple(nxt)

    def violations(self, allvals):
        """Names of failed asserts and the truth of all assumes."""
        bad = []
        ok_assume = True
        for k, (n, pg) in enumerate(self.insts):
            for name, e in pg.asserts:
                if not allvals[k][e]:
                    bad.append(f"{n}.{name}")
            for e in pg.assumes:
                if not allvals[k][e]:
                    ok_assume = False
        return bad, ok_assume

    def run(self, ticks, lanes=1, seed=1, trace=0, on_trace=None):
        """Random-stimulus simulation; returns the 64-bit output checksum."""
        csum = 0
        tys = [ty for _, ty in self.d.system.inputs]
        for lane in range(lanes):
            state = self.initial()
            for t in range(ticks):
                ins = [stim(seed, t, i, lane, ty) for i, ty in enumerate(tys)]
                try:
                    vals, nstate = self.tick(state, ins)
                except prims.NarrowViolation as e:
                    raise Failure("narrow", "", t, lane, str(e))
                bad, _ = self.violations(vals)
                if bad:
                    raise Failure("assert", bad[0], t, lane)
                outs = [vals[k][e] for k, e in self.outs]
                for k, v in enumerate(outs):
                    csum = (csum + mix_output(t, k, lane, v)) & M64
                if lane == 0 and t < trace and on_trace:
                    on_trace(t, ins, outs)
                state = nstate
        return csum
