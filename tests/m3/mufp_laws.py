"""Sources for tests/m3/mufp.sh: each μFP law of formal/Strachey/Mu.lean as a checker process.

Both sides of a law are circuits; the checker feeds them the same inputs and asserts that
their outputs agree at every tick. Z3 (`strachey prove`) then proves the assert for all input
sequences. The components are stateful where the law allows it, and every register is
observable, so the agreement is inductive.
"""
import subprocess
import sys

COMPONENTS = """
type S = Int[0..7]
-- linear arithmetic mod 8 with odd coefficients, so every register shows in the outputs
proc f(x: S, y: S) -> (u: S, v: S) {
  reg r: S = 3
  next r = wrap<S>(r + x)
  u = wrap<S>(x + r)
  v = wrap<S>(y + 2 * r)
}
proc g(u: S, v: S) -> (p: S, q: S) {
  p = wrap<S>(u + 3)
  q = wrap<S>(v + u)
}
proc h(p: S, q: S) -> (o: S, o2: S) {
  reg t: S = 0
  next t = p
  o = t
  o2 = wrap<S>(p + 2 * q)
}
proc inc(v: S) -> (w: S) {
  w = wrap<S>(v + 1)
}
proc inc2(a: S) -> (b: S) {
  b = wrap<S>(a * 3 + 1)
}
proc cell(c: S, x: S) -> (y: S, c2: S) {
  y = wrap<S>(c + x)
  c2 = wrap<S>(c * x + 1)
}
"""

# name: (left, right, inputs, outputs, holds)
LAWS = {
    "seq_assoc":          ("(f ; g) ; h", "f ; (g ; h)", ["x", "y"], 2, True),
    "vmap_lane":          ("map(1, f ; g)", "f ; g", ["x", "y"], 2, True),
    "par_seq_interchange": ("(f || inc2) ; (g || inc2)", "(f ; g) || (inc2 ; inc2)", ["x", "y", "a"], 3, True),
    "vmap_fusion":        ("map(2, f) ; map(2, g)", "map(2, f ; g)", ["x_0", "x_1", "y_0", "y_1"], 4, True),
    "retime":             ("inc ; delay<S>(4)", "delay<S>(3) ; inc", ["v"], 1, True),
    "col_add":            ("col(5, inc)", "col(2, inc) ; col(3, inc)", ["v"], 1, True),
    "row_append":         ("row(3, cell)", "row3_split", ["c", "x_0", "x_1", "x_2"], 4, True),
    # negative controls: false laws must fail
    "col_miscount":       ("col(5, inc)", "col(2, inc) ; col(2, inc)", ["v"], 1, False),
    "retime_wrong_init":  ("inc ; delay<S>(3)", "delay<S>(3) ; inc", ["v"], 1, False),
    "par_swapped":        ("(f || inc2) ; (g || inc2)", "(f ; g) || (inc2 ; inc)", ["x", "y", "a"], 3, False),
}

EXTRA = """
-- row(3, cell) split as row(1, cell) then row(2, cell), the carry passed between (row_append)
circuit row1 = row(1, cell)
circuit row2 = row(2, cell)
proc row3_split(c: S, x_0: S, x_1: S, x_2: S) -> (y_0: S, y_1: S, y_2: S, c2: S) {
  inst a = row1(c, x_0)
  inst b = row2(a.c2, x_1, x_2)
  y_0 = a.y_0
  y_1 = b.y_0
  y_2 = b.y_1
  c2 = b.c2
}
"""


def outputs(binary, path, top):
    """The output port names of `top`, in order, from the core graph."""
    out = subprocess.run([binary, "sg", path, "--top", top], capture_output=True, text=True, check=True).stdout
    names, inside = [], False
    for line in out.splitlines():
        if line.startswith("proc ") or line.startswith("system "):
            inside = line.startswith("proc ") and line.split()[1] == top
        elif inside and line.startswith("  out "):
            names.append(line.split()[1])
    return names


def source(binary, name, path):
    left, right, ins, nout, _ = LAWS[name]
    s = COMPONENTS + EXTRA + f"circuit lhs = {left}\ncircuit rhs = {right}\n"
    open(path, "w").write(s)
    lo, ro = outputs(binary, path, "lhs"), outputs(binary, path, "rhs")
    assert len(lo) == len(ro) == nout, (lo, ro)
    same = " and ".join(f"l.{a} == r.{b}" for a, b in zip(lo, ro))
    args = ", ".join(ins)
    s += f"proc law({', '.join(f'{i}: S' for i in ins)}) -> (ok: Bool) {{\n"
    s += f"  inst l = lhs({args})\n  inst r = rhs({args})\n"
    s += f"  assert same: {same}\n  ok = {same}\n}}\n"
    open(path, "w").write(s)


if __name__ == "__main__":
    if sys.argv[1] == "--list":
        for k, v in LAWS.items():
            print(k, "holds" if v[4] else "fails", f"{v[0]}  =  {v[1]}", sep="\t")
    else:
        source(sys.argv[1], sys.argv[2], sys.argv[3])
