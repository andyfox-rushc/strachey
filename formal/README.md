# formal: the Lean 4 development of Strachey

Machine-checked definitions and theorems for `spec/strachey-core.md`.

| file | contents |
|---|---|
| `Strachey/Machine.lean` | machines, partitions (`Setoid`), substitution property, partition pairs; **Theorem 7** (parallel decomposition) in lattice form and in quotient-function (`decompose … by`) form |
| `Strachey/Crt.lean` | the M1 example: the `Mod[1001]` accumulator realised exactly by independent `Mod[7]`, `Mod[11]`, `Mod[13]` channels |

Build with `lake build` (Lean via elan; Mathlib's cache via `lake exe cache get`).
The theorems depend only on Lean's standard axioms (`propext`, `Quot.sound`,
`Classical.choice`); `make check` at the top level verifies this.

Note: this machine's git (2.25) is too old for Lake's package fetch. Mathlib and its
dependencies were fetched with shallow clones at the revisions in `lake-manifest.json`.
