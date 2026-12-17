/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Strachey.Sti
public import Strachey.Machine
public import Mathlib.Data.ZMod.Basic

/-!
# Images as machines, and `Mod` primitives as ring operations

* `Image.machine` is a compiled system as a `Machine` (one step per tick), so the
  decomposition theorems of `Strachey.Machine` apply to compiled images directly.
* Read through `ℤ → ZMod m`, each `Mod[m]` primitive is the corresponding operation of
  `ZMod m` (`madd_cast`, `msub_cast`, `mneg_cast`, `mmul_cast`, `wrap_cast`, `apply_mod`).
  This licenses `decompose`'s node-by-node homomorphism push (cpp/src/decompose.cpp) at the
  level of the bits each executor computes.
-/

@[expose] public section

namespace Strachey.Sti

namespace Image

variable (im : Image)

/-- **The meaning of an image**: a synchronous machine, one step per tick. -/
def machine : Machine State (Array Int) (Array Int) where
  δ := im.next
  ω := im.outs

end Image

/-! ### `Mod` primitives are ring operations -/

section ModHom

variable (m : ℕ) (x y : ℤ)

/-- `madd` is addition in `ZMod m`. -/
theorem madd_cast : ((madd m x y : ℤ) : ZMod m) = x + y := by
  unfold madd; split_ifs <;> push_cast <;> simp

/-- `msub` is subtraction in `ZMod m`. -/
theorem msub_cast : ((msub m x y : ℤ) : ZMod m) = x - y := by
  unfold msub; split_ifs <;> push_cast <;> simp

/-- `mneg` is negation in `ZMod m`. -/
theorem mneg_cast : ((mneg m x : ℤ) : ZMod m) = -x := by
  unfold mneg; split_ifs with h
  · simp [h]
  · push_cast; simp

/-- `mmul` is multiplication in `ZMod m`. -/
theorem mmul_cast : ((x * y % (m : ℤ) : ℤ) : ZMod m) = x * y := by
  rw [ZMod.intCast_mod]; push_cast; rfl

/-- `wrap<Mod[m]>` is the ring map `ℤ → ZMod m`. -/
theorem wrap_cast : ((wrap 0 ((m : ℤ) - 1) x : ℤ) : ZMod m) = x := by
  unfold wrap
  simp only [zero_add, sub_zero, sub_add_cancel]
  rw [Int.fmod_eq_emod_of_nonneg _ (Int.natCast_nonneg m), ZMod.intCast_mod]

/-- The image-level operators on a `Mod[m]` type, read in `ZMod m`, are the ring operations. -/
theorem apply_mod (t : Ty) (ht : t.hi + 1 = m) (z : ℤ) :
    ((apply .madd t x y z : ℤ) : ZMod m) = x + y ∧
    ((apply .msub t x y z : ℤ) : ZMod m) = x - y ∧
    ((apply .mmul t x y z : ℤ) : ZMod m) = x * y ∧
    ((apply .mneg t x y z : ℤ) : ZMod m) = -x := by
  simp only [apply, ht]
  exact ⟨madd_cast m x y, msub_cast m x y, mmul_cast m x y, mneg_cast m x⟩

end ModHom

end Strachey.Sti
