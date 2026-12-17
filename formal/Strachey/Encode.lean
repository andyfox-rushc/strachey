/-
Copyright (c) 2026 Andrew Fox. All rights reserved.
Authors: Andrew Fox, Claude
-/
module

public import Strachey.Machine

/-!
# State assignment (M5): an encoded machine has the original's outputs

`strachey encode` (`cpp/src/encode.cpp`) gives each enum register a code: an injective map
`enc : S → C` into words, chosen to make the logic small (by two-level minimisation of every
next-state and output bit, over the candidates binary, Gray, one-hot and assignments that embed
symbolic minimisation's face constraints). The encoded process keeps the code in its register;
a decoding table `dec` gives the symbol back wherever the register is used, and an encoding
table gives the code of the next state.

That is the machine `M.encode enc dec` below. When `dec` inverts `enc` on the states, the
encoded machine started from `enc s` produces, for every input sequence, exactly the outputs of
`M` from `s` (`encode_outputs`), and its state is always the code of `M`'s (`encode_run`).
Which codes are chosen does not matter for correctness, only for size: any injective
assignment has such a `dec` (`exists_dec`). The tool checks `dec (enc s) = s` for every state
when it builds the tables, and Z3 proves each encoded process equal to its original (a miter
whose registers are compared through `dec`).
-/

@[expose] public section

namespace Strachey.Machine

variable {S C I O : Type*}

/-- The machine on codes: decode, step, encode. -/
def encode (M : Machine S I O) (enc : S → C) (dec : C → S) : Machine C I O where
  δ c i := enc (M.δ (dec c) i)
  ω c i := M.ω (dec c) i

/-- The outputs along an input sequence (oldest first). -/
def outputs (M : Machine S I O) (s : S) : List I → List O
  | [] => []
  | i :: is => M.ω s i :: M.outputs (M.δ s i) is

/-- **The encoded machine's state is always the code of the original's.** -/
theorem encode_run (M : Machine S I O) (enc : S → C) (dec : C → S) (h : ∀ s, dec (enc s) = s)
    (s : S) (is : List I) : (M.encode enc dec).run (enc s) is = enc (M.run s is) := by
  induction is generalizing s with
  | nil => rfl
  | cons i is ih =>
    have hδ : (M.encode enc dec).δ (enc s) i = enc (M.δ s i) := by simp [encode, h]
    change (M.encode enc dec).run ((M.encode enc dec).δ (enc s) i) is = enc (M.run (M.δ s i) is)
    rw [hδ, ih]

/-- **State assignment is sound:** from the code of the initial state, the encoded machine has
the original's outputs on every input sequence. -/
theorem encode_outputs (M : Machine S I O) (enc : S → C) (dec : C → S)
    (h : ∀ s, dec (enc s) = s) (s : S) (is : List I) :
    (M.encode enc dec).outputs (enc s) is = M.outputs s is := by
  induction is generalizing s with
  | nil => rfl
  | cons i is ih =>
    have hδ : (M.encode enc dec).δ (enc s) i = enc (M.δ s i) := by simp [encode, h]
    have hω : (M.encode enc dec).ω (enc s) i = M.ω s i := by simp [encode, h]
    change (M.encode enc dec).ω (enc s) i ::
        (M.encode enc dec).outputs ((M.encode enc dec).δ (enc s) i) is =
      M.ω s i :: M.outputs (M.δ s i) is
    rw [hδ, hω, ih]

/-- Every injective assignment has a decoder (so any choice of distinct codes is sound). -/
theorem exists_dec [Nonempty S] (enc : S → C) (hinj : Function.Injective enc) :
    ∃ dec : C → S, ∀ s, dec (enc s) = s :=
  ⟨Function.invFun enc, Function.leftInverse_invFun hinj⟩

end Strachey.Machine

end
