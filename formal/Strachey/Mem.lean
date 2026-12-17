/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Mathlib.Logic.Function.Basic
public import Mathlib.Data.List.Basic

/-!
# Memories (M3): `mem` is a register of function type

A memory of `n` words is, in the semantics, one register holding a function from addresses to
words. A read gives the function's value at the address, and a write gives the next value of
the register: the function updated at the address. Reads see the register, so they see the
contents before this tick's writes. Several writes in one tick apply in statement order, so
the later one wins.

The tools (cpp/src/front.cpp) carry a memory as one register per word. A read is a balanced
tree of muxes comparing the address with midpoints (`readTree`), and a write sets each word's
next value to `if en ∧ a = k then v else (its previous next value)` (`writeWords`). These
theorems show that the two descriptions agree.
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

end Strachey.Mem

end
