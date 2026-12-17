"""The Strachey Graph (SG): the formal core that every tool consumes.

A *process graph* is a straight-line, typed, SSA dataflow graph:

    nodes 0..n-1, in topological order; each node is
        input  T name             a process input
        reg    T name init        a register (its value in the current cycle)
        const  T value
        op     T a [b [c]]        a primitive (prims.py) over earlier nodes
    next  r e                     register r takes value of node e next cycle
    out   name e                  output port
    assert name e                 Bool invariant (must hold every cycle)
    assume e                      Bool environment assumption (verification)

Causality is structural: an operand must have a smaller id than its user, so
every combinational path is acyclic and every feedback loop goes through a
register.  A *system* composes process instances that communicate only
through *registered* outputs (see spec section 3.3), which is what makes it
safe to run every instance in parallel.

The text form (.sg) is the interchange artifact between the front end, the
reference interpreter, the model checker, the C host runtime and (in the
design) the FPGA overlay loader.
"""
from __future__ import annotations

from dataclasses import dataclass, field

from . import prims
from .types import BOOL, TBool, Type, StracheyError, parse_type, subtype


@dataclass
class Node:
    op: str
    ty: Type
    args: tuple = ()
    name: str | None = None     # input / reg
    value: int | None = None    # const value, or reg init


@dataclass
class ProcGraph:
    name: str
    nodes: list = field(default_factory=list)
    nexts: dict = field(default_factory=dict)        # reg id -> node id
    outputs: list = field(default_factory=list)      # (name, node id)
    asserts: list = field(default_factory=list)      # (name, node id)
    assumes: list = field(default_factory=list)      # node id

    # convenience views -------------------------------------------------
    @property
    def inputs(self):
        return [(n.name, i) for i, n in enumerate(self.nodes) if n.op == "input"]

    @property
    def regs(self):
        return [i for i, n in enumerate(self.nodes) if n.op == "reg"]

    def output(self, name):
        for n, i in self.outputs:
            if n == name:
                return i
        raise StracheyError(f"process {self.name} has no output {name!r}")

    def input_index(self, name):
        for k, (n, _) in enumerate(self.inputs):
            if n == name:
                return k
        raise StracheyError(f"process {self.name} has no input {name!r}")

    # well-formedness ----------------------------------------------------
    def validate(self):
        seen_leaf_end = False
        for i, n in enumerate(self.nodes):
            if n.op not in prims.ALL_OPS:
                raise StracheyError(f"{self.name}: %{i}: unknown op {n.op}")
            if len(n.args) != prims.ARITY[n.op]:
                raise StracheyError(f"{self.name}: %{i}: {n.op} takes {prims.ARITY[n.op]} operands")
            if n.op in ("input", "reg"):
                if seen_leaf_end:
                    raise StracheyError(f"{self.name}: %{i}: inputs/regs must precede other nodes")
            else:
                seen_leaf_end = True
            for a in n.args:
                if not (0 <= a < i):
                    # the causality condition: operands strictly earlier
                    raise StracheyError(f"{self.name}: %{i}: operand %{a} is not earlier "
                                    "(combinational cycle or bad order)")
            if n.op == "const" or n.op == "reg":
                if not n.ty.contains(n.value):
                    raise StracheyError(f"{self.name}: %{i}: value {n.value} not in {n.ty.pretty()}")
            elif n.op != "input":
                prims.check_node_type(n.op, n.ty, [self.nodes[a].ty for a in n.args])
        for r, e in self.nexts.items():
            if self.nodes[r].op != "reg":
                raise StracheyError(f"{self.name}: next of non-register %{r}")
            if not subtype(self.nodes[e].ty, self.nodes[r].ty):
                raise StracheyError(f"{self.name}: next %{r}: {self.nodes[e].ty.pretty()} "
                                f"not within {self.nodes[r].ty.pretty()}")
        for name, e in self.asserts:
            if not isinstance(self.nodes[e].ty, TBool):
                raise StracheyError(f"{self.name}: assert {name} is not Bool")
        for e in self.assumes:
            if not isinstance(self.nodes[e].ty, TBool):
                raise StracheyError(f"{self.name}: assume is not Bool")

    def is_registered_output(self, name) -> bool:
        return self.nodes[self.output(name)].op == "reg"

    def next_of(self, r):
        """Next-state node of register r; an unassigned register holds."""
        return self.nexts.get(r, r)


@dataclass
class System:
    name: str
    inputs: list = field(default_factory=list)       # (name, Type)
    insts: list = field(default_factory=list)        # (inst name, proc name)
    binds: dict = field(default_factory=dict)        # (inst, port) -> ("in", name) | ("reg", inst, port)
    outputs: list = field(default_factory=list)      # (name, inst, port)

    def validate(self, procs: dict):
        names = {}
        for iname, pname in self.insts:
            if pname not in procs:
                raise StracheyError(f"system {self.name}: unknown process {pname}")
            if iname in names:
                raise StracheyError(f"system {self.name}: duplicate instance {iname}")
            names[iname] = procs[pname]
        sys_inputs = dict(self.inputs)
        for iname, pname in self.insts:
            pg = procs[pname]
            for port, nid in pg.inputs:
                src = self.binds.get((iname, port))
                if src is None:
                    raise StracheyError(f"system {self.name}: {iname}.{port} is unconnected")
                if src[0] == "in":
                    sty = sys_inputs.get(src[1])
                    if sty is None:
                        raise StracheyError(f"system {self.name}: no system input {src[1]}")
                else:
                    _, si, sp = src
                    if si not in names:
                        raise StracheyError(f"system {self.name}: unknown instance {si}")
                    sp_node = names[si].output(sp)
                    if names[si].nodes[sp_node].op != "reg":
                        raise StracheyError(
                            f"system {self.name}: {iname}.{port} reads {si}.{sp}, which is "
                            f"not a registered output. Processes may only communicate "
                            f"through registers (spec 3.3); make {sp} a reg in {names[si].name}")
                    sty = names[si].nodes[sp_node].ty
                if not subtype(sty, pg.nodes[nid].ty):
                    raise StracheyError(f"system {self.name}: {iname}.{port} expects "
                                    f"{pg.nodes[nid].ty.pretty()}, given {sty.pretty()}")
        for oname, si, sp in self.outputs:
            if si not in names:
                raise StracheyError(f"system {self.name}: unknown instance {si}")
            names[si].output(sp)


@dataclass
class Design:
    procs: dict          # name -> ProcGraph
    system: System

    def validate(self):
        for p in self.procs.values():
            p.validate()
        self.system.validate(self.procs)
        return self

    def out_type(self, k):
        _, si, sp = self.system.outputs[k]
        pg = self.procs[dict(self.system.insts)[si]]
        return pg.nodes[pg.output(sp)].ty


# --------------------------------------------------------------------------
# text format
# --------------------------------------------------------------------------

def write_design(d: Design) -> str:
    out = ["strachey 1"]
    used = {p for _, p in d.system.insts}
    for p in d.procs.values():
        if p.name not in used:
            continue
        out.append(f"proc {p.name}")
        for i, n in enumerate(p.nodes):
            if n.op == "input":
                out.append(f"  %{i} = input {n.ty} {n.name}")
            elif n.op == "reg":
                out.append(f"  %{i} = reg {n.ty} {n.name} {n.value}")
            elif n.op == "const":
                out.append(f"  %{i} = const {n.ty} {n.value}")
            else:
                out.append(f"  %{i} = {n.op} {n.ty} " + " ".join(f"%{a}" for a in n.args))
        for r in p.regs:
            if r in p.nexts:
                out.append(f"  next %{r} %{p.nexts[r]}")
        for name, e in p.outputs:
            out.append(f"  out {name} %{e}")
        for name, e in p.asserts:
            out.append(f"  assert {name} %{e}")
        for e in p.assumes:
            out.append(f"  assume %{e}")
        out.append("end")
    s = d.system
    out.append(f"system {s.name}")
    for name, ty in s.inputs:
        out.append(f"  input {name} {ty}")
    for iname, pname in s.insts:
        out.append(f"  inst {iname} {pname}")
    for (iname, port), src in s.binds.items():
        if src[0] == "in":
            out.append(f"  bind {iname} {port} in {src[1]}")
        else:
            out.append(f"  bind {iname} {port} reg {src[1]} {src[2]}")
    for oname, si, sp in s.outputs:
        out.append(f"  out {oname} {si} {sp}")
    out.append("end")
    return "\n".join(out) + "\n"


def read_design(text: str) -> Design:
    procs, system = {}, None
    cur = None
    lines = [ln.split("#")[0].split() for ln in text.splitlines()]
    lines = [l for l in lines if l]
    if not lines or lines[0] != ["strachey", "1"]:
        raise StracheyError("not a strachey 1 graph file")

    def ref(tok):
        if not tok.startswith("%"):
            raise StracheyError(f"expected %id, got {tok}")
        return int(tok[1:])

    for l in lines[1:]:
        k = l[0]
        if k == "proc":
            cur = ProcGraph(l[1])
            procs[cur.name] = cur
        elif k == "system":
            cur = system = System(l[1])
        elif k == "end":
            cur = None
        elif isinstance(cur, ProcGraph):
            if k.startswith("%"):
                i, op, ty = ref(k), l[2], parse_type(l[3])
                if i != len(cur.nodes):
                    raise StracheyError(f"{cur.name}: node ids must be dense and in order (%{i})")
                if op == "input":
                    cur.nodes.append(Node(op, ty, (), name=l[4]))
                elif op == "reg":
                    cur.nodes.append(Node(op, ty, (), name=l[4], value=int(l[5])))
                elif op == "const":
                    cur.nodes.append(Node(op, ty, (), value=int(l[4])))
                else:
                    cur.nodes.append(Node(op, ty, tuple(ref(a) for a in l[4:])))
            elif k == "next":
                cur.nexts[ref(l[1])] = ref(l[2])
            elif k == "out":
                cur.outputs.append((l[1], ref(l[2])))
            elif k == "assert":
                cur.asserts.append((l[1], ref(l[2])))
            elif k == "assume":
                cur.assumes.append(ref(l[1]))
            else:
                raise StracheyError(f"bad proc line: {' '.join(l)}")
        elif isinstance(cur, System):
            if k == "input":
                cur.inputs.append((l[1], parse_type(l[2])))
            elif k == "inst":
                cur.insts.append((l[1], l[2]))
            elif k == "bind":
                cur.binds[(l[1], l[2])] = ("in", l[4]) if l[3] == "in" else ("reg", l[4], l[5])
            elif k == "out":
                cur.outputs.append((l[1], l[2], l[3]))
            else:
                raise StracheyError(f"bad system line: {' '.join(l)}")
        else:
            raise StracheyError(f"line outside proc/system: {' '.join(l)}")
    if system is None:
        raise StracheyError("graph file has no system")
    return Design(procs, system).validate()


def stats(pg: ProcGraph) -> dict:
    """Size and depth figures used by the FPGA cost model (spec section 7.4)."""
    depth = [0] * len(pg.nodes)
    ops = 0
    for i, n in enumerate(pg.nodes):
        if n.op in prims.LEAVES:
            continue
        ops += 1
        depth[i] = 1 + max((depth[a] for a in n.args), default=0)
    level_width = {}
    for i, n in enumerate(pg.nodes):
        if n.op not in prims.LEAVES:
            level_width[depth[i]] = level_width.get(depth[i], 0) + 1
    return {"nodes": len(pg.nodes), "ops": ops, "regs": len(pg.regs),
            "depth": max(depth, default=0), "levels": level_width}
