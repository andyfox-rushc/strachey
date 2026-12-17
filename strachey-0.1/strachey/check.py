"""Explicit-state model checking of a Strachey design.

A design denotes a finite transition system (spec 6.1): the state is the tuple
of all register values, and an input is a tuple of system-input values, all of
finite type.  This module explores *every* reachable state under *every*
input that satisfies the `assume`s, breadth first, and checks in each
transition:

  * every `assert` holds,
  * every `narrow<T>` obligation holds (the value really is in T).

If the search finishes, the properties are *proved* for all input sequences of
any length (they are invariants of the reachable state space).  If not, the
shortest counterexample trace is returned.  This is exact, not sampled: the
proof is only as large as the state space, so it suits control logic and
scaled-down datapaths.  Larger designs export the same transition relation to
SMT/BTOR2 for k-induction (spec 6.3).
"""
from __future__ import annotations

import itertools
from collections import deque

from .graph import Design
from .ref import SystemSim
from .types import format_value


class Result:
    def __init__(self, proved, states, transitions, trace=None, reason="", complete=True):
        self.proved, self.states, self.transitions = proved, states, transitions
        self.trace, self.reason, self.complete = trace, reason, complete


def model_check(d: Design, max_states=1_000_000, max_inputs=65536) -> Result:
    sim = SystemSim(d)
    tys = [ty for _, ty in d.system.inputs]
    n_in = 1
    for t in tys:
        n_in *= t.card()
    if n_in > max_inputs:
        return Result(False, 0, 0, reason=f"input space too large ({n_in} combinations)",
                      complete=False)
    all_inputs = list(itertools.product(*[range(t.lo, t.hi + 1) for t in tys]))
    init = sim.initial()
    parent = {init: None}
    q = deque([init])
    transitions = 0
    while q:
        s = q.popleft()
        for ins in all_inputs:
            narrow_log = []
            vals, ns = sim.tick(s, list(ins), check_types=True, narrow_log=narrow_log)
            bad, ok = sim.violations(vals)
            bad = [f"narrow obligation ({m})" for m in narrow_log] + bad
            if not ok:
                continue
            transitions += 1
            if bad:
                return Result(False, len(parent), transitions,
                              trace=_trace(sim, parent, s, ins), reason=bad[0])
            if ns not in parent:
                parent[ns] = (s, ins)
                if len(parent) > max_states:
                    return Result(False, len(parent), transitions,
                                  reason=f"state limit {max_states} reached",
                                  complete=False)
                q.append(ns)
    return Result(True, len(parent), transitions)


def _trace(sim, parent, last_state, last_inputs):
    steps = [(last_state, last_inputs)]
    s = last_state
    while parent[s] is not None:
        ps, pin = parent[s]
        steps.append((ps, pin))
        s = ps
    steps.reverse()
    return steps


def format_trace(d: Design, res: Result) -> str:
    sim = SystemSim(d)
    lines = []
    names = []
    for (iname, pg) in sim.insts:
        for r in pg.regs:
            names.append((f"{iname}.{pg.nodes[r].name}", pg.nodes[r].ty))
    in_names = d.system.inputs
    for t, (s, ins) in enumerate(res.trace):
        flat = [v for inst in s for v in inst]
        st = ", ".join(f"{n}={format_value(ty, v)}" for (n, ty), v in zip(names, flat))
        it = ", ".join(f"{n}={format_value(ty, v)}" for (n, ty), v in zip(in_names, ins))
        lines.append(f"  tick {t}: state[{st}]  inputs[{it}]")
    return "\n".join(lines)
