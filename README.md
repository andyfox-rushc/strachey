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
| `cpp/` | the C++ host: `.sti` image encoder and decoder, the graph reducer, `decompose` (`make -C cpp`, then `cpp/build/strachey`) |
| `examples/` | M1 designs (`mac.strachey`: the Mod[1001] multiply–accumulate that `decompose` splits into 7/11/13 lanes) |
| `tests/` | top-level conformance checks (`tests/m1/run.sh`: the M1 host acceptance tests) |
| `strachey-0.1/` | the first prototype, Strachey 0.1 (originally written under the working name *Weft*): typed language, model checker, C host runtime, 16-PE AC701 overlay. See `strachey-0.1/README.md`; run `make test` there. |

`make check` builds the proofs, verifies they use only Lean's standard axioms, runs the prototype's tests, builds the C++ host and runs the M1 acceptance tests.

The M1 flow, on the decomposition example:

```
cd strachey-0.1 && python3 -m strachey compile ../examples/mac.strachey -o /tmp/mac.sg && cd ..
cpp/build/strachey decompose /tmp/mac.sg --inst u --by 7,11,13 -o /tmp/mac_rns.sg
cpp/build/strachey compile /tmp/mac_rns.sg -o /tmp/mac_rns.sti
cpp/build/strachey run /tmp/mac_rns.sti --ticks 1000 --threads 4    # same checksum as /tmp/mac.sg
``` It needs Lean 4 via [elan](https://github.com/leanprover/elan).
