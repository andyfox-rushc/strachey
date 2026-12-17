/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Data.BitVec
public import Mathlib.Data.ZMod.QuotientRing
public import Mathlib.Algebra.Ring.Pi

/-!
# Representations (M3): two's complement and RNS refine the integer datapath

Strachey's types are mathematical value sets. How a value is carried (two's complement,
residues, ...) is a separate *representation* choice (spec 0.1 §4.2). For operator `o` a
representation needs an implementation `ô` with

  **(R_o)**  `ρ (o v₁ … vₙ) = ô (ρ v₁) … (ρ vₙ)`.

For the ring fragment of FCore (`add`, `sub`, `mul`, `neg`, constants) both representations
used by the tools are ring homomorphisms out of `ℤ`, so `R_o` is `map_add`, `map_mul`, ...
and one theorem (`eval_hom`) refines every expression at once. What a representation *loses*
is the window: an `n`-bit two's complement value, or a residue vector over moduli with product
`M`, determines the integer only within a window of `2ⁿ` (resp. `M`) consecutive values. The
static side condition that makes decoding exact is exactly what range inference computes
(`RExpr.range`, the rules of `prims.result_type`), proved sound here (`range_sound`):

* `twos_refine`: if the inferred range fits `[-2ⁿ⁻¹, 2ⁿ⁻¹)`, the `n`-bit datapath's result,
  read as a signed integer, is the exact value; order and equality are then implemented
  directly on the bit vectors (`twos_slt`, `twos_eq`);
* `rns_refine`: if the inferred range is narrower than `M = ∏ mᵢ` (pairwise coprime), the
  channel-wise datapath's result decodes (CRT) to the exact value.

Order comparisons, division, `sat` and `narrow` have no channel-wise RNS implementation: the
tools convert at those nodes, and the theorem tells them where a value may stay in residues.
-/

@[expose] public section

namespace Strachey.Repr

open scoped Function

/-- The ring fragment of FCore's integer datapath. -/
inductive RExpr where
  | var (i : ℕ)
  | const (c : ℤ)
  | add (a b : RExpr)
  | sub (a b : RExpr)
  | mul (a b : RExpr)
  | neg (a : RExpr)
  deriving Repr, DecidableEq

/-- Evaluation in any commutative ring: `ℤ` is the meaning; `BitVec n`, `ZMod m` and
residue vectors are representations. -/
def RExpr.eval {R : Type*} [CommRing R] (ρ : ℕ → R) : RExpr → R
  | var i => ρ i
  | const c => c
  | add a b => a.eval ρ + b.eval ρ
  | sub a b => a.eval ρ - b.eval ρ
  | mul a b => a.eval ρ * b.eval ρ
  | neg a => -a.eval ρ

/-- **Refinement, ring fragment.** A representation that is a ring homomorphism commutes with
evaluation: computing on representations gives the representation of the exact value. -/
theorem eval_hom {R S : Type*} [CommRing R] [CommRing S] (f : R →+* S) (ρ : ℕ → R)
    (e : RExpr) : f (e.eval ρ) = e.eval (fun i => f (ρ i)) := by
  induction e with
  | var i => rfl
  | const c => simp [RExpr.eval]
  | add a b iha ihb => simp [RExpr.eval, iha, ihb]
  | sub a b iha ihb => simp [RExpr.eval, iha, ihb]
  | mul a b iha ihb => simp [RExpr.eval, iha, ihb]
  | neg a iha => simp [RExpr.eval, iha]

/-! ## Range inference -/

/-- An integer interval `lo..hi`, as in `Int[lo..hi]`. -/
structure Itv where
  lo : ℤ
  hi : ℤ
  deriving Repr, DecidableEq

/-- `x ∈ lo..hi`. -/
def Itv.Mem (I : Itv) (x : ℤ) : Prop := I.lo ≤ x ∧ x ≤ I.hi

/-- Interval multiplication: the hull of the four corner products (`prims._corners`). -/
def Itv.mul (A B : Itv) : Itv :=
  ⟨min (min (A.lo * B.lo) (A.lo * B.hi)) (min (A.hi * B.lo) (A.hi * B.hi)),
   max (max (A.lo * B.lo) (A.lo * B.hi)) (max (A.hi * B.lo) (A.hi * B.hi))⟩

/-- The inferred range of an expression, given the ranges of its variables: the rules of
`prims.result_type` (and of the C++ front end) for `add`, `sub`, `mul`, `neg`, constants. -/
def RExpr.range (box : ℕ → Itv) : RExpr → Itv
  | var i => box i
  | const c => ⟨c, c⟩
  | add a b => ⟨(a.range box).lo + (b.range box).lo, (a.range box).hi + (b.range box).hi⟩
  | sub a b => ⟨(a.range box).lo - (b.range box).hi, (a.range box).hi - (b.range box).lo⟩
  | mul a b => (a.range box).mul (b.range box)
  | neg a => ⟨-(a.range box).hi, -(a.range box).lo⟩

theorem Itv.mul_mem {A B : Itv} {x y : ℤ} (hx : A.Mem x) (hy : B.Mem y) :
    (A.mul B).Mem (x * y) := by
  obtain ⟨a, b⟩ := A
  obtain ⟨c, d⟩ := B
  simp only [Itv.Mem, Itv.mul] at *
  have hxy : min (a * y) (b * y) ≤ x * y ∧ x * y ≤ max (a * y) (b * y) := by
    rcases le_total 0 y with hy0 | hy0
    · exact ⟨min_le_of_left_le (mul_le_mul_of_nonneg_right hx.1 hy0),
        le_max_of_le_right (mul_le_mul_of_nonneg_right hx.2 hy0)⟩
    · exact ⟨min_le_of_right_le (mul_le_mul_of_nonpos_right hx.2 hy0),
        le_max_of_le_left (mul_le_mul_of_nonpos_right hx.1 hy0)⟩
  have hty : ∀ t : ℤ, min (t * c) (t * d) ≤ t * y ∧ t * y ≤ max (t * c) (t * d) := by
    intro t
    rcases le_total 0 t with ht | ht
    · exact ⟨min_le_of_left_le (mul_le_mul_of_nonneg_left hy.1 ht),
        le_max_of_le_right (mul_le_mul_of_nonneg_left hy.2 ht)⟩
    · exact ⟨min_le_of_right_le (mul_le_mul_of_nonpos_left hy.2 ht),
        le_max_of_le_left (mul_le_mul_of_nonpos_left hy.1 ht)⟩
  constructor
  · exact le_trans (le_min (min_le_of_left_le (hty a).1) (min_le_of_right_le (hty b).1)) hxy.1
  · exact le_trans hxy.2 (max_le (le_max_of_le_left (hty a).2) (le_max_of_le_right (hty b).2))

/-- **Range inference is sound**: if every variable lies in its declared range, the exact value
of the expression lies in its inferred range. -/
theorem range_sound (box : ℕ → Itv) (ρ : ℕ → ℤ) (hρ : ∀ i, (box i).Mem (ρ i)) :
    ∀ e : RExpr, (e.range box).Mem (e.eval ρ)
  | .var i => hρ i
  | .const c => ⟨le_rfl, le_rfl⟩
  | .add a b => by
    have ha := range_sound box ρ hρ a
    have hb := range_sound box ρ hρ b
    simp only [RExpr.range, RExpr.eval, Itv.Mem] at *
    omega
  | .sub a b => by
    have ha := range_sound box ρ hρ a
    have hb := range_sound box ρ hρ b
    simp only [RExpr.range, RExpr.eval, Itv.Mem] at *
    omega
  | .mul a b => Itv.mul_mem (range_sound box ρ hρ a) (range_sound box ρ hρ b)
  | .neg a => by
    have ha := range_sound box ρ hρ a
    simp only [RExpr.range, RExpr.eval, Itv.Mem] at *
    omega

/-! ## Two's complement -/

/-- The `n`-bit two's complement representation: the ring map `ℤ → BitVec n`. -/
def twos (n : ℕ) : ℤ →+* BitVec n := Int.castRingHom (BitVec n)

/-- Per-operator lemmas (R_o): the bit-vector operators implement the integer ones, mod `2ⁿ`. -/
theorem twos_add (n : ℕ) (x y : ℤ) : twos n (x + y) = twos n x + twos n y := map_add _ _ _
theorem twos_sub (n : ℕ) (x y : ℤ) : twos n (x - y) = twos n x - twos n y := map_sub _ _ _
theorem twos_mul (n : ℕ) (x y : ℤ) : twos n (x * y) = twos n x * twos n y := map_mul _ _ _
theorem twos_neg (n : ℕ) (x : ℤ) : twos n (-x) = -twos n x := map_neg _ _

/-- Decoding: in the window `[-2ⁿ⁻¹, 2ⁿ⁻¹)`, reading the bits as a signed integer is exact. -/
theorem twos_toInt {n : ℕ} (hn : 0 < n) {x : ℤ} (h : -2 ^ (n - 1) ≤ x) (h' : x < 2 ^ (n - 1)) :
    (twos n x).toInt = x :=
  BitVec.toInt_ofInt_eq_self hn h h'

/-- Signed comparison on bit vectors implements `<` within the window. -/
theorem twos_slt {n : ℕ} (hn : 0 < n) {x y : ℤ}
    (hx : -2 ^ (n - 1) ≤ x ∧ x < 2 ^ (n - 1)) (hy : -2 ^ (n - 1) ≤ y ∧ y < 2 ^ (n - 1)) :
    (twos n x).slt (twos n y) = true ↔ x < y := by
  rw [BitVec.slt_iff_toInt_lt, twos_toInt hn hx.1 hx.2, twos_toInt hn hy.1 hy.2]

/-- Bit-vector equality implements `=` within the window. -/
theorem twos_eq {n : ℕ} (hn : 0 < n) {x y : ℤ}
    (hx : -2 ^ (n - 1) ≤ x ∧ x < 2 ^ (n - 1)) (hy : -2 ^ (n - 1) ≤ y ∧ y < 2 ^ (n - 1)) :
    twos n x = twos n y ↔ x = y := by
  constructor
  · intro h
    rw [← twos_toInt hn hx.1 hx.2, ← twos_toInt hn hy.1 hy.2, h]
  · rintro rfl
    rfl

/-- **Two's complement refines the datapath.** If range inference puts the result in the
`n`-bit window, computing on `n`-bit vectors (from inputs in their declared ranges) and reading
the result as a signed integer gives the exact value. -/
theorem twos_refine {n : ℕ} (hn : 0 < n) (box : ℕ → Itv) (e : RExpr)
    (hfit : -2 ^ (n - 1) ≤ (e.range box).lo ∧ (e.range box).hi < 2 ^ (n - 1))
    (ρ : ℕ → ℤ) (hρ : ∀ i, (box i).Mem (ρ i)) :
    (e.eval (fun i => twos n (ρ i))).toInt = e.eval ρ := by
  have hr := range_sound box ρ hρ e
  rw [← eval_hom]
  exact twos_toInt hn (le_trans hfit.1 hr.1) (lt_of_le_of_lt hr.2 hfit.2)

/-! ## Binary encodings of a value set (`as binary`, `as offset`, `as gray`, `as onehot`)

These store a value of a range `lo..hi` (the carrier of an `Int`, `Mod` or enum type) as a bit
pattern. Each is exact on its window: decoding gives the value back, so choosing one never
changes what a design means. The widths are the ones `strachey repr` checks and reports. -/

/-- Offset binary in `n` bits: `x ↦ x − lo`. Unsigned binary is the case `lo = 0`. -/
def offset (n : ℕ) (lo x : ℤ) : BitVec n := BitVec.ofNat n (x - lo).toNat

/-- Offset binary is exact on the window `[lo, lo + 2ⁿ)`. -/
theorem offset_exact {n : ℕ} {lo x : ℤ} (h : lo ≤ x) (h' : x < lo + 2 ^ n) :
    lo + ((offset n lo x).toNat : ℤ) = x := by
  have h0 : ((x - lo).toNat : ℤ) = x - lo := Int.toNat_of_nonneg (by omega)
  have hlt : (x - lo).toNat < 2 ^ n := by
    have : ((x - lo).toNat : ℤ) < ((2 ^ n : ℕ) : ℤ) := by push_cast; omega
    exact_mod_cast this
  simp only [offset, BitVec.toNat_ofNat, Nat.mod_eq_of_lt hlt]
  omega

/-- Unsigned binary is exact on `[0, 2ⁿ)`. -/
theorem binary_exact {n : ℕ} {x : ℤ} (h : 0 ≤ x) (h' : x < 2 ^ n) :
    ((offset n 0 x).toNat : ℤ) = x := by
  simpa using offset_exact (n := n) (lo := 0) h (by simpa using h')

/-- The reflected Gray code of a carrier value: neighbours differ in one bit. -/
def gray (x : ℕ) : ℕ := x ^^^ (x >>> 1)

/-- The Gray code stays in the width of the value. -/
theorem gray_lt {n x : ℕ} (h : x < 2 ^ n) : gray x < 2 ^ n :=
  Nat.xor_lt_two_pow h (lt_of_le_of_lt (Nat.shiftRight_le x 1) h)

/-- The Gray code is exact: distinct values have distinct codes. -/
theorem gray_injective : Function.Injective gray := by
  intro a b h
  apply Nat.eq_of_testBit_eq
  have hbit : ∀ i, (a.testBit i ^^ a.testBit (i + 1)) = (b.testBit i ^^ b.testBit (i + 1)) := by
    intro i
    have := congrArg (fun n => n.testBit i) h
    simpa [gray, Nat.testBit_xor, Nat.testBit_shiftRight, Nat.add_comm] using this
  have high : ∀ i, a + b ≤ i → a.testBit i = b.testBit i := by
    intro i hi
    have ha : a < 2 ^ i :=
      lt_of_lt_of_le Nat.lt_two_pow_self (Nat.pow_le_pow_right (by norm_num) (by omega))
    have hb : b < 2 ^ i :=
      lt_of_lt_of_le Nat.lt_two_pow_self (Nat.pow_le_pow_right (by norm_num) (by omega))
    rw [Nat.testBit_lt_two_pow ha, Nat.testBit_lt_two_pow hb]
  have down : ∀ k i, a + b - k ≤ i → a.testBit i = b.testBit i := by
    intro k
    induction k with
    | zero => intro i hi; exact high i (by omega)
    | succ k ih =>
      intro i hi
      by_cases hk : a + b - k ≤ i
      · exact ih i hk
      · have h1 := hbit i
        have h2 := ih (i + 1) (by omega)
        rw [h2] at h1
        cases ha : a.testBit i <;> cases hb : b.testBit i <;> cases b.testBit (i + 1) <;> simp_all
  intro i
  exact down (a + b) i (by omega)

/-- One-hot: value `x` of `lo..hi` sets bit `x − lo` alone. -/
def onehot (lo x : ℤ) : ℕ := 2 ^ (x - lo).toNat

/-- One-hot fits `hi − lo + 1` bits ... -/
theorem onehot_lt {lo x : ℤ} {n : ℕ} (h : lo ≤ x) (h' : x < lo + n) : onehot lo x < 2 ^ n :=
  Nat.pow_lt_pow_right (by norm_num) (by omega)

/-- ... and is exact. -/
theorem onehot_injective {lo x y : ℤ} (hx : lo ≤ x) (hy : lo ≤ y) (h : onehot lo x = onehot lo y) :
    x = y := by
  have := Nat.pow_right_injective (le_refl 2) h
  omega

/-! ## Residue number systems -/

section RNS

variable {k : ℕ} (m : Fin k → ℕ)

/-- The residue representation over moduli `m`: the ring map `x ↦ (x mod mᵢ)ᵢ`. -/
def rns : ℤ →+* (∀ i, ZMod (m i)) := RingHom.pi fun i => Int.castRingHom (ZMod (m i))

/-- Per-operator lemmas (R_o): every channel computes independently (no carries between them). -/
theorem rns_add (x y : ℤ) (i : Fin k) : rns m (x + y) i = rns m x i + rns m y i := by
  simp [rns]
theorem rns_sub (x y : ℤ) (i : Fin k) : rns m (x - y) i = rns m x i - rns m y i := by
  simp [rns]
theorem rns_mul (x y : ℤ) (i : Fin k) : rns m (x * y) i = rns m x i * rns m y i := by
  simp [rns]
theorem rns_neg (x : ℤ) (i : Fin k) : rns m (-x) i = -rns m x i := by
  simp [rns]

variable (hm : Pairwise (Nat.Coprime on m))

/-- CRT decoding into the window `lo .. lo + M - 1`, `M = ∏ mᵢ`. -/
noncomputable def rnsDec (lo : ℤ) (v : ∀ i, ZMod (m i)) : ℤ :=
  lo + (((ZMod.prodEquivPi m hm).symm v - (lo : ZMod (∏ i, m i))).val : ℤ)

theorem rnsDec_rns {lo x : ℤ} (h : lo ≤ x ∧ x < lo + ∏ i, (m i : ℤ)) :
    rnsDec m hm lo (rns m x) = x := by
  have hM : 0 < ∏ i, m i := by
    have : (0 : ℤ) < ∏ i, (m i : ℤ) := by omega
    exact_mod_cast this
  have : NeZero (∏ i, m i) := ⟨hM.ne'⟩
  have hcrt : (ZMod.prodEquivPi m hm).symm (rns m x) = (x : ZMod (∏ i, m i)) := by
    rw [RingEquiv.symm_apply_eq]
    funext i
    simp [rns]
  have hval : (((x - lo : ℤ) : ZMod (∏ i, m i)).val : ℤ) = x - lo := by
    rw [ZMod.val_intCast]
    exact Int.emod_eq_of_lt (by omega) (by push_cast; omega)
  simp only [rnsDec, hcrt]
  push_cast at hval ⊢
  omega

/-- **RNS refines the datapath.** If range inference makes the result's range narrower than
`M = ∏ mᵢ` (pairwise coprime moduli), computing channel-wise on residues (from inputs in their
declared ranges) and decoding by CRT into the inferred window gives the exact value. -/
theorem rns_refine (box : ℕ → Itv) (e : RExpr)
    (hfit : (e.range box).hi < (e.range box).lo + ∏ i, (m i : ℤ))
    (ρ : ℕ → ℤ) (hρ : ∀ i, (box i).Mem (ρ i)) :
    rnsDec m hm (e.range box).lo (e.eval (fun i => rns m (ρ i))) = e.eval ρ := by
  have hr := range_sound box ρ hρ e
  rw [← eval_hom]
  exact rnsDec_rns m hm ⟨hr.1, lt_of_le_of_lt hr.2 hfit⟩

end RNS

theorem coprime_7_11_13 : Pairwise (Nat.Coprime on ![7, 11, 13]) := by
  intro i j h
  simp only [Function.onFun]
  fin_cases i <;> fin_cases j <;> first | exact absurd rfl h | decide

/-- The M1 example's lanes as an instance: moduli 7, 11, 13 are pairwise coprime, so any
datapath whose inferred range is narrower than 1001 runs exactly in three carry-free lanes. -/
theorem rns_7_11_13 (box : ℕ → Itv) (e : RExpr)
    (hfit : (e.range box).hi < (e.range box).lo + 1001)
    (ρ : ℕ → ℤ) (hρ : ∀ i, (box i).Mem (ρ i)) :
    rnsDec ![7, 11, 13] coprime_7_11_13 (e.range box).lo
      (e.eval (fun i => rns ![7, 11, 13] (ρ i))) = e.eval ρ :=
  rns_refine _ coprime_7_11_13 box e (by simpa [Fin.prod_univ_succ] using hfit) ρ hρ

end Strachey.Repr

end
