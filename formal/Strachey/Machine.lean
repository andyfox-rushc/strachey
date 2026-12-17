/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Order.Setoid.Basic
public import Mathlib.Logic.Function.Basic

/-!
# Machines, partitions and the parallel decomposition theorem

This is spec `strachey-core.md` §5: Theorem 7.

A partition of any value set is a `Setoid`; Mathlib orders setoids by refinement into a
complete lattice whose bottom `⊥` is the identity partition (every value alone).
A partition has the *substitution property* (Hartmanis–Stearns) for a machine if it is
respected by the next-state function. If SP partitions meet in `⊥`, the machine is realised
exactly by its quotient machines running in parallel, with no communication between them.
-/

@[expose] public section

namespace Strachey

/-- A Mealy machine with states `S`, inputs `I` and outputs `O` (spec §4.2). -/
structure Machine (S I O : Type*) where
  δ : S → I → S
  ω : S → I → O

variable {S I O : Type*}

namespace Machine

/-- The state reached from `s` after the inputs `is` (oldest first). -/
def run (M : Machine S I O) (s : S) : List I → S
  | [] => s
  | i :: is => M.run (M.δ s i) is

/-- **Substitution property** (Hartmanis–Stearns): equivalent states go to equivalent states. -/
def SP (M : Machine S I O) (π : Setoid S) : Prop :=
  ∀ ⦃s s' : S⦄, π s s' → ∀ i, π (M.δ s i) (M.δ s' i)

/-- **Partition pair** `(π, π')`: `π`-equivalent states go to `π'`-equivalent states.
`SP M π` is `IsPair M π π`. Used for serial decompositions (M2). -/
def IsPair (M : Machine S I O) (π π' : Setoid S) : Prop :=
  ∀ ⦃s s' : S⦄, π s s' → ∀ i, π' (M.δ s i) (M.δ s' i)

theorem sp_iff_isPair (M : Machine S I O) (π : Setoid S) : M.SP π ↔ M.IsPair π π := Iff.rfl

/-- The next-state function of the quotient machine `M/π`, well defined by SP. -/
def qδ (M : Machine S I O) (π : Setoid S) (h : M.SP π) (q : Quotient π) (i : I) :
    Quotient π :=
  Quotient.map (fun s => M.δ s i) (fun _ _ hab => h hab i) q

@[simp] theorem qδ_mk (M : Machine S I O) (π : Setoid S) (h : M.SP π) (s : S) (i : I) :
    M.qδ π h (Quotient.mk π s) i = Quotient.mk π (M.δ s i) := rfl

/-- Running the quotient machine. -/
def qrun (M : Machine S I O) (π : Setoid S) (h : M.SP π) (q : Quotient π) : List I → Quotient π
  | [] => q
  | i :: is => M.qrun π h (M.qδ π h q i) is

/-- The quotient machine tracks the original: `[run s is] = qrun [s] is`. -/
theorem mk_run (M : Machine S I O) (π : Setoid S) (h : M.SP π) (s : S) (is : List I) :
    Quotient.mk π (M.run s is) = M.qrun π h (Quotient.mk π s) is := by
  induction is generalizing s with
  | nil => rfl
  | cons i is ih => simp [run, qrun, ih]

/-- Meet equal to the identity partition, stated elementwise. -/
theorem iInf_eq_bot_iff {ι : Type*} (π : ι → Setoid S) :
    (⨅ j, π j) = ⊥ ↔ ∀ s s', (∀ j, π j s s') → s = s' := by
  constructor
  · intro h s s' hs
    have : (⨅ j, π j) s s' := by
      rw [iInf, Setoid.sInf_iff]
      rintro _ ⟨j, rfl⟩
      exact hs j
    rw [h, Setoid.bot_def] at this
    exact this
  · intro h
    apply le_antisymm _ bot_le
    rw [Setoid.le_def]
    intro x y hxy
    rw [iInf, Setoid.sInf_iff] at hxy
    rw [Setoid.bot_def]
    exact h x y (fun j => hxy _ ⟨j, rfl⟩)

/-- **Theorem 7 (parallel decomposition).** Let `π j` be SP partitions whose meet is the
identity partition. Then the map `h s = ([s]_j)_j` into the product of the quotient machines

1. is injective, and
2. commutes with every run: `h (run s is) = (qrun_j [s]_j is)_j`.

So `M` is realised exactly by the quotient machines `M/π j` running in parallel. -/
theorem parallel_decomposition {ι : Type*} (M : Machine S I O) (π : ι → Setoid S)
    (hsp : ∀ j, M.SP (π j)) (hmeet : (⨅ j, π j) = ⊥) :
    Function.Injective (fun s (j : ι) => Quotient.mk (π j) s) ∧
    ∀ s is, (fun j => Quotient.mk (π j) (M.run s is)) =
            (fun j => M.qrun (π j) (hsp j) (Quotient.mk (π j) s) is) := by
  refine ⟨?_, ?_⟩
  · intro s s' hss'
    apply (iInf_eq_bot_iff π).1 hmeet
    intro j
    exact Quotient.exact (congrFun hss' j)
  · intro s is
    funext j
    exact M.mk_run (π j) (hsp j) s is

/-- **Outputs (Theorem 7, part 3).** Outputs are a function of the parallel state: there is a
reconstruction `r` with `r ∘ h = id`, so `ω s i = ω (r (h s)) i` for every run. -/
theorem outputs_reconstructed {ι : Type*} [Nonempty S] (M : Machine S I O)
    (π : ι → Setoid S) (hmeet : (⨅ j, π j) = ⊥) :
    ∃ r : (∀ j, Quotient (π j)) → S,
      ∀ s i, M.ω s i = M.ω (r (fun j => Quotient.mk (π j) s)) i := by
  have hinj : Function.Injective (fun s (j : ι) => Quotient.mk (π j) s) := by
    intro s s' hss'
    exact (iInf_eq_bot_iff π).1 hmeet s s' (fun j => Quotient.exact (congrFun hss' j))
  obtain ⟨r, hr⟩ := hinj.hasLeftInverse
  exact ⟨r, fun s i => by rw [hr s]⟩

/-! ### Decomposition by quotient functions (spec §5.4, `decompose … by { q₁, …, q_k }`)

In Strachey a partition is presented by a quotient function `q : S → T`. If each `q j`
is a homomorphism onto a machine `N j` (it commutes with the next-state functions), then
`ker (q j)` has SP, and the meet of the kernels is `⊥` iff the `q j` jointly separate states.
The compiler emits exactly the machines `N j`; this theorem is their correctness. -/

/-- `q` is a homomorphism from `M`'s transitions onto the machine `N` (outputs ignored). -/
def IsHom {T O' : Type*} (M : Machine S I O) (N : Machine T I O') (q : S → T) : Prop :=
  ∀ s i, q (M.δ s i) = N.δ (q s) i

theorem IsHom.run {T O' : Type*} {M : Machine S I O} {N : Machine T I O'} {q : S → T}
    (h : M.IsHom N q) (s : S) (is : List I) : q (M.run s is) = N.run (q s) is := by
  induction is generalizing s with
  | nil => rfl
  | cons i is ih => simp only [Machine.run, ih, h s i]

/-- The kernel of a homomorphism has the substitution property. -/
theorem IsHom.sp_ker {T O' : Type*} {M : Machine S I O} {N : Machine T I O'} {q : S → T}
    (h : M.IsHom N q) : M.SP (Setoid.ker q) := by
  intro s s' hss' i
  rw [Setoid.ker_def] at hss' ⊢
  rw [h, h, hss']

/-- Kernels meet in the identity partition iff the quotient functions jointly separate states. -/
theorem iInf_ker_eq_bot_iff {ι : Type*} {T : ι → Type*} (q : ∀ j, S → T j) :
    (⨅ j, Setoid.ker (q j)) = ⊥ ↔ Function.Injective (fun s j => q j s) := by
  rw [iInf_eq_bot_iff]
  constructor
  · intro h s s' hss'
    exact h s s' (fun j => (Setoid.ker_def).2 (congrFun hss' j))
  · intro h s s' hs
    exact h (funext fun j => (Setoid.ker_def).1 (hs j))

/-- **Theorem 7, homomorphism form.** If each `q j` is a homomorphism onto `N j` and the
`q j` jointly separate states, then running the machines `N j` independently, in parallel,
tracks `M` exactly, and `M`'s outputs are recovered from their states. -/
theorem decompose_by {ι : Type*} {T : ι → Type*} {O' : ι → Type*} [Nonempty S]
    (M : Machine S I O) (N : ∀ j, Machine (T j) I (O' j)) (q : ∀ j, S → T j)
    (hhom : ∀ j, M.IsHom (N j) (q j)) (hsep : Function.Injective (fun s j => q j s)) :
    (∀ s is, (fun j => q j (M.run s is)) = (fun j => (N j).run (q j s) is)) ∧
    ∃ r : (∀ j, T j) → S, ∀ s is i,
      M.ω (M.run s is) i = M.ω (r (fun j => (N j).run (q j s) is)) i := by
  refine ⟨fun s is => funext fun j => (hhom j).run s is, ?_⟩
  obtain ⟨r, hr⟩ := hsep.hasLeftInverse
  refine ⟨r, fun s is i => ?_⟩
  have : (fun j => (N j).run (q j s) is) = (fun j => q j (M.run s is)) :=
    funext fun j => ((hhom j).run s is).symm
  rw [this, hr]

end Machine

end Strachey

end
