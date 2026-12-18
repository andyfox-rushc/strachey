/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

/-!
# FCore images and their synchronous meaning

The portable image `.sti` (spec `strachey-core.md` §6) in Lean, with its meaning (§4).
This file needs only Lean's core library, so the executable oracle (`Oracle.lean`) is built
from exactly these definitions; `Strachey.Image` states and proves their properties.

* `apply` gives the meaning of each primitive operator (§3.1), with the floor division and
  modulus of the C++ reducer and the RTL engine;
* `evalTemplate` gives the meaning of a supercombinator template: its locals are evaluated in
  order (each operand names an earlier local, F2), so the definition is a plain fold. It is
  the *specification*: the graph reducers (C++, RTL) reach the same values by a different
  algorithm, demand-driven reduction with sharing, and the conformance tests check that they do;
* `Image.next` and `Image.outs` give a whole system's step, one per tick (F3, Theorem 4).
* Memories (spec §6.6, image 0.2): an instance's state is its registers followed by its
  memory area. `mrd off a` reads word `off + a` of the area as it was at the start of the tick,
  and after the tick the root tuple's writes are applied in order (`writeMem`), so the later of
  two writes to one word wins. `Strachey.Mem.writeMem_eq` shows this is the function-update
  semantics of a memory.
-/

@[expose] public section

namespace Strachey.Sti

/-- The primitive operators, numbered as in the image (§6.5, `PRI` atoms). -/
inductive Op where
  | add | sub | mul | div | mod | min | max | eq | ne | lt | le | and | or | xor
  | madd | msub | mmul | narrow | neg | abs | not | val | mneg | wrap | sat | mux | mrd | tbl
  deriving DecidableEq, Repr, Inhabited

/-- Decode the image's operator number. -/
def Op.ofNat? : Nat → Option Op
  | 0 => some .add | 1 => some .sub | 2 => some .mul | 3 => some .div | 4 => some .mod
  | 5 => some .min | 6 => some .max | 7 => some .eq | 8 => some .ne | 9 => some .lt
  | 10 => some .le | 11 => some .and | 12 => some .or | 13 => some .xor | 14 => some .madd
  | 15 => some .msub | 16 => some .mmul | 17 => some .narrow | 18 => some .neg | 19 => some .abs
  | 20 => some .not | 21 => some .val | 22 => some .mneg | 23 => some .wrap | 24 => some .sat
  | 25 => some .mux | 26 => some .mrd | 27 => some .tbl | _ => none

/-- A type, as its carrier range (Bool `0..1`, `Mod[m]` `0..m-1`, enums `0..n-1`). -/
structure Ty where
  lo : Int
  hi : Int
  deriving Repr, Inhabited

/-- `Bool` as an integer. -/
def b2i (b : Bool) : Int := if b then 1 else 0

/-- Addition on `Mod[m]` carriers, as the engines compute it (no division). -/
def madd (m x y : Int) : Int := if m ≤ x + y then x + y - m else x + y
/-- Subtraction on `Mod[m]` carriers. -/
def msub (m x y : Int) : Int := if x - y < 0 then x - y + m else x - y
/-- Negation on `Mod[m]` carriers. -/
def mneg (m x : Int) : Int := if x = 0 then 0 else m - x
/-- `wrap<T>`: the ring map into the range `lo..hi` (floor modulus). -/
def wrap (lo hi x : Int) : Int := lo + Int.fmod (x - lo) (hi - lo + 1)
/-- Saturation into `lo..hi` (also the value of a failing `narrow`). -/
def clamp (lo hi x : Int) : Int := if x < lo then lo else if hi < x then hi else x

/-- The meaning of primitive `op` with result type `t` on operands `x y z` (§3.1). -/
def apply (op : Op) (t : Ty) (x y z : Int) : Int :=
  match op with
  | .add => x + y
  | .sub => x - y
  | .mul => x * y
  | .div => Int.fdiv x y
  | .mod => Int.fmod x y
  | .min => min x y
  | .max => max x y
  | .eq => b2i (x == y)
  | .ne => b2i (x != y)
  | .lt => b2i (decide (x < y))
  | .le => b2i (decide (x ≤ y))
  | .and => Int.ofNat (x.toNat &&& y.toNat)   -- bitwise; typing (F1) makes the operands Bool
  | .or => Int.ofNat (x.toNat ||| y.toNat)    -- or non-negative Int, so 0/1 gives the logical
  | .xor => Int.ofNat (x.toNat ^^^ y.toNat)   -- operator (`and_bool` and friends, Image.lean)
  | .madd => madd (t.hi + 1) x y
  | .msub => msub (t.hi + 1) x y
  | .mmul => x * y % (t.hi + 1)
  | .narrow => clamp t.lo t.hi x
  | .neg => -x
  | .abs => if x < 0 then -x else x
  | .not => 1 - x
  | .val => x
  | .mneg => mneg (t.hi + 1) x
  | .wrap => wrap t.lo t.hi x
  | .sat => clamp t.lo t.hi x
  | .mux => if x ≠ 0 then y else z
  | .mrd => 0   -- a memory read: evaluated against the memory, by `nodeValue`
  | .tbl => 0   -- a table read: evaluated against the image's tables, by `nodeValue`

/-- A `narrow` obligation fails when its guard `y` holds and `x` is outside the type. -/
def narrowFails (t : Ty) (x y : Int) : Bool := (decide (x < t.lo) || decide (t.hi < x)) && y != 0

/-! ### Templates -/

/-- An atom of a template node (§6.3). -/
inductive Atom where
  | int (v : Int)
  | arg (i : Nat)
  | loc (j : Nat)
  | pri (op : Op) (ty : Nat)
  | con (n : Nat)
  | bad
  deriving Repr, Inhabited

/-- An application node: a head and its operands. -/
structure Node where
  head : Atom
  ops : Array Atom
  deriving Repr, Inhabited

/-- A supercombinator template: `arity` arguments, locals in dependency order, a root tuple. -/
structure Template where
  name : String
  arity : Nat
  locals : Array Node
  root : Nat
  deriving Repr, Inhabited

/-- The value of an operand, given the arguments and the values of earlier locals. -/
def operand (args vals : Array Int) : Atom → Int
  | .int v => v
  | .arg i => args.getD i 0
  | .loc j => vals.getD j 0
  | _ => 0

/-- The value of one node, and whether it is a failing `narrow`. `mem` is the instance's
memory area at the start of the tick, `tbl` the image's table pool (image 0.3). -/
def nodeValue (types : Array Ty) (args vals mem : Array Int) (n : Node) (tbl : Array Int := #[]) :
    Int × Bool :=
  match n.head with
  | .pri op ty =>
    let t := types.getD ty default
    let x := operand args vals (n.ops.getD 0 .bad)
    let y := operand args vals (n.ops.getD 1 .bad)
    let z := operand args vals (n.ops.getD 2 .bad)
    if op == .mrd then (mem.getD (x + y).toNat 0, false)
    else if op == .tbl then (tbl.getD (x + y).toNat 0, false)
    else (apply op t x y z, op == .narrow && narrowFails t x y)
  | _ => (0, false)

/-- **Meaning of a template** applied to `args` (and the memory area `mem`): every local's
value, in order, and whether any `narrow` obligation failed. -/
def evalTemplate (types : Array Ty) (tp : Template) (args mem : Array Int) (tbl : Array Int := #[]) :
    Array Int × Bool :=
  tp.locals.foldl (fun (vals, bad) n =>
    let (v, b) := nodeValue types args vals mem n tbl
    (vals.push v, bad || b)) (#[], false)

/-- The root tuple's values. -/
def rootValues (types : Array Ty) (tp : Template) (args mem : Array Int) (tbl : Array Int := #[]) :
    Array Int × Bool :=
  let (vals, bad) := evalTemplate types tp args mem tbl
  let root := tp.locals.getD tp.root default
  (root.ops.map (operand args vals), bad)

/-! ### Memories -/

/-- A tick's writes `(enable, word, value)`, in order, applied to a memory area. A write
outside the area changes nothing (the loaders refuse images that could make one). -/
def writeMem (ws : List (Bool × Nat × Int)) (m : Array Int) : Array Int :=
  ws.foldl (fun m w => if w.1 then m.setIfInBounds w.2.1 w.2.2 else m) m

/-- The writes in a root tuple: its last `4 * n` values, four per write (enable, memory
offset, address, value). -/
def rootWrites (vals : Array Int) (n : Nat) : List (Bool × Nat × Int) :=
  let b := vals.size - 4 * n
  (List.range n).map fun k =>
    let i := b + 4 * k
    (vals.getD i 0 != 0, (vals.getD (i + 1) 0 + vals.getD (i + 2) 0).toNat, vals.getD (i + 3) 0)

/-! ### Systems -/

/-- A process: its step template, register initial values and port counts (§6.5). -/
structure Proc where
  name : String
  step : Nat
  init : Array Int
  nin : Nat
  nout : Nat
  asserts : Array String
  /-- the memory area's initial words (empty without memories) -/
  mem : Array Int := #[]
  /-- the number of writes at the end of the root tuple -/
  nwrite : Nat := 0
  deriving Repr, Inhabited

/-- Where an instance input comes from: a system input, or a register of an instance (F3). -/
inductive Source where
  | input (k : Nat)
  | reg (inst r : Nat)
  deriving Repr, Inhabited

/-- An instance of a process. -/
structure Inst where
  name : String
  proc : Nat
  inputs : Array Source
  deriving Repr, Inhabited

/-- A system output: output `out` of instance `inst`. -/
structure Output where
  name : String
  inst : Nat
  out : Nat
  deriving Repr, Inhabited

/-- A decoded portable image. -/
structure Image where
  types : Array Ty
  templates : Array Template
  procs : Array Proc
  system : String
  inputNames : Array String
  inputTypes : Array Nat
  insts : Array Inst
  outputs : Array Output
  /-- the table pool (image 0.3): read-only words shared by every instance -/
  tables : Array Int := #[]
  deriving Repr, Inhabited

/-- The state of a system: each instance's registers, then its memory area. -/
abbrev State := Array (Array Int)

namespace Image

variable (im : Image)

/-- Initial state. -/
def init : State := im.insts.map fun u =>
  let p := im.procs.getD u.proc default
  p.init ++ p.mem

/-- The process of instance `u`. -/
def procOf (u : Nat) : Proc := im.procs.getD (im.insts.getD u default).proc default

/-- The memory area of instance `u` in state `s`. -/
def memOf (s : State) (u : Nat) : Array Int :=
  (s.getD u #[]).extract (im.procOf u).init.size (s.getD u #[]).size

/-- The arguments of instance `u` in state `s` with system inputs `x`: its registers, then
its inputs (a system input, or another instance's *current* register: registered links). -/
def args (s : State) (x : Array Int) (u : Nat) : Array Int :=
  let ins := im.insts.getD u default
  (s.getD u #[]).extract 0 (im.procOf u).init.size ++ ins.inputs.map fun
    | .input k => x.getD k 0
    | .reg a r => (s.getD a #[]).getD r 0

/-- Instance `u`'s root tuple in state `s` (next state, outputs, asserts, obligations,
writes), and whether a `narrow` obligation failed. -/
def results (s : State) (x : Array Int) (u : Nat) : Array Int × Bool :=
  let p := im.procOf u
  rootValues im.types (im.templates.getD p.step default) (im.args s x u) (im.memOf s u) im.tables

/-- Next state: every instance steps simultaneously from the current state (Theorem 4). Its
registers take the root tuple's next values, and its memory area the tick's writes. -/
def next (s : State) (x : Array Int) : State :=
  (Array.range im.insts.size).map fun u =>
    let p := im.procOf u
    let r := (im.results s x u).1
    r.extract 0 p.init.size ++ writeMem (rootWrites r p.nwrite) (im.memOf s u)

/-- The system outputs. -/
def outs (s : State) (x : Array Int) : Array Int :=
  im.outputs.map fun o =>
    (im.results s x o.inst).1.getD ((im.procOf o.inst).init.size + o.out) 0

end Image

end Strachey.Sti
