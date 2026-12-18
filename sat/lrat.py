#!/usr/bin/env python3
"""lrat.py: turn a Strachey SAT design's word stream into an answer and a certificate (M8).

Input: the CNF, and the design's words (cnf2strachey.py documents them): either a file of
integers, one per line, as `strachey sat` writes them, or `strachey run --trace` output, from
which the nonzero `w=` values are taken.

* SAT: the model is checked against every clause of the CNF here (a model is its own
  certificate), and written as a DIMACS `v` line.
* UNSAT: an LRAT proof is written. The design emits, per learned clause, its literals and the
  clauses it used (conflict first, then reasons in reverse trail order) and the variables of
  level 0 it met; this program numbers the clauses, puts the hints in propagation order
  (level-0 units first, then reasons in trail order, the conflict last), and derives a unit
  clause for every variable the design fixed at level 0. Nothing here is trusted: the proof
  is checked against the CNF by Lean's verified LRAT checker (formal/StracheyLrat.lean),
  or, for quick tests, by --check.

usage: lrat.py x.cnf words [-o x.lrat|x.model] [--check]
exit status: 10 SAT, 20 UNSAT (as SAT solvers do), 0 unknown, 1 error
"""
import argparse
import re
import sys

sys.path.insert(0, __import__("os").path.dirname(__file__))
from cnf2strachey import parse_dimacs  # noqa: E402


def read_words(path):
    words = []
    text = open(path).read()
    lines = text.split("\n")
    if lines and lines[-1] != "":
        lines = lines[:-1]      # an unfinished last line: the run was stopped while writing it
    for line in lines:
        if "w=" in line:
            m = re.search(r"\bw=(-?\d+)", line)
            if m and int(m.group(1)) != 0:
                words.append(int(m.group(1)))
        else:
            s = line.strip()
            if s and re.fullmatch(r"-?\d+", s) and int(s) != 0:
                words.append(int(s))
    return words


def convert(nv, clauses, words):
    N = max(nv, 1)
    Md = len(clauses)
    lits = {k: list(dict.fromkeys(c)) for k, c in enumerate(clauses, 1)}   # proof id -> literals
    idmap = {k: k for k in lits}           # the design's id -> LRAT id
    uid = {}                               # variable fixed at level 0 -> its unit clause's LRAT id
    nxt = Md + 1
    out = []
    hints, zvars, cl = [], [], []
    model = None
    result = "unknown"

    def internal(l):
        return l // 2 if l % 2 == 0 else -(l // 2)

    for w in words:
        kind, val = w % 16, w // 16
        if kind == 1:
            hints.append(val)
        elif kind == 2:
            zvars.append(val)
        elif kind == 3:
            cl.append(val)
        elif kind in (4, 7):
            units = []
            for v in zvars:
                if v not in uid:
                    raise ValueError(f"variable {v} used at level 0 without a unit")
                if uid[v] not in units:
                    units.append(uid[v])
            hs = units + [idmap[h] for h in reversed(hints)]
            if kind == 4:
                out.append(f"{nxt} {' '.join(map(str, cl))} 0 {' '.join(map(str, hs))} 0")
                idmap[val] = nxt
                lits[val] = list(cl)
                if len(cl) == 1:
                    uid[abs(cl[0])] = nxt
                nxt += 1
            else:
                out.append(f"{nxt} 0 {' '.join(map(str, hs))} 0")
                nxt += 1
                result = "unsat"
            hints, zvars, cl = [], [], []
        elif kind == 5:
            hid, l = divmod(val, 2 * N + 2)
            lit = internal(l)
            rc = lits[hid]
            hs = []
            for y in rc:
                if y != lit:
                    if abs(y) not in uid:
                        raise ValueError(f"clause {hid} implied {lit} but {y} has no unit")
                    if uid[abs(y)] not in hs:
                        hs.append(uid[abs(y)])
            if abs(lit) not in uid:
                out.append(f"{nxt} {lit} 0 {' '.join(map(str, hs + [idmap[hid]]))} 0")
                uid[abs(lit)] = nxt
                nxt += 1
        elif kind == 6:
            out.append(f"{nxt - 1} d {idmap[val]} 0")
        elif kind == 8:
            model = (model or []) + [val]
            if len(model) == N:
                result = "sat"
        elif kind == 9:
            result = "unknown"
        else:
            raise ValueError(f"bad word {w}")
    return result, out, model


def check_model(clauses, model):
    true = set(model)
    return all(any(x in true for x in c) for c in clauses)


def check_lrat(clauses, proof):
    """A plain RUP checker, for tests only (the trusted checker is Lean's)."""
    db = {k: list(c) for k, c in enumerate(clauses, 1)}
    empty = False
    for line in proof:
        f = list(map(int, line.split()[1:])) if " d " not in line else None
        if f is None:
            for i in map(int, line.split()[2:-1]):
                db.pop(i, None)
            continue
        cid = int(line.split()[0])
        z = f.index(0)
        c, hs = f[:z], f[z + 1:-1]
        asg = {-x for x in c}
        ok = False
        for h in hs:
            unk = [x for x in db[h] if -x not in asg]
            if any(x in asg for x in unk):
                return False, f"hint {h} satisfied in clause {cid}"
            if not unk:
                ok = True
                break
            if len(unk) > 1:
                return False, f"hint {h} not unit in clause {cid}"
            asg.add(unk[0])
        if not ok:
            return False, f"clause {cid}: no conflict"
        db[cid] = c
        empty = empty or not c
    return empty, "ok" if empty else "no empty clause"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cnf")
    ap.add_argument("words")
    ap.add_argument("-o", "--out", help="the LRAT proof (UNSAT) or the model (SAT)")
    ap.add_argument("--check", action="store_true", help="also check the proof here (tests)")
    a = ap.parse_args()
    nv, clauses = parse_dimacs(open(a.cnf).read())
    result, proof, model = convert(nv, clauses, read_words(a.words))
    if result == "sat":
        if not check_model(clauses, model):
            print("s ERROR: the model does not satisfy the CNF")
            return 1
        print("s SATISFIABLE")
        print("v " + " ".join(map(str, model)) + " 0")
        if a.out:
            open(a.out, "w").write("v " + " ".join(map(str, model)) + " 0\n")
        return 10
    if result == "unsat":
        if a.out:
            open(a.out, "w").write("\n".join(proof) + "\n")
        print(f"s UNSATISFIABLE  ({len(proof)} proof lines{', written to ' + a.out if a.out else ''})")
        if a.check:
            ok, why = check_lrat(clauses, proof)
            print(f"c python RUP check: {why}")
            if not ok:
                return 1
        return 20
    print("s UNKNOWN")
    return 0


if __name__ == "__main__":
    sys.exit(main())
