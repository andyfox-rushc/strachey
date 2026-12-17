"""Generate a ring of N cells with K mixing rounds each (benchmark design).

    python3 examples/gen_ring.py N K > ring.strachey

Each cell reads its two neighbours' *registered* state, so the N cells are
independent within a tick and run in parallel on any number of threads.
"""
import sys

n, k = int(sys.argv[1]), int(sys.argv[2])
P = 65521
print(f"-- generated: ring of {n} cells, {k} rounds")
print(f"type W = Mod[{P}]\ntype Byte = Int[0..255]\n")
print("proc cell(l: W, r: W, x: Byte) -> (s: W) {")
print(f"  reg a: W = 1\n  reg h: Int[0..65535] = 0")
prev = "a"
for i in range(k):
    print(f"  let t{i} = {prev} * {31 + 2 * i} + l * {7 + i} + r + x")
    prev = f"t{i}"
print(f"  next a = {prev}")
print(f"  next h = wrap<Int[0..65535]>(h * 5 + val({prev}) + (if val(a) > 30000 then 1 else 0))")
print("  s = a\n}\n")
print(f"system ring(x: Byte) -> (s0: W) {{")
for i in range(n):
    print(f"  inst c{i} = cell(c{(i - 1) % n}.s, c{(i + 1) % n}.s, x)")
print("  s0 = c0.s\n}")
