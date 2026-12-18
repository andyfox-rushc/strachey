# formal: the Lean 4 development of Strachey

Machine-checked definitions and theorems for `spec/strachey-core.md`, and the Lean oracle,
an executor built from the same definitions.

| file | milestone | contents |
|---|---|---|
| `Strachey/Machine.lean` | M1 | machines, partitions (`Setoid`), the substitution property, partition pairs; **Theorem 7** (parallel decomposition) in lattice form (`parallel_decomposition`) and in quotient-function form (`decompose_by`, which `decompose … by` uses); serial decomposition (`serial_decomposition`, `serial_of_partitions`) |
| `Strachey/Crt.lean` | M1 | the M1 example: the `Mod[1001]` accumulator realised exactly by independent `Mod[7]`, `Mod[11]`, `Mod[13]` channels (`mac_decomposition`) |
| `Strachey/Sti.lean` | M1 | the portable image `.sti` and its meaning: `apply` (each primitive), `evalTemplate` (a template's locals in order), `Image.next` / `Image.outs` (one step per tick), memories (`mrd`, `writeMem`). Core library only, so the oracle is built from exactly these definitions |
| `Strachey/Image.lean` | M1 | an image as a `Machine`, so Theorem 7 applies to compiled images; each `Mod[m]` primitive is the ring operation of `ZMod m` (`madd_cast`, `mmul_cast`, …), which licenses `decompose`'s node-by-node push |
| `Strachey/Elab.lean` | M3 | the elaborator is sound: inlining, hash-consing, constant folding (`build_sound`, `elaborate_sound`, `inline_sound`), path conditions (`path_sound`, `path_complete`) and dead-node removal (`prune_sound`) preserve meaning |
| `Strachey/Repr.lean` | M3 | representations refine the integer datapath: range inference is sound (`range_sound`); two's complement (`twos_refine`, `twos_slt`, `twos_eq`) and RNS (`rns_refine`) are exact when the inferred range fits; `binary`, `offset`, `gray` and `onehot` codes are injective |
| `Strachey/Mu.lean` | M3 | μFP's combinators as machines and their laws: `;` associative with unit `lift id`, `‖` interchanging with `;` (`par_seq_interchange`), map fusion (`vmap_fusion`), retiming (`retime`), space–time folding (`fold_space_time`, `row_in_time`) |
| `Strachey/Mem.lean` | M3, M4 | a memory is a register of function type: M3's desugaring (read tree, per-word writes) agrees with function update (`readTree_eq`, `writeWords_eq`); reads see the start of the tick (`read_before_write`); the later write wins (`later_wins`); M4's in-place writes are the same semantics (`writeMem_eq`) |
| `Strachey/Bits.lean` | M3, M7 | `Bits[n]`'s desugaring into integer arithmetic is exact: shifts, `cat`, bit selects (`shr_desugar`, `shl_desugar`, `cat_desugar`, `bit_desugar`); M3's bit-by-bit `&`, `\|`, `xor` (`and_desugar`, …) and M7's native bitwise nodes (`and_native`, `or_native`, `xor_native`) |
| `Strachey/Tabulate.lean` | M5 | tables are exact: the mixed-radix index is in range and injective (`horner_lt`, `horner_injective`, `table_sound`); the Ashenhurst–Curtis split is exact (`curtis_sound`) and needs exactly the column multiplicity (`curtis_iff`) |
| `Strachey/Encode.lean` | M5 | state assignment: an encoded machine has the original's outputs whenever the decoder inverts the code (`encode_run`, `encode_outputs`), and every injective code has such a decoder (`exists_dec`) |
| `Oracle.lean` | M1 | `lake exe strachey-oracle x.sti [--ticks N] [--lanes N] [--seed N]`: runs an image with `Strachey.Sti`'s definitions and prints the checksum line of `strachey run` |
| `SatCheck.lean` | M8 | `lake exe strachey-satcheck x.cnf --unsat x.lrat \| --sat x.model`: certifies a SAT design's answer. UNSAT: Lean's own LRAT checker, `Std.Tactic.BVDecide.LRAT.check`, whose soundness theorem (`LRAT.check_sound`, restated for a proof file as `certifyUnsat_sound`) gives `CNF.Unsat`; SAT: the CNF evaluated under the model (`certifySat_sound`). Trusted: its DIMACS reader (`parseDimacs`) and Lean's compiler |

`Strachey.lean` imports every file above.

**What is checked rather than proved.** Some tools are checked by tests and by Z3, without a
Lean theorem of their own:
- M7's process splitting (`cpp/src/split.cpp`) relies on registered links carrying start-of-tick
  values (spec §4, F3). Each split image is compared with the original on the host, the oracle
  and the engine.
- M7's range recovery (`cpp/src/ranges.cpp`) states its result as `narrow` obligations. Every
  executor checks them at run time, and `strachey prove` proves them with Z3.
- The engine RTL, the C++ reducer and the HDL translator are compared with the oracle by the
  conformance tests (`tests/`).

Build with `lake build`, and the oracle with `lake build strachey-oracle` (Lean via elan;
Mathlib's cache via `lake exe cache get`). The theorems depend only on Lean's standard axioms
(`propext`, `Quot.sound`, `Classical.choice`); `make check` (or `make formal`) at the top
level verifies this.

Note: this machine's git (2.25) is too old for Lake's package fetch. Mathlib and its
dependencies were fetched with shallow clones at the revisions in `lake-manifest.json`.
