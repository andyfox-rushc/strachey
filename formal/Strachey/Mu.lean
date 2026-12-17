/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Strachey.Machine
public import Mathlib.Data.List.Basic

/-!
# μFP: circuit combinators and their laws (M3)

Sheeran's μFP describes circuits by combining smaller ones. Here a circuit is a `Machine`
(a Mealy machine: a combinational step plus a state register) and the combinators build
machines from machines:

* `lift f`: a combinational circuit (no state);
* `mu f s₀`: μFP's `μ`, feedback through a register: `f : S × I → O × S`;
* `delay a`: one register (`μ` of the swap);
* `M ⨾ N`: serial composition (μFP's `;`: `M` first);
* `M ‖ N`: parallel composition, on pairs;
* `vmap n M`: `n` copies side by side, on vectors (μFP's `map`);
* `row f`, `col f`: a chain of cells passing a carry, laid out in space.

Two circuits are equal when, from their initial states, they produce the same outputs for
every input sequence (`Equiv`). The laws below are the ones transformations use:
`;` is associative with `lift id` as its unit, `‖` interchanges with `;`, `map` fuses,
retiming moves a register across combinational logic, and space–time folding trades a row
of cells in one tick for one cell over many ticks.
-/

@[expose] public section

namespace Strachey.Mu

open Machine

variable {S T U I J O P Q : Type*}

/-- The output sequence of `M` from state `s` for the inputs `is`. -/
def outs (M : Machine S I O) : S → List I → List O
  | _, [] => []
  | s, i :: is => M.ω s i :: outs M (M.δ s i) is

/-- Behavioural equality of two circuits with their initial states. -/
def Equiv (M : Machine S I O) (s : S) (N : Machine T I O) (t : T) : Prop :=
  ∀ is, outs M s is = outs N t is

theorem Equiv.refl (M : Machine S I O) (s : S) : Equiv M s M s := fun _ => rfl
theorem Equiv.symm {M : Machine S I O} {s : S} {N : Machine T I O} {t : T}
    (h : Equiv M s N t) : Equiv N t M s := fun is => (h is).symm
theorem Equiv.trans {M : Machine S I O} {s : S} {N : Machine T I O} {t : T}
    {K : Machine U I O} {u : U} (h : Equiv M s N t) (h' : Equiv N t K u) : Equiv M s K u :=
  fun is => (h is).trans (h' is)

/-! ## The combinators -/

/-- A combinational circuit. -/
def lift (f : I → O) : Machine Unit I O where
  δ _ _ := ()
  ω _ i := f i

/-- μFP's `μ`: feedback through a register. `f` maps the input and the register's value to the
output and the register's next value. -/
def mu (f : I × S → O × S) : Machine S I O where
  δ s i := (f (i, s)).2
  ω s i := (f (i, s)).1

/-- One register: it outputs its value and stores its input. -/
def delay (α : Type*) : Machine α α α := mu fun p => (p.2, p.1)

/-- Serial composition `M ⨾ N`: `M`'s output feeds `N`. -/
def seq (M : Machine S I O) (N : Machine T O P) : Machine (S × T) I P where
  δ st i := (M.δ st.1 i, N.δ st.2 (M.ω st.1 i))
  ω st i := N.ω st.2 (M.ω st.1 i)

@[inherit_doc] infixl:70 " ⨾ " => seq

/-- Parallel composition `M ‖ N` on pairs of inputs. -/
def par (M : Machine S I O) (N : Machine T J P) : Machine (S × T) (I × J) (O × P) where
  δ st ij := (M.δ st.1 ij.1, N.δ st.2 ij.2)
  ω st ij := (M.ω st.1 ij.1, N.ω st.2 ij.2)

@[inherit_doc] infixr:65 " ‖ " => par

/-- `n` copies of `M` side by side, on vectors (μFP's `map`). -/
def vmap (n : ℕ) (M : Machine S I O) : Machine (Fin n → S) (Fin n → I) (Fin n → O) where
  δ s v := fun k => M.δ (s k) (v k)
  ω s v := fun k => M.ω (s k) (v k)

/-- A row of cells, in space: each cell takes the carry and its own input and passes on a
carry; the row's result is the last carry. -/
def row (f : A → I → A) (c : A) (xs : List I) : A := xs.foldl f c

/-- The carries along a row (the cells' outputs, left to right). -/
def rowOuts (f : A → I → A) (c : A) (xs : List I) : List A := (xs.scanl f c).tail

/-- A column: `n` cells stacked, each feeding the next. -/
def col (f : I → I) (n : ℕ) : I → I := f^[n]

/-! ## Laws of `⨾` and `lift` -/

@[simp] theorem outs_nil (M : Machine S I O) (s : S) : outs M s [] = [] := rfl
@[simp] theorem outs_cons (M : Machine S I O) (s : S) (i : I) (is : List I) :
    outs M s (i :: is) = M.ω s i :: outs M (M.δ s i) is := rfl

/-- A combinational circuit maps its inputs. -/
theorem outs_lift (f : I → O) (is : List I) : outs (lift f) () is = is.map f := by
  induction is with
  | nil => rfl
  | cons i is ih => exact congrArg₂ List.cons rfl ih

/-- Serial composition is composition of behaviours. -/
theorem outs_seq (M : Machine S I O) (N : Machine T O P) (s : S) (t : T) (is : List I) :
    outs (M ⨾ N) (s, t) is = outs N t (outs M s is) := by
  induction is generalizing s t with
  | nil => rfl
  | cons i is ih => exact congrArg₂ List.cons rfl (ih _ _)

/-- `⨾` is associative. -/
theorem seq_assoc (M : Machine S I O) (N : Machine T O P) (K : Machine U P Q) (s : S) (t : T)
    (u : U) : Equiv ((M ⨾ N) ⨾ K) ((s, t), u) (M ⨾ (N ⨾ K)) (s, (t, u)) := by
  intro is
  simp [outs_seq]

/-- `lift id` is a unit for `⨾`, on both sides. -/
theorem lift_id_seq (M : Machine S I O) (s : S) : Equiv (lift id ⨾ M) ((), s) M s := by
  intro is
  simp [outs_seq, outs_lift]

theorem seq_lift_id (M : Machine S I O) (s : S) : Equiv (M ⨾ lift id) (s, ()) M s := by
  intro is
  simp [outs_seq, outs_lift]

/-- Combinational circuits compose as functions. -/
theorem lift_seq_lift (f : I → O) (g : O → P) :
    Equiv (lift f ⨾ lift g) ((), ()) (lift (g ∘ f)) () := by
  intro is
  simp [outs_seq, outs_lift]

/-! ## Laws of `‖` -/

theorem outs_par (M : Machine S I O) (N : Machine T J P) (s : S) (t : T) (is : List (I × J)) :
    outs (M ‖ N) (s, t) is = (outs M s (is.map Prod.fst)).zip (outs N t (is.map Prod.snd)) := by
  induction is generalizing s t with
  | nil => rfl
  | cons i is ih => exact congrArg₂ List.cons rfl (ih _ _)

/-- **Interchange**: two parallel pipelines are a pipeline of parallel stages. -/
theorem par_seq_interchange (M : Machine S I O) (N : Machine T J P) (K : Machine U O Q)
    {V R : Type*} (L : Machine V P R) (s : S) (t : T) (u : U) (v : V) :
    Equiv ((M ‖ N) ⨾ (K ‖ L)) ((s, t), (u, v)) ((M ⨾ K) ‖ (N ⨾ L)) ((s, u), (t, v)) := by
  intro is
  induction is generalizing s t u v with
  | nil => rfl
  | cons i is ih => exact congrArg₂ List.cons rfl (ih _ _ _ _)

/-! ## `map` fusion -/

/-- **Map fusion**: `map M ⨾ map N = map (M ⨾ N)`: two layers of `n` cells are one layer of
`n` two-stage cells. -/
theorem vmap_fusion (n : ℕ) (M : Machine S I O) (N : Machine T O P) (s : Fin n → S)
    (t : Fin n → T) :
    Equiv (vmap n M ⨾ vmap n N) (s, t) (vmap n (M ⨾ N)) (fun k => (s k, t k)) := by
  intro is
  induction is generalizing s t with
  | nil => rfl
  | cons i is ih =>
    simp only [outs_cons]
    exact congrArg₂ _ rfl (ih _ _)

/-- Each lane of `map M` behaves as `M` on its own lane of the inputs. -/
theorem vmap_lane (n : ℕ) (M : Machine S I O) (s : Fin n → S) (k : Fin n)
    (is : List (Fin n → I)) :
    (outs (vmap n M) s is).map (· k) = outs M (s k) (is.map (· k)) := by
  induction is generalizing s with
  | nil => rfl
  | cons i is ih => exact congrArg₂ List.cons rfl (ih _)

/-! ## Retiming -/

/-- **Retiming**: a register may move from the output of a combinational circuit to its input
(Leiserson–Saxe), with the register's initial value mapped through the circuit. -/
theorem retime (f : I → O) (a : I) :
    Equiv (lift f ⨾ delay O) ((), f a) (delay I ⨾ lift f) (a, ()) := by
  intro is
  induction is generalizing a with
  | nil => rfl
  | cons i is ih =>
    simp only [outs_cons]
    exact congrArg₂ _ rfl (ih i)

/-- A delay line: a value seen at the output is the input of the tick before. -/
theorem outs_delay (a : I) (is : List I) : outs (delay I) a is = (a :: is).dropLast := by
  induction is generalizing a with
  | nil => rfl
  | cons i is ih =>
    simp only [outs_cons, ih]
    cases is <;> rfl

/-! ## Space–time folding -/

/-- The cell of a row, run in time: one register holds the carry, and each tick consumes one
input. -/
def cellInTime (f : A → I → A) : Machine A I A where
  δ c i := f c i
  ω c i := f c i

/-- **Space–time folding**: a row of `n` cells evaluated in one tick produces the same carries
as one cell run for `n` ticks (and so the same result). It is the law that lets the tools
trade area for time, folding a row onto one processing element or unfolding it across many. -/
theorem fold_space_time (f : A → I → A) (c : A) (xs : List I) :
    outs (cellInTime f) c xs = rowOuts f c xs := by
  induction xs generalizing c with
  | nil => simp [rowOuts, List.scanl_nil]
  | cons x xs ih =>
    rw [outs_cons, ih]
    cases xs <;> simp [rowOuts, cellInTime, List.scanl_cons, List.scanl_nil]

theorem row_in_time (f : A → I → A) (c : A) (xs : List I) :
    (cellInTime f).run c xs = row f c xs := by
  induction xs generalizing c with
  | nil => rfl
  | cons x xs ih => exact ih _

/-- A row splits: the cells of `xs ++ ys` are the row over `xs`, then the row over `ys`. -/
theorem row_append (f : A → I → A) (c : A) (xs ys : List I) :
    row f c (xs ++ ys) = row f (row f c xs) ys := by
  simp [row, List.foldl_append]

/-- A column splits: `m + n` stacked cells are `n` cells, then `m` more. -/
theorem col_add (f : I → I) (m n : ℕ) : col f (m + n) = col f m ∘ col f n := by
  simp [col, Function.iterate_add]

end Strachey.Mu

end
