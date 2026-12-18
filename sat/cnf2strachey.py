#!/usr/bin/env python3
"""cnf2strachey: compile a DIMACS CNF into a Strachey design that decides it (M8).

The design is MiniSat's CDCL search as a synchronous machine. Each tick is one step of it:

* The problem's clauses are compiled into logic. Every tick, every clause adds up the codes of
  its literals (false 1, unassigned 0, true -1) from a memory `lv` indexed by literal; a
  clause of k literals is unit or conflicting exactly when the sum is at least k - 1. A tree
  over all clauses picks the first such clause; its literals, read from a table, say which
  it is, and a unit clause's literal is assigned in the same tick: unit propagation of the
  whole problem, one implication per tick, with no watch lists.
* Learned clauses live in block RAM: a pool of literals and K slots (start, length, two
  watched literals, proof id, activity). Every tick each slot checks its two watches in
  parallel (the sum of their codes is at least 1); the first slot whose watch is false
  (and whose other watch is not true) is
  scanned one literal per tick for a new watch, as MiniSat's propagate does, and found unit
  or conflicting when there is none.
* Decisions: VSIDS. A max-tree over all variables picks the unassigned one of highest
  activity in one tick, with its saved phase (MiniSat's default, negative first).
* Conflicts: first-UIP analysis walking the trail backwards (MiniSat's analyze, without
  clause minimisation), activity bumps, backjumping with phase saving, Luby restarts
  (base 100 conflicts), and reduceDB at restarts: learned clauses below the mean activity,
  except binary ones, are deleted and the pool compacted.

Activities are integers: var_inc grows by 1/19 per conflict (MiniSat's decay 0.95), cla_inc
by 1/999 (0.999), and both are rescaled by 2^16 when they pass 2^30.

Every tick the design may emit one word `w` = kind + 16*value (0: nothing); sat/lrat.py
turns the stream into an LRAT proof (UNSAT) or a model (SAT). Kinds:
  1 HINT id    a clause used in the current derivation (conflict first, then reasons)
  2 ZVAR v     a variable assigned at level 0 used in the current derivation
  3 LIT l      a literal of the learned clause (DIMACS numbering)
  4 LEND id    end of a learned clause; id is its proof id
  5 ZPROP      id*(2N+2) + lit: at level 0, clause id implied literal lit (internal numbering)
  6 DEL id     a learned clause deleted by reduceDB
  7 EMPTY      the empty clause: UNSAT (its hints are the HINT/ZVAR words since the last LEND)
  8 MODEL l    one literal of the model (SAT)
  9 UNKNOWN    out of learned-clause space
Proof ids: problem clause k of the DIMACS file is k (from 1); learned clause n (from 0) is
Mdimacs + 1 + n. The words also go into a ring buffer `ring` (R words, `pw` counts them) so
that a host can drain them from an engine between chunks of ticks.

Output `status`: 0 searching, 1 SAT, 2 UNSAT, 3 unknown. The asserts `not_sat`, `not_unsat`
and `not_unknown` fail the tick after the answer is known, so `strachey run` (host, oracle,
simulator or board) stops there and names the answer.

usage: cnf2strachey.py x.cnf [-o x.strachey] [--slots K] [--pool P] [--ring R]
"""
import argparse
import sys


def parse_dimacs(text):
    nv, clauses, cur = 0, [], []
    header = None
    for line in text.splitlines():
        s = line.strip()
        if not s or s[0] in 'c%':
            if s.startswith('%'):
                break
            continue
        if s[0] == 'p':
            f = s.split()
            header = (int(f[2]), int(f[3]))
            nv = header[0]
            continue
        for tok in s.split():
            x = int(tok)
            if x == 0:
                clauses.append(cur)
                cur = []
            else:
                cur.append(x)
                nv = max(nv, abs(x))
    if cur:
        clauses.append(cur)
    return nv, clauses


def first(lines, flags, prefix):
    """The first true flag: (found, index). Indexes are relative to each subtree, so a node's
    type depends only on the sizes of its subtrees, not on where it is (the engine's type
    table is small)."""
    def rec(lo, n, path):
        if n == 1:
            return flags[lo], "0"
        a = 1 << ((n - 1).bit_length() - 1)          # the largest power of two below n
        fl, il = rec(lo, a, path + "l")
        fr, ir = rec(lo + a, n - a, path + "r")
        f, i = f"{prefix}f{path}", f"{prefix}i{path}"
        lines.append(f"  let {f} = {fl} or {fr}")
        lines.append(f"  let {i} = if {fl} then {il} else {ir} + {a}")
        return f, i
    return rec(0, len(flags), "_")


def argmax(lines, keys, prefix):
    """The largest key and its index (the lowest index on ties), with relative indexes."""
    def rec(lo, n, path):
        if n == 1:
            return keys[lo], "0"
        a = 1 << ((n - 1).bit_length() - 1)
        kl, il = rec(lo, a, path + "l")
        kr, ir = rec(lo + a, n - a, path + "r")
        c, k, i = f"{prefix}c{path}", f"{prefix}k{path}", f"{prefix}i{path}"
        lines.append(f"  let {c} = {kl} >= {kr}")
        lines.append(f"  let {k} = if {c} then {kl} else {kr}")
        lines.append(f"  let {i} = if {c} then {il} else {ir} + {a}")
        return k, i
    return rec(0, len(keys), "_")


def generate(nv, clauses, K, P, R, name="solver"):
    N = max(nv, 1)
    Md = len(clauses)
    # compiled clauses: duplicates removed, tautologies dropped (they are never unit or false)
    comp = []   # (dimacs index from 1, [internal literals])
    for k, c in enumerate(clauses, 1):
        lits = []
        for x in c:
            l = 2 * abs(x) + (1 if x < 0 else 0)
            if l not in lits:
                lits.append(l)
        if any((l ^ 1) in lits for l in lits):
            continue
        comp.append((k, lits))
    if not comp:   # no clause can ever fire: one dummy clause made of the constant-true literal 1
        comp.append((1, [1]))
    M = len(comp)
    W = max(1, max(len(l) for _, l in comp))
    P = max(P, N + 2)
    K = max(K, 1)
    IDN = 1 << 30
    IDMAX = Md + 1 + IDN
    VMAX, CMAX = 1 << 31, 1 << 31            # var_inc, cla_inc (rescaled past 2^30)
    AMAX, CAMAX = 1 << 40, 1 << 44           # variable and clause activities (saturating)
    VALMAX = max(IDMAX * (2 * N + 2) + 2 * N + 1, N)
    WMAX = 16 * VALMAX + 15
    WMIN = 16 * (-N)
    JM = max(N + 1, K, W)
    maxl0 = min(K, max(8, M // 3))
    L = []
    o = L.append
    o(f"-- Generated by sat/cnf2strachey.py: {nv} variables, {Md} clauses ({M} compiled, longest {W}),")
    o(f"-- {K} learned-clause slots, a pool of {P} literals, a ring of {R} proof words.")
    o(f"type Lit = Int[0..{2 * N + 1}]")
    o(f"type Var = Int[0..{N}]")
    o(f"type Ref = Int[0..{M + K}]")
    o(f"type Slot = Int[0..{K - 1}]")
    o(f"type PIdx = Int[0..{P - 1}]")
    o("type Code = Int[-1..1]")
    o(f"type Word = Int[{WMIN}..{WMAX}]")
    o(f"type Act = Int[0..{AMAX}]")
    o(f"type CAct = Int[0..{CAMAX}]")
    o(f"type Id = Int[0..{IDN}]")
    o("enum St { Prop, Conf, Ana, Walk, Emit, Lend, Back, Learn, Resc, Scan, Sum, Comp, Final, Fend, Model, Unk, Halt }")
    o(f"fn neg(l: Lit) -> Lit = wrap<Lit>(l + 1 - 2 * (l % 2))")
    o(f"fn dimacs(l: Lit) -> Int[{-N}..{N}] = if l % 2 == 0 then l / 2 else 0 - l / 2")
    o(f"proc {name}() -> (w: Word, status: Int[0..3], conflicts: Int[0..{1 << 40}]) {{")
    # ---- tables: the problem's clauses
    clit = []
    for _, lits in comp:
        clit += lits + [0] * (W - len(lits))       # padding: literal 0 is always false
    o(f"  table olen: Int[0..{W}][{M}] = [{', '.join(str(len(l)) for _, l in comp)}]")
    o(f"  table clit: Lit[{M * W}] = [{', '.join(map(str, clit))}]")
    o(f"  table opid: Int[1..{max(Md, 1)}][{M}] = [{', '.join(str(k) for k, _ in comp)}]")
    # ---- memories
    o(f"  mem lv: Code[{2 * N + 2}] = [1, -1{', 0' * (2 * N)}]   -- per literal: 0 unassigned, 1 false, -1 true")
    o(f"  mem lev: Var[{N + 1}] = 0")
    o(f"  mem rsn: Ref[{N + 1}] = 0")
    o(f"  mem act: Act[{N + 1}] = 0")
    o(f"  mem pha: Bool[{N + 1}] = true")
    o(f"  mem seen: Bool[{N + 1}] = false")
    o(f"  mem trl: Lit[{N}] = 0")
    o(f"  mem tlim: Int[0..{N}][{N + 1}] = 0")
    o(f"  mem pool: Lit[{P}] = 0")
    o(f"  mem sb: PIdx[{K}] = 0")
    o(f"  mem sl: Int[0..{N}][{K}] = 0")
    o(f"  mem wa: Lit[{K}] = 1")
    o(f"  mem wb: Lit[{K}] = 1")
    o(f"  mem sid: Id[{K}] = 0")
    o(f"  mem sact: CAct[{K}] = 0")
    o(f"  mem ring: Word[{R}] = 0")
    # ---- registers
    o("  reg st: St = St.Prop")
    o("  reg stat: Int[0..3] = 0")
    o(f"  reg dl: Var = 0")
    o(f"  reg tsz: Int[0..{N}] = 0")
    o(f"  reg cr: Ref = 0")
    o(f"  reg j: Int[0..{JM}] = 0")
    o(f"  reg pathc: Int[0..{N}] = 0")
    o(f"  reg pv: Var = 0")
    o(f"  reg ti: Int[0..{N}] = 0")
    o(f"  reg lsz: Int[1..{N + 1}] = 1")
    o(f"  reg ml: Var = 0")
    o(f"  reg mi: Int[0..{N}] = 1")
    o(f"  reg tl: Var = 0")
    o("  reg aft: Bool = false")
    o("  reg ss: Slot = 0")
    o(f"  reg nsl: Int[0..{K}] = 0")
    o(f"  reg pfree: Int[0..{P}] = 0")
    o(f"  reg nid: Id = 0")
    o(f"  reg vinc: Int[1..{VMAX}] = {1 << 16}")
    o(f"  reg cinc: Int[1..{CMAX}] = {1 << 20}")
    o("  reg rv: Bool = false")
    o("  reg rc: Bool = false")
    o(f"  reg crs: Int[0..{1 << 40}] = 0")
    o(f"  reg nconf: Int[0..{1 << 40}] = 0")
    o(f"  reg lu: Int[1..{1 << 31}] = 1")
    o(f"  reg lw: Int[1..{1 << 31}] = 1")
    o(f"  reg rlim: Int[1..{100 << 31}] = 100")
    o(f"  reg maxl: Int[1..{K}] = {maxl0}")
    o("  reg fred: Bool = false")
    o(f"  reg acc: Int[0..{K * CAMAX}] = 0")
    o(f"  reg thr: CAct = 0")
    o(f"  reg rs: Int[0..{K}] = 0")
    o(f"  reg ws: Int[0..{K}] = 0")
    o(f"  reg rj: Int[0..{N}] = 0")
    o(f"  reg rb: PIdx = 0")
    o(f"  reg wp: Int[0..{P}] = 0")
    o(f"  reg pw: Int[0..{1 << 48}] = 0")
    o("  let in_prop = st == St.Prop")
    # ---- the problem's clauses, all at once
    o("  -- compiled clauses: the first one that is unit or conflicting (sum >= length - 1: no")
    o("  -- literal true, at most one unassigned)")
    hf = []
    for c, (_, lits) in enumerate(comp):
        k = len(lits)
        sm = " + ".join(f"lv[{l}]" for l in lits) if lits else "0"
        o(f"  let h{c} = {sm} >= {k - 1}")
        hf.append(f"h{c}")
    fh, ih = first(L, hf, "th")
    o(f"  let ohit = {fh}")
    o(f"  let oc = sat<Int[0..{M - 1}]>({ih})")
    for i in range(W):
        o(f"  let ua{i} = clit[oc * {W} + {i}]")
    ul = f"ua{W - 1}"
    for i in range(W - 2, -1, -1):
        ul = f"(if lv[ua{i}] == 0 then ua{i} else {ul})"
    o(f"  let ulit = {ul}")
    o(f"  let osum = {' + '.join(f'lv[ua{i}]' for i in range(W))}")   # padding literal 0 is false
    o(f"  let oconf = ohit and osum == {W}")
    o("  let ounit = ohit and not oconf")
    # ---- learned clauses: two watches per slot, all slots at once
    o("  -- learned slots: a slot needs attention when a watch is false and the other is not true")
    nf = []
    for s_ in range(K):
        o(f"  let a{s_} = lv[wa[{s_}]]")
        o(f"  let b{s_} = lv[wb[{s_}]]")
        o(f"  let n{s_} = {s_} < nsl and a{s_} + b{s_} >= 1")
        nf.append(f"n{s_}")
    fs, is_ = first(L, nf, "ts")
    o(f"  let sneed = {fs}")
    o(f"  let sbest = {is_}")
    # ---- decisions
    o("  -- VSIDS: the unassigned variable of highest activity (lowest index on ties)")
    dk = []
    for v in range(1, N + 1):
        o(f"  let d{v} = if lv[{2 * v}] == 0 then act[{v}] + 1 else 0")
        dk.append(f"d{v}")
    kd, idd = argmax(L, dk, "td")
    o(f"  let dbest = {kd}")
    o(f"  let dvar = sat<Var>({idd} + 1)")
    o(f"  let dlit = wrap<Lit>(2 * dvar + (if pha[dvar] then 1 else 0))")
    # ---- control in Prop
    o(f"  let room = nsl < {K} and pfree + {N + 1} <= {P}")
    o("  let needred = fred or nsl >= maxl or not room")
    o("  let fix = in_prop and not oconf and not ounit and not sneed")
    o("  let restart = fix and dl > 0 and (crs >= rlim or needred)")
    o("  let reduce = fix and dl == 0 and needred and nsl > 0")
    o("  let decide = fix and not restart and not reduce")
    o("  let nomore = dbest == 0")
    # ---- the clause `cr` and its j-th literal
    o("  -- clause cr: a problem clause (cr < M) or a learned slot (cr - M)")
    o(f"  let iso = cr < {M}")
    o(f"  let coc = sat<Int[0..{M - 1}]>(cr)")
    o(f"  let csl = sat<Slot>(cr - {M})")
    o("  let clen = if iso then olen[coc] else sl[csl]")
    o(f"  let jw = sat<Int[0..{W - 1}]>(j)")
    o(f"  let clitj = if iso then clit[coc * {W} + jw] else pool[sat<PIdx>(sb[csl] + j)]")
    o(f"  let cid = if iso then opid[coc] else {Md + 1} + sid[csl]")
    # ---- Ana: one literal of cr per tick
    o("  let q = clitj")
    o("  let qv = q / 2")
    o("  let ql = lev[qv]")
    o("  let hit = st == St.Ana and qv != pv and not seen[qv] and ql > 0")
    o("  let lower = hit and ql < dl")
    o("  let alast = j + 1 >= clen")
    # ---- Walk: the trail backwards to the next seen variable
    o(f"  let x = trl[sat<Int[0..{N - 1}]>(ti)]")
    o("  let xv = x / 2")
    o("  let found = st == St.Walk and seen[xv]")
    o("  let uip = found and pathc == 1")
    o("  let wr = rsn[xv]")
    o(f"  let wid = if wr < {M} then opid[sat<Int[0..{M - 1}]>(wr)] else {Md + 1} + sid[sat<Slot>(wr - {M})]")
    o(f"  let wsl = sat<Slot>(wr - {M})")
    # ---- Emit: the learned clause's literals
    o("  let ex = pool[sat<PIdx>(pfree + j)]")
    # ---- Back: pop the trail
    o(f"  let lim = tlim[sat<Var>(tl + 1)]")
    o("  let pop = st == St.Back and tsz > lim")
    o(f"  let bx = trl[sat<Int[0..{N - 1}]>(tsz - 1)]")
    o("  let bv = bx / 2")
    # ---- Learn
    o("  let la = pool[sat<PIdx>(pfree)]")
    o("  let lslot = sat<Slot>(nsl)")
    o(f"  let vinc2 = sat<Int[1..{VMAX}]>(vinc + vinc / 19)")
    o(f"  let cinc2 = sat<Int[1..{CMAX}]>(cinc + cinc / 999)")
    o(f"  let rv2 = vinc2 > {1 << 30}")
    o(f"  let rc2 = cinc2 > {1 << 30}")
    # ---- Scan: one slot, one literal per tick
    o("  let sbs = sb[ss]")
    o("  let sls = sl[ss]")
    o("  let wA = wa[ss]")
    o("  let wB = wb[ss]")
    o("  let fa = lv[wA] == 1")
    o("  let fwl = if fa then wA else wB")
    o("  let ol = if fa then wB else wA")
    o("  let ov = lv[ol]")
    o("  let sx = pool[sat<PIdx>(sbs + j)]")
    o("  let xok = st == St.Scan and j < sls and lv[sx] != 1")
    o("  let sdone = st == St.Scan and not xok and j + 1 >= sls")
    o("  let sunit = sdone and ov == 0")
    o("  let sconf = sdone and ov == 1")
    # ---- Comp: reduceDB's compaction
    o("  let rsl_ = sat<Slot>(rs)")
    o("  let rsl = sl[rsl_]")
    o("  let cdone = st == St.Comp and rs >= nsl")
    o("  let keep = rsl <= 2 or sact[rsl_] > thr")
    o("  let cdel = st == St.Comp and not cdone and not keep")
    o("  let ccopy = st == St.Comp and not cdone and keep")
    o("  let rbase = if rj == 0 then sb[rsl_] else rb")
    o("  let csrc = pool[sat<PIdx>(rbase + rj)]")
    o("  let clast = rj + 1 >= rsl")
    o(f"  let wsl_ = sat<Slot>(ws)")
    o(f"  let maxl2 = min({K}, max(maxl + maxl / 10 + 1, ws + 1))")
    o(f"  let roomc = ws < {K} and wp + {N + 1} <= {P}")
    # ---- Model
    o("  let mv = sat<Var>(j)")
    # ---- the assignment made this tick (at most one)
    o("  let a_prop = in_prop and not oconf and ounit")
    o("  let a_dec = decide and not nomore")
    o("  let a_learn = st == St.Learn")
    o("  let asg = a_prop or a_dec or sunit or a_learn")
    o("  let al = if a_prop then ulit else if a_dec then dlit else if sunit then ol else la")
    o(f"  let ar = if a_prop then oc else if a_dec then {M + K} else if sunit then {M} + ss else if lsz == 1 then {M + K} else {M} + nsl")
    o("  let alv = if a_dec then dl + 1 else dl")
    o("  write lv[al] = -1 when asg")
    o("  write lv[neg(al)] = 1 when asg")
    o("  write lev[al / 2] = sat<Var>(alv) when asg")
    o("  write rsn[al / 2] = sat<Ref>(ar) when asg")
    o(f"  write trl[sat<Int[0..{N - 1}]>(tsz)] = al when asg")
    o(f"  write tlim[sat<Var>(dl + 1)] = tsz when a_dec")
    o(f"  next tsz = sat<Int[0..{N}]>(if asg then tsz + 1 else if pop then tsz - 1 else tsz)")
    # ---- Back's unassignments, with phase saving
    o("  write lv[2 * bv] = 0 when pop")
    o("  write lv[2 * bv + 1] = 0 when pop")
    o("  write pha[bv] = bx % 2 == 1 when pop")
    # ---- Ana / Walk / Emit
    o("  write seen[qv] = true when hit")
    o("  write act[qv] = sat<Act>(act[qv] + vinc) when hit")
    o("  write pool[sat<PIdx>(pfree + lsz)] = q when lower")
    o("  write seen[xv] = false when found")
    o("  write pool[sat<PIdx>(pfree)] = neg(x) when uip")
    o("  write pool[sat<PIdx>(pfree + 1)] = pool[sat<PIdx>(pfree + mi)] when uip and lsz > 1")
    o("  write pool[sat<PIdx>(pfree + mi)] = pool[sat<PIdx>(pfree + 1)] when uip and lsz > 1")
    o("  write seen[ex / 2] = false when st == St.Emit")
    # clause activity bumps: the conflict clause, then each reason visited
    o(f"  let bumpc = st == St.Conf and dl > 0 and room and cr >= {M}")
    o(f"  let bumpw = found and not uip and wr >= {M} and wr < {M + K}")
    o("  write sact[csl] = sat<CAct>(sact[csl] + cinc) when bumpc")
    o("  write sact[wsl] = sat<CAct>(sact[wsl] + cinc) when bumpw")
    # ---- Learn: store the clause in a slot
    o("  let lnew = a_learn and lsz > 1")
    o("  write sb[lslot] = sat<PIdx>(pfree) when lnew")
    o("  write sl[lslot] = sat<Int[0.." + str(N) + "]>(lsz) when lnew")
    o("  write wa[lslot] = la when lnew")
    o("  write wb[lslot] = pool[sat<PIdx>(pfree + 1)] when lnew")
    o("  write sid[lslot] = nid when lnew")
    o("  write sact[lslot] = sat<CAct>(cinc) when lnew")
    # ---- Resc
    o("  let rz = st == St.Resc")
    o(f"  write act[sat<Var>(j)] = act[sat<Var>(j)] / 65536 when rz and rv and j <= {N}")
    o(f"  write sact[sat<Slot>(j)] = sact[sat<Slot>(j)] / 65536 when rz and rc and j < {K}")
    # ---- Scan: move a watch
    o("  write pool[sat<PIdx>(sbs + (if fa then 0 else 1))] = sx when xok")
    o("  write pool[sat<PIdx>(sbs + j)] = fwl when xok")
    o("  write wa[ss] = sx when xok and fa")
    o("  write wb[ss] = sx when xok and not fa")
    # ---- Comp: copy a kept clause down
    o("  let cfirst = ccopy and rj == 0")
    o("  write pool[sat<PIdx>(wp)] = csrc when ccopy")
    o("  write sb[wsl_] = sat<PIdx>(wp) when cfirst")
    o("  write sl[wsl_] = rsl when cfirst")
    o("  write wa[wsl_] = wa[rsl_] when cfirst")
    o("  write wb[wsl_] = wb[rsl_] when cfirst")
    o("  write sid[wsl_] = sid[rsl_] when cfirst")
    o("  write sact[wsl_] = sact[rsl_] when cfirst")
    # ---- the proof word of this tick
    o(f"  let zp = (if a_prop then opid[oc] else {Md + 1} + sid[ss]) * {2 * N + 2} + al")
    o("  let wk = if a_prop and dl == 0 then 5 else if sunit and dl == 0 then 5"
      " else if st == St.Conf and (dl == 0 or room) then 1"
      " else if st == St.Ana and qv != pv and ql == 0 then 2"
      " else if found and not uip then 1"
      " else if st == St.Emit then 3 else if st == St.Lend then 4"
      " else if cdel then 6 else if st == St.Final and j < clen then 2"
      " else if st == St.Fend then 7 else if st == St.Model then 8 else if st == St.Unk then 9 else 0")
    o("  let wv = if wk == 5 then zp else if st == St.Conf then cid else if st == St.Ana then qv"
      " else if st == St.Walk then wid else if st == St.Emit then dimacs(ex)"
      f" else if st == St.Lend then {Md + 1} + nid else if cdel then {Md + 1} + sid[rsl_]"
      " else if st == St.Final then clitj / 2"
      f" else if st == St.Model then (if lv[2 * mv] == -1 then mv else 0 - mv) else 0")
    o("  let wout = if wk == 0 then 0 else wk + 16 * wv")
    o(f"  write ring[pw % {R}] = wout when wk != 0")
    o(f"  next pw = sat<Int[0..{1 << 48}]>(if wk != 0 then pw + 1 else pw)")
    # ---- registers
    o("  next st = if in_prop then (if oconf then St.Conf else if ounit then St.Prop else if sneed then St.Scan"
      " else if restart then St.Back else if reduce then St.Sum else if nomore then St.Model else St.Prop)"
      " else if st == St.Conf then (if dl == 0 then St.Final else if room then St.Ana else St.Back)"
      " else if st == St.Ana then (if alast then St.Walk else St.Ana)"
      " else if st == St.Walk then (if uip then St.Emit else if found then St.Ana else St.Walk)"
      " else if st == St.Emit then (if j + 1 >= lsz then St.Lend else St.Emit)"
      " else if st == St.Lend then St.Back"
      " else if st == St.Back then (if pop then St.Back else if aft then St.Learn else St.Prop)"
      " else if st == St.Learn then (if rv2 or rc2 then St.Resc else St.Prop)"
      f" else if st == St.Resc then (if j >= {JM - 1} then St.Prop else St.Resc)"
      " else if st == St.Scan then (if xok or sunit then St.Prop else if sconf then St.Conf else if sdone then St.Prop else St.Scan)"
      " else if st == St.Sum then (if j + 1 >= nsl then St.Comp else St.Sum)"
      " else if st == St.Comp then (if cdone then (if roomc then St.Prop else if ws < nsl then St.Sum else St.Unk) else St.Comp)"
      " else if st == St.Final then (if j >= clen then St.Fend else St.Final)"
      " else if st == St.Fend then St.Halt"
      f" else if st == St.Model then (if j >= {N} then St.Halt else St.Model)"
      " else if st == St.Unk then St.Halt else St.Halt")
    o("  next stat = if st == St.Fend then 2 else if st == St.Model and j >= " + str(N) +
      " then 1 else if st == St.Unk then 3 else stat")
    o("  next dl = if a_dec then sat<Var>(dl + 1) else if st == St.Back and not pop then tl else dl")
    o("  next cr = if in_prop and oconf then sat<Ref>(oc) else if sconf then sat<Ref>(" + str(M) +
      " + ss) else if found and not uip then wr else cr")
    o(f"  next j = sat<Int[0..{JM}]>(if in_prop then (if sneed then 2 else if reduce then 0 else 1)"
      " else if cdone then 0"
      " else if st == St.Conf then 0"
      " else if st == St.Ana then (if alast then 0 else j + 1)"
      " else if st == St.Walk then 0"
      " else if st == St.Emit then j + 1"
      " else if st == St.Learn then 0"
      " else if st == St.Resc then j + 1"
      " else if st == St.Scan then j + 1"
      " else if st == St.Sum then j + 1"
      " else if st == St.Final then j + 1"
      " else if st == St.Model then j + 1 else j)")
    o(f"  next pathc = sat<Int[0..{N}]>(if st == St.Conf then 0 else if hit and ql >= dl then pathc + 1"
      " else if found then pathc - 1 else pathc)")
    o("  next pv = if st == St.Conf then 0 else if found then xv else pv")
    o(f"  next ti = sat<Int[0..{N}]>(if st == St.Conf then tsz - 1 else if st == St.Walk then ti - 1 else ti)")
    o(f"  next lsz = sat<Int[1..{N + 1}]>(if st == St.Conf then 1 else if lower then lsz + 1 else lsz)")
    o("  let mbig = lower and ql > ml")
    o("  next ml = if st == St.Conf then 0 else if mbig then ql else ml")
    o(f"  next mi = sat<Int[0..{N}]>(if st == St.Conf then 1 else if mbig then lsz else mi)")
    o("  let gorest = restart or (st == St.Conf and dl > 0 and not room)")
    o("  next tl = if gorest then 0 else if st == St.Lend then ml else tl")
    o("  next aft = if gorest then false else if st == St.Lend then true else aft")
    o("  next ss = if in_prop and sneed then sat<Slot>(sbest) else ss")
    o("  next nsl = if lnew then sat<Int[0.." + str(K) + "]>(nsl + 1) else if cdone then ws else nsl")
    o(f"  next pfree = if lnew then sat<Int[0..{P}]>(pfree + lsz) else if cdone then wp else pfree")
    o("  next nid = if a_learn then sat<Id>(nid + 1) else nid")
    o(f"  next vinc = if a_learn then vinc2 else if st == St.Resc and j >= {JM - 1} and rv then sat<Int[1..{VMAX}]>(vinc / 65536) else vinc")
    o(f"  next cinc = if a_learn then cinc2 else if st == St.Resc and j >= {JM - 1} and rc then sat<Int[1..{CMAX}]>(cinc / 65536) else cinc")
    o("  next rv = if a_learn then rv2 else rv")
    o("  next rc = if a_learn then rc2 else rc")
    o(f"  next crs = if restart then 0 else if st == St.Conf and dl > 0 and room then sat<Int[0..{1 << 40}]>(crs + 1) else crs")
    o(f"  next nconf = if st == St.Conf then sat<Int[0..{1 << 40}]>(nconf + 1) else nconf")
    # Luby by reluctant doubling: (u, v) -> if u & -u == v then (u + 1, 1) else (u, 2v)
    o("  let ub = wrap<Bits[32]>(lu)")
    o("  let low = val(ub & wrap<Bits[32]>(0 - lu))")
    o("  let lstep = low == lw")
    o(f"  next lu = if restart and dl > 0 and crs >= rlim then (if lstep then sat<Int[1..{1 << 31}]>(lu + 1) else lu) else lu")
    o(f"  next lw = if restart and dl > 0 and crs >= rlim then (if lstep then 1 else sat<Int[1..{1 << 31}]>(2 * lw)) else lw")
    o(f"  next rlim = if restart and dl > 0 and crs >= rlim then sat<Int[1..{100 << 31}]>(100 * (if lstep then 1 else 2 * lw)) else rlim")
    o("  next fred = if st == St.Conf and dl > 0 and not room then true else if cdone then false else fred")
    o("  next maxl = if cdone then sat<Int[1.." + str(K) + "]>(maxl2) else maxl")
    o(f"  next acc = if reduce or cdone then 0 else if st == St.Sum then sat<Int[0..{K * CAMAX}]>(acc + sact[sat<Slot>(j)]) else acc")
    o(f"  next thr = if st == St.Sum and j + 1 >= nsl then sat<CAct>((acc + sact[sat<Slot>(j)]) / wrap<Int[1..{K}]>(nsl)) else thr")
    o("  let cstart = st == St.Sum and j + 1 >= nsl")
    o("  next rs = if cstart then 0 else if cdel or (ccopy and clast) then sat<Int[0.." + str(K) + "]>(rs + 1) else rs")
    o("  next ws = if cstart then 0 else if ccopy and clast then sat<Int[0.." + str(K) + "]>(ws + 1) else ws")
    o(f"  next rj = if cstart then 0 else if ccopy then (if clast then 0 else sat<Int[0..{N}]>(rj + 1)) else rj")
    o("  next rb = if cfirst then sb[rsl_] else rb")
    o(f"  next wp = if cstart then 0 else if ccopy then sat<Int[0..{P}]>(wp + 1) else wp")
    o("  w = wout")
    o("  status = stat")
    o("  conflicts = nconf")
    o("  assert not_sat: stat != 1")
    o("  assert not_unsat: stat != 2")
    o("  assert not_unknown: stat != 3")
    o("}")
    o(f"system {name}_top() -> (w: Word, status: Int[0..3], conflicts: Int[0..{1 << 40}]) {{")
    o(f"  inst s = {name}()")
    o("  w = s.w")
    o("  status = s.status")
    o("  conflicts = s.conflicts")
    o("}")
    return "\n".join(L) + "\n"


def main():
    ap = argparse.ArgumentParser(description=__doc__, formatter_class=argparse.RawDescriptionHelpFormatter)
    ap.add_argument("cnf")
    ap.add_argument("-o", "--out")
    ap.add_argument("--slots", type=int, default=64)
    ap.add_argument("--pool", type=int, default=2048)
    ap.add_argument("--ring", type=int, default=256)
    a = ap.parse_args()
    nv, clauses = parse_dimacs(open(a.cnf).read())
    text = generate(nv, clauses, a.slots, a.pool, a.ring)
    if a.out:
        open(a.out, "w").write(text)
    else:
        sys.stdout.write(text)


if __name__ == "__main__":
    main()
