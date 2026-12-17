/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Data.List.Basic

/-!
# Elaboration soundness (M3): inlining, sharing, constant folding, path conditions and
# dead-node removal preserve meaning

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

The later sections prove the elaborator's other steps: **inlining** of `let`s, function calls
and instances (`inline_sound`, `elaborate_inline_sound`, `eval_rename`), **path conditions**
on `narrow` (`path_sound`: the strict graph computes the lazy source when the obligations
hold; `path_complete`: no false alarms), and **dead-node removal** with renumbering
(`prune_sound`, `prune_wf`).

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
/-- A node's value from its definition, without well-formedness. -/
theorem valAt_leaf {g : List (Node α)} {i k : ℕ} (h : g[i]? = some (.leaf k)) :
    valAt sem ρ g i = ρ k := by
  rw [valAt, h]

omit [DecidableEq α] in
theorem valAt_bin {g : List (Node α)} {i a b : ℕ} {o : α} (h : g[i]? = some (.bin o a b)) :
    valAt sem ρ g i =
      if a < i then if b < i then sem o (valAt sem ρ g a) (valAt sem ρ g b) else 0 else 0 := by
  rw [valAt, h]
  simp only [dite_eq_ite]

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

/-! ## Inlining

Before building, the elaborator inlines: a `let` and a call of a (non-recursive) function are
replaced by their definitions, substituted for the bound names. `Ex` is the source with `let`
and calls of binary functions from a table `fns` (parameters are names `0` and `1` in the
body). Its meaning `den` reads names from an environment and runs a call's body in a fresh
one. Calls are bounded by a depth `n` (the call graph is acyclic, so its depth bounds every
call chain); inlining stops at the same depth. `inline_sound`: inlining gives a tree with the
source's meaning, and `elaborate_inline_sound`: the graph built from it computes the source. -/

/-- Source expressions: names, constants, operators, `let`, and calls. -/
inductive Ex (α : Type*) where
  | var (x : ℕ)
  | lit (c : Int)
  | bin (o : α) (a b : Ex α)
  | let_ (x : ℕ) (e b : Ex α)
  | call (f : ℕ) (a b : Ex α)

/-- A call's fresh environment: the parameters `0` and `1`. -/
def params {β : Type*} (z u v : β) : ℕ → β := fun k => if k = 0 then u else if k = 1 then v else z

variable (fns : ℕ → Ex α)

/-- The source's meaning, with calls to depth `n`. -/
def den : ℕ → (ℕ → Int) → Ex α → Int
  | _, env, .var x => env x
  | _, _, .lit c => c
  | n, env, .bin o a b => sem o (den n env a) (den n env b)
  | n, env, .let_ x e b => den n (Function.update env x (den n env e)) b
  | 0, _, .call _ _ _ => 0
  | n + 1, env, .call f a b => den n (params 0 (den (n + 1) env a) (den (n + 1) env b)) (fns f)

/-- Inlining: names are replaced by the trees they stand for. -/
def inline : ℕ → (ℕ → Tm α) → Ex α → Tm α
  | _, σ, .var x => σ x
  | _, _, .lit c => .const c
  | n, σ, .bin o a b => .bin o (inline n σ a) (inline n σ b)
  | n, σ, .let_ x e b => inline n (Function.update σ x (inline n σ e)) b
  | 0, _, .call _ _ _ => .const 0
  | n + 1, σ, .call f a b =>
    inline n (params (.const 0) (inline (n + 1) σ a) (inline (n + 1) σ b)) (fns f)

omit [DecidableEq α] in
/-- **Inlining is sound**: the inlined tree means what the source means. -/
theorem inline_sound : ∀ (n : ℕ) (σ : ℕ → Tm α) (e : Ex α),
    (inline fns n σ e).eval sem ρ = den sem fns n (fun x => (σ x).eval sem ρ) e := by
  intro n
  induction n using Nat.strongRecOn with
  | ind n ihn =>
    intro σ e
    induction e generalizing σ with
    | var x => simp [inline, den]
    | lit c => simp [inline, den, Tm.eval]
    | bin o a b iha ihb => simp [inline, den, Tm.eval, iha, ihb]
    | let_ x e b ihe ihb =>
      simp only [inline, den]
      rw [ihb]
      congr 1
      funext y
      by_cases h : y = x
      · subst h; simp [ihe]
      · simp [Function.update, h]
    | call f a b iha ihb =>
      cases n with
      | zero => simp [inline, den, Tm.eval]
      | succ m =>
        simp only [inline, den]
        rw [ihn m (Nat.lt_succ_self m)]
        congr 1
        funext k
        simp only [params]
        split_ifs <;> simp [iha, ihb, Tm.eval]

/-- **Elaboration of the source is sound**: inline (with the leaves for the names), then build
with sharing and folding; the node computes the source's meaning. -/
theorem elaborate_inline_sound (n : ℕ) (e : Ex α) :
    let r := build sem (inline fns n Tm.leaf e) []
    valAt sem ρ r.1 r.2 =
      den sem fns n ρ e := by
  intro r
  rw [elaborate_sound, inline_sound]
  rfl

/-- Inlining an instance prefixes its registers' names: an injective renaming of leaves, which
changes nothing but where the leaves are read. -/
def Tm.rename (r : ℕ → ℕ) : Tm α → Tm α
  | .leaf k => .leaf (r k)
  | .const c => .const c
  | .bin o a b => .bin o (a.rename r) (b.rename r)

omit [DecidableEq α] in
theorem eval_rename (r : ℕ → ℕ) : ∀ t : Tm α, (t.rename r).eval sem ρ = t.eval sem (ρ ∘ r)
  | .leaf _ => rfl
  | .const _ => rfl
  | .bin o a b => by simp [Tm.rename, Tm.eval, eval_rename r a, eval_rename r b]

/-! ## Path conditions

Hardware evaluates both arms of a multiplexer every tick, so the graph computes `if` strictly
and `narrow` cannot fail in an arm that is not taken: the elaborator attaches to each `narrow`
the conjunction of the conditions of the `if`s around it (its *path condition*), and only a
`narrow` whose path condition holds is an obligation. The reference is the source's lazy
meaning `lev`, where an `if` evaluates only the taken arm and a failing `narrow` has no value.
`path_sound`: when every obligation holds, the graph's value is the source's. `path_complete`:
when the source has a value, every obligation holds (no false alarms). -/

/-- Expressions with `if` (on a value ≠ 0) and `narrow lo hi`. -/
inductive PE (α : Type*) where
  | var (k : ℕ)
  | lit (c : Int)
  | bin (o : α) (a b : PE α)
  | ite (c a b : PE α)
  | narrow (lo hi : Int) (a : PE α)

/-- The lazy (source) meaning: `none` when a `narrow` on the taken path fails. -/
def lev : PE α → Option Int
  | .var k => some (ρ k)
  | .lit c => some c
  | .bin o a b => do let x ← lev a; let y ← lev b; pure (sem o x y)
  | .ite c a b => do let v ← lev c; if v ≠ 0 then lev a else lev b
  | .narrow lo hi a => do let x ← lev a; if lo ≤ x ∧ x ≤ hi then some x else none

/-- The graph's (strict) value: both arms computed, and a `narrow` that is no obligation
clamps (spec 0.1 §5.2). -/
def sev : PE α → Int
  | .var k => ρ k
  | .lit c => c
  | .bin o a b => sem o (sev a) (sev b)
  | .ite c a b => if sev c ≠ 0 then sev a else sev b
  | .narrow lo hi a => max lo (min hi (sev a))

/-- The obligations under path condition `g`: each `narrow` reached with `g` true is in range. -/
def oblig : Prop → PE α → Prop
  | _, .var _ => True
  | _, .lit _ => True
  | g, .bin _ a b => oblig g a ∧ oblig g b
  | g, .ite c a b => oblig g c ∧ oblig (g ∧ sev sem ρ c ≠ 0) a ∧ oblig (g ∧ sev sem ρ c = 0) b
  | g, .narrow lo hi a => oblig g a ∧ (g → lo ≤ sev sem ρ a ∧ sev sem ρ a ≤ hi)

omit [DecidableEq α] in
theorem path_sound_under :
    ∀ (e : PE α) (g : Prop), oblig sem ρ g e → g → lev sem ρ e = some (sev sem ρ e)
  | .var _, _, _, _ => rfl
  | .lit _, _, _, _ => rfl
  | .bin o a b, g, ⟨ha, hb⟩, hg => by
    simp [lev, sev, path_sound_under a g ha hg, path_sound_under b g hb hg]
  | .ite c a b, g, ⟨hc, ha, hb⟩, hg => by
    simp only [lev, sev, path_sound_under c g hc hg, Option.bind_eq_bind, Option.bind_some]
    by_cases h : sev sem ρ c = 0
    · simp [h, path_sound_under b _ hb ⟨hg, h⟩]
    · simp [h, path_sound_under a _ ha ⟨hg, h⟩]
  | .narrow lo hi a, g, ⟨ha, hr⟩, hg => by
    obtain ⟨h1, h2⟩ := hr hg
    simp only [lev, sev, path_sound_under a g ha hg, Option.bind_eq_bind, Option.bind_some, h1, h2,
      and_self, ite_true, Option.some.injEq]
    omega

omit [DecidableEq α] in
/-- **Path conditions are sound**: if every obligation holds, the graph computes the source. -/
theorem path_sound (e : PE α) (h : oblig sem ρ True e) : lev sem ρ e = some (sev sem ρ e) :=
  path_sound_under sem ρ e True h trivial

omit [DecidableEq α] in
theorem path_complete_under : ∀ (e : PE α) (g : Prop), (g → (lev sem ρ e).isSome) → oblig sem ρ g e
  | .var _, _, _ => trivial
  | .lit _, _, _ => trivial
  | .bin o a b, g, h => by
    refine ⟨path_complete_under a g fun hg => ?_, path_complete_under b g fun hg => ?_⟩
    · have := h hg; simp [lev] at this; cases ha : lev sem ρ a <;> simp_all
    · have := h hg; simp [lev] at this
      cases ha : lev sem ρ a <;> cases hb : lev sem ρ b <;> simp_all
  | .ite c a b, g, h => by
    have hc : oblig sem ρ g c := path_complete_under c g fun hg => by
      have := h hg; simp [lev] at this; cases hc : lev sem ρ c <;> simp_all
    refine ⟨hc, path_complete_under a _ fun ⟨hg, hv⟩ => ?_,
      path_complete_under b _ fun ⟨hg, hv⟩ => ?_⟩
    · have := h hg
      simp only [lev, path_sound_under sem ρ c g hc hg, Option.bind_eq_bind,
        Option.bind_some] at this
      simpa [hv] using this
    · have := h hg
      simp only [lev, path_sound_under sem ρ c g hc hg, Option.bind_eq_bind,
        Option.bind_some] at this
      simpa [hv] using this
  | .narrow lo hi a, g, h => by
    have ha : oblig sem ρ g a := path_complete_under a g fun hg => by
      have := h hg; simp [lev] at this; cases ha : lev sem ρ a <;> simp_all
    refine ⟨ha, fun hg => ?_⟩
    have := h hg
    simp only [lev, path_sound_under sem ρ a g ha hg, Option.bind_eq_bind, Option.bind_some] at this
    by_contra hr
    simp [hr] at this

omit [DecidableEq α] in
/-- **No false alarms**: when the source has a value, every obligation holds. -/
theorem path_complete (e : PE α) (h : (lev sem ρ e).isSome) : oblig sem ρ True e :=
  path_complete_under sem ρ e True fun _ => h

/-! ## Dead-node removal

After building, the elaborator keeps only the nodes the outputs, next states and asserts
need, renumbered in order (`compact` in cpp/src/front.cpp). `live` is any set of nodes that
contains those roots and is closed under operands (the reachable set is the least one); node
`i` moves to `newIdx i`, the number of live nodes before it. `prune_sound`: every live node
keeps its value, and `prune_wf`: the pruned graph is well formed. -/

/-- Where live node `i` moves: the number of live nodes before it. -/
def newIdx (live : ℕ → Bool) (i : ℕ) : ℕ := ((List.range i).filter live).length

/-- A node with its operands renumbered. -/
def remap (live : ℕ → Bool) : Node α → Node α
  | .bin o a b => .bin o (newIdx live a) (newIdx live b)
  | n => n

/-- The live nodes, in order, renumbered. -/
def prune (g : List (Node α)) (live : ℕ → Bool) : List (Node α) :=
  ((List.range g.length).filter live).map fun i => remap live (g.getD i (.const 0))

/-- Closed: a live operator's operands are live. -/
def Closed (g : List (Node α)) (live : ℕ → Bool) : Prop :=
  ∀ i (h : i < g.length) o a b, live i → g[i] = .bin o a b → live a ∧ live b

omit [DecidableEq α] in
theorem newIdx_lt {live : ℕ → Bool} {a i : ℕ} (ha : live a) (hai : a < i) :
    newIdx live a < newIdx live i := by
  unfold newIdx
  obtain ⟨k, rfl⟩ := Nat.exists_eq_add_of_lt hai
  rw [show a + k + 1 = a + (k + 1) by omega, List.range_add, List.filter_append]
  simp only [List.length_append]
  have : 0 < (List.filter live (List.map (fun x => a + x) (List.range (k + 1)))).length := by
    apply List.length_pos_of_mem (a := a)
    simp [ha]
  omega

omit [DecidableEq α] in
theorem filter_range_at {live : ℕ → Bool} {i n : ℕ} (hl : live i) (hi : i < n) :
    ((List.range n).filter live)[newIdx live i]? = some i := by
  obtain ⟨k, rfl⟩ := Nat.exists_eq_add_of_lt hi
  rw [show i + k + 1 = i + (k + 1) by omega, List.range_add, List.filter_append,
    List.range_succ_eq_map]
  simp [newIdx, hl]

omit [DecidableEq α] in
theorem prune_at (g : List (Node α)) {live : ℕ → Bool} {i : ℕ} (hl : live i) (hi : i < g.length) :
    (prune g live)[newIdx live i]? = some (remap live g[i]) := by
  simp [prune, filter_range_at hl hi, List.getD_eq_getElem?_getD, hi]

omit [DecidableEq α] in
/-- **Dead-node removal is sound**: a live node keeps its value. -/
theorem prune_sound (g : List (Node α)) (live : ℕ → Bool) (hwf : WF g) (hc : Closed g live) :
    ∀ i, i < g.length → live i → valAt sem ρ (prune g live) (newIdx live i) = valAt sem ρ g i := by
  intro i
  induction i using Nat.strongRecOn with
  | ind i ih =>
    intro hi hl
    have hp := prune_at g hl hi
    have hs : g[i]? = some g[i] := List.getElem?_eq_getElem hi
    rcases hn : g[i] with k | c | ⟨o, a, b⟩
    · rw [hn] at hp hs
      rw [valAt_leaf sem ρ hp, valAt_leaf sem ρ hs]
    · rw [hn] at hp hs
      rw [valAt_const sem ρ hp, valAt_const sem ρ hs]
    · rw [hn] at hp hs
      obtain ⟨ha, hb⟩ := hwf i hi o a b hn
      obtain ⟨la, lb⟩ := hc i hi o a b hl hn
      rw [valAt_bin sem ρ hp, valAt_bin sem ρ hs]
      simp only [newIdx_lt la ha, newIdx_lt lb hb, ha, hb, ite_true]
      rw [ih a ha (by omega) la, ih b hb (by omega) lb]

omit [DecidableEq α] in
/-- The pruned graph is well formed. -/
theorem prune_wf (g : List (Node α)) (live : ℕ → Bool) (hwf : WF g) (hc : Closed g live) :
    WF (prune g live) := by
  intro j hj o a' b' he
  have hj' : j < ((List.range g.length).filter live).length := by simpa [prune] using hj
  set L := (List.range g.length).filter live with hL
  have hmem := List.mem_filter.mp (List.getElem_mem hj')
  have hLi : L[j] < g.length := List.mem_range.mp hmem.1
  have hlive : live L[j] = true := hmem.2
  -- L[j] sits at newIdx L[j], and L has no duplicates, so that index is j
  have hidx : newIdx live L[j] = j := by
    have h1 := filter_range_at hlive hLi
    rw [← hL] at h1
    have hlt : newIdx live L[j] < L.length := by
      by_contra hc'; rw [List.getElem?_eq_none (by omega)] at h1; cases h1
    have h3 : L[newIdx live L[j]] = L[j] := by
      rw [List.getElem?_eq_getElem hlt] at h1; exact Option.some.inj h1
    exact (List.Nodup.getElem_inj (List.nodup_range.sublist (List.filter_sublist))).mp h3
  have hp := prune_at g hlive hLi
  rw [hidx, List.getElem?_eq_getElem hj, he] at hp
  have hp' := Option.some.inj hp
  rcases hn : g[L[j]] with k | c | ⟨o2, a, b⟩
  · rw [hn] at hp'; cases hp'
  · rw [hn] at hp'; cases hp'
  · rw [hn] at hp'
    simp only [remap, Node.bin.injEq] at hp'
    obtain ⟨-, rfl, rfl⟩ := hp'
    obtain ⟨ha, hb⟩ := hwf _ hLi o2 a b hn
    obtain ⟨la, lb⟩ := hc _ hLi o2 a b hlive hn
    rw [← hidx]
    exact ⟨newIdx_lt la ha, newIdx_lt lb hb⟩

end Strachey.Elab

end
