"""Random Bits[n] expressions: the C++ front end's desugaring against Python's operators.

    python3 tests/m3/bits_fuzz.py STRACHEY_BINARY [--count N] [--seed S]

Each program has inputs x, y: Bits[n] and s: Int[0..n+1], and one output, a random
expression tree over & | xor ~ << >> + - * slices, cat and bit selects. Python evaluates the
same tree with its own bit operators on the same stimulus; the checksums must agree.
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile

sys.path.insert(0, os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "strachey-0.1"))
from strachey.ref import M64, mix_output, stim  # noqa: E402
from strachey.types import TInt  # noqa: E402


def gen(r, n, d):
    """(source text, python function of (x, y, s)) for a Bits[n] expression."""
    mask = (1 << n) - 1
    if d == 0 or r.random() < 0.15:
        k = r.random()
        if k < 0.4:
            return "x", lambda x, y, s: x
        if k < 0.8:
            return "y", lambda x, y, s: y
        c = r.randint(0, mask)
        return f"wrap<Bits[{n}]>({c})", lambda x, y, s, c=c: c
    k = r.random()
    a, fa = gen(r, n, d - 1)
    b, fb = gen(r, n, d - 1)
    if k < 0.12:
        return f"({a} & {b})", lambda x, y, s: fa(x, y, s) & fb(x, y, s)
    if k < 0.24:
        return f"({a} | {b})", lambda x, y, s: fa(x, y, s) | fb(x, y, s)
    if k < 0.36:
        return f"({a} xor {b})", lambda x, y, s: fa(x, y, s) ^ fb(x, y, s)
    if k < 0.44:
        return f"~({a})", lambda x, y, s: ~fa(x, y, s) & mask
    if k < 0.52:
        c = r.randint(0, n + 1)
        return f"({a} << {c})", lambda x, y, s: (fa(x, y, s) << c) & mask
    if k < 0.60:
        return f"({a} >> s)", lambda x, y, s: fa(x, y, s) >> s
    if k < 0.66:
        return f"({a} << s)", lambda x, y, s: (fa(x, y, s) << s) & mask
    if k < 0.74:
        return f"({a} + {b})", lambda x, y, s: (fa(x, y, s) + fb(x, y, s)) & mask
    if k < 0.80:
        return f"({a} - {b})", lambda x, y, s: (fa(x, y, s) - fb(x, y, s)) & mask
    if k < 0.86:
        return f"({a} * {b})", lambda x, y, s: (fa(x, y, s) * fb(x, y, s)) & mask
    if k < 0.93 and n >= 2:
        # a slice of x, zero-extended back to n bits with cat
        lo = r.randint(0, n - 2)
        hi = r.randint(lo, n - 2)
        w = hi - lo + 1
        return (f"cat(wrap<Bits[{n - w}]>(0), x[{hi}..{lo}])",
                lambda x, y, s: (x >> lo) & ((1 << w) - 1))
    i = r.randint(0, n - 1)
    return (f"(if x[{i}] then {a} else {b})",
            lambda x, y, s: fa(x, y, s) if (x >> i) & 1 else fb(x, y, s))


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("--count", type=int, default=150)
    ap.add_argument("--seed", type=int, default=1)
    a = ap.parse_args()
    tmp = tempfile.mkdtemp()
    bad = 0
    for k in range(a.count):
        r = random.Random(a.seed * 7919 + k)
        n = r.choice([1, 2, 3, 5, 8, 12, 16])
        src, f = gen(r, n, 4)
        prog = (f"proc p(x: Bits[{n}], y: Bits[{n}], s: Int[0..{n + 1}]) -> (o: Bits[{n}]) {{\n"
                f"  o = {src}\n}}\n")
        path = os.path.join(tmp, f"b{k}.strachey")
        open(path, "w").write(prog)
        sti = path[:-9] + ".sti"
        c = subprocess.run([a.binary, "compile", path, "-o", sti], capture_output=True, text=True)
        if c.returncode != 0:
            bad += 1
            print(f"REJECTED {path}: {c.stderr.strip()}")
            continue
        tys = [TInt(0, (1 << n) - 1), TInt(0, (1 << n) - 1), TInt(0, n + 1)]
        csum = 0
        for t in range(64):
            x, y, s = (stim(3, t, i, 0, ty) for i, ty in enumerate(tys))
            csum = (csum + mix_output(t, 0, 0, f(x, y, s))) & M64
        run = subprocess.run([a.binary, "run", sti, "--ticks", "64", "--seed", "3"], capture_output=True, text=True)
        got = run.stdout.split()[1] if run.returncode == 0 else run.stderr.strip()
        if got != f"{csum:016x}":
            bad += 1
            if bad <= 5:
                print(f"DIFF {path} (Bits[{n}]): python {csum:016x}, C++ {got}")
    print(f"Bits fuzz: {a.count} random expressions: {'all agree' if not bad else f'{bad} differ'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
