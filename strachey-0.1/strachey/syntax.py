"""Lexer and parser for the Strachey surface language (grammar in spec section 2.6)."""
from __future__ import annotations

import re
from dataclasses import dataclass, field

from .types import StracheyError

KEYWORDS = {"type", "enum", "const", "fn", "proc", "system", "reg", "let", "in",
            "next", "inst", "assert", "assume", "if", "then", "else", "and",
            "or", "xor", "not", "true", "false", "wrap", "sat", "narrow"}

TOKEN_RE = re.compile(r"""
    (?P<ws>[ \t\r\n]+|--[^\n]*)
  | (?P<int>\d+)
  | (?P<id>[A-Za-z_][A-Za-z0-9_']*)
  | (?P<sym>\.\.|->|==|!=|<=|>=|[-+*/%^()\[\]{},:=<>.;])
""", re.VERBOSE)


@dataclass
class Tok:
    kind: str   # int | id | kw | sym | eof
    text: str
    line: int


def lex(src: str) -> list:
    toks, pos, line = [], 0, 1
    while pos < len(src):
        m = TOKEN_RE.match(src, pos)
        if not m:
            raise StracheyError(f"line {line}: unexpected character {src[pos]!r}")
        kind, text = m.lastgroup, m.group()
        if kind != "ws":
            if kind == "id" and text in KEYWORDS:
                kind = "kw"
            toks.append(Tok(kind, text, line))
        line += text.count("\n")
        pos = m.end()
    toks.append(Tok("eof", "", line))
    return toks


# ---------------------------------------------------------------- AST ----
@dataclass
class Num:
    v: int
    line: int = 0

@dataclass
class BoolLit:
    v: bool
    line: int = 0

@dataclass
class Var:
    name: str
    line: int = 0

@dataclass
class Field:
    base: str
    field: str
    line: int = 0

@dataclass
class Bin:
    op: str
    l: object
    r: object
    line: int = 0

@dataclass
class Un:
    op: str
    e: object
    line: int = 0

@dataclass
class If:
    c: object
    t: object
    e: object
    line: int = 0

@dataclass
class LetIn:
    name: str
    e: object
    body: object
    line: int = 0

@dataclass
class Call:
    name: str
    args: list
    line: int = 0

@dataclass
class Conv:
    kind: str       # wrap | sat | narrow
    ty: object      # type AST
    e: object
    line: int = 0

# type AST
@dataclass
class TyName:
    name: str
    line: int = 0

@dataclass
class TyInt:
    lo: object
    hi: object
    line: int = 0

@dataclass
class TyMod:
    m: object
    line: int = 0

# declarations
@dataclass
class Port:
    name: str
    ty: object

@dataclass
class ProcDecl:
    name: str
    inputs: list
    outputs: list
    regs: list = field(default_factory=list)     # (name, ty, init, line)
    lets: list = field(default_factory=list)     # (name, expr, line)
    nexts: list = field(default_factory=list)    # (name, expr, line)
    assigns: list = field(default_factory=list)  # (name, expr, line)
    insts: list = field(default_factory=list)    # (name, proc, args, kwargs, line)
    asserts: list = field(default_factory=list)  # (name, expr, line)
    assumes: list = field(default_factory=list)  # (expr, line)
    is_system: bool = False
    line: int = 0

@dataclass
class FnDecl:
    name: str
    params: list     # (name, ty or None)
    ret: object
    body: object
    line: int = 0

@dataclass
class Program:
    types: dict = field(default_factory=dict)
    enums: dict = field(default_factory=dict)
    consts: dict = field(default_factory=dict)
    fns: dict = field(default_factory=dict)
    procs: dict = field(default_factory=dict)


class Parser:
    def __init__(self, src: str):
        self.toks = lex(src)
        self.i = 0

    # helpers
    @property
    def t(self):
        return self.toks[self.i]

    def err(self, msg):
        raise StracheyError(f"line {self.t.line}: {msg} (at {self.t.text!r})")

    def at(self, *texts):
        return self.t.text in texts and self.t.kind in ("kw", "sym")

    def eat(self, text):
        if not self.at(text):
            self.err(f"expected {text!r}")
        self.i += 1

    def opt(self, text):
        if self.at(text):
            self.i += 1
            return True
        return False

    def ident(self):
        if self.t.kind != "id":
            self.err("expected identifier")
        self.i += 1
        return self.toks[self.i - 1].text

    # program
    def program(self) -> Program:
        p = Program()
        while self.t.kind != "eof":
            line = self.t.line
            if self.opt("type"):
                n = self.ident(); self.eat("="); p.types[n] = self.type_()
            elif self.opt("enum"):
                n = self.ident(); self.eat("{")
                ms = [self.ident()]
                while self.opt(","):
                    ms.append(self.ident())
                self.eat("}")
                p.enums[n] = ms
            elif self.opt("const"):
                n = self.ident(); self.eat("="); p.consts[n] = self.expr()
            elif self.opt("fn"):
                n = self.ident(); self.eat("(")
                params = []
                if not self.at(")"):
                    while True:
                        pn = self.ident()
                        pt = self.type_() if self.opt(":") else None
                        params.append((pn, pt))
                        if not self.opt(","):
                            break
                self.eat(")")
                ret = self.type_() if self.opt("->") else None
                self.eat("=")
                p.fns[n] = FnDecl(n, params, ret, self.expr(), line)
            elif self.at("proc", "system"):
                d = self.proc()
                p.procs[d.name] = d
            elif self.t.kind == "id" and self.t.text == "machine":
                d = self.machine(p)
                p.procs[d.name] = d
            else:
                self.err("expected a declaration")
            self.opt(";")
        return p

    def ports(self):
        self.eat("(")
        ps = []
        if not self.at(")"):
            while True:
                n = self.ident(); self.eat(":")
                ps.append(Port(n, self.type_()))
                if not self.opt(","):
                    break
        self.eat(")")
        return ps

    def proc(self) -> ProcDecl:
        is_sys = self.t.text == "system"
        line = self.t.line
        self.i += 1
        name = self.ident()
        ins = self.ports()
        self.eat("->")
        outs = self.ports()
        d = ProcDecl(name, ins, outs, is_system=is_sys, line=line)
        self.eat("{")
        while not self.opt("}"):
            self.proc_stmt(d)
        return d

    def proc_stmt(self, d: ProcDecl):
            line = self.t.line
            if self.opt("reg"):
                n = self.ident(); self.eat(":"); ty = self.type_(); self.eat("=")
                d.regs.append((n, ty, self.expr(), line))
            elif self.opt("let"):
                n = self.ident(); self.eat("=")
                d.lets.append((n, self.expr(), line))
            elif self.opt("next"):
                n = self.ident(); self.eat("=")
                d.nexts.append((n, self.expr(), line))
            elif self.opt("inst"):
                n = self.ident(); self.eat("="); pn = self.ident()
                args, kwargs = self.call_args()
                d.insts.append((n, pn, args, kwargs, line))
            elif self.opt("assert"):
                n = self.ident(); self.eat(":")
                d.asserts.append((n, self.expr(), line))
            elif self.opt("assume"):
                d.assumes.append((self.expr(), line))
            elif self.t.kind == "id":
                n = self.ident(); self.eat("=")
                d.assigns.append((n, self.expr(), line))
            else:
                self.err("expected a process statement")
            self.opt(";")

    # ---------------------------------------------------------------- machines (M2) ----
    # machine NAME(inputs) -> (outputs) {
    #   state S0, S1, ...                   the states; S0 is initial (an enum NAME_state)
    #   S0 -> S1 when COND                  transitions, first match wins; no match: stay
    #   _  -> S0 when COND                  from any state
    #   table x { S0: T, U  S1: ... }       or a state table: a column per value of the inputs
    #   o = EXPR                            outputs, and any other process statement
    # }
    # In the body, a state name stands for the state, and `state` for the current one.
    def machine(self, prog: Program) -> ProcDecl:
        line = self.t.line
        self.i += 1
        name = self.ident()
        ins = self.ports()
        self.eat("->")
        outs = self.ports()
        d = ProcDecl(name, ins, outs, line=line)
        self.eat("{")
        if not (self.t.kind == "id" and self.t.text == "state"):
            self.err("a machine starts with its states: state S0, S1, ...")
        self.i += 1
        states = [self.ident()]
        while self.opt(","):
            states.append(self.ident())
        self.opt(";")
        if len(set(states)) != len(states):
            _serr(line, "a state is named twice")
        ename = f"{name}_state"
        if ename in prog.enums:
            _serr(line, f"{ename} is already declared")
        prog.enums[ename] = states
        trans, table = [], None
        while not self.opt("}"):
            tl = self.t.line
            if self.t.kind == "id" and self.t.text == "table" and self.toks[self.i + 1].text != "=":
                if table is not None:
                    self.err("a machine has one state table")
                table = self.state_table(prog, ins, states, tl)
            elif (self.t.kind == "id" and self.toks[self.i + 1].text == "->"):
                src = self.ident()
                self.eat("->")
                dst = self.ident()
                cond = None
                if self.t.kind == "id" and self.t.text == "when":
                    self.i += 1
                    cond = self.expr()
                for x in (src, dst):
                    if x != "_" and x not in states:
                        _serr(tl, f"{x} is not a state of {name}")
                if dst == "_":
                    _serr(tl, "a transition goes to a state, not _")
                trans.append((src, dst, cond, tl))
                self.opt(";")
            else:
                self.proc_stmt(d)
        if table is not None and trans:
            _serr(line, "a machine has transitions or a state table, not both")
        sub = lambda e: _subst_states(e, states, ename)
        st = lambda n: Field(ename, n, line)
        cur = Var("state", line)
        if table is not None:
            nxt = table
        else:
            # per state: the first matching transition, else stay
            arms = []
            for sname in states:
                e = st(sname)
                for src, dst, cond, tl in reversed([t for t in trans if t[0] in (sname, "_")]):
                    e = st(dst) if cond is None else If(sub(cond), st(dst), e, tl)
                arms.append((sname, e))
            nxt = _case(cur, [(st(a), e) for a, e in arms], line)
        d.regs.insert(0, ("state", TyName(ename, line), st(states[0]), line))
        d.nexts.append(("state", sub(nxt), line))
        d.lets = [(n, sub(e), l) for n, e, l in d.lets]
        d.assigns = [(n, sub(e), l) for n, e, l in d.assigns]
        d.nexts = [(n, sub(e), l) for n, e, l in d.nexts]
        d.asserts = [(n, sub(e), l) for n, e, l in d.asserts]
        d.assumes = [(sub(e), l) for e, l in d.assumes]
        return d

    def state_table(self, prog, ins, states, line):
        # table x { ... } or table (x, y) { ... }: columns in mixed radix, the first input fastest
        self.i += 1
        names = []
        if self.opt("("):
            names.append(self.ident())
            while self.opt(","):
                names.append(self.ident())
            self.eat(")")
        else:
            names.append(self.ident())
        ports = {p.name: p.ty for p in ins}
        doms = []
        for n in names:
            if n not in ports:
                _serr(line, f"{n} is not an input")
            doms.append(_values(prog, ports[n], line))
        cols = 1
        for dv in doms:
            cols *= len(dv)
        self.eat("{")
        rows = {}
        while not self.opt("}"):
            rl = self.t.line
            src = self.ident()
            if src not in states:
                _serr(rl, f"{src} is not a state")
            if src in rows:
                _serr(rl, f"{src} has two rows")
            self.eat(":")
            row = [self.ident()]
            while self.opt(","):
                row.append(self.ident())
            self.opt(";")
            if len(row) != cols:
                _serr(rl, f"row {src} has {len(row)} entries; the inputs have {cols} combinations")
            for x in row:
                if x not in states:
                    _serr(rl, f"{x} is not a state")
            rows[src] = row
        missing = [x for x in states if x not in rows]
        if missing:
            _serr(line, f"the table has no row for {', '.join(missing)}")
        ename = None
        for k, v in prog.enums.items():
            if v is states:
                ename = k
        st = lambda n: Field(ename, n, line)
        def col_expr(row):
            # select among the columns by the inputs: index = sum v_k * radix_k, first input fastest
            radix = [1]
            for dv in doms[:-1]:
                radix.append(radix[-1] * len(dv))
            def sel(k, idx):
                if k < 0:
                    return st(row[idx])
                arms = [(lit, sel(k - 1, idx + j * radix[k])) for j, lit in enumerate(doms[k])]
                return _case(Var(names[k], line), arms, line)
            return sel(len(doms) - 1, 0)
        return _case(Var("state", line), [(st(sname), col_expr(rows[sname])) for sname in states], line)

    # case EXPR of { P -> E, ..., _ -> E }: patterns are literals (numbers, true/false, E.M,
    # or a bare enum member when the scrutinee's type makes it clear, in a machine)
    def case_expr(self, line):
        scrut = self.expr()
        if not (self.t.kind == "id" and self.t.text == "of"):
            self.err("expected 'of'")
        self.i += 1
        self.eat("{")
        arms, default = [], None
        while not self.opt("}"):
            if default is not None:
                self.err("_ must be the last arm of a case")
            if self.t.kind == "id" and self.t.text == "_":
                self.i += 1
                self.eat("->")
                default = self.expr()
            else:
                pat = self.primary()
                self.eat("->")
                arms.append((pat, self.expr()))
            if not self.opt(","):
                self.opt(";")
        if default is not None:
            arms.append((None, default))
        return _case(scrut, arms, line)

    def call_args(self):
        self.eat("(")
        args, kwargs = [], {}
        if not self.at(")"):
            while True:
                if self.t.kind == "id" and self.toks[self.i + 1].text == "=" :
                    k = self.ident(); self.eat("=")
                    kwargs[k] = self.expr()
                else:
                    args.append(self.expr())
                if not self.opt(","):
                    break
        self.eat(")")
        return args, kwargs

    # types
    def type_(self):
        line = self.t.line
        n = self.ident()
        if n == "Int" and self.opt("["):
            lo = self.expr(); self.eat(".."); hi = self.expr(); self.eat("]")
            return TyInt(lo, hi, line)
        if n == "Mod" and self.opt("["):
            m = self.expr(); self.eat("]")
            return TyMod(m, line)
        return TyName(n, line)

    # expressions (lowest precedence first)
    def expr(self):
        line = self.t.line
        if self.opt("if"):
            c = self.expr(); self.eat("then"); t = self.expr(); self.eat("else")
            return If(c, t, self.expr(), line)
        if self.opt("let"):
            n = self.ident(); self.eat("="); e = self.expr(); self.eat("in")
            return LetIn(n, e, self.expr(), line)
        return self.binary(0)

    LEVELS = [("or",), ("xor",), ("and",), None,  # None = comparison level
              ("+", "-"), ("*", "/", "%")]

    def binary(self, lvl):
        if lvl == len(self.LEVELS):
            return self.unary()
        ops = self.LEVELS[lvl]
        if ops is None:   # non-associative comparisons
            l = self.binary(lvl + 1)
            if self.at("==", "!=", "<", "<=", ">", ">="):
                op, line = self.t.text, self.t.line
                self.i += 1
                return Bin(op, l, self.binary(lvl + 1), line)
            return l
        l = self.binary(lvl + 1)
        while self.at(*ops):
            op, line = self.t.text, self.t.line
            self.i += 1
            l = Bin(op, l, self.binary(lvl + 1), line)
        return l

    def unary(self):
        line = self.t.line
        if self.opt("-"):
            return Un("-", self.unary(), line)
        if self.opt("not"):
            return Un("not", self.unary(), line)
        return self.power()

    def power(self):
        b = self.primary()
        if self.at("^"):
            line = self.t.line
            self.i += 1
            return Bin("^", b, self.unary(), line)   # right assoc
        return b

    def primary(self):
        t = self.t
        if t.kind == "int":
            self.i += 1
            return Num(int(t.text), t.line)
        if self.opt("true"):
            return BoolLit(True, t.line)
        if self.opt("false"):
            return BoolLit(False, t.line)
        if self.opt("("):
            e = self.expr(); self.eat(")")
            return e
        if self.at("wrap", "sat", "narrow"):
            self.i += 1
            self.eat("<"); ty = self.type_(); self.eat(">")
            self.eat("("); e = self.expr(); self.eat(")")
            return Conv(t.text, ty, e, t.line)
        if t.kind == "id" and t.text == "case" and self.toks[self.i + 1].text not in ("(", ".", ")", ",", "=", "}"):
            self.i += 1
            return self.case_expr(t.line)
        if t.kind == "id":
            n = self.ident()
            if self.at("("):
                args, kw = self.call_args()
                if kw:
                    self.err("named arguments are only for inst")
                return Call(n, args, t.line)
            if self.opt("."):
                return Field(n, self.ident(), t.line)
            return Var(n, t.line)
        self.err("expected an expression")


def _serr(line, msg):
    raise StracheyError(f"line {line}: {msg}")


def _case(scrut, arms, line):
    """Nested ifs: arms [(pattern or None, expr)]; the last arm is the fallback (its pattern is
    not tested, so a case over all members needs no default)."""
    if not arms:
        _serr(line, "a case needs an arm")
    e = arms[-1][1]
    for pat, val in reversed(arms[:-1]):
        if pat is None:
            _serr(line, "_ must be the last arm")
        e = If(Bin("==", scrut, pat, line), val, e, line)
    return e


def _values(prog, ty, line):
    """The literals of a finite input type, in order."""
    if isinstance(ty, TyName) and ty.name == "Bool":
        return [BoolLit(False, line), BoolLit(True, line)]
    if isinstance(ty, TyName) and ty.name in prog.enums:
        return [Field(ty.name, m, line) for m in prog.enums[ty.name]]
    if isinstance(ty, TyName) and ty.name in prog.types:
        return _values(prog, prog.types[ty.name], line)
    if isinstance(ty, TyInt) and isinstance(ty.lo, Num) and isinstance(ty.hi, Num) and ty.hi.v - ty.lo.v < 64:
        return [Num(v, line) for v in range(ty.lo.v, ty.hi.v + 1)]
    _serr(line, "a state table's inputs must be Bool, an enum or a small Int[lo..hi]")


def _subst_states(e, states, ename):
    """In a machine body a bare state name stands for that state."""
    f = lambda x: _subst_states(x, states, ename)
    if isinstance(e, Var):
        return Field(ename, e.name, e.line) if e.name in states else e
    if isinstance(e, Bin):
        return Bin(e.op, f(e.l), f(e.r), e.line)
    if isinstance(e, Un):
        return Un(e.op, f(e.e), e.line)
    if isinstance(e, If):
        return If(f(e.c), f(e.t), f(e.e), e.line)
    if isinstance(e, LetIn):
        return LetIn(e.name, f(e.e), f(e.body) if e.name not in states else e.body, e.line)
    if isinstance(e, Call):
        return Call(e.name, [f(a) for a in e.args], e.line)
    if isinstance(e, Conv):
        return Conv(e.kind, e.ty, f(e.e), e.line)
    return e


def parse(src: str) -> Program:
    return Parser(src).program()
