"""Differential test of range recovery (--ranges) and process splitting (split), on random
processes in the style of a translated HDL design.

    python3 tests/m7/ranges_fuzz.py [--binary B] [--count N] [--seed S] [--sim DIR] [--keep DIR]

Each program is a process over Bits[n] words, as `strachey verilog` writes them: counters that
wrap at an arbitrary limit, one-hot and sparse state machines, accumulators under constant
masks, shift registers, registers that never leave their reset value, a memory with a
data-dependent write, and outputs that are random expressions over all of these. Each is
compiled plainly, with --ranges, with --ranges --encode --tabulate, and split into pieces
(strachey split --pieces 3); every version must give the same checksum on the host. With
--sim, every fourth program's ranged and split images also run on the engine RTL
(engine_sim_ac701: the AC701's sizes, 4 cores; the loader splits there too).
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile

here = os.path.dirname(os.path.abspath(__file__))


class Gen:
    def __init__(self, r):
        self.r = r
        self.leaves = {}   # width -> names

    def add(self, name, w):
        self.leaves.setdefault(w, []).append(name)

    def const(self, w):
        return f"wrap<Bits[{w}]>({self.r.randint(0, (1 << w) - 1)})"

    def cond(self, d):
        r = self.r
        ws = list(self.leaves)
        w = r.choice(ws)
        k = r.random()
        if k < 0.35:
            return f"val({self.expr(w, d)}) == {r.randint(0, (1 << w) - 1)}"
        if k < 0.6:
            return f"val({self.expr(w, d)}) < val({self.expr(w, d)})"
        if k < 0.85:
            return f"{r.choice(self.leaves[w])}[{r.randint(0, w - 1)}]"
        return f"({self.cond(d - 1)} and not ({self.cond(d - 1)}))" if d > 0 else "true"

    def expr(self, w, d):
        r = self.r
        if d <= 0 or r.random() < 0.25:
            if w in self.leaves and r.random() < 0.8:
                return r.choice(self.leaves[w])
            wider = [v for v in self.leaves if v > w]
            if wider and r.random() < 0.5:
                v = r.choice(wider)
                lo = r.randint(0, v - w)
                return f"{r.choice(self.leaves[v])}[{lo + w - 1}..{lo}]"
            return self.const(w)
        k = r.random()
        if k < 0.35:
            op = r.choice(["+", "-", "&", "|", "xor"])
            return f"({self.expr(w, d - 1)} {op} {self.expr(w, d - 1)})"
        if k < 0.45:
            return f"~{self.expr(w, d - 1)}"
        if k < 0.6 and w >= 2:
            a = r.randint(1, w - 1)
            return f"cat({self.expr(w - a, d - 1)}, {self.expr(a, d - 1)})"
        if k < 0.85:
            return f"(if {self.cond(d - 1)} then {self.expr(w, d - 1)} else {self.expr(w, d - 1)})"
        return f"({self.expr(w, d - 1)} & {self.const(w)})"


def program(r):
    g = Gen(r)
    ins = []
    for i in range(r.randint(1, 3)):
        w = r.choice([1, 2, 4, 8])
        ins.append((f"i{i}", w))
        g.add(f"i{i}", w)
    regs, nexts, lets = [], [], []
    nreg = r.randint(3, 8)
    kinds = [r.choice(["count", "onehot", "sparse", "mask", "shift", "stuck", "free"]) for _ in range(nreg)]
    for j, kind in enumerate(kinds):
        w = r.choice([3, 4, 6, 8]) if kind != "onehot" else r.choice([4, 6, 8])
        name = f"r{j}"
        if kind == "onehot":
            regs.append((name, w, 1))
        elif kind == "sparse":
            regs.append((name, w, 0))
        else:
            regs.append((name, w, r.randint(0, (1 << w) - 1) if kind == "free" else 0))
        g.add(name, w)
    mem = r.random() < 0.4
    maddr = g.expr(3, 1) if mem else None   # before m_rd is a leaf: no cycle through the read
    if mem:
        g.add("m_rd", 8)
    for j, kind in enumerate(kinds):
        name, w, _ = regs[j]
        c = g.cond(1)
        if kind == "count":
            lim = r.randint(1, (1 << w) - 2)
            nexts.append((name, f"(if val({name}) == {lim} then wrap<Bits[{w}]>(0) else (if {c} then {name} + wrap<Bits[{w}]>(1) else {name}))"))
        elif kind == "onehot":   # rotate the hot bit, or jump to a fixed state
            st = 1 << r.randint(0, w - 1)
            nexts.append((name, f"(if {c} then cat({name}[{w - 2}..0], {name}[{w - 1}..{w - 1}]) else (if {g.cond(1)} then wrap<Bits[{w}]>({st}) else {name}))"))
        elif kind == "sparse":
            vals = sorted(r.sample(range(1 << w), r.randint(2, 5)))
            arms = f"wrap<Bits[{w}]>({vals[0]})"
            for v in vals[1:]:
                arms = f"(if {g.cond(1)} then wrap<Bits[{w}]>({v}) else {arms})"
            nexts.append((name, f"(if {c} then {arms} else {name})"))
        elif kind == "mask":
            m = r.randint(0, (1 << w) - 1)
            nexts.append((name, f"(({name} + {g.expr(w, 2)}) & wrap<Bits[{w}]>({m}))"))
        elif kind == "shift":
            nexts.append((name, f"cat({name}[{w - 2}..0], (if {c} then wrap<Bits[1]>(1) else wrap<Bits[1]>(0)))"))
        elif kind == "stuck":
            nexts.append((name, f"(if {name}[0] then {g.expr(w, 2)} else {name})"))
        else:
            nexts.append((name, g.expr(w, 3)))
    outs = []
    for k in range(r.randint(1, 3)):
        w = r.choice([1, 4, 8])
        outs.append((f"o{k}", w, g.expr(w, 3)))
    src = [f"proc p({', '.join(f'{n}: Bits[{w}]' for n, w in ins)})",
           f"    -> ({', '.join(f'{n}: Bits[{w}]' for n, w, _ in outs)}) {{"]
    for n, w, v in regs:
        src.append(f"  reg {n}: Bits[{w}] = {v}")
    if mem:
        init = ", ".join(str(r.randint(0, 3)) for _ in range(8))
        src.append(f"  mem m: Bits[8][8] = [{init}]")
        src.append(f"  let m_rd = m[val({maddr})]")
    for n, e in nexts:
        src.append(f"  next {n} = {e}")
    if mem:
        src.append(f"  write m[val({g.expr(3, 1)})] = (m_rd & wrap<Bits[8]>(15)) + wrap<Bits[8]>(1) when {g.cond(1)}")
    for n, w, e in outs:
        src.append(f"  {n} = {e}")
    src.append("}")
    src.append(f"system top({', '.join(f'{n}: Bits[{w}]' for n, w in ins)}) -> "
               f"({', '.join(f'{n}: Bits[{w}]' for n, w, _ in outs)}) {{")
    src.append(f"  inst u = p({', '.join(n for n, _ in ins)})")
    for n, _, _ in outs:
        src.append(f"  {n} = u.{n}")
    src.append("}")
    return "\n".join(src) + "\n"


def result(cmd):
    p = subprocess.run(cmd, capture_output=True, text=True)
    for line in (p.stdout + p.stderr).splitlines():
        if line.startswith("checksum "):
            return line.split("  ticks=")[0]
        if "FAILED at tick" in line:
            return line[line.index("FAILED"):].split(":")[0]
    return f"rc={p.returncode} {(p.stdout + p.stderr).strip()[-300:]}"


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("--binary", default=os.path.join(here, "..", "..", "cpp", "build", "strachey"))
    ap.add_argument("--count", type=int, default=200)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--sim")
    ap.add_argument("--keep")
    a = ap.parse_args()
    B = a.binary
    tmp = a.keep or tempfile.mkdtemp()
    os.makedirs(tmp, exist_ok=True)
    bad = ran = rejected = changed = engine = 0
    narrowed = symbolic = 0
    for k in range(a.count):
        rng = random.Random(a.seed * 100003 + k)
        path = os.path.join(tmp, f"g{k}.strachey")
        open(path, "w").write(program(rng))
        base = path[:-9]
        p = subprocess.run([B, "compile", path, "-o", base + ".sti"], capture_output=True, text=True)
        if p.returncode != 0:
            rejected += 1
            if rejected <= 3:
                print(f"rejected by the front end: {path}: {p.stderr.strip()[:300]}")
            continue
        ran += 1
        args = ["--ticks", "300", "--lanes", "2", "--seed", str(k), "--check"]
        want = result([B, "run", base + ".sti"] + args)
        got = {}
        for tag, opts in (("ranges", ["--ranges"]), ("ranges+encode+tabulate", ["--ranges", "--encode", "--tabulate"])):
            q = subprocess.run([B, "compile", path, "-o", f"{base}_{tag}.sti"] + opts, capture_output=True, text=True)
            got[tag] = result([B, "run", f"{base}_{tag}.sti"] + args) if q.returncode == 0 else f"compile: {q.stderr.strip()[:300]}"
            if tag == "ranges":
                n = q.stderr.count("-> int")
                y = q.stderr.count("-> enum")
                narrowed += n
                symbolic += y
                changed += 1 if n + y else 0
        q = subprocess.run([B, "split", base + "_ranges.sti", "--pieces", "3", "-o", base + "_split.sti"],
                           capture_output=True, text=True)
        got["split"] = result([B, "run", base + "_split.sti"] + args) if q.returncode == 0 else f"split: {q.stderr.strip()[:300]}"
        if a.sim and k % 4 == 0:
            engine += 1
            for tag in ("ranges", "split"):
                got["engine " + tag] = result([os.path.join(a.sim, "engine_sim_ac701"), f"{base}_{tag}.sti",
                                               "--ticks", "300", "--lanes", "2", "--seed", str(k), "--pieces", "4"])
        diffs = {t: v for t, v in got.items() if v != want}
        if diffs:
            bad += 1
            if bad <= 5:
                print(f"DIFF {path}\n  plain: {want}\n" + "".join(f"  {t}: {v}\n" for t, v in diffs.items()))
        elif not a.keep:
            for f in os.listdir(tmp):
                if f.startswith(f"g{k}.") or f.startswith(f"g{k}_"):
                    os.remove(os.path.join(tmp, f))
    print(f"ranges/split fuzz: {ran} programs ({changed} changed by range recovery: {narrowed} registers narrowed, "
          f"{symbolic} made symbols; {rejected} rejected by the "
          f"front end; {engine} also on the engine RTL): {'all agree' if not bad else f'{bad} differ'}")
    return 1 if bad or ran == 0 else 0


if __name__ == "__main__":
    sys.exit(main())
