"""Elaboration: surface program -> core Strachey Graph (Design).

  * process bodies are *equations*: statement order is irrelevant; names are
    resolved on demand, and a name that is needed while it is being defined
    is a combinational cycle (a causality error, reported with the cycle);
  * `fn` calls and `inst` inside a `proc` are inlined (pure, so inlining is
    semantics-preserving); a `system` keeps its instances separate, and they
    become parallel processes;
  * every node gets an exact range type; constants are folded and identical
    nodes are shared (hash-consing).
"""
from __future__ import annotations

from . import prims, syntax as S
from .graph import Design, Node, ProcGraph, System
from .types import BOOL, TBool, TEnum, TInt, TMod, Type, StracheyError, subtype


def _err(line, msg):
    raise StracheyError(f"line {line}: {msg}" if line else msg)


# --------------------------------------------------------- graph builder --
class Builder:
    def __init__(self, name):
        self.g = ProcGraph(name)
        self.cse = {}

    def leaf(self, op, ty, name, value=None):
        self.g.nodes.append(Node(op, ty, (), name=name, value=value))
        return len(self.g.nodes) - 1

    def const(self, ty, v):
        key = ("const", ty, v)
        if key not in self.cse:
            self.g.nodes.append(Node("const", ty, (), value=v))
            self.cse[key] = len(self.g.nodes) - 1
        return self.cse[key]

    def ty(self, i) -> Type:
        return self.g.nodes[i].ty

    def cval(self, i):
        n = self.g.nodes[i]
        return n.value if n.op == "const" else None

    def op(self, op, args, target=None, line=0):
        args = tuple(args)
        try:
            ty = prims.result_type(op, [self.ty(a) for a in args], target)
        except StracheyError as e:
            _err(line, str(e))
        cs = [self.cval(a) for a in args]
        # constant folding
        if all(c is not None for c in cs):
            try:
                v = prims.evaluate(op, ty, cs)
            except prims.NarrowViolation as e:
                _err(line, f"constant {e}")
            if isinstance(ty, TInt) and op not in ("wrap", "sat", "narrow"):
                ty = TInt(v, v)
            return self.const(ty, v)
        # cheap algebraic simplifications (all exact)
        if op == "mux" and cs[0] is not None:
            return args[1] if cs[0] else args[2]
        if op == "mux" and args[1] == args[2]:
            return args[1]
        if op in ("and", "or") and (cs[0] is not None or cs[1] is not None):
            c, other = (cs[0], args[1]) if cs[0] is not None else (cs[1], args[0])
            if op == "and":
                return other if c else self.const(BOOL, 0)
            return self.const(BOOL, 1) if c else other
        if op in ("wrap", "sat", "narrow") and subtype(self.ty(args[0]), target) \
                and not isinstance(target, TMod):
            return args[0]          # already in range: identity
        key = (op, ty, args)
        if key not in self.cse:
            self.g.nodes.append(Node(op, ty, args))
            self.cse[key] = len(self.g.nodes) - 1
        return self.cse[key]


# ---------------------------------------------------------------- scopes --
class Scope:
    """One (possibly inlined) process instance during elaboration."""

    def __init__(self, el, decl, prefix, b: Builder, inputs: dict):
        self.el, self.decl, self.prefix, self.b = el, decl, prefix, b
        self.defs, self.memo, self.visiting = {}, {}, []
        self.regs = {}
        for name, thunk in inputs.items():
            self.defs[name] = ("in", thunk)
        for n, tyast, init, line in decl.regs:
            ty = el.type_(tyast)
            iv = el.const_value(init, line)
            if not ty.contains(iv):
                _err(line, f"reg {n}: initial value {iv} not in {ty.pretty()}")
            rid = b.leaf("reg", ty, prefix + n, iv)
            self.regs[n] = rid
            self.defs[n] = ("node", rid)
        for n, e, line in decl.lets:
            self.define(n, ("expr", e, line), line)
        for n, e, line in decl.assigns:
            if n not in {p.name for p in decl.outputs}:
                _err(line, f"`{n} = ...` but {n} is not an output of {decl.name} "
                           f"(use `let` for local names)")
            self.define(n, ("expr", e, line), line)
        for n, pn, args, kwargs, line in decl.insts:
            sub = el.prog.procs.get(pn)
            if sub is None or sub.is_system:
                _err(line, f"unknown process {pn}")
            if len(args) > len(sub.inputs):
                _err(line, f"{pn} takes {len(sub.inputs)} inputs")
            bound = {}
            for port, a in zip(sub.inputs, args):
                bound[port.name] = a
            for k, a in kwargs.items():
                if k not in {p.name for p in sub.inputs}:
                    _err(line, f"{pn} has no input {k}")
                bound[k] = a
            missing = [p.name for p in sub.inputs if p.name not in bound]
            if missing:
                _err(line, f"inst {n}: inputs {missing} not connected")
            thunks = {p.name: self.make_input_thunk(bound[p.name], p, pn)
                      for p in sub.inputs}
            child = Scope(el, sub, f"{prefix}{n}.", b, thunks)
            self.define(n, ("inst", child), line)
        for n, e, line in decl.nexts:
            if n not in self.regs:
                _err(line, f"next {n}: {n} is not a register")
            el.work.append(("next", self, n, e, line))
        for n, e, line in decl.asserts:
            el.work.append(("assert", self, prefix + n, e, line))
        for e, line in decl.assumes:
            el.work.append(("assume", self, None, e, line))

    def make_input_thunk(self, ast, port, pn):
        def thunk():
            nid = self.el.expr(ast, self, {})
            return self.el.coerce(nid, self.el.type_(port.ty), self.b,
                                  getattr(ast, "line", 0), f"input {pn}.{port.name}")
        return thunk

    def define(self, n, d, line):
        if n in self.defs:
            _err(line, f"{n} defined twice in {self.decl.name}")
        self.defs[n] = d

    def lookup(self, n, line):
        if n in self.memo:
            return self.memo[n]
        d = self.defs.get(n)
        if d is None:
            return None
        if d[0] == "node":
            return d[1]
        if d[0] == "inst":
            _err(line, f"{n} is an instance; use {n}.<output>")
        if n in self.visiting:
            cyc = self.visiting[self.visiting.index(n):] + [n]
            _err(line, "combinational cycle (no register on the loop): "
                       + " -> ".join(self.prefix + c for c in cyc))
        self.visiting.append(n)
        saved, self.el.guard = self.el.guard, None   # named definitions are unconditional
        if d[0] == "in":
            nid = d[1]()
        else:
            nid = self.el.expr(d[1], self, {})
            out = next((p for p in self.decl.outputs if p.name == n), None)
            if out is not None:
                nid = self.el.coerce(nid, self.el.type_(out.ty), self.b, d[2],
                                     f"output {n}")
        self.el.guard = saved
        self.visiting.pop()
        self.memo[n] = nid
        return nid


# ------------------------------------------------------------ elaborator --
BINOPS = {"+": "add", "-": "sub", "*": "mul", "/": "div", "%": "mod",
          "==": "eq", "!=": "ne", "<": "lt", "<=": "le", "and": "and",
          "or": "or", "xor": "xor"}
MOD_OPS = {"add": "madd", "sub": "msub", "mul": "mmul"}


class Elaborator:
    def __init__(self, prog: S.Program):
        self.prog = prog
        self.depth = 0
        self.guard = None     # path condition (node id) or None = true

    # ---- types & constants
    def type_(self, t) -> Type:
        if isinstance(t, S.TyInt):
            return TInt(self.const_value(t.lo, t.line), self.const_value(t.hi, t.line))
        if isinstance(t, S.TyMod):
            return TMod(self.const_value(t.m, t.line))
        if t.name == "Bool":
            return BOOL
        if t.name in self.prog.types:
            return self.type_(self.prog.types[t.name])
        if t.name in self.prog.enums:
            return TEnum(t.name, tuple(self.prog.enums[t.name]))
        _err(t.line, f"unknown type {t.name}")

    def const_value(self, e, line=0) -> int:
        if isinstance(e, S.Num):
            return e.v
        if isinstance(e, S.Un) and e.op == "-":
            return -self.const_value(e.e, line)
        if isinstance(e, S.Var) and e.name in self.prog.consts:
            return self.const_value(self.prog.consts[e.name], line)
        if isinstance(e, S.Bin) and e.op in ("+", "-", "*", "/", "%", "^"):
            a, b = self.const_value(e.l, line), self.const_value(e.r, line)
            if e.op in ("/", "%") and b == 0:
                _err(line, "division by zero in constant")
            if e.op == "^" and b < 0:
                _err(line, "negative exponent")
            return {"+": a + b, "-": a - b, "*": a * b, "/": a // b if b else 0,
                    "%": a % b if b else 0, "^": a ** b}[e.op]
        if isinstance(e, S.BoolLit):
            return int(e.v)
        if isinstance(e, S.Field) and e.base in self.prog.enums:
            return self.prog.enums[e.base].index(e.field)
        _err(getattr(e, "line", line), "expected a compile-time constant")

    # ---- conversions
    def coerce(self, nid, target: Type, b: Builder, line, what):
        t = b.ty(nid)
        if subtype(t, target):
            return nid
        if isinstance(target, TMod) and isinstance(t, TInt):
            return b.op("wrap", [nid], target, line)   # ring homomorphism Z -> Z/m
        hint = ""
        if isinstance(t, TInt) and isinstance(target, TInt):
            hint = (f"; the value may lie outside the target. Use wrap<T>(e), "
                    f"sat<T>(e), or narrow<T>(e) to assert it is in range "
                    f"(a proof obligation)")
        _err(line, f"{what}: {t.pretty()} does not fit {target.pretty()}{hint}")

    def unify_mod(self, a, b_, b: Builder, line):
        ta, tb = b.ty(a), b.ty(b_)
        if isinstance(ta, TMod) and isinstance(tb, TInt):
            return a, b.op("wrap", [b_], ta, line)
        if isinstance(tb, TMod) and isinstance(ta, TInt):
            return b.op("wrap", [a], tb, line), b_
        return a, b_

    # ---- expressions
    def expr(self, e, sc: Scope, env: dict) -> int:
        b = sc.b
        if isinstance(e, S.Num):
            return b.const(TInt(e.v, e.v), e.v)
        if isinstance(e, S.BoolLit):
            return b.const(BOOL, int(e.v))
        if isinstance(e, S.Var):
            if e.name in env:
                return env[e.name]
            nid = sc.lookup(e.name, e.line)
            if nid is not None:
                return nid
            if e.name in self.prog.consts:
                v = self.const_value(self.prog.consts[e.name], e.line)
                return b.const(TInt(v, v), v)
            _err(e.line, f"unknown name {e.name} in {sc.decl.name}")
        if isinstance(e, S.Field):
            if e.base in self.prog.enums:
                ms = self.prog.enums[e.base]
                if e.field not in ms:
                    _err(e.line, f"{e.base} has no member {e.field}")
                return b.const(TEnum(e.base, tuple(ms)), ms.index(e.field))
            d = sc.defs.get(e.base)
            if d is None or d[0] != "inst":
                _err(e.line, f"{e.base} is not an instance or enum")
            child = d[1]
            if e.field not in {p.name for p in child.decl.outputs}:
                _err(e.line, f"{child.decl.name} has no output {e.field}")
            return child.lookup(e.field, e.line)
        if isinstance(e, S.Un):
            x = self.expr(e.e, sc, env)
            if e.op == "not":
                return b.op("not", [x], line=e.line)
            if isinstance(b.ty(x), TMod):
                return b.op("mneg", [x], line=e.line)
            return b.op("neg", [x], line=e.line)
        if isinstance(e, S.Bin):
            if e.op == "^":
                v = self.const_value(e, e.line)
                return b.const(TInt(v, v), v)
            l, r = self.expr(e.l, sc, env), self.expr(e.r, sc, env)
            if e.op in (">", ">="):
                return b.op("lt" if e.op == ">" else "le", [r, l], line=e.line)
            op = BINOPS[e.op]
            if op in ("add", "sub", "mul", "eq", "ne"):
                l, r = self.unify_mod(l, r, b, e.line)
                if op in MOD_OPS and isinstance(b.ty(l), TMod):
                    op = MOD_OPS[op]
            return b.op(op, [l, r], line=e.line)
        if isinstance(e, S.If):
            c = self.expr(e.c, sc, env)
            saved = self.guard
            self.guard = c if saved is None else b.op("and", [saved, c])
            t = self.expr(e.t, sc, env)
            nc = b.op("not", [c])
            self.guard = nc if saved is None else b.op("and", [saved, nc])
            f = self.expr(e.e, sc, env)
            self.guard = saved
            t, f = self.unify_mod(t, f, b, e.line)
            return b.op("mux", [c, t, f], line=e.line)
        if isinstance(e, S.LetIn):
            v = self.expr(e.e, sc, env)
            return self.expr(e.body, sc, {**env, e.name: v})
        if isinstance(e, S.Conv):
            x = self.expr(e.e, sc, env)
            if e.kind == "narrow":
                g = self.guard if self.guard is not None else b.const(BOOL, 1)
                return b.op("narrow", [x, g], self.type_(e.ty), e.line)
            return b.op(e.kind, [x], self.type_(e.ty), e.line)
        if isinstance(e, S.Call):
            return self.call(e, sc, env)
        _err(getattr(e, "line", 0), f"cannot elaborate {type(e).__name__}")

    BUILTINS = {"min": 2, "max": 2, "abs": 1, "val": 1}

    def call(self, e: S.Call, sc, env):
        b = sc.b
        args = [self.expr(a, sc, env) for a in e.args]
        if e.name in self.BUILTINS and e.name not in self.prog.fns:
            if len(args) != self.BUILTINS[e.name]:
                _err(e.line, f"{e.name} takes {self.BUILTINS[e.name]} arguments")
            return b.op(e.name, args, line=e.line)
        f = self.prog.fns.get(e.name)
        if f is None:
            _err(e.line, f"unknown function {e.name}"
                 + (" (processes are used with `inst`)" if e.name in self.prog.procs else ""))
        if len(args) != len(f.params):
            _err(e.line, f"{f.name} takes {len(f.params)} arguments")
        self.depth += 1
        if self.depth > 200:
            _err(e.line, "function inlining too deep (recursion is not allowed)")
        fenv = {}
        for (pn, pty), a in zip(f.params, args):
            fenv[pn] = a if pty is None else self.coerce(
                a, self.type_(pty), b, e.line, f"argument {pn} of {f.name}")
        r = self.expr(f.body, _FnScope(sc), fenv)
        if f.ret is not None:
            r = self.coerce(r, self.type_(f.ret), b, e.line, f"result of {f.name}")
        self.depth -= 1
        return r

    # ---- processes
    def proc_graph(self, decl: S.ProcDecl) -> ProcGraph:
        b = Builder(decl.name)
        inputs = {}
        for p in decl.inputs:
            nid = b.leaf("input", self.type_(p.ty), p.name)
            inputs[p.name] = (lambda nid=nid: nid)
        self.work = []
        top = Scope(self, decl, "", b, inputs)
        g = b.g
        for p in decl.outputs:
            if p.name not in top.defs:
                _err(decl.line, f"output {p.name} of {decl.name} is never assigned")
            g.outputs.append((p.name, top.lookup(p.name, decl.line)))
        # register equations, assertions and assumptions; may add more work
        i = 0
        self.guard = None
        while i < len(self.work):
            kind, sc, n, e, line = self.work[i]
            nid = self.expr(e, sc, {})
            if kind == "next":
                rid = sc.regs[n]
                g.nexts[rid] = self.coerce(nid, b.ty(rid), b, line, f"next {sc.prefix}{n}")
            elif kind == "assert":
                if not isinstance(b.ty(nid), TBool):
                    _err(line, f"assert {n} is not Bool")
                g.asserts.append((n, nid))
            else:
                if not isinstance(b.ty(nid), TBool):
                    _err(line, "assume is not Bool")
                g.assumes.append(nid)
            i += 1
        return compact(g)

    def system(self, decl: S.ProcDecl, procs: dict) -> System:
        sys = System(decl.name, [(p.name, self.type_(p.ty)) for p in decl.inputs])
        inst_names = {}
        for n, pn, args, kwargs, line in decl.insts:
            sub = self.prog.procs.get(pn)
            if sub is None or sub.is_system:
                _err(line, f"unknown process {pn}")
            if pn not in procs:
                procs[pn] = self.proc_graph(sub)
            sys.insts.append((n, pn))
            inst_names[n] = pn
        sys_in = {p.name for p in decl.inputs}

        def source(a, line):
            if isinstance(a, S.Var) and a.name in sys_in:
                return ("in", a.name)
            if isinstance(a, S.Field) and a.base in inst_names:
                return ("reg", a.base, a.field)
            _err(line, "a system connects ports only: use a system input or "
                       "inst.output (put logic inside a proc)")

        for n, pn, args, kwargs, line in decl.insts:
            sub = self.prog.procs[pn]
            bound = dict(zip([p.name for p in sub.inputs], args))
            bound.update(kwargs)
            for p in sub.inputs:
                if p.name not in bound:
                    _err(line, f"inst {n}: input {p.name} not connected")
                sys.binds[(n, p.name)] = source(bound[p.name], line)
        for n, e, line in decl.assigns:
            src = source(e, line)
            if src[0] != "reg":
                _err(line, "system outputs must come from instances")
            sys.outputs.append((n, src[1], src[2]))
        if decl.lets or decl.regs or decl.nexts or decl.asserts or decl.assumes:
            _err(decl.line, "a system only contains inst statements and output "
                            "connections")
        return sys


class _FnScope:
    """Function bodies see only their parameters, constants and functions."""

    def __init__(self, sc):
        self.b, self.decl = sc.b, sc.decl
        self.defs = {}

    def lookup(self, n, line):
        return None


def compact(g: ProcGraph) -> ProcGraph:
    """Dead-node elimination and dense renumbering (keeps topological order;
    keeps all inputs and registers so port lists are stable)."""
    live = set()
    roots = [e for _, e in g.outputs] + [e for _, e in g.asserts] + g.assumes \
        + list(g.nexts.values())
    stack = list(roots)
    while stack:
        i = stack.pop()
        if i in live:
            continue
        live.add(i)
        stack.extend(g.nodes[i].args)
    keep = [i for i, n in enumerate(g.nodes) if i in live or n.op in ("input", "reg")]
    # leaves first: inputs, regs, then the rest in original (topological) order
    keep.sort(key=lambda i: (0 if g.nodes[i].op == "input" else
                             1 if g.nodes[i].op == "reg" else 2, i))
    remap = {old: new for new, old in enumerate(keep)}
    ng = ProcGraph(g.name)
    for old in keep:
        n = g.nodes[old]
        ng.nodes.append(Node(n.op, n.ty, tuple(remap[a] for a in n.args), n.name, n.value))
    ng.nexts = {remap[r]: remap[e] for r, e in g.nexts.items() if remap[e] != remap[r]}
    ng.outputs = [(n, remap[e]) for n, e in g.outputs]
    ng.asserts = [(n, remap[e]) for n, e in g.asserts]
    ng.assumes = [remap[e] for e in g.assumes]
    ng.validate()
    return ng


def elaborate(src: str, top: str | None = None) -> Design:
    prog = S.parse(src)
    el = Elaborator(prog)
    if top is None:
        systems = [p for p in prog.procs.values() if p.is_system]
        used = {i[1] for p in prog.procs.values() for i in p.insts}
        roots = systems or [p for p in prog.procs.values() if p.name not in used]
        if len(roots) != 1:
            raise StracheyError("say which design is the top (--top NAME)")
        top = roots[0].name
    decl = prog.procs.get(top)
    if decl is None:
        raise StracheyError(f"no proc or system named {top}")
    procs = {}
    if decl.is_system:
        sys = el.system(decl, procs)
    else:
        # a lone process becomes a one-instance system
        procs[decl.name] = el.proc_graph(decl)
        sys = System(decl.name + "_sys", [(p.name, el.type_(p.ty)) for p in decl.inputs])
        sys.insts.append(("u", decl.name))
        for p in decl.inputs:
            sys.binds[("u", p.name)] = ("in", p.name)
        for p in decl.outputs:
            sys.outputs.append((p.name, "u", p.name))
    return Design(procs, sys).validate()
