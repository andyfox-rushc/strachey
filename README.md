# Strachey

A formal, graph-based functional language for hardware design. Designs run
slowly on a host and fast on any FPGA, from the same compiled image, with no
place-and-route and no recompilation. Their parallel structure comes from proved
lattice decompositions.

The language is named after Christopher Strachey (1916–1975).

| path | |
|---|---|
| `idea.txt` | the original statement of the idea |
| `docs/strachey-idea-summary.pdf` | the agreed summary of the idea (built by `docs/make_idea_pdf.py`) |
| `docs/plan.md` | the implementation plan: milestones M0–M7 |
| `spec/strachey-core.md` | the core definition: FCore, its synchronous meaning, partitions and the decomposition theorem, the portable image format `.sti` (draft) |
| `formal/` | the Lean 4 proofs (Theorem 7, parallel decomposition; the `Mod[1001]` → 7/11/13 channels instance) |
| `tests/` | top-level conformance checks |
| `strachey-0.1/` | the first prototype, Strachey 0.1 (originally written under the working name *Weft*): typed language, model checker, C host runtime, 16-PE AC701 overlay. See `strachey-0.1/README.md`; run `make test` there. |

`make check` builds the proofs, verifies they use only Lean's standard axioms, and runs the prototype's tests. It needs Lean 4 via [elan](https://github.com/leanprover/elan).
