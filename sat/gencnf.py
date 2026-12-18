#!/usr/bin/env python3
"""gencnf.py: small DIMACS benchmarks for the M8 tests.

  gencnf.py rand N M SEED out.cnf     random 3-SAT: M clauses over N variables
                                      (M = 4.26 N is the hard region, about half unsatisfiable)
  gencnf.py php P H out.cnf           pigeonhole: P pigeons in H holes (unsatisfiable when P > H)
"""
import random
import sys


def rand3(n, m, seed):
    r = random.Random(seed)
    cl = []
    for _ in range(m):
        vs = r.sample(range(1, n + 1), 3)
        cl.append([v if r.random() < 0.5 else -v for v in vs])
    return n, cl


def php(p, h):
    def v(i, j):
        return i * h + j + 1
    cl = [[v(i, j) for j in range(h)] for i in range(p)]
    for j in range(h):
        for a in range(p):
            for b in range(a + 1, p):
                cl.append([-v(a, j), -v(b, j)])
    return p * h, cl


def write(path, n, cl):
    with open(path, "w") as f:
        f.write(f"p cnf {n} {len(cl)}\n")
        for c in cl:
            f.write(" ".join(map(str, c)) + " 0\n")


if __name__ == "__main__":
    a = sys.argv[1:]
    if len(a) == 5 and a[0] == "rand":
        write(a[4], *rand3(int(a[1]), int(a[2]), int(a[3])))
    elif len(a) == 4 and a[0] == "php":
        write(a[3], *php(int(a[1]), int(a[2])))
    else:
        sys.exit(__doc__)
