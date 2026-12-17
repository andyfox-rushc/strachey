"""Differential test of the C++ front end against the prototype (the oracle).

    python3 tests/m3/fuzz.py STRACHEY_BINARY [--count N] [--seed S] [--keep DIR]

Generates random Strachey programs (types, constants, functions, processes with registers,
lets, ifs, lets-in, conversions, case, machines with transitions or state tables, inlined
instances and systems). Many are ill-typed on purpose. For each, the prototype's verdict
(the graph text, or the error message) must equal the C++ front end's, byte for byte.
"""
import argparse
import os
import random
import subprocess
import sys
import tempfile

root = os.path.join(os.path.dirname(os.path.abspath(__file__)), "..", "..", "strachey-0.1")
sys.path.insert(0, root)
from strachey import elab, graph  # noqa: E402


class Gen:
    def __init__(self, rng):
        self.r = rng
        self.enums = {}
        self.consts = []
        self.fns = []        # (name, [param types or None], ret or None, kind)

    def pick(self, xs):
        return self.r.choice(xs)

    def int_ty(self):
        lo = self.r.randint(-20, 20)
        return f"Int[{lo}..{lo + self.r.randint(0, 40)}]"

    def ty(self):
        k = self.r.random()
        if k < 0.45:
            return self.int_ty()
        if k < 0.65:
            return "Bool"
        if k < 0.85:
            return f"Mod[{self.pick([2, 3, 5, 7, 12, 16])}]"
        if self.enums:
            return self.pick(sorted(self.enums))
        return "Bool"

    def lit(self, ty):
        if ty == "Bool":
            return self.pick(["true", "false"])
        if ty.startswith("Int["):
            lo, hi = ty[4:-1].split("..")
            return str(self.r.randint(int(lo), int(hi)))
        if ty.startswith("Mod["):
            return str(self.r.randint(0, int(ty[4:-1]) - 1))
        return f"{ty}.{self.pick(self.enums[ty])}"

    def expr(self, ty, names, d):
        """An expression meant to have type ty (not always well typed)."""
        same = [n for n, t in names if t == ty]
        r = self.r.random()
        if d <= 0 or r < 0.2:
            if same and self.r.random() < 0.7:
                return self.pick(same)
            if ty.startswith("Int") and self.consts and self.r.random() < 0.2:
                return self.pick(self.consts)
            v = self.lit(ty)
            return f"({v})" if v.startswith("-") else v
        sub = lambda t=ty: self.expr(t, names, d - 1)
        if r < 0.3:
            return f"(if {self.expr('Bool', names, d - 1)} then {sub()} else {sub()})"
        if r < 0.36:
            v = f"v{self.r.randint(0, 99)}"
            t = self.ty()
            return f"(let {v} = {self.expr(t, names, d - 1)} in {self.expr(ty, names + [(v, t)], d - 1)})"
        if r < 0.42 and self.fns:
            f = self.pick(self.fns)
            return f"{f[0]}({', '.join(self.expr(p or self.ty(), names, d - 1) for p in f[1])})"
        if r < 0.47:
            t = self.ty()
            alts = [self.lit(t) for _ in range(self.r.randint(1, 3))]
            alts = [f"({a})" if a.startswith("-") else a for a in alts]
            arms = ", ".join(f"{a} -> {sub()}" for a in alts)
            tail = f", _ -> {sub()}" if self.r.random() < 0.7 else ""
            scr = [n for n, nt in names if nt == t] or [self.lit(t).lstrip("-")]
            return f"(case {self.pick(scr)} of {{ {arms}{tail} }})"
        if ty == "Bool":
            k = self.r.random()
            if k < 0.3:
                return f"({sub()} {self.pick(['and', 'or', 'xor'])} {sub()})"
            if k < 0.4:
                return f"not ({sub()})"
            t = self.ty()
            op = self.pick(["==", "!=", "<", "<=", ">", ">="] if t.startswith("Int") else ["==", "!="])
            return f"({self.expr(t, names, d - 1)} {op} {self.expr(t, names, d - 1)})"
        if ty.startswith("Int"):
            k = self.r.random()
            it = self.int_ty()
            if k < 0.35:
                return f"({self.expr(it, names, d - 1)} {self.pick(['+', '-', '*'])} {self.expr(it, names, d - 1)})"
            if k < 0.45:
                return f"({self.expr(it, names, d - 1)} {self.pick(['/', '%'])} {self.pick(['3', '7', self.expr(it, names, d - 1)])})"
            if k < 0.55:
                return f"{self.pick(['min', 'max'])}({self.expr(it, names, d - 1)}, {self.expr(it, names, d - 1)})"
            if k < 0.6:
                return f"abs({self.expr(it, names, d - 1)})"
            if k < 0.65:
                return f"-({self.expr(it, names, d - 1)})"
            if k < 0.72:
                m = self.pick([2, 3, 5, 7, 12, 16])
                return f"val(wrap<Mod[{m}]>({self.expr(it, names, d - 1)}))"
            if k < 0.9:
                return f"{self.pick(['wrap', 'sat', 'narrow'])}<{ty}>({self.expr(it, names, d - 1)})"
            return f"{self.pick(['2', '3'])} ^ {self.pick(['2', '3'])}"
        if ty.startswith("Mod"):
            k = self.r.random()
            if k < 0.5:
                return f"({sub()} {self.pick(['+', '-', '*'])} {self.pick([sub(), self.expr(self.int_ty(), names, d - 1)])})"
            if k < 0.6:
                return f"-({sub()})"
            return f"wrap<{ty}>({self.expr(self.pick([self.int_ty(), 'Mod[' + str(self.pick([4, 6, 12, 16, 21])) + ']']), names, d - 1)})"
        return sub()

    def fit(self, ty, names, d):
        """An expression of type ty, usually made to fit (Int ranges by a conversion)."""
        e = self.expr(ty, names, d)
        if ty.startswith("Int") and self.r.random() < 0.8:
            return f"{self.pick(['sat', 'wrap', 'sat', 'narrow'])}<{ty}>({e})"
        return e

    def proc(self, name, procs, depth):
        ins = [(f"i{k}", self.ty()) for k in range(self.r.randint(0, 3))]
        outs = [(f"o{k}", self.ty()) for k in range(self.r.randint(1, 3))]
        regs = [(f"r{k}", self.ty()) for k in range(self.r.randint(0, 3))]
        names = ins + regs
        body = []
        for n, t in regs:
            body.append(f"  reg {n}: {t} = {self.lit(t)}")
        lets = []
        for k in range(self.r.randint(0, 3)):
            t = self.ty()
            body.append(f"  let l{k} = {self.expr(t, names + lets, depth)}")
            lets.append((f"l{k}", t))
        names = names + lets
        insts = []
        if procs and self.r.random() < 0.4:
            sp, sins, souts = self.pick(procs)
            args = ", ".join(self.expr(t, names, 2) for _, t in sins)
            body.append(f"  inst u = {sp}({args})")
            insts = [(f"u.{o}", t) for o, t in souts]
        names = names + insts
        for n, t in regs:
            if self.r.random() < 0.85:
                body.append(f"  next {n} = {self.fit(t, names, depth)}")
        for n, t in outs:
            body.append(f"  {n} = {self.fit(t, names, depth)}")
        if self.r.random() < 0.4:
            body.append(f"  assert a0: {self.expr('Bool', names, depth)}")
        if self.r.random() < 0.15:
            body.append(f"  assume {self.expr('Bool', names, 2)}")
        sig = lambda ps: ", ".join(f"{n}: {t}" for n, t in ps)
        src = f"proc {name}({sig(ins)}) -> ({sig(outs)}) {{\n" + "\n".join(body) + "\n}\n"
        return src, (name, ins, outs)

    def machine(self, name):
        states = [f"S{k}" for k in range(self.r.randint(2, 5))]
        ins = [(f"i{k}", self.pick(["Bool", "Int[0..2]"])) for k in range(self.r.randint(1, 2))]
        body = [f"  state {', '.join(states)}"]
        if self.r.random() < 0.5:
            for _ in range(self.r.randint(1, 6)):
                src = self.pick(states + ["_"])
                cond = f" when {self.expr('Bool', ins, 2)}" if self.r.random() < 0.8 else ""
                body.append(f"  {src} -> {self.pick(states)}{cond}")
        else:
            used = ins[:self.r.randint(1, len(ins))]
            cols = 1
            for _, t in used:
                cols *= 2 if t == "Bool" else 3
            hdr = used[0][0] if len(used) == 1 else "(" + ", ".join(n for n, _ in used) + ")"
            body.append(f"  table {hdr} {{")
            for s in states:
                body.append(f"    {s}: {', '.join(self.pick(states) for _ in range(cols))}")
            body.append("  }")
        body.append(f"  o = state == {self.pick(states)} or {self.pick(states)} == state")
        sig = ", ".join(f"{n}: {t}" for n, t in ins)
        return f"machine {name}({sig}) -> (o: Bool) {{\n" + "\n".join(body) + "\n}\n"

    def program(self):
        out = []
        for k in range(self.r.randint(0, 2)):
            ms = [f"E{k}m{j}" for j in range(self.r.randint(1, 4))]
            self.enums[f"E{k}"] = ms
            out.append(f"enum E{k} {{ {', '.join(ms)} }}")
        for k in range(self.r.randint(0, 2)):
            out.append(f"const C{k} = {self.r.randint(-5, 9)} {self.pick(['+', '*', '-'])} {self.r.randint(1, 4)}")
            self.consts.append(f"C{k}")
        if self.r.random() < 0.3:
            out.append(f"type T0 = {self.int_ty()}")
        for k in range(self.r.randint(0, 2)):
            ps = [self.pick([self.ty(), None]) for _ in range(self.r.randint(1, 2))]
            ret = self.pick([self.ty(), None])
            pnames = [(f"p{j}", t or "Bool") for j, t in enumerate(ps)]
            body = self.expr(ret or pnames[0][1], pnames, 2)
            params = ", ".join(f"p{j}: {t}" if t else f"p{j}" for j, t in enumerate(ps))
            out.append(f"fn f{k}({params}){' -> ' + ret if ret else ''} = {body}")
            self.fns.append((f"f{k}", ps, ret))
        procs = []
        if self.r.random() < 0.3:
            out.append(self.machine("m0"))
            procs.append(("m0", [], [("o", "Bool")]))   # used as an instance only with no args
            procs.pop()
        for k in range(self.r.randint(1, 3)):
            src, sig = self.proc(f"p{k}", procs, 3)
            out.append(src)
            procs.append(sig)
        top = procs[-1][0]
        if self.r.random() < 0.35:
            # a system: instances linked through registered outputs, or inputs
            sp, sins, souts = procs[-1]
            sys_ins = [(f"x{k}", t) for k, (_, t) in enumerate(sins)]
            lines = []
            for j in range(self.r.randint(1, 3)):
                args = []
                for k, (_, t) in enumerate(sins):
                    srcs = [f"x{k}"] + [f"c{jj}.{o}" for jj in range(j + 1) for o, ot in souts if ot == t]
                    args.append(self.pick(srcs))
                lines.append(f"  inst c{j} = {sp}({', '.join(args)})")
            o, ot = souts[0]
            lines.append(f"  y = c0.{o}")
            sig = ", ".join(f"{n}: {t}" for n, t in sys_ins)
            out.append(f"system top({sig}) -> (y: {ot}) {{\n" + "\n".join(lines) + "\n}\n")
            top = None
        return "\n".join(out) + "\n", top


def oracle(src, top):
    try:
        return 0, graph.write_design(elab.elaborate(src, top))
    except RecursionError:
        return None, None
    except Exception as e:  # noqa: BLE001
        return 1, str(e)


def main():
    ap = argparse.ArgumentParser()
    ap.add_argument("binary")
    ap.add_argument("--count", type=int, default=500)
    ap.add_argument("--seed", type=int, default=1)
    ap.add_argument("--keep")
    a = ap.parse_args()
    tmp = a.keep or tempfile.mkdtemp()
    os.makedirs(tmp, exist_ok=True)
    stats = {"graph": 0, "error": 0}
    bad = 0
    for k in range(a.count):
        src, top = Gen(random.Random(a.seed * 100003 + k)).program()
        rc, want = oracle(src, top)
        if rc is None:
            continue
        path = os.path.join(tmp, f"f{k}.strachey")
        open(path, "w").write(src)
        cmd = [a.binary, "sg", path] + (["--top", top] if top else [])
        p = subprocess.run(cmd, capture_output=True, text=True)
        got = p.stdout if p.returncode == 0 else p.stderr.strip().removeprefix("strachey: ")
        if rc == 1:
            want = want.strip()
        if (p.returncode == 0) != (rc == 0) or got != want:
            bad += 1
            if bad <= 5:
                print(f"DIFF {path}\n  prototype: {want[:300]!r}\n  C++:       {got[:300]!r}")
        else:
            os.remove(path)
        stats["graph" if rc == 0 else "error"] += 1
    total = stats["graph"] + stats["error"]
    print(f"front-end fuzz: {total} programs ({stats['graph']} graphs, {stats['error']} errors): "
          f"{'all agree' if not bad else f'{bad} differ'}")
    return 1 if bad else 0


if __name__ == "__main__":
    sys.exit(main())
