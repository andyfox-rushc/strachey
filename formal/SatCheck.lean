/-
strachey-satcheck: check a SAT solver's answer for a DIMACS CNF (M8).

  strachey-satcheck x.cnf --unsat x.lrat     the LRAT proof shows the CNF unsatisfiable
  strachey-satcheck x.cnf --sat x.model      the model (a DIMACS `v` line) satisfies the CNF

The UNSAT check is Lean's own LRAT checker, `Std.Tactic.BVDecide.LRAT.check`, the one
`bv_decide` trusts; `LRAT.check_sound` proves that when it returns true the CNF is
unsatisfiable (`CNF.Unsat`: every assignment makes it false). `certifyUnsat_sound` below
restates that for the bytes of a proof file. The SAT check evaluates the CNF under the model
(`certifySat_sound`: the CNF is then satisfied by that assignment).

What is trusted: this file's DIMACS reader (`parseDimacs`, which follows Lean's LRAT
convention: DIMACS variable v is atom v − 1), Lean's compiler, and the kernel that checked
the two theorems. Not trusted: the Strachey design that found the answer, the engine or
host that ran it, and sat/lrat.py, which wrote the proof file.
-/
import Std.Tactic.BVDecide.LRAT.Checker
import Std.Tactic.BVDecide.LRAT.Parser

open Std.Sat Std.Tactic.BVDecide

namespace StracheySat

/-- A DIMACS literal x ≠ 0 as Lean's literal: atom |x| − 1, positive when x > 0. -/
def lit (x : Int) : Literal Nat := (x.natAbs - 1, decide (x > 0))

/-- DIMACS: `c` comment lines, the `p cnf` header, then integers; 0 ends a clause; `%` ends
the file (as in the SATLIB benchmarks). -/
def parseDimacs (s : String) : Except String (CNF Nat) := Id.run do
  let mut clauses : Array (CNF.Clause Nat) := #[]
  let mut cur : List (Literal Nat) := []
  for line in s.splitOn "\n" do
    let t := line.trimAscii.toString
    if t.isEmpty || t.startsWith "c" || t.startsWith "p" then continue
    if t.startsWith "%" then break
    for tok in t.splitOn " " do
      if tok.isEmpty then continue
      match tok.toInt? with
      | none => return .error s!"bad DIMACS token '{tok}'"
      | some 0 =>
        clauses := clauses.push (CNF.Clause.ofLiterals cur.reverse)
        cur := []
      | some x => cur := lit x :: cur
  if !cur.isEmpty then clauses := clauses.push (CNF.Clause.ofLiterals cur.reverse)
  return .ok ⟨clauses⟩

/-- The UNSAT certificate check: parse an LRAT proof (text or binary) and run Lean's checker. -/
def certifyUnsat (cnf : CNF Nat) (proof : ByteArray) : Bool :=
  match LRAT.parseLRATProof proof with
  | .ok actions => LRAT.check actions cnf
  | .error _ => false

theorem certifyUnsat_sound (cnf : CNF Nat) (proof : ByteArray) :
    certifyUnsat cnf proof = true → cnf.Unsat := by
  unfold certifyUnsat
  split
  · exact LRAT.check_sound _ _
  · intro h; cases h

/-- The assignment a model gives: atom a is true when DIMACS literal a + 1 is in the model. -/
def assignment (model : Array Int) (a : Nat) : Bool := model.contains (Int.ofNat (a + 1))

def certifySat (cnf : CNF Nat) (model : Array Int) : Bool := cnf.eval (assignment model)

theorem certifySat_sound (cnf : CNF Nat) (model : Array Int) :
    certifySat cnf model = true → cnf.Sat (assignment model) := id

/-- The integers of a model file: `v` lines (others are skipped), 0 ignored. -/
def parseModel (s : String) : Array Int := Id.run do
  let mut m : Array Int := #[]
  for line in s.splitOn "\n" do
    let t := line.trimAscii.toString
    unless t.startsWith "v" do continue
    for tok in (t.drop 1).toString.splitOn " " do
      if let some x := tok.toInt? then
        if x != 0 then m := m.push x
  return m

end StracheySat

open StracheySat in
def main (args : List String) : IO UInt32 := do
  match args with
  | [cnfPath, mode, certPath] =>
    let cnf ← match parseDimacs (← IO.FS.readFile cnfPath) with
      | .ok c => pure c
      | .error e => IO.eprintln e; return 1
    if mode == "--unsat" then
      let proof ← IO.FS.readBinFile certPath
      if certifyUnsat cnf proof then
        IO.println s!"s VERIFIED UNSAT  {cnfPath}: {cnf.clauses.size} clauses; the LRAT proof {certPath} passes Lean's checker (LRAT.check_sound)"
        return 0
      IO.println s!"s NOT VERIFIED  the proof {certPath} fails Lean's LRAT checker"
      return 1
    else if mode == "--sat" then
      let model := parseModel (← IO.FS.readFile certPath)
      if certifySat cnf model then
        IO.println s!"s VERIFIED SAT  {cnfPath}: {cnf.clauses.size} clauses all satisfied by the model in {certPath}"
        return 0
      IO.println s!"s NOT VERIFIED  the model in {certPath} falsifies a clause"
      return 1
    IO.eprintln "usage: strachey-satcheck x.cnf --unsat x.lrat | --sat x.model"
    return 2
  | _ =>
    IO.eprintln "usage: strachey-satcheck x.cnf --unsat x.lrat | --sat x.model"
    return 2
