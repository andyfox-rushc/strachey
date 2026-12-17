/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Data.List.Basic

/-!
# Elaboration soundness (M3): sharing and constant folding preserve meaning

The elaborator (cpp/src/front.cpp, as strachey-0.1/strachey/elab.py) turns each process into
a graph. It inlines functions and `let`s, which gives expression trees, and builds them into
an operator graph with **hash-consing**: a node equal to one already built is not built
again, so equal subexpressions are shared. It also **folds constants**: an operator whose
operands are all constants becomes a constant. This file proves that this construction
preserves meaning:

* a graph is a list of nodes whose operands name earlier nodes (`WF`), and its meaning is
  the value of each node (`valAt`);
* `build` is the elaborator's builder: operands first, then the node, reused when present,
  folded when its operands are constants;
* `build_sound`: building any tree from any well-formed graph keeps the graph well formed,
  only appends to it (so earlier nodes keep their values), and returns a node whose value is
  the tree's value.

Operators are binary here. Unary and ternary nodes, and the side conditions on the
simplifications the elaborator also applies (`if true`, `x and false`, ...), follow the same
pattern.
-/

@[expose] public section

namespace Strachey.Elab

variable {α : Type*} [DecidableEq α]

/-- An expression tree after inlining: leaves are inputs and registers (by slot), constants,
and binary operators. -/
inductive Tm (α : Type*) where
  | leaf (k : ℕ)
  | const (c : Int)
  | bin (o : α) (a b : Tm α)

/-- A graph node; operands are indices of earlier nodes. -/
inductive Node (α : Type*) where
  | leaf (k : ℕ)
  | const (c : Int)
  | bin (o : α) (i j : ℕ)
  deriving DecidableEq

variable (sem : α → Int → Int → Int) (ρ : ℕ → Int)

/-- The meaning of a tree, given the operators' meaning and the leaves' values. -/
def Tm.eval : Tm α → Int
  | .leaf k => ρ k
  | .const c => c
  | .bin o a b => sem o (a.eval) (b.eval)

/-- The value of node `i` of graph `g`. -/
def valAt (g : List (Node α)) (i : ℕ) : Int :=
  match g[i]? with
  | some (.leaf k) => ρ k
  | some (.const c) => c
  | some (.bin o a b) =>
    if _ha : a < i then if _hb : b < i then sem o (valAt g a) (valAt g b) else 0 else 0
  | none => 0
termination_by i

/-- Well formed: every operand names an earlier node (the causality rule). -/
def WF (g : List (Node α)) : Prop :=
  ∀ i (h : i < g.length) o a b, g[i] = .bin o a b → a < i ∧ b < i

/-- Where `x` first occurs in `l`. -/
def findNode (x : Node α) : List (Node α) → Option ℕ
  | [] => none
  | y :: ys => if y = x then some 0 else (findNode x ys).map (· + 1)

theorem findNode_spec (x : Node α) :
    ∀ (l : List (Node α)) (i : ℕ), findNode x l = some i → ∃ h : i < l.length, l[i] = x
  | [], i, h => by simp [findNode] at h
  | y :: ys, i, h => by
    unfold findNode at h
    split_ifs at h with hy
    · cases h
      exact ⟨by simp, hy⟩
    · obtain ⟨j, hj, rfl⟩ := Option.map_eq_some_iff.1 h
      obtain ⟨hl, he⟩ := findNode_spec x ys j hj
      exact ⟨by simp; omega, by simpa using he⟩

/-- Add node `n`, or reuse an equal node (hash-consing). -/
def intern (g : List (Node α)) (n : Node α) : List (Node α) × ℕ :=
  match findNode n g with
  | some i => (g, i)
  | none => (g ++ [n], g.length)

/-- The elaborator's builder: operands first; an operator on two constants is folded. -/
def build : Tm α → List (Node α) → List (Node α) × ℕ
  | .leaf k, g => intern g (.leaf k)
  | .const c, g => intern g (.const c)
  | .bin o a b, g =>
    let r₁ := build a g
    let r₂ := build b r₁.1
    match r₁.1[r₁.2]?, r₂.1[r₂.2]? with
    | some (.const x), some (.const y) => intern r₂.1 (.const (sem o x y))   -- constant folding
    | _, _ => intern r₂.1 (.bin o r₁.2 r₂.2)

omit [DecidableEq α] in
/-- Appending nodes does not change the earlier nodes' values. -/
theorem valAt_append (g h : List (Node α)) : ∀ i, i < g.length → valAt sem ρ (g ++ h) i = valAt sem ρ g i := by
  intro i
  induction i using Nat.strongRecOn with
  | ind i ih =>
    intro hi
    rw [valAt, valAt, List.getElem?_append_left hi]
    split
    · rfl
    · rfl
    · rename_i o a b _
      split_ifs with ha hb
      · rw [ih a ha (by omega), ih b hb (by omega)]
      · rfl
      · rfl
    · rfl

omit [DecidableEq α] in
theorem valAt_const {g : List (Node α)} {i : ℕ} {c : Int} (h : g[i]? = some (.const c)) :
    valAt sem ρ g i = c := by
  rw [valAt, h]

omit [DecidableEq α] in
/-- A node's value, read through its definition. -/
theorem valAt_node (g : List (Node α)) (i : ℕ) (hi : i < g.length) (hwf : WF g) :
    valAt sem ρ g i = match g[i] with
      | .leaf k => ρ k
      | .const c => c
      | .bin o a b => sem o (valAt sem ρ g a) (valAt sem ρ g b) := by
  have hs : g[i]? = some g[i] := List.getElem?_eq_getElem hi
  rcases hn : g[i] with k | c | ⟨o, a, b⟩
  · rw [valAt, hs, hn]
  · rw [valAt, hs, hn]
  · have := hwf i hi o a b hn
    rw [valAt, hs, hn]
    simp [this.1, this.2]

theorem intern_spec (g : List (Node α)) (n : Node α) (hwf : WF g)
    (hn : ∀ o a b, n = .bin o a b → a < g.length ∧ b < g.length) :
    let r := intern g n
    WF r.1 ∧ (∃ h, r.1 = g ++ h) ∧ ∃ hlt : r.2 < r.1.length, r.1[r.2] = n := by
  unfold intern
  split
  · rename_i i hf
    obtain ⟨hl, he⟩ := findNode_spec n g i hf
    exact ⟨hwf, ⟨[], by simp⟩, hl, he⟩
  · refine ⟨?_, ⟨[n], rfl⟩, by simp, by simp⟩
    intro i hi o a b he
    by_cases hlt : i < g.length
    · rw [List.getElem_append_left hlt] at he
      exact hwf i hlt o a b he
    · have : i = g.length := by simp at hi; omega
      subst this
      simp at he
      have := hn o a b he
      omega

/-- **Elaboration soundness (sharing and folding).** Building a tree into a well-formed graph
keeps it well formed, only appends to it, and yields a node whose value is the tree's. -/
theorem build_sound : ∀ (t : Tm α) (g : List (Node α)), WF g →
    let r := build sem t g
    WF r.1 ∧ (∃ h, r.1 = g ++ h) ∧ r.2 < r.1.length ∧ valAt sem ρ r.1 r.2 = t.eval sem ρ
  | .leaf k, g, hwf => by
    obtain ⟨w, ext, hl, he⟩ := intern_spec g (.leaf k) hwf (by simp)
    refine ⟨w, ext, hl, ?_⟩
    show valAt sem ρ (intern g (.leaf k)).1 (intern g (.leaf k)).2 = _
    rw [valAt_node sem ρ _ _ hl w, he]
    rfl
  | .const c, g, hwf => by
    obtain ⟨w, ext, hl, he⟩ := intern_spec g (.const c) hwf (by simp)
    refine ⟨w, ext, hl, ?_⟩
    show valAt sem ρ (intern g (.const c)).1 (intern g (.const c)).2 = _
    rw [valAt_node sem ρ _ _ hl w, he]
    rfl
  | .bin o a b, g, hwf => by
    obtain ⟨w₁, ⟨h₁, e₁⟩, l₁, v₁⟩ := build_sound a g hwf
    obtain ⟨w₂, ⟨h₂, e₂⟩, l₂, v₂⟩ := build_sound b (build sem a g).1 w₁
    set r₁ := build sem a g with hr₁
    set r₂ := build sem b r₁.1 with hr₂
    -- the left operand's value survives building the right one
    have v₁' : valAt sem ρ r₂.1 r₁.2 = a.eval sem ρ := by
      rw [e₂, valAt_append sem ρ _ _ _ l₁, v₁]
    have hlen : r₁.1.length ≤ r₂.1.length := by rw [e₂]; simp
    have key : ∀ (n : Node α), (∀ o' x y, n = .bin o' x y → x < r₂.1.length ∧ y < r₂.1.length) →
        WF (intern r₂.1 n).1 ∧ (∃ h, (intern r₂.1 n).1 = g ++ h) ∧ ∃ hlt : (intern r₂.1 n).2 < (intern r₂.1 n).1.length,
          (intern r₂.1 n).1[(intern r₂.1 n).2] = n := by
      intro n hn
      obtain ⟨w, ⟨h, e⟩, rest⟩ := intern_spec r₂.1 n w₂ hn
      exact ⟨w, ⟨h₁ ++ h₂ ++ h, by rw [e, e₂, e₁]; simp⟩, rest⟩
    -- the value of the node interned on top of r₂
    have val_on_top : ∀ (n : Node α) (hn : ∀ o' x y, n = .bin o' x y → x < r₂.1.length ∧ y < r₂.1.length),
        valAt sem ρ (intern r₂.1 n).1 (intern r₂.1 n).2 = match n with
          | .leaf k => ρ k
          | .const c => c
          | .bin o' x y => sem o' (valAt sem ρ r₂.1 x) (valAt sem ρ r₂.1 y) := by
      intro n hn
      obtain ⟨w, ⟨h, e⟩, hl, he⟩ := intern_spec r₂.1 n w₂ hn
      rw [valAt_node sem ρ _ _ hl w, he]
      cases n with
      | leaf k => rfl
      | const c => rfl
      | bin o' x y =>
        obtain ⟨hx, hy⟩ := hn o' x y rfl
        simp only
        rw [e, valAt_append sem ρ _ _ _ hx, valAt_append sem ρ _ _ _ hy]
    show WF (build sem (.bin o a b) g).1 ∧ _
    simp only [build]
    rw [← hr₁, ← hr₂]
    split
    · -- both operands are constants: the node is folded
      rename_i x y hx hy
      have nb : ∀ o' x' y', (Node.const (sem o x y) : Node α) = .bin o' x' y' →
          x' < r₂.1.length ∧ y' < r₂.1.length := by simp
      obtain ⟨w, ext, hl, -⟩ := key _ nb
      refine ⟨w, ext, hl, ?_⟩
      rw [val_on_top _ nb]
      -- the operands' values are the constants
      have cx : valAt sem ρ r₂.1 r₁.2 = x := by
        apply valAt_const
        rw [e₂, List.getElem?_append_left l₁]
        exact hx
      have cy : valAt sem ρ r₂.1 r₂.2 = y := valAt_const sem ρ hy
      rw [Tm.eval, ← v₁', ← v₂, cx, cy]
    · have nb : ∀ o' x' y', (Node.bin o r₁.2 r₂.2 : Node α) = .bin o' x' y' →
          x' < r₂.1.length ∧ y' < r₂.1.length := by
        intro o' x' y' h
        simp only [Node.bin.injEq] at h
        obtain ⟨-, rfl, rfl⟩ := h
        exact ⟨by omega, l₂⟩
      obtain ⟨w, ext, hl, -⟩ := key _ nb
      refine ⟨w, ext, hl, ?_⟩
      rw [val_on_top _ nb]
      show sem o (valAt sem ρ r₂.1 r₁.2) (valAt sem ρ r₂.1 r₂.2) = sem o (a.eval sem ρ) (b.eval sem ρ)
      rw [v₁', v₂]

/-- From the empty graph: the elaborated node computes the tree. -/
theorem elaborate_sound (t : Tm α) :
    valAt sem ρ (build sem t []).1 (build sem t []).2 = t.eval sem ρ :=
  (build_sound sem ρ t [] (by intro i h; simp at h)).2.2.2

end Strachey.Elab

end
