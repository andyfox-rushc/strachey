/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Algebra.BigOperators.Group.Finset.Basic
public import Mathlib.Algebra.Order.BigOperators.Group.Finset
public import Mathlib.Algebra.BigOperators.Ring.Finset
public import Mathlib.Tactic.Ring
public import Strachey.Sti

/-!
# `Bits[n]` (M3): the desugaring of the bit operators is exact

`Bits[n]` is `Mod[2ⁿ]`. The C++ front end turns each bit operator into exact integer
arithmetic that every executor already has:

* `x & y`, `x | y`, `x xor y`: since M7, one `and`, `or` or `xor` node, which every executor
  computes bitwise on non-negative values (`and_native` and friends below). Before M7 they were
  desugared bit by bit: bit `i` of an operand is `x / 2ⁱ % 2`, the bits were combined with
  `min`, `max` and `(a + b) % 2`, scaled by `2ⁱ` and summed (`and_desugar` and friends);
* `x >> k` is `x / 2ᵏ`; `x << k` is `(x % 2ⁿ⁻ᵏ) · 2ᵏ` (the low bits first, so that no
  intermediate value exceeds `2ⁿ`); `cat(x, y)` is `x · 2ᵐ + y`.

These theorems show that each desugaring equals the operator on natural numbers (Lean's
`&&&`, `|||`, `^^^`, `>>>`, `<<<`), reduced mod `2ⁿ` as `Bits[n]` requires.
-/

@[expose] public section

namespace Strachey.Bits

open Finset

/-- Bit `i` of `x`, as the front end computes it. -/
def bitAt (x i : ℕ) : ℕ := x / 2 ^ i % 2

/-- The front end's form of a bitwise operator: combine bit `i` of each operand with `g`,
scale by `2ⁱ`, and sum over the `n` bits. -/
def bitsum (g : ℕ → ℕ → ℕ) (n x y : ℕ) : ℕ := ∑ i ∈ range n, g (bitAt x i) (bitAt y i) * 2 ^ i

theorem bitsum_succ (g : ℕ → ℕ → ℕ) (n x y : ℕ) :
    bitsum g (n + 1) x y = g (x % 2) (y % 2) + 2 * bitsum g n (x / 2) (y / 2) := by
  unfold bitsum
  rw [sum_range_succ', mul_sum]
  have hb : ∀ z i, bitAt z (i + 1) = bitAt (z / 2) i := by
    intro z i
    simp only [bitAt, pow_succ', Nat.div_div_eq_div_mul]
  simp only [hb]
  have h0 : ∀ z, bitAt z 0 = z % 2 := by intro z; simp [bitAt]
  rw [h0, h0, pow_zero, mul_one, add_comm]
  congr 1
  apply sum_congr rfl
  intro i _
  rw [pow_succ]
  ring

/-- **The bitwise desugaring**, for any operator that acts bit by bit: if halving commutes with
`op` and the low bit of `op a b` is `g` of the low bits, the front end's sum is `op x y`
reduced mod `2ⁿ`. -/
theorem bitsum_eq (g : ℕ → ℕ → ℕ) (op : ℕ → ℕ → ℕ)
    (hdiv : ∀ a b, op a b / 2 = op (a / 2) (b / 2))
    (hmod : ∀ a b, op a b % 2 = g (a % 2) (b % 2)) :
    ∀ n x y, bitsum g n x y = op x y % 2 ^ n := by
  intro n
  induction n with
  | zero => intro x y; simp [bitsum, Nat.mod_one]
  | succ n ih =>
    intro x y
    rw [bitsum_succ, ih, ← hdiv, ← hmod, pow_succ', Nat.mod_mul]

private theorem two_cases (a : ℕ) : a % 2 = 0 ∨ a % 2 = 1 := Nat.mod_two_eq_zero_or_one a

/-- `&`: bits combined with `min`. -/
theorem and_desugar (n x y : ℕ) : bitsum min n x y = (x &&& y) % 2 ^ n := by
  refine bitsum_eq min (· &&& ·) (fun a b => Nat.and_div_two) (fun a b => ?_) n x y
  have h := @Nat.and_mod_two_eq_one a b
  rcases two_cases a with ha | ha <;> rcases two_cases b with hb | hb <;>
    rcases two_cases (a &&& b) with hc | hc <;> simp_all

/-- `|`: bits combined with `max`. -/
theorem or_desugar (n x y : ℕ) : bitsum max n x y = (x ||| y) % 2 ^ n := by
  refine bitsum_eq max (· ||| ·) (fun a b => Nat.or_div_two) (fun a b => ?_) n x y
  have h := @Nat.or_mod_two_eq_one a b
  rcases two_cases a with ha | ha <;> rcases two_cases b with hb | hb <;>
    rcases two_cases (a ||| b) with hc | hc <;> simp_all

/-- `xor`: bits combined with their sum mod 2. -/
theorem xor_desugar (n x y : ℕ) : bitsum (fun a b => (a + b) % 2) n x y = (x ^^^ y) % 2 ^ n := by
  refine bitsum_eq _ (· ^^^ ·) (fun a b => Nat.xor_div_two) (fun a b => ?_) n x y
  have h := @Nat.xor_mod_two_eq_one a b
  rcases two_cases a with ha | ha <;> rcases two_cases b with hb | hb <;>
    rcases two_cases (a ^^^ b) with hc | hc <;> simp_all

/-- `>>`: division by `2ᵏ`. -/
theorem shr_desugar (x k : ℕ) : x / 2 ^ k = x >>> k := (Nat.shiftRight_eq_div_pow x k).symm

/-- `<<`: keep the low `n - k` bits, then scale; this is the shift reduced mod `2ⁿ`. -/
theorem shl_desugar (n x k : ℕ) (hk : k ≤ n) : x % 2 ^ (n - k) * 2 ^ k = (x <<< k) % 2 ^ n := by
  rw [Nat.shiftLeft_eq, show 2 ^ n = 2 ^ (n - k) * 2 ^ k by rw [← pow_add, Nat.sub_add_cancel hk],
    Nat.mul_mod_mul_right]

/-- `cat(x, y)` with `y : Bits[m]`: `x` shifted above `y`'s bits, or-ed with `y`. -/
theorem cat_desugar (x y m : ℕ) (hy : y < 2 ^ m) : x * 2 ^ m + y = (x <<< m) ||| y := by
  rw [← Nat.shiftLeft_add_eq_or_of_lt hy, Nat.shiftLeft_eq]

/-- A bit select: bit `i` of `x` is set exactly when `x / 2ⁱ % 2 = 1`. -/
theorem bit_desugar (x i : ℕ) : bitAt x i = 1 ↔ x.testBit i = true := by
  rw [bitAt, Nat.testBit_eq_decide_div_mod_eq, decide_eq_true_iff]

/-! ### Native bitwise operators (M7)

The image's `and`, `or` and `xor` are bitwise on non-negative operands (`Sti.apply`). On the
carriers of `Bits[n]` (values below `2ⁿ`) one node is therefore the HDL operator exactly, with
no reduction needed; on Bool's carriers 0 and 1 it is the logical operator, as before. -/

theorem and_native (t : Sti.Ty) (n x y : ℕ) (hy : y < 2 ^ n) :
    Sti.apply .and t x y 0 = (((x &&& y) % 2 ^ n : ℕ) : ℤ) := by
  rw [Nat.mod_eq_of_lt (Nat.and_lt_two_pow x hy)]; rfl

theorem or_native (t : Sti.Ty) (n x y : ℕ) (hx : x < 2 ^ n) (hy : y < 2 ^ n) :
    Sti.apply .or t x y 0 = (((x ||| y) % 2 ^ n : ℕ) : ℤ) := by
  rw [Nat.mod_eq_of_lt (Nat.or_lt_two_pow hx hy)]; rfl

theorem xor_native (t : Sti.Ty) (n x y : ℕ) (hx : x < 2 ^ n) (hy : y < 2 ^ n) :
    Sti.apply .xor t x y 0 = (((x ^^^ y) % 2 ^ n : ℕ) : ℤ) := by
  rw [Nat.mod_eq_of_lt (Nat.xor_lt_two_pow hx hy)]; rfl

/-- On Bool's carriers the bitwise operators are the logical ones the image had before M7. -/
theorem and_bool (t : Sti.Ty) (a b : Bool) :
    Sti.apply .and t (Sti.b2i a) (Sti.b2i b) 0 = Sti.b2i (a && b) := by
  cases a <;> cases b <;> rfl

theorem or_bool (t : Sti.Ty) (a b : Bool) :
    Sti.apply .or t (Sti.b2i a) (Sti.b2i b) 0 = Sti.b2i (a || b) := by
  cases a <;> cases b <;> rfl

theorem xor_bool (t : Sti.Ty) (a b : Bool) :
    Sti.apply .xor t (Sti.b2i a) (Sti.b2i b) 0 = Sti.b2i (a != b) := by
  cases a <;> cases b <;> rfl

end Strachey.Bits

end
