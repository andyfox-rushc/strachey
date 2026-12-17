"""Differential test of the engine RTL against the host reducer, on random programs.

    python3 tests/m4/engine_fuzz.py SIM_DIR [--count N] [--seed S] [--cores C ...] [--keep DIR]

Three generators:
  * the front-end fuzz's programs (tests/m3/fuzz.py): every construct of the language, small
    values. Only those the front end accepts are run.
  * a wide-arithmetic generator: registers and inputs over wide ranges, Mod[m] with moduli up
    to 2^59 (so mmul's product has up to 118 bits), division and modulus with negative operands,
    and wraps from far outside the type. These exercise the engine's multiplier and divider.
  * a memory generator (image 0.2): several memories per process and several instances, reads
    whose addresses come from other reads (mrd feeding mrd), several writes to one memory in a
    tick with data-dependent enables (the later one wins), and asserts on what was read, so
    some runs fail and the first failure is compared too.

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


def memory_program(r):
    """Processes with memories, instances linked through registers."""
    L = r.choice([1, 15, 255, 65535])
    W = f"Int[0..{L}]"
    procs, insts = [], []
    for pi in range(r.randint(1, 2)):
        mems = [(f"x{k}", r.choice([1, 2, 3, 7, 16, 64, 300])) for k in range(r.randint(1, 3))]
        regs = [f"r{k}" for k in range(r.randint(1, 3))]
        lines = [f"proc m{pi}(a: Int[0..1000], b: Int[0..1000], c: Bool, d: {W}) -> (" +
                 ", ".join(f"o{k}: {W}" for k in range(len(regs))) + ") {"]
        for name, n in mems:
            init = r.choice(["0", str(r.randint(0, L)),
                             "[" + ", ".join(str(r.randint(0, L)) for _ in range(n)) + "]"])
            lines.append(f"  mem {name}: {W}[{n}] = {init}")
        for g in regs:
            lines.append(f"  reg {g}: {W} = {r.randint(0, L)}")

        def term(d):
            k = r.random()
            if d == 0 or k < 0.3:
                return r.choice(["a", "b", "d"] + regs + [str(r.randint(0, 9))])
            if k < 0.65:   # a read, its address possibly another read
                name, n = r.choice(mems)
                return f"{name}[wrap<Int[0..{n - 1}]>({term(d - 1)})]"
            return f"({term(d - 1)} {r.choice(['+', '-', '*'])} {term(d - 1)})"

        def word(d):
            return f"wrap<{W}>({term(d)})"

        for _ in range(r.randint(0, 4)):
            name, n = r.choice(mems)
            en = r.choice(["", " when c", " when a < 500", f" when {term(1)} > {r.randint(0, 9)}"])
            addr = r.choice([str(r.randint(0, n - 1)), f"wrap<Int[0..{n - 1}]>({term(2)})"])
            lines.append(f"  write {name}[{addr}] = {word(2)}{en}")
        for g in regs:
            lines.append(f"  next {g} = {word(r.randint(1, 3))}")
        for k, g in enumerate(regs):
            lines.append(f"  o{k} = {g}")
        if r.random() < 0.3:
            lines.append(f"  assert ok: {r.choice(regs)} != {r.randint(0, min(L, 20))}")
        lines.append("}")
        procs.append(("\n".join(lines), len(regs)))
    sys_ins = "a: Int[0..1000], b: Int[0..1000], c: Bool, d: " + W
    ninst = r.randint(1, 3)
    body = []
    for u in range(ninst):
        pi = r.randrange(len(procs))
        # d: a system input, or a register of an earlier instance (a registered link)
        d = "d"
        if insts and r.random() < 0.5:
            v, vn = r.choice(insts)
            d = f"u{v}.o{r.randrange(vn)}"
        body.append(f"  inst u{u} = m{pi}(a, b, c, {d})")
        insts.append((u, procs[pi][1]))
    outs = [(f"y{u}", f"u{u}.o0") for u, _ in insts]
    src = "\n".join(p for p, _ in procs) + "\n"
    src += f"system top({sys_ins}) -> (" + ", ".join(f"{n}: {W}" for n, _ in outs) + ") {\n"
    src += "\n".join(body) + "\n" + "\n".join(f"  {n} = {e}" for n, e in outs) + "\n}\n"
    return src, "top"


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
    ap.add_argument("--mem-count", type=int, default=0, help="programs with memories, after the others")
    ap.add_argument("--seed", type=int, default=1)
    # a core count (engine_sim_N), or a board's configuration (engine_sim_tang20k: smaller
    # memories, so a program the board cannot hold is refused, and that is counted, not failed)
    ap.add_argument("--cores", nargs="*", default=["1"])
    ap.add_argument("--keep")
    a = ap.parse_args()
    tmp = a.keep or tempfile.mkdtemp()
    os.makedirs(tmp, exist_ok=True)
    ran = {"lang": 0, "wide": 0, "mem": 0}
    bad = 0
    refused = 0
    jobs = [("wide" if k % 2 else "lang", k) for k in range(a.count)] + \
           [("mem", a.count + k) for k in range(a.mem_count)]
    for kind, k in jobs:
        rng = random.Random(a.seed * 100003 + k)
        src, top = (wide_program(rng) if kind == "wide" else memory_program(rng) if kind == "mem"
                    else Gen(rng).program())
        path = os.path.join(tmp, f"e{k}.strachey")
        sti = path[:-9] + ".sti"
        open(path, "w").write(src)
        p = subprocess.run([a.binary, "compile", path, "-o", sti] + (["--top", top] if top else []),
                           capture_output=True, text=True)
        if p.returncode != 0:
            if kind != "lang":
                print(f"{kind} program rejected: {path}: {p.stderr.strip()[:200]}")
                bad += 1
            else:
                os.remove(path)
            continue
        args = ["--ticks", "40", "--lanes", "2", "--seed", str(k)]
        want = run([a.binary, "run", sti, "--threads", "1"] + args)
        ok = True
        for c in a.cores:
            got = run([os.path.join(a.sim, f"engine_sim_{c}"), sti] + args)
            if not c.isdigit() and "does not fit this engine" in got:
                refused += 1
                continue
            if got != want:
                ok = False
                bad += 1
                if bad <= 5:
                    print(f"DIFF {path} on {c} core(s)\n  host:   {want}\n  engine: {got}")
        ran[kind] += 1
        if ok:
            os.remove(path)
            os.remove(sti)
    print(f"engine fuzz: {ran['lang'] + ran['wide'] + ran['mem']} programs ({ran['lang']} from the language fuzz, "
          f"{ran['wide']} wide-arithmetic, {ran['mem']} with memories) on {', '.join(a.cores)}"
          f"{'' if all(c.isdigit() for c in a.cores) else f' ({refused} too large for a board, refused)'}: "
          f"{'all agree' if not bad else f'{bad} differ'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
