"""Primitive operators of the Strachey core graph: typing rules and semantics.

This module *is* the operational meaning of every node.  It is used by the
elaborator (type inference, constant folding), by the reference interpreter
and by the model checker, so all three agree by construction.  The C runtime
re-implements the same table (runtime/stracheyrun.c) and is cross-checked
against this one by tests/test_strachey.py.

Every operator except `narrow` is total on its typed domain; `narrow` is
partial and each use is a proof obligation (see spec section 5.4).
"""
from __future__ import annotations

from .types import BOOL, TBool, TEnum, TInt, TMod, Type, StracheyError, hull, subtype


class NarrowViolation(Exception):
    def __init__(self, value, ty):
        super().__init__(f"narrow: value {value} is outside {ty.pretty()}")
        self.value, self.ty = value, ty


UNARY = {"neg", "abs", "not", "val", "mneg", "wrap", "sat"}
BINARY = {"add", "sub", "mul", "div", "mod", "min", "max", "eq", "ne", "lt",
          "le", "and", "or", "xor", "madd", "msub", "mmul", "narrow"}
TERNARY = {"mux"}
LEAVES = {"input", "reg", "const"}
ALL_OPS = UNARY | BINARY | TERNARY | LEAVES

ARITY = {**{o: 1 for o in UNARY}, **{o: 2 for o in BINARY}, "mux": 3,
         "input": 0, "reg": 0, "const": 0}


# --------------------------------------------------------------------------
# semantics on canonical representatives (Python ints: unbounded, exact)
# --------------------------------------------------------------------------

def wrap_to(t: Type, x: int) -> int:
    if isinstance(t, TMod):
        return x % t.m
    span = t.hi - t.lo + 1
    return t.lo + (x - t.lo) % span


def evaluate(op: str, ty: Type, args: list) -> int:
    """Value of one node, given the values of its operands.

    `ty` is the node's result type (it carries the modulus for m-ops and the
    target for conversions).  Python's // and % are floor division / floor
    modulo, which is exactly Strachey's definition.
    """
    if op == "add":
        return args[0] + args[1]
    if op == "sub":
        return args[0] - args[1]
    if op == "mul":
        return args[0] * args[1]
    if op == "neg":
        return -args[0]
    if op == "abs":
        return abs(args[0])
    if op == "div":
        return args[0] // args[1]
    if op == "mod":
        return args[0] % args[1]
    if op == "min":
        return min(args)
    if op == "max":
        return max(args)
    if op == "eq":
        return int(args[0] == args[1])
    if op == "ne":
        return int(args[0] != args[1])
    if op == "lt":
        return int(args[0] < args[1])
    if op == "le":
        return int(args[0] <= args[1])
    if op == "and":
        return args[0] & args[1]
    if op == "or":
        return args[0] | args[1]
    if op == "xor":
        return args[0] ^ args[1]
    if op == "not":
        return 1 - args[0]
    if op == "madd":
        return (args[0] + args[1]) % ty.m
    if op == "msub":
        return (args[0] - args[1]) % ty.m
    if op == "mmul":
        return (args[0] * args[1]) % ty.m
    if op == "mneg":
        return (-args[0]) % ty.m
    if op == "val":
        return args[0]
    if op == "mux":
        return args[1] if args[0] else args[2]
    if op == "wrap":
        return wrap_to(ty, args[0])
    if op == "sat":
        return max(ty.lo, min(ty.hi, args[0]))
    if op == "narrow":
        # narrow T x g : the obligation is  g => x in T  (g = path condition).
        # Where g is false the node is still total: it yields clamp(x).
        x, g = args
        if ty.contains(x):
            return x
        if g:
            raise NarrowViolation(x, ty)
        return max(ty.lo, min(ty.hi, x))
    raise StracheyError(f"no semantics for operator {op!r}")


# --------------------------------------------------------------------------
# typing rules (range inference)
# --------------------------------------------------------------------------

def _corners(f, a: TInt, b: TInt):
    vals = [f(x, y) for x in (a.lo, a.hi) for y in (b.lo, b.hi)]
    return TInt(min(vals), max(vals))


def result_type(op: str, ts: list, target: Type | None = None) -> Type:
    """Result type of `op` applied to operand types `ts`.

    Raises StracheyError when the application is ill-typed.  For conversions
    (wrap/sat/narrow) `target` is the requested type.

    Soundness (checked dynamically by the reference interpreter, and by the
    C loader): if each operand value lies in its type, the result lies in the
    returned type.  For Int this is interval arithmetic; every rule below is
    exact at the interval corners because each operator is monotone in each
    argument on the stated domain.
    """
    def need(cond, msg):
        if not cond:
            raise StracheyError(msg)

    def ints():
        need(all(isinstance(t, TInt) for t in ts),
             f"`{op}` needs Int operands, got {', '.join(t.pretty() for t in ts)}")

    if op in ("add", "sub", "mul", "min", "max"):
        ints()
        a, b = ts
        if op == "add":
            return TInt(a.lo + b.lo, a.hi + b.hi)
        if op == "sub":
            return TInt(a.lo - b.hi, a.hi - b.lo)
        if op == "mul":
            return _corners(lambda x, y: x * y, a, b)
        if op == "min":
            return TInt(min(a.lo, b.lo), min(a.hi, b.hi))
        return TInt(max(a.lo, b.lo), max(a.hi, b.hi))
    if op == "neg":
        ints()
        return TInt(-ts[0].hi, -ts[0].lo)
    if op == "abs":
        ints()
        a = ts[0]
        if a.lo >= 0:
            return a
        if a.hi <= 0:
            return TInt(-a.hi, -a.lo)
        return TInt(0, max(-a.lo, a.hi))
    if op in ("div", "mod"):
        ints()
        a, b = ts
        need(not (b.lo <= 0 <= b.hi),
             f"division by a value of type {b.pretty()}, which may be 0; "
             f"narrow or sat the divisor to a range excluding 0")
        if op == "div":
            return _corners(lambda x, y: x // y, a, b)
        if b.lo > 0:
            if a.lo >= 0 and a.hi < b.lo:   # x mod y == x
                return a
            return TInt(0, b.hi - 1)
        return TInt(b.lo + 1, 0)
    if op in ("eq", "ne"):
        a, b = ts
        need(type(a) is type(b), f"cannot compare {a.pretty()} with {b.pretty()}")
        need(isinstance(a, TInt) or a == b,
             f"cannot compare {a.pretty()} with {b.pretty()}")
        return BOOL
    if op in ("lt", "le"):
        need(all(isinstance(t, TInt) for t in ts),
             f"ordering needs Int operands, got {', '.join(t.pretty() for t in ts)}"
             + ("; Mod[m] is a ring with no order: use val(x)"
                if any(isinstance(t, TMod) for t in ts) else ""))
        return BOOL
    if op in ("and", "or", "xor", "not"):
        need(all(isinstance(t, TBool) for t in ts), f"`{op}` needs Bool operands")
        return BOOL
    if op in ("madd", "msub", "mmul", "mneg"):
        need(all(isinstance(t, TMod) for t in ts) and len({t.m for t in ts}) == 1,
             f"`{op}` needs Mod operands with one modulus, got "
             f"{', '.join(t.pretty() for t in ts)}")
        return ts[0]
    if op == "val":
        need(isinstance(ts[0], (TMod, TEnum)), "val() takes a Mod or Enum value")
        return TInt(ts[0].lo, ts[0].hi)
    if op == "mux":
        c, a, b = ts
        need(isinstance(c, TBool), "if-condition must be Bool")
        if isinstance(a, TInt) and isinstance(b, TInt):
            return hull(a, b)
        need(a == b, f"if-branches have different types {a.pretty()} / {b.pretty()}")
        return a
    if op == "wrap":
        (a,) = ts
        need(isinstance(target, (TInt, TMod)), "wrap<T> needs an Int or Mod target")
        if isinstance(a, TMod):
            need(isinstance(target, TMod) and a.m % target.m == 0,
                 f"wrap<{target.pretty()}> of {a.pretty()} is not a function on "
                 f"residues (needs a modulus dividing {a.m}); use val() first")
        else:
            need(isinstance(a, TInt), f"wrap<> of {a.pretty()}")
        return target
    if op == "sat":
        need(isinstance(ts[0], TInt) and isinstance(target, TInt), "sat<> converts Int to Int")
        return target
    if op == "narrow":
        need(isinstance(ts[0], TInt) and isinstance(target, TInt), "narrow<> converts Int to Int")
        need(isinstance(ts[1], TBool), "narrow guard must be Bool")
        return target
    raise StracheyError(f"unknown operator {op!r}")


def check_node_type(op: str, declared: Type, ts: list) -> None:
    """Graph well-formedness: the declared result type must contain the
    inferred one (declared types may be wider, never narrower)."""
    target = declared if op in ("wrap", "sat", "narrow") else None
    inferred = result_type(op, ts, target)
    if not subtype(inferred, declared):
        raise StracheyError(f"`{op}` declared {declared.pretty()} but operands give "
                        f"{inferred.pretty()}")
