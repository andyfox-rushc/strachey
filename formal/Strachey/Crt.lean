/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Strachey.Machine
public import Mathlib.Data.ZMod.Basic
public import Mathlib.Tactic.NormNum.GCD

/-!
# The M1 example: a `Mod[1001]` multiply–accumulate, decomposed into three channels

Spec `strachey-core.md` §5.3, *Instance (CRT)*. The designer writes one accumulator

```
proc mac(a: Int[0..7], b: Int[0..7], clr: Bool) -> (r: Mod[1001]) {
  reg acc: Mod[1001] = 0
  next acc = if clr then 0 else acc + a * b
}
decompose mac.acc by { mod 7, mod 11, mod 13 }
```

and the tools emit three independent processes over `Mod[7]`, `Mod[11]`, `Mod[13]`.
This file proves that transformation correct: each reduction is a homomorphism onto its
channel, and the three reductions jointly separate the 1001 states (Chinese remainder
theorem). Theorem 7 (`Machine.decompose_by`) then gives exact parallel realisation.
-/

@[expose] public section

namespace Strachey.Crt

/-- Inputs of `mac`: operands `a`, `b` and the clear signal. -/
abbrev Input := ℕ × ℕ × Bool

/-- The accumulator over `Mod[n]` (`n = 1001` for `mac`; `7`, `11`, `13` for the channels). -/
def acc (n : ℕ) : Machine (ZMod n) Input (ZMod n) where
  δ s i := if i.2.2 then 0 else s + (i.1 : ZMod n) * (i.2.1 : ZMod n)
  ω s _ := s

/-- Reduction mod `d` is a homomorphism from the `Mod[n]` accumulator onto the `Mod[d]`
one, whenever `d ∣ n`: the "homomorphism push" of spec §5.4. -/
theorem reduce_isHom {n d : ℕ} (hd : d ∣ n) :
    (acc n).IsHom (acc d) (ZMod.castHom hd (ZMod d)) := by
  intro s i
  by_cases hc : i.2.2 <;> simp [acc, hc, map_add, map_mul, map_natCast]

/-- The three channel reductions of `mac`. -/
def channel : Fin 3 → ℕ
  | 0 => 7
  | 1 => 11
  | 2 => 13

theorem channel_dvd : ∀ j : Fin 3, channel j ∣ 1001 := by decide

/-- Reduction of a `Mod[1001]` value into channel `j`. -/
def q (j : Fin 3) : ZMod 1001 → ZMod (channel j) :=
  ZMod.castHom (channel_dvd j) (ZMod (channel j))

/-- Reduction mod `d` is determined by the residue of the canonical representative. -/
theorem q_eq_iff (j : Fin 3) (s s' : ZMod 1001) :
    q j s = q j s' ↔ s.val % channel j = s'.val % channel j := by
  simp only [q, ZMod.castHom_apply, ZMod.cast_eq_val]
  exact ZMod.natCast_eq_natCast_iff' _ _ _

/-- **CRT:** the reductions mod 7, 11 and 13 jointly separate the states of `Mod[1001]`,
i.e. their kernels meet in the identity partition. -/
theorem q_separates : Function.Injective (fun s (j : Fin 3) => q j s) := by
  intro s s' h
  have h7 : s.val ≡ s'.val [MOD 7] := (q_eq_iff 0 s s').1 (congrFun h 0)
  have h11 : s.val ≡ s'.val [MOD 11] := (q_eq_iff 1 s s').1 (congrFun h 1)
  have h13 : s.val ≡ s'.val [MOD 13] := (q_eq_iff 2 s s').1 (congrFun h 2)
  have h77 : s.val ≡ s'.val [MOD 77] :=
    (Nat.modEq_and_modEq_iff_modEq_mul (by norm_num)).1 ⟨h7, h11⟩
  have h1001 : s.val ≡ s'.val [MOD 1001] :=
    (Nat.modEq_and_modEq_iff_modEq_mul (m := 77) (n := 13) (by norm_num)).1 ⟨h77, h13⟩
  apply ZMod.val_injective
  have hs := ZMod.val_lt s
  have hs' := ZMod.val_lt s'
  unfold Nat.ModEq at h1001
  rwa [Nat.mod_eq_of_lt hs, Nat.mod_eq_of_lt hs'] at h1001

/-- **The M1 decomposition, proved.** Running the three channels `Mod[7]`, `Mod[11]`,
`Mod[13]` independently and in parallel tracks the `Mod[1001]` accumulator exactly, for every
input sequence, and its output is recovered from the channel states. -/
theorem mac_decomposition :
    (∀ s is, (fun j => q j ((acc 1001).run s is)) =
             (fun j => (acc (channel j)).run (q j s) is)) ∧
    ∃ r : (∀ j, ZMod (channel j)) → ZMod 1001, ∀ s is i,
      (acc 1001).ω ((acc 1001).run s is) i =
      (acc 1001).ω (r (fun j => (acc (channel j)).run (q j s) is)) i :=
  Machine.decompose_by (acc 1001) (fun j => acc (channel j)) q
    (fun j => reduce_isHom (channel_dvd j)) q_separates

/-- The same fact in lattice form: the partitions "mod 7", "mod 11", "mod 13" of `Mod[1001]`
have the substitution property and meet in the identity partition. -/
theorem mac_partitions :
    (∀ j, (acc 1001).SP (Setoid.ker (q j))) ∧ (⨅ j, Setoid.ker (q j)) = ⊥ :=
  ⟨fun j => (reduce_isHom (channel_dvd j)).sp_ker,
   (Machine.iInf_ker_eq_bot_iff q).2 q_separates⟩

end Strachey.Crt

end
