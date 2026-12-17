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
        return d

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


def parse(src: str) -> Program:
    return Parser(src).program()
