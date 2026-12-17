/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Logic.Function.Basic
public import Mathlib.Data.List.Basic
public import Strachey.Sti

/-!
# Memories (M3): `mem` is a register of function type

A memory of `n` words is, in the semantics, one register holding a function from addresses to
words. A read gives the function's value at the address, and a write gives the next value of
the register: the function updated at the address. Reads see the register, so they see the
contents before this tick's writes. Several writes in one tick apply in statement order, so
the later one wins.

In M3 the tools carried a memory as one register per word. A read was a balanced tree of
muxes comparing the address with midpoints (`readTree`), and a write set each word's next value
to `if en ∧ a = k then v else (its previous next value)` (`writeWords`). The first theorems show
that this desugaring agrees with the function-update semantics.

Since M4 the image carries memories directly (spec §6.6): an instance's memory area is an
array, a read is `mrd` (the array's word), and the tick's writes are applied in order by
`Sti.writeMem`, which is how the engine writes its block RAM. `writeMem_eq` shows that this is
the same function-update semantics, so the image-level memory and M3's desugaring agree.
-/

@[expose] public section

namespace Strachey.Mem

variable {V : Type*}

/-- The read tree over words `lo..hi`: `if a < mid then (left half) else (right half)`. -/
def readTree (w : ℕ → V) (a : ℕ) (lo hi : ℕ) : V :=
  if h : lo < hi then
    let mid := (lo + hi + 1) / 2
    if a < mid then readTree w a lo (mid - 1) else readTree w a mid hi
  else w lo
termination_by hi - lo
decreasing_by all_goals omega

/-- **Reads**: for an address in range, the mux tree selects that word. -/
theorem readTree_eq (w : ℕ → V) (a lo hi : ℕ) (h1 : lo ≤ a) (h2 : a ≤ hi) :
    readTree w a lo hi = w a := by
  induction lo, hi using readTree.induct a with
  | case1 lo hi hlt mid hmid ih =>
    rw [readTree]; simp only [hlt, ↓reduceDIte]
    simp only [mid] at hmid ih ⊢
    simp only [hmid, ↓reduceIte]
    exact ih h1 (by omega)
  | case2 lo hi hlt mid hmid ih =>
    rw [readTree]; simp only [hlt, ↓reduceDIte]
    simp only [mid] at hmid ih ⊢
    simp only [hmid, ↓reduceIte]
    exact ih (by omega) h2
  | case3 lo hi hlt =>
    rw [readTree]; simp only [hlt, ↓reduceDIte]
    have : a = lo := by omega
    rw [this]

/-- One write, word by word: each word takes `v` when enabled and addressed. -/
def writeWords (en : Bool) (a : ℕ) (v : V) (m : ℕ → V) : ℕ → V :=
  fun k => if en = true ∧ a = k then v else m k

/-- **Writes**: the word-by-word form is the function update. -/
theorem writeWords_eq (en : Bool) (a : ℕ) (v : V) (m : ℕ → V) :
    writeWords en a v m = if en then Function.update m a v else m := by
  funext k
  cases en <;> by_cases h : a = k <;> simp [writeWords, Function.update, h, eq_comm]

/-- A tick's writes `(enable, address, value)`, in statement order. -/
def applyWrites (ws : List (Bool × ℕ × V)) (m : ℕ → V) : ℕ → V :=
  ws.foldl (fun m w => writeWords w.1 w.2.1 w.2.2 m) m

/-- The function-update semantics of a tick's writes. -/
def updates (ws : List (Bool × ℕ × V)) (m : ℕ → V) : ℕ → V :=
  ws.foldl (fun m w => if w.1 then Function.update m w.2.1 w.2.2 else m) m

theorem applyWrites_eq (ws : List (Bool × ℕ × V)) (m : ℕ → V) :
    applyWrites ws m = updates ws m := by
  induction ws generalizing m with
  | nil => rfl
  | cons w ws ih =>
    simp only [applyWrites, updates, List.foldl_cons] at ih ⊢
    rw [writeWords_eq]
    exact ih _

/-- **Later writes win**: of two enabled writes to one address in a tick, the word holds the
later value. -/
theorem later_wins (a : ℕ) (v₁ v₂ : V) (m : ℕ → V) :
    applyWrites [(true, a, v₁), (true, a, v₂)] m a = v₂ := by
  simp [applyWrites_eq, updates]

/-- **Read-before-write**: a read in a tick sees the old contents; the written value appears
in the next tick's register. -/
theorem read_before_write (w : ℕ → V) (a b lo hi : ℕ) (v : V) (h1 : lo ≤ b) (h2 : b ≤ hi) :
    readTree w b lo hi = w b ∧ readTree (writeWords true a v w) b lo hi =
      Function.update w a v b := by
  refine ⟨readTree_eq w b lo hi h1 h2, ?_⟩
  rw [readTree_eq _ b lo hi h1 h2, writeWords_eq]
  rfl

/-! ### The image-level memory (M4) -/

/-- One in-bounds array write is a function update of the array's words. -/
theorem getD_setIfInBounds (m : Array Int) (a : ℕ) (v : Int) (ha : a < m.size) (i : ℕ) :
    (m.setIfInBounds a v).getD i 0 = Function.update (fun k => m.getD k 0) a v i := by
  by_cases h : a = i
  · subst h; simp [Array.getD, Array.size_setIfInBounds, ha, Function.update]
  · rw [Function.update_of_ne (Ne.symm h)]
    simp only [Array.getD, Array.size_setIfInBounds]
    split <;> simp_all

/-- **The engine's memory writes are the function-update semantics.** Applying a tick's
writes to the memory area in order (`Sti.writeMem`) gives, word by word, `updates`: when every
write stays inside the area (the loaders check this), the later of two writes to one word wins
and the reads, made before, see the old contents. -/
theorem writeMem_eq (ws : List (Bool × ℕ × Int)) (m : Array Int) (h : ∀ w ∈ ws, w.2.1 < m.size)
    (i : ℕ) : (Sti.writeMem ws m).getD i 0 = updates ws (fun k => m.getD k 0) i := by
  induction ws generalizing m with
  | nil => rfl
  | cons w ws ih =>
    simp only [Sti.writeMem, updates, List.foldl_cons] at ih ⊢
    by_cases hw : w.1 = true
    · simp only [hw, ↓reduceIte]
      have hs : (m.setIfInBounds w.2.1 w.2.2).size = m.size := Array.size_setIfInBounds
      rw [ih _ (fun x hx => hs ▸ h x (List.mem_cons_of_mem _ hx))]
      have hf : (fun k => (m.setIfInBounds w.2.1 w.2.2).getD k 0) =
          Function.update (fun k => m.getD k 0) w.2.1 w.2.2 :=
        funext (getD_setIfInBounds m _ _ (h w (List.mem_cons_self ..)))
      rw [hf]
    · simp only [hw, Bool.false_eq_true, ↓reduceIte]
      exact ih m (fun x hx => h x (List.mem_cons_of_mem _ hx))

end Strachey.Mem

end
