/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Data.Fintype.Card
public import Mathlib.Data.Fintype.EquivFin
public import Mathlib.Data.Finset.Card
public import Mathlib.Logic.Equiv.Fin.Basic

/-!
# Tables (M5): tabulation and the Ashenhurst–Curtis decomposition are exact

`strachey tabulate` (`cpp/src/tabulate.cpp`) replaces a cone of nodes, a function of a few
leaves with a small joint domain, by one table read. The index is the leaves' digits in mixed
radix, built by Horner's rule:

    idx = ((d₁ · c₂ + d₂) · c₃ + d₃) ...      dⱼ = leafⱼ - loⱼ < cⱼ = |leafⱼ|

and word `idx` of the table is the cone's value at those leaves. This is exact when the index
of every point lies inside the table (`horner_lt`) and different points have different
indexes (`horner_injective`): then the table has one word per point and no two points share one.

When the joint domain is too large for one table, the cone `f(a, b)` is split over a bound set
`A` and a free set `B` (Ashenhurst, Curtis). The partition matrix of `f` has a column
`f a : B → V` per value of `A`; its *column multiplicity* μ is the number of distinct columns.
With `cls a` the class of `a`'s column and `reps c` a representative of class `c`,

    f(a, b) = G (cls a · |B| + idx b)        G q = reps (q / |B|) (b at q % |B|)

where `h a = cls a · |B|` is one table over `A` and `G` one table of μ·|B| words (`curtis_sound`).
μ is the least number of codes any such split can use: `f` factors through `k` codes exactly
when μ ≤ k (`curtis_iff`), Ashenhurst's condition for a simple disjoint decomposition.
-/

@[expose] public section

namespace Strachey.Tabulate

/-! ### Mixed radix -/

theorem pair_lt {a b A B : ℕ} (ha : a < A) (hb : b < B) : a * B + b < A * B := by
  have h1 : a * B + b < (a + 1) * B := by rw [Nat.succ_mul]; omega
  exact Nat.lt_of_lt_of_le h1 (Nat.mul_le_mul_right B ha)

theorem pair_div {a b B : ℕ} (hb : b < B) : (a * B + b) / B = a := by
  rw [Nat.add_comm, Nat.add_mul_div_right _ _ (by omega), Nat.div_eq_of_lt hb, Nat.zero_add]

theorem pair_mod {a b B : ℕ} (hb : b < B) : (a * B + b) % B = b := by
  rw [Nat.add_comm, Nat.add_mul_mod_self_right, Nat.mod_eq_of_lt hb]

/-- Horner's rule over (digit, radix) pairs, from an accumulator: the tool's index. -/
def horner : List (ℕ × ℕ) → ℕ → ℕ
  | [], acc => acc
  | (d, c) :: r, acc => horner r (acc * c + d)

/-- The product of the radixes: the table's size. -/
def size (ds : List (ℕ × ℕ)) : ℕ := (ds.map Prod.snd).prod

/-- Every digit is below its radix. -/
def Digits (ds : List (ℕ × ℕ)) : Prop := ∀ p ∈ ds, p.1 < p.2

/-- **The index lies inside the table.** -/
theorem horner_lt (ds : List (ℕ × ℕ)) (h : Digits ds) {acc A : ℕ} (ha : acc < A) :
    horner ds acc < A * size ds := by
  induction ds generalizing acc A with
  | nil => simpa [horner, size] using ha
  | cons p r ih =>
    obtain ⟨d, c⟩ := p
    have hd : d < c := h (d, c) (List.mem_cons_self ..)
    have := ih (fun q hq => h q (List.mem_cons_of_mem _ hq)) (pair_lt ha hd)
    simpa [horner, size, Nat.mul_assoc] using this

/-- **Different points have different indexes** (for the same radixes). -/
theorem horner_injective (ds es : List (ℕ × ℕ)) (hd : Digits ds) (he : Digits es)
    (hc : ds.map Prod.snd = es.map Prod.snd) {a b : ℕ} (h : horner ds a = horner es b) :
    a = b ∧ ds = es := by
  induction ds generalizing es a b with
  | nil =>
    cases es with
    | nil => exact ⟨h, rfl⟩
    | cons _ _ => simp at hc
  | cons p r ih =>
    cases es with
    | nil => simp at hc
    | cons q s =>
      obtain ⟨d, c⟩ := p
      obtain ⟨e, c'⟩ := q
      simp only [List.map_cons, List.cons.injEq] at hc
      obtain ⟨rfl, hrs⟩ := hc
      have hdc : d < c := hd (d, c) (List.mem_cons_self ..)
      have hec : e < c := he (e, c) (List.mem_cons_self ..)
      obtain ⟨h1, h2⟩ := ih s (fun x hx => hd x (List.mem_cons_of_mem _ hx))
        (fun x hx => he x (List.mem_cons_of_mem _ hx)) hrs h
      have hde : d = e := by rw [← pair_mod (a := a) hdc, h1, pair_mod hec]
      have hab : a = b := by rw [← pair_div (a := a) hdc, h1, pair_div hec]
      exact ⟨hab, by rw [hde, h2]⟩

/-- **A table is its cone.** If `enc` gives every point its own index (`dec ∘ enc = id`), the
table whose word `q` is `f (dec q)` holds, at `enc x`, the value `f x`. -/
theorem table_sound {X V : Type*} (f : X → V) (enc : X → ℕ) (dec : ℕ → X)
    (h : ∀ x, dec (enc x) = x) (x : X) : (fun q => f (dec q)) (enc x) = f x := by
  simp [h]

/-! ### Ashenhurst–Curtis -/

/-- **The decomposition is exact.** `bidx` numbers the free set (`bs` inverts it), `cls` gives
each bound-set value its column's class and `reps` a representative column per class. Then the
table `G`, indexed by `h a + idx b` with `h a = cls a · |B|`, gives back `f`. -/
theorem curtis_sound {α β V : Type*} (f : α → β → V) (nB : ℕ) (bidx : β → ℕ) (bs : ℕ → β)
    (hb : ∀ b, bidx b < nB ∧ bs (bidx b) = b) (cls : α → ℕ) (reps : ℕ → β → V)
    (hcls : ∀ a, reps (cls a) = f a) (a : α) (b : β) :
    (fun q => reps (q / nB) (bs (q % nB))) (cls a * nB + bidx b) = f a b := by
  simp only [pair_div (hb b).1, pair_mod (hb b).1, (hb b).2, hcls]

/-- The column multiplicity: the number of distinct columns of the partition matrix. -/
noncomputable def mu {α β V : Type*} [Fintype α] [DecidableEq (β → V)] (f : α → β → V) : ℕ :=
  (Finset.univ.image f).card

/-- **Ashenhurst's condition.** `f` factors as `g (h a) b` through `k` codes exactly when its
column multiplicity is at most `k`. So the tool's classes, numbered `0..μ-1`, use as few codes
as any decomposition over this bound set can. -/
theorem curtis_iff {α β V : Type*} [Fintype α] [Nonempty α] [DecidableEq (β → V)] (f : α → β → V)
    (k : ℕ) : (∃ (h : α → Fin k) (g : Fin k → β → V), ∀ a, f a = g (h a)) ↔ mu f ≤ k := by
  constructor
  · rintro ⟨h, g, hf⟩
    have hsub : Finset.univ.image f ⊆ Finset.univ.image g := by
      intro x hx
      obtain ⟨a, -, rfl⟩ := Finset.mem_image.mp hx
      exact Finset.mem_image.mpr ⟨h a, Finset.mem_univ _, (hf a).symm⟩
    calc mu f ≤ (Finset.univ.image g).card := Finset.card_le_card hsub
      _ ≤ Finset.univ.card := Finset.card_image_le
      _ = k := by simp
  · intro hk
    classical
    set S := Finset.univ.image f with hSdef
    -- number the distinct columns 0..μ-1, inside Fin k
    let e : S ≃ Fin (Fintype.card S) := Fintype.equivFin S
    have hS : Fintype.card S ≤ k := by rw [Fintype.card_coe]; exact hk
    let col : α → S := fun a => ⟨f a, Finset.mem_image_of_mem f (Finset.mem_univ a)⟩
    refine ⟨fun a => Fin.castLE hS (e (col a)),
      fun c => if hc : c.val < Fintype.card S then (e.symm ⟨c.val, hc⟩).val
        else f (Classical.arbitrary α), fun a => ?_⟩
    have hlt : (Fin.castLE hS (e (col a))).val < Fintype.card S := (e (col a)).isLt
    dsimp only
    simp only [hlt, ↓reduceDIte]
    have : (⟨(Fin.castLE hS (e (col a))).val, hlt⟩ : Fin (Fintype.card S)) = e (col a) :=
      Fin.ext rfl
    rw [this, Equiv.symm_apply_apply]

end Strachey.Tabulate

end
