"""Strachey value types.

Strachey types describe *mathematical* value sets, not bit vectors:

    Bool            {false, true}            (carried as 0 / 1)
    Int[lo..hi]     integers lo <= x <= hi   (exact; there is no overflow)
    Mod[m]          the ring Z/mZ            (carried as canonical rep 0..m-1)
    Enum E          a finite set of tags     (carried as index 0..k-1)

How a value is encoded (two's complement, offset binary, residue number
system, one-hot, ...) is a separate *representation* decision; see
docs/strachey-spec.md section 4.
"""
from __future__ import annotations

from dataclasses import dataclass


class StracheyError(Exception):
    """A user-facing error (syntax, typing, causality, ...)."""


class Type:
    lo: int
    hi: int

    def contains(self, v: int) -> bool:
        return self.lo <= v <= self.hi

    def card(self) -> int:
        return self.hi - self.lo + 1


@dataclass(frozen=True)
class TBool(Type):
    @property
    def lo(self):
        return 0

    @property
    def hi(self):
        return 1

    def __str__(self):
        return "bool"

    def pretty(self):
        return "Bool"


@dataclass(frozen=True)
class TInt(Type):
    lo: int
    hi: int

    def __post_init__(self):
        if self.lo > self.hi:
            raise StracheyError(f"empty integer range Int[{self.lo}..{self.hi}]")

    def __str__(self):
        return f"int[{self.lo},{self.hi}]"

    def pretty(self):
        return f"Int[{self.lo}..{self.hi}]"


@dataclass(frozen=True)
class TMod(Type):
    m: int

    def __post_init__(self):
        if self.m < 1:
            raise StracheyError(f"Mod[{self.m}]: modulus must be >= 1")

    @property
    def lo(self):
        return 0

    @property
    def hi(self):
        return self.m - 1

    def __str__(self):
        return f"mod[{self.m}]"

    def pretty(self):
        return f"Mod[{self.m}]"


@dataclass(frozen=True)
class TEnum(Type):
    name: str
    members: tuple

    @property
    def lo(self):
        return 0

    @property
    def hi(self):
        return len(self.members) - 1

    def __str__(self):
        return f"enum[{self.name}:{','.join(self.members)}]"

    def pretty(self):
        return self.name


BOOL = TBool()


def subtype(a: Type, b: Type) -> bool:
    """a <: b.  Only integer ranges have non-trivial subtyping (widening)."""
    if isinstance(a, TInt) and isinstance(b, TInt):
        return b.lo <= a.lo and a.hi <= b.hi
    return a == b


def hull(a: TInt, b: TInt) -> TInt:
    return TInt(min(a.lo, b.lo), max(a.hi, b.hi))


def parse_type(tok: str) -> Type:
    """Parse the type token used in the .sg graph text format."""
    if tok == "bool":
        return BOOL
    if tok.startswith("int[") and tok.endswith("]"):
        lo, hi = tok[4:-1].split(",")
        return TInt(int(lo), int(hi))
    if tok.startswith("mod[") and tok.endswith("]"):
        return TMod(int(tok[4:-1]))
    if tok.startswith("enum[") and tok.endswith("]"):
        name, members = tok[5:-1].split(":")
        return TEnum(name, tuple(members.split(",")))
    raise StracheyError(f"bad type token {tok!r}")


def format_value(t: Type, v: int) -> str:
    if isinstance(t, TBool):
        return "true" if v else "false"
    if isinstance(t, TEnum):
        return f"{t.name}.{t.members[v]}"
    return str(v)
