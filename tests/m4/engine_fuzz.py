"""Differential test of the engine RTL against the host reducer, on random programs.

    python3 tests/m4/engine_fuzz.py SIM_DIR [--count N] [--seed S] [--cores C ...] [--keep DIR]

Two generators:
  * the front-end fuzz's programs (tests/m3/fuzz.py): every construct of the language, small
    values. Only those the front end accepts are run.
  * a wide-arithmetic generator: registers and inputs over wide ranges, Mod[m] with moduli up
    to 2^59 (so mmul's product has up to 118 bits), division and modulus with negative operands,
    and wraps from far outside the type. These exercise the engine's multiplier and divider.

Each program is compiled to a .sti and run on the host (1 thread) and on the cycle-exact engine
(engine_sim_C for each C). The checksum line, or the first failure, must be the same.
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))
sys.path.insert(0, os.path.join(here, "..", "m3"))
from fuzz import Gen  # noqa: E402


def wide_program(r):
    """A process over wide values, every operator the multiplier and divider serve."""
    tys = []
    for _ in range(r.randint(2, 4)):
        k = r.random()
        if k < 0.4:
            b = r.choice([7, 16, 29])
            lo = -r.randint(0, 1 << b)
            tys.append(f"Int[{lo}..{lo + r.randint(1, 1 << b)}]")
        else:
            tys.append(f"Mod[{r.choice([3, 65521, (1 << 31) - 1, r.randint(2, 1 << 40), r.randint(1 << 50, 1 << 59)])}]")
    ins = [(f"i{j}", r.choice(tys)) for j in range(r.randint(1, 3))]
    regs = [(f"q{j}", r.choice(tys)) for j in range(r.randint(1, 3))]
    names = ins + regs

    def as_int(e, t):
        return f"val({e})" if t.startswith("Mod") else e

    def small(e, t):
        """An Int expression of e within +-2^29, so a product fits 60 bits."""
        return f"wrap<Int[-536870912..536870911]>({as_int(e, t)})"

    def expr(t, d):
        same = [n for n, nt in names if nt == t]
        if d == 0 or r.random() < 0.25:
            if same and r.random() < 0.8:
                return r.choice(same)
            n, nt = r.choice(names)
            return f"wrap<{t}>({as_int(n, nt)})"
        k = r.random()
        if t.startswith("Mod"):
            if k < 0.45:
                return f"({expr(t, d - 1)} * {expr(t, d - 1)})"
            if k < 0.65:
                return f"({expr(t, d - 1)} {r.choice(['+', '-'])} {expr(t, d - 1)})"
            if k < 0.75:
                return f"-({expr(t, d - 1)})"
            n, nt = r.choice(names)
            return f"wrap<{t}>({small(n, nt)} * {small(expr(nt, d - 1), nt)})"
        # Int: product, quotient, remainder, wrapped back into t
        ta, tb = r.choice(tys), r.choice(tys)
        a = small(expr(ta, d - 1), ta)
        b = small(expr(tb, d - 1), tb)
        if k < 0.3:
            e = f"{a} * {b}"
        elif k < 0.5:
            dv = r.choice(["wrap<Int[1..1000003]>", "wrap<Int[-77777..-1]>", "wrap<Int[1..3]>"])
            e = f"{a} {r.choice(['/', '%'])} {dv}({b})"
        elif k < 0.7:
            e = f"{r.choice(['min', 'max'])}({a}, {b})"
        else:
            e = f"{a} - {b}"
        return f"{r.choice(['wrap', 'wrap', 'sat'])}<{t}>({e})"

    out = []
    out.append("proc p(" + ", ".join(f"{n}: {t}" for n, t in ins) + ") -> (" +
               ", ".join(f"o{j}: {t}" for j, (_, t) in enumerate(regs)) + ") {")
    for n, t in regs:
        out.append(f"  reg {n}: {t} = {0 if t.startswith('Mod') else t[4:-1].split('..')[0]}")
    for n, t in regs:
        out.append(f"  next {n} = {expr(t, r.randint(2, 4))}")
    for j, (n, _) in enumerate(regs):
        out.append(f"  o{j} = {n}")
    out.append("}")
    return "\n".join(out) + "\n", None


def run(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    for line in (p.stdout + p.stderr).splitlines():
        if line.startswith("checksum ") or "FAILED at tick" in line:
            return line.split("  ticks=")[0] if line.startswith("checksum") else line[line.index("FAILED"):].split(":")[0]
    return f"rc={p.returncode} {p.stderr.strip()[:200]}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("sim")
    ap.add_argument("--binary", default=os.path.join(here, "..", "..", "cpp", "build", "strachey"))
    ap.add_argument("--count", type=int, default=200)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--cores", type=int, nargs="*", default=[1])
    ap.add_argument("--keep")
    a = ap.parse_args()
    tmp = a.keep or tempfile.mkdtemp()
    os.makedirs(tmp, exist_ok=True)
    ran = {"lang": 0, "wide": 0}
    bad = 0
    for k in range(a.count):
        rng = random.Random(a.seed * 100003 + k)
        kind = "wide" if k % 2 else "lang"
        src, top = wide_program(rng) if kind == "wide" else Gen(rng).program()
        path = os.path.join(tmp, f"e{k}.strachey")
        sti = path[:-9] + ".sti"
        open(path, "w").write(src)
        p = subprocess.run([a.binary, "compile", path, "-o", sti] + (["--top", top] if top else []),
                           capture_output=True, text=True)
        if p.returncode != 0:
            if kind == "wide":
                print(f"wide program rejected: {path}: {p.stderr.strip()[:200]}")
                bad += 1
            else:
                os.remove(path)
            continue
        args = ["--ticks", "40", "--lanes", "2", "--seed", str(k)]
        want = run([a.binary, "run", sti, "--threads", "1"] + args)
        ok = True
        for c in a.cores:
            got = run([os.path.join(a.sim, f"engine_sim_{c}"), sti] + args)
            if got != want:
                ok = False
                bad += 1
                if bad <= 5:
                    print(f"DIFF {path} on {c} core(s)\n  host:   {want}\n  engine: {got}")
        ran[kind] += 1
        if ok:
            os.remove(path)
            os.remove(sti)
    print(f"engine fuzz: {ran['lang'] + ran['wide']} programs ({ran['lang']} from the language fuzz, "
          f"{ran['wide']} wide-arithmetic) on {a.cores} core(s): {'all agree' if not bad else f'{bad} differ'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
