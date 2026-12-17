/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
import Strachey.Sti

/-!
# The Lean oracle

`lake exe strachey-oracle x.sti [--ticks N] [--lanes N] [--seed N]`

Decodes a portable image and runs it with the definitions of `Strachey.Sti` (the meaning of
FCore, evaluated directly rather than by graph reduction). It prints the golden checksum in
the format of `strachey run`, so the conformance tests compare it with the C++ reducer and the
RTL engine on the *same* `.sti` file.
-/

open Strachey.Sti

namespace Oracle

/-! ### splitmix64, stimulus and checksum (spec §4.4) -/

def sm64 (x : UInt64) : UInt64 :=
  let x := x + 0x9E3779B97F4A7C15
  let z := (x ^^^ (x >>> 30)) * 0xBF58476D1CE4E5B9
  let z := (z ^^^ (z >>> 27)) * 0x94D049BB133111EB
  z ^^^ (z >>> 31)

def u64 (n : Nat) : UInt64 := UInt64.ofNat n

/-- An integer as a 64-bit two's complement word. -/
def word (v : Int) : UInt64 := UInt64.ofNat (v % (2 ^ 64 : Int)).toNat

def stimulus (seed tick idx lane : Nat) (t : Ty) : Int :=
  let h := sm64 (u64 seed ^^^ sm64 (u64 tick ^^^ sm64 (u64 idx ^^^ sm64 (u64 lane))))
  t.lo + (h.toNat % (t.hi - t.lo + 1).toNat : Nat)

def mix (tick k lane : Nat) (v : Int) : UInt64 :=
  sm64 (word v ^^^ sm64 (u64 tick ^^^ sm64 (u64 k ^^^ sm64 (u64 lane ^^^ 0x5157))))

/-! ### Decoding `.sti` (spec §6, the layout of cpp/src/image.cpp) -/

abbrev P := ReaderT ByteArray (StateT Nat (Except String))

def byte : P Nat := do
  let b ← read
  let p ← get
  if p ≥ b.size then throw "truncated image"
  set (p + 1)
  return (b.get! p).toNat

def le (n : Nat) : P Nat := do
  let mut v := 0
  for i in [0:n] do
    v := v + (← byte) * 256 ^ i
  return v

def u32 : P Nat := le 4
def u64n : P Nat := le 8
def i64 : P Int := do
  let v ← u64n
  return if v ≥ 2 ^ 63 then (v : Int) - 2 ^ 64 else v

def str : P String := do
  let n ← u32
  let b ← read
  let p ← get
  if p + n > b.size then throw "truncated string"
  set (p + n)
  match String.fromUTF8? (b.extract p (p + n)) with
  | some s => return s
  | none => throw "bad UTF-8"

def many {α} (x : P α) : P (Array α) := do
  let n ← u32
  let mut a := #[]
  for _ in [0:n] do
    a := a.push (← x)
  return a

def atom (w : Nat) : Atom :=
  let tag : Nat := w / 2 ^ 60
  let pl : Nat := w % 2 ^ 60
  match tag with
  | 0 => .int (if pl ≥ 2 ^ 59 then (pl : Int) - 2 ^ 60 else (pl : Int))
  | 1 => .arg pl
  | 2 => .loc pl
  | 4 => match Op.ofNat? (pl % 256) with
         | some op => .pri op (pl / 256 % 2 ^ 32)
         | none => .bad
  | 5 => .con pl
  | _ => .bad

def node : P Node := do
  let a ← many u64n
  return { head := atom (a.getD 0 0), ops := (a.extract 1 a.size).map atom }

def template : P Template := do
  let name ← str
  let arity ← u32
  let root ← u32
  let locals ← many node
  return { name, arity, locals, root }

def ty : P Ty := do
  let _kind ← u32
  let lo ← i64
  let hi ← i64
  let _ename ← str
  let _tags ← many str
  return { lo, hi }

def proc : P Proc := do
  let name ← str
  let step ← u32
  let _regNames ← many str
  let _regTypes ← many u32
  let init ← many i64
  let inNames ← many str
  let _inTypes ← many u32
  let outNames ← many str
  let _outTypes ← many u32
  let asserts ← many str
  let _obl ← u32
  return { name, step, init, nin := inNames.size, nout := outNames.size, asserts }

def source : P Source := do
  let kind ← u32
  let a ← u32
  let b ← u32
  return if kind == 0 then .input a else .reg a b

def inst : P Inst := do
  let name ← str
  let proc ← u32
  let inputs ← many source
  return { name, proc, inputs }

def output : P Output := do
  let name ← str
  let inst ← u32
  let out ← u32
  return { name, inst, out }

/-- CRC-32 (IEEE), bitwise. -/
def crc32 (b : ByteArray) (start : Nat) : UInt32 := Id.run do
  let mut c : UInt32 := 0xFFFFFFFF
  for i in [start:b.size] do
    c := c ^^^ (b.get! i).toNat.toUInt32
    for _ in [0:8] do
      c := if c &&& 1 == 1 then (0xEDB88320 : UInt32) ^^^ (c >>> 1) else c >>> 1
  return c ^^^ 0xFFFFFFFF

def tag4 (s : String) : Nat :=
  s.toList.foldr (fun ch acc => acc * 256 + ch.toNat) 0

def image : P Image := do
  let b ← read
  if b.size < 32 || b.get! 0 != 83 || b.get! 1 != 84 || b.get! 2 != 73 || b.get! 3 != 0 then
    throw "not a .sti image"
  set 4
  let ver ← u32
  if ver % 65536 != 0 then throw "unsupported .sti major version"
  let _flags ← u32
  let nsec ← u32
  let crc ← u32
  let len ← u64n
  if len != b.size then throw "image length mismatch"
  if (crc32 b 32).toNat != crc then throw "CRC mismatch (corrupt image)"
  let mut im : Image := { types := #[], templates := #[], procs := #[], system := "",
                          inputNames := #[], inputTypes := #[], insts := #[], outputs := #[] }
  let mut p := 32
  for _ in [0:nsec] do
    set p
    let tag ← u32
    let n ← u32
    let start ← get
    if tag == tag4 "TYPE" then im := { im with types := ← many ty }
    else if tag == tag4 "SCMB" then im := { im with templates := ← many template }
    else if tag == tag4 "PROC" then im := { im with procs := ← many proc }
    else if tag == tag4 "SYST" then
      let system ← str
      im := { im with system, insts := ← many inst }
    else if tag == tag4 "IOPT" then
      let inputNames ← many str
      let inputTypes ← many u32
      im := { im with inputNames, inputTypes, outputs := ← many output }
    else if tag == tag4 "MEMS" then   -- image 0.2: memories (after PROC)
      let n ← u32
      if n != im.procs.size then throw "MEMS does not match PROC"
      let mut procs := im.procs
      for i in [0:n] do
        let _names ← many str
        let _types ← many u32
        let _sizes ← many u32
        let mem ← many i64
        let nwrite ← u32
        procs := procs.modify i fun p => { p with mem, nwrite }
      im := { im with procs }
    else if tag == tag4 "TABS" then   -- image 0.3: the table pool
      let ntab ← u32
      for _ in [0:ntab] do
        let _name ← str
        let _ty ← u32
        let _off ← u32
        let _size ← u32
      im := { im with tables := ← many i64 }
    p := (start + n + 7) / 8 * 8
  return im

def decode (b : ByteArray) : Except String Image :=
  (image.run b).run' 0

/-! ### Running -/

def hex16 (v : UInt64) : String :=
  let s := String.ofList (Nat.toDigits 16 v.toNat)
  "".pushn '0' (16 - s.length) ++ s

/-- The first failure of a tick, in instance order (as every executor reports it). -/
def failure (im : Image) (s : State) (x : Array Int) : Option String := Id.run do
  for u in [0:im.insts.size] do
    let ins := im.insts.getD u default
    let p := im.procs.getD ins.proc default
    let (vals, bad) := im.results s x u
    if bad then return some s!"narrow obligation failed in {ins.name}"
    for a in [0:p.asserts.size] do
      if vals.getD (p.init.size + p.nout + a) 0 == 0 then
        return some s!"assert {ins.name}.{p.asserts.getD a "?"} failed"
  return none

def run (im : Image) (ticks lanes seed : Nat) : Except String UInt64 := do
  let mut csum : UInt64 := 0
  for lane in [0:lanes] do
    let mut s := im.init
    for tick in [0:ticks] do
      let x := (Array.range im.inputTypes.size).map fun k =>
        stimulus seed tick k lane (im.types.getD (im.inputTypes.getD k 0) default)
      if let some f := failure im s x then
        throw s!"FAILED at tick {tick} lane {lane}: {f}"
      let o := im.outs s x
      for k in [0:o.size] do
        csum := csum + mix tick k lane (o.getD k 0)
      s := im.next s x
  return csum

end Oracle

def usage : IO UInt32 := do
  IO.eprintln "usage: strachey-oracle x.sti [--ticks N] [--lanes N] [--seed N]"
  return 2

def main (argv : List String) : IO UInt32 := do
  let some path := argv.head? | usage
  let rec opts : List String → Nat × Nat × Nat → Option (Nat × Nat × Nat)
    | [], acc => some acc
    | "--ticks" :: n :: rest, (_, l, s) => n.toNat?.bind fun t => opts rest (t, l, s)
    | "--lanes" :: n :: rest, (t, _, s) => n.toNat?.bind fun l => opts rest (t, l, s)
    | "--seed" :: n :: rest, (t, l, _) => n.toNat?.bind fun s => opts rest (t, l, s)
    | _, _ => none
  let some (ticks, lanes, seed) := opts argv.tail (1000, 1, 1) | usage
  let bytes ← IO.FS.readBinFile path
  match Oracle.decode bytes with
  | .error e => IO.eprintln s!"strachey-oracle: {e}"; return 1
  | .ok im =>
    match Oracle.run im ticks lanes seed with
    | .error e => IO.println e; return 1
    | .ok c =>
      IO.println s!"checksum {Oracle.hex16 c}  ticks={ticks} lanes={lanes} seed={seed}  lean oracle"
      return 0
