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
| `docs/plan.md` | the implementation plan: milestones M0–M7, with progress and measurements |
| `spec/strachey-core.md` | the core definition: FCore, its synchronous meaning, partitions and the decomposition theorem, the portable image format `.sti` |
| `formal/` | Lean 4: Theorem 7 (parallel decomposition), the `Mod[1001]` → 7/11/13 instance, FCore images and their tick semantics (`Strachey/Sti.lean`, `Image.lean`), and the executable **Lean oracle** (`lake exe strachey-oracle x.sti`) |
| `cpp/` | the C++ host: `.sti` encoder and decoder, the graph reducer, `decompose`, `libstracheydev` (loads and runs images on an engine) and the prompt (`strachey repl`) |
| `rtl/` | the **parallel graph-reduction engine** (`rtl/engine/`, register map in `engine_map.md`), the UART host link (`rtl/link/`) and the vendor-independent unit `strachey_engine_system.v` |
| `platform/` | thin per-FPGA layers: `verilator` (simulation, 1/2/4 cores and the UART path), `ac701` (AMD Artix-7, Vivado), `gowin` (Yosys synthesis and gate-level simulation) |
| `examples/` | M1 designs (`mac.strachey`: the `Mod[1001]` multiply–accumulate that `decompose` splits into 7/11/13 lanes) |
| `tests/` | conformance: `check_axioms.sh`; `m1/run.sh` (host tools, `decompose`); `m1/executors.sh` (one `.sti` on every executor) |
| `strachey-0.1/` | the first prototype, Strachey 0.1 (originally written under the working name *Weft*): typed language, model checker, C host runtime, 16-PE AC701 overlay. See `strachey-0.1/README.md`; run `make test` there. |

`make check` builds the proofs and verifies they use only Lean's standard axioms, runs the prototype's tests, builds the C++ host, the Lean oracle and the Verilator engines, and runs the M1 acceptance tests. It needs Lean 4 via [elan](https://github.com/leanprover/elan), Verilator and Python 3. `make gowin` and `make ac701` run the slower vendor builds.

The M1 flow, on the decomposition example:

```
cd strachey-0.1 && python3 -m strachey compile ../examples/mac.strachey -o /tmp/mac.sg && cd ..
cpp/build/strachey decompose /tmp/mac.sg --inst u --by 7,11,13 -o /tmp/mac_rns.sg
cpp/build/strachey compile /tmp/mac_rns.sg -o /tmp/mac_rns.sti
cpp/build/strachey run /tmp/mac_rns.sti --ticks 1000 --threads 4          # host graph reducer
formal/.lake/build/bin/strachey-oracle /tmp/mac_rns.sti --ticks 1000      # Lean oracle
platform/verilator/build/engine_sim_4 /tmp/mac_rns.sti --ticks 1000       # engine RTL, 4 cores
cpp/build/strachey run /tmp/mac_rns.sti --device /dev/ttyUSB0 --ticks 1000  # a board
```

All of them print the same checksum, which is also the checksum of the undecomposed `/tmp/mac.sg`.
