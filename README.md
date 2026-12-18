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
| `docs/strachey-manual.pdf` | **the programmer's manual**: writing Strachey, running it on the host and the FPGA, proving properties, and translating Verilog and VHDL (source `docs/manual.md`, built by `docs/make_manual_pdf.py`; examples in `examples/manual/`) |
| `docs/plan.md` | the implementation plan: milestones M0–M8, with progress and measurements |
| `spec/strachey-core.md` | the core definition: FCore, its synchronous meaning, partitions and the decomposition theorem, the portable image format `.sti` |
| `formal/` | Lean 4: Theorem 7 (parallel decomposition), the `Mod[1001]` → 7/11/13 instance, serial decomposition, FCore images and their tick semantics (`Strachey/Sti.lean`, `Image.lean`), the executable **Lean oracle** (`lake exe strachey-oracle x.sti`), and for M3: two's complement and RNS refinement (`Repr.lean`), μFP laws (`Mu.lean`), memories (`Mem.lean`), the `Bits[n]` operators (`Bits.lean`) and elaboration soundness for sharing and folding (`Elab.lean`); for M5: tables and the Ashenhurst–Curtis split (`Tabulate.lean`) and state assignment (`Encode.lean`); for M8: `strachey-satcheck` (`SatCheck.lean`), which certifies a SAT answer with Lean's verified LRAT checker; `formal/README.md` lists every file |
| `cpp/` | the C++ host: the **front end** (`.strachey` → graph; byte-identical to the prototype's), `.sti` encoder and decoder, the graph reducer, `decompose`, `prove` (Z3: bounded model checking and k-induction), the **HDL front end** (`strachey verilog` / `vhdl`: a Verilog or VHDL design through Yosys as Strachey source, with a Verilator testbench for the original RTL), range recovery (`strachey ranges`), process splitting (`strachey split`, and in the loader), `libstracheydev` (loads and runs images on an engine), the prompt (`strachey repl`) and the FPGA terminal (`strachey term`) |
| `rtl/` | the **parallel graph-reduction engine** (`rtl/engine/`, register map in `engine_map.md`), the UART and host link (`rtl/link/`), the monitor SoC (`rtl/soc/`, a vendored PicoRV32) and the vendor-independent unit `strachey_engine_system.v` |
| `firmware/` | `strachey-mon`, the **FPGA-resident prompt** (`strachey>`): loads, steps, pokes and runs `.sti` images on the engine; builds minimal machines from regular expressions; reads a design's machine off the engine, finds its Hartmanis–Stearns lattice and parallel or serial decomposition, and prints a Lean certificate for it; shows a design's step as symbolic terms |
| `platform/` | thin per-FPGA layers: `verilator` (simulation: 1/2/4 cores, each board's configuration, and the UART path), `ac701` (AMD Artix-7, Vivado; `make bit-large` for M7's larger code store and local heap), `de10nano` and `gowin` (open-source flows) |
| `examples/` | `mac.strachey` (M1: the `Mod[1001]` multiply–accumulate that `decompose` splits into 7/11/13 lanes); `machines.strachey` (M2: machines entered as states and transitions, and as a state table); M3: `mac_split.strachey` (the decomposition asked for in the source), `fifo.strachey` (memories), `bits.strachey` (`Bits[n]` and its operators), `repr.strachey` (representations, `T as R`), `mufp.strachey` (μFP circuits: `row`, `map`, `loop`, …); M4: `histogram.strachey` (memories in block RAM); M5: `crc.strachey` (tables), `thermostat.strachey` (an Ashenhurst–Curtis decomposition) |
| `tests/` | conformance: `check_axioms.sh`; `m1/run.sh` (host tools, `decompose`); `m1/executors.sh` (one `.sti` on every executor); `m2/run.sh` (a scripted prompt transcript, in Verilator or on a board, with the FPGA's Lean certificates checked); `m2/smt.sh` (Z3 against the explicit-state model checker); `m3/front.sh` (the C++ front end against the prototype, on examples, the prototype's test sources and random programs), `m3/mem.sh` and `m3/bits.sh` (memories and `Bits[n]` against independent models); `m3/repr.sh` (representations: `as rns` against `decompose`, the checks, `strachey repr`); `m3/mufp.sh` (μFP circuits: the laws on instances with Z3); `m4/run.sh` (the engine's divider, random programs on 1 and 4 cores, the first failure across cores) and `m4/bench.sh` (ticks/s, host against engine); `m5/tables.sh` (tables on every executor); `m5/tabulate.sh` (decomposition into tables, proved equal with Z3); `m5/encode.sh` (state assignment, proved equal with Z3); `m6/run.sh` (the DE10-Nano's and Tang Primer 20K's configurations: M2's session and every image); `m7/run.sh` (Verilog and VHDL translated, against Verilator on the original RTL: a probe of every cell kind, and picorv32 running a program, split onto the AC701's engine and range-recovered); `m7/ranges_fuzz.py` (range recovery and splitting on random processes); `m8/run.sh` (CNFs compiled to SAT designs: every executor, answers certified in Lean against Z3, and the board); `manual/run.sh` (the manual's examples and every output it quotes, on every executor and the board) |
| `sat/` | M8: `cnf2strachey.py` (a DIMACS CNF as a Strachey design that decides it: compiled CDCL), `lrat.py` (its word stream as a model or an LRAT proof), `gencnf.py` (random 3-SAT and pigeonhole benchmarks) |
| `strachey-0.1/` | the first prototype, Strachey 0.1 (originally written under the working name *Weft*): typed language, model checker, C host runtime, 16-PE AC701 overlay. See `strachey-0.1/README.md`; run `make test` there. |

`make check` builds the proofs and verifies they use only Lean's standard axioms, runs the prototype's tests, builds the C++ host, the Lean oracle and the Verilator engines, and runs the acceptance tests of M1 to M7, including the M2 prompt transcript, its run on the other boards' configurations, and picorv32 translated from Verilog. It needs Lean 4 via [elan](https://github.com/leanprover/elan), Verilator, Python 3, a RISC-V GCC (`riscv64-unknown-elf-gcc`) and, for M7, Yosys (with ghdl-yosys-plugin for VHDL, as in the OSS CAD Suite). `make gowin` and `make ac701` run the slower vendor builds; `platform/gowin` (Tang Primer 20K) and `platform/de10nano` (DE10-Nano) build with the open-source OSS CAD Suite and nextpnr-mistral (see docs/plan.md, M6).

The M1 flow, on the decomposition example (since M3 the C++ tools read `.strachey` sources directly):

```
cpp/build/strachey sg examples/mac.strachey > /tmp/mac.sg                    # the core graph
cpp/build/strachey decompose /tmp/mac.sg --inst u --by 7,11,13 -o /tmp/mac_rns.sg
cpp/build/strachey compile /tmp/mac_rns.sg -o /tmp/mac_rns.sti
cpp/build/strachey run /tmp/mac_rns.sti --ticks 1000 --threads 4          # host graph reducer
formal/.lake/build/bin/strachey-oracle /tmp/mac_rns.sti --ticks 1000      # Lean oracle
platform/verilator/build/engine_sim_4 /tmp/mac_rns.sti --ticks 1000       # engine RTL, 4 cores
cpp/build/strachey run /tmp/mac_rns.sti --device /dev/ttyUSB0 --ticks 1000  # a board
```

All of them print the same checksum, which is also the checksum of the undecomposed `/tmp/mac.sg`.

## The language at full size (M3)

The C++ front end (`cpp/src/front.cpp`) reads the whole language. It produces byte-identical graphs to the prototype's elaborator on every example, on every source the prototype's tests elaborate, and on 1000 random programs (rejections included, with the same messages). M3 adds the following:

```strachey
proc p(push: Bool, d: Bits[8], s: Int[0..7]) -> (q: Bits[8], r: Bits[8]) {
  mem buf: Bits[8][16] = 0               -- a memory: a read sees the words before this
  reg wp: Int[0..15] = 0                 -- tick's writes; of two writes to one word,
  write buf[wp] = d when push            -- the later statement wins
  next wp = wrap<Int[0..15]>(wp + 1)
  let x = buf[wp]
  q = (x >> s) xor ~d & cat(x[3..0], d[7..4])   -- Bits[n] = Mod[2^n], HDL operators:
  r = if x[0] then x << 1 else d                -- & | xor ~ << >> x[i] x[h..l] cat
}
-- and in a system, the proved RNS split, applied while compiling (examples/mac_split.strachey):
--   decompose u by {mod 7, mod 11, mod 13}
```

Designs can be built with μFP's combinators (`circuit add8 = row(8, fa)`, `map`, `col`, `loop`, `;`, `||`), whose laws are proved in Lean. Each type can say how its values are encoded (`type Acc = Mod[1001] as rns(7, 11, 13)`, `as twos`, `offset`, `gray`, `onehot`); without one the tools choose, and `strachey repr` reports the choices. Residues are realised by the proved decomposition. `Bits[n]` is desugared into the core (exact integer arithmetic), so every executor runs it unchanged: the host, the Lean oracle, the engine RTL and the board. Since M4 the image carries memories directly (a read is one `mrd` node, a write a record applied after the tick's reads), and the engine keeps them in block RAM. Since M5 a `table` is read-only data shared by every instance, filled from a list or a function, and read with one `tbl` node, and `strachey tabulate` turns cones of logic over small domains into tables, splitting large ones by an Ashenhurst–Curtis decomposition, and `strachey encode` chooses each enum register's code by two-level minimisation (Lean proves the index, the split and any encoding exact, and Z3 proves each result equal to its original). Lean proves the desugarings and the memory semantics exact (`formal/Strachey/Bits.lean`, `Mem.lean`), and the tests compare them with independent models.

## A faster engine (M4, in progress)

The Lean semantics evaluates a template's locals in order, and every operator is strict. So each engine core streams a template's nodes through a six-stage pipeline with forwarding, and finishes about one node a cycle (`rtl/engine/strachey_core.v`). Multiplies and divisions go to a sequential unit with a radix-16 divider. While the cores evaluate a tick, the controller folds the previous tick's outputs into the checksum and draws the next tick's stimulus. Per core the engine is 3.5–7× faster than M1's. An 8-core AC701 build meets 80 MHz after placement (`make -C platform/ac701 analyse NCORES=8`) and fills 98% of the block RAM.

```
make m4                                   # divider, engine fuzz, first failure across cores
make -C platform/verilator build/engine_sim_8
tests/m4/bench.sh 1 4 8                   # ticks/s: host (1 thread) against 1, 4, 8 cores
```

Memories live in the block RAM of the core that runs their instance: a read is one node, and writes are applied in place after the tick's reads (`examples/histogram.strachey`). On a 64-cell ring, 8 cores run at 56,400 ticks/s, about 1.4× one host thread. Four background units draw the stimulus and fold the checksum for different ports at once. On small designs the engine is still 1.2–8× slower than the host: there, the cost of starting each job (header, arguments, root tuple) dominates. `docs/plan.md` has the full table and the next steps.

## From Verilog and VHDL (M7, in progress)

`strachey verilog` reads a synchronous design through Yosys and writes it as Strachey source over `Bits[n]`. The process has a register per flip-flop and a memory per Yosys memory; the one clock is the tick. `--harness` writes a Verilator testbench for the original RTL that prints the executors' checksum line:

```
cpp/build/strachey verilog tests/m7/pico_soc.v rtl/third_party/picorv32/picorv32.v --top pico_soc \
    -o /tmp/pico.strachey --harness /tmp/pico_tb.cpp
cpp/build/strachey compile /tmp/pico.strachey -o /tmp/pico.sti
cpp/build/strachey run /tmp/pico.sti --ticks 20000 --lanes 2         # the translation
verilator --cc --exe --build -Itests/m7 -CFLAGS -I$PWD/cpp/include --top-module pico_soc \
    tests/m7/pico_soc.v rtl/third_party/picorv32/picorv32.v /tmp/pico_tb.cpp
obj_dir/Vpico_soc --ticks 20000 --lanes 2                             # the original RTL: same line
```

picorv32, running a C program from its RAM, becomes one process of 1,641 nodes. It gives the original's checksum on the host, the Lean oracle and the engine RTL. `strachey vhdl` does the same for VHDL through ghdl-yosys-plugin. To make this practical, the image's `and`, `or` and `xor` became bitwise on non-negative integers, so `Bits[n]`'s `&`, `|` and `xor` are one node each.

**Example: an attention block in SystemVerilog** (`examples/attention.sv`). One attention head: a query against a cache of 8 key/value pairs (4 signed 8-bit elements each), with dot-product scores, a softmax from a 16-entry exponent table, and a signed division per output element. It uses packed 2-D arrays, an enum state, functions, `always_ff`/`always_comb` and `$signed`. `attention_top` wraps it with a power-on reset and a rare random one, so that random stimulus reaches every phase. To run it everywhere (`STRACHEY_YOSYS` names Yosys, if it is not on the PATH):

```
cpp/build/strachey verilog examples/attention.sv --top attention_top -o /tmp/att.strachey --harness /tmp/att_tb.cpp
cpp/build/strachey compile /tmp/att.strachey -o /tmp/att.sti                     # 469 nodes, 4 memories
cpp/build/strachey run /tmp/att.sti --ticks 20000 --lanes 2 --seed 1             # the host
verilator --cc --exe --build -Wno-fatal -Wno-lint --x-initial 0 -CFLAGS -I$PWD/cpp/include \
    --top-module attention_top -Mdir /tmp/att_obj examples/attention.sv /tmp/att_tb.cpp -o vatt
/tmp/att_obj/vatt --ticks 20000 --lanes 2 --seed 1                                    # the original RTL: same line
cpp/build/strachey run /tmp/att.sti --ticks 2000 --seed 4                         # the host, a shorter run
formal/.lake/build/bin/strachey-oracle /tmp/att.sti --ticks 2000 --seed 4         # the Lean oracle: same line
platform/verilator/build/engine_sim_ac701 /tmp/att.sti --ticks 2000 --seed 4     # the engine RTL: same line
make -C platform/ac701 program                                                   # the AC701 (USB-UART as /dev/ttyUSB0)
cpp/build/strachey run /tmp/att.sti --device /dev/ttyUSB0 --ticks 20000 --lanes 2 --seed 1   # the board: the first line's
python3 tests/m7/attention_ref.py /tmp/att.sti                                   # against a reference model
cpp/build/strachey run /tmp/att.sti --ticks 60 --trace 60                        # each cycle's inputs and outputs
```

Runs with the same arguments print the same checksum, on every executor. `attention_ref.py` predicts every result, and the cycle it appears, from the inputs alone. It also reports the distance from exact softmax attention: a mean of about 3 output units in −128..127, from the coarse exponent table. On the board one process runs on one core at about 71,000 cycles/s, slower than one host thread (135,000). Split over cores (`--pieces 4`) it runs at 96,000, limited by the piece that holds the memories.

**Splitting a process** (`cpp/src/split.cpp`). The AC701's engine holds 1,024 locals a template, fewer than picorv32's step. The loader therefore splits a process that is too large. Each piece computes some of the registers, reading the others through registered links, which deliver exactly the start-of-tick values the step read. So nothing is delayed, and the outputs are the original's on every tick. Logic that two pieces need is computed in both. A memory stays whole, with every root atom that reads it. `--pieces K` asks for more pieces, to spread a process over more cores. `strachey split` does the same to an image file.

```
cpp/build/strachey split /tmp/pico.sti --pieces 3 -o /tmp/pico3.sti   # 1,641 locals -> 727, 656, 616
platform/verilator/build/engine_sim_ac701 /tmp/pico.sti --pieces 4 --placement
```

**Range recovery** (`cpp/src/ranges.cpp`, `strachey ranges`, `compile --ranges`). The pass works out the values each register can hold in any run, from any inputs, by an abstract interpretation to a fixpoint. It then gives each register a representation of that size:
- A register with fewer values than its width allows gets the interval they span, with a `narrow` on its next value.
- A sparse register, such as a one-hot state, becomes an enum, decoded by a table. M5's `encode` can then choose its code.
- A node that is constant in every reachable state becomes a constant.

On picorv32, `cpu_state` (one-hot in 8 bits) becomes an enum of 8 symbols, 12 feature bits turn out always to be 0, and `mem_addr` is always word-aligned. The step goes from 1,641 nodes to 1,599, the original RTL's checksum is unchanged, and Z3 proves all 15 range obligations by 1-induction in 20 s.

**On the board.** picorv32 runs on the AC701 itself and gives the host's checksum, and so the original RTL's: at about 28,000 cycles/s whole on the large build (`make -C platform/ac701 bit-large program-large`), and 54,600 in pieces on 3 or 4 cores. `STRACHEY_DEVICE=/dev/ttyUSB0 tests/m7/run.sh` includes the board. Getting there found a Vivado fault, present in every AC701 build since M4: optimising across the shared code store's boundary, Vivado dropped the loader's address from one RAM port, so root tuples were loaded at the wrong words, though every RTL simulation was right. The code store is now kept whole (`rtl/engine/engine_map.md`).

## A CNF as a machine: SAT on the FPGA (M8)

`sat/cnf2strachey.py` compiles a DIMACS CNF into a Strachey design that decides it: MiniSat's CDCL search as a synchronous machine, one step of it per tick. The problem's clauses become logic. Every tick each clause sums its literals' values (false 1, unassigned 0, true −1, from a memory indexed by literal); a clause of k literals is unit or conflicting exactly when the sum is at least k − 1. A tree over all clauses picks the first such clause, and a unit clause's literal is assigned in the same tick, so unit propagation needs no watch lists. Learned clauses live in block RAM: a pool of literals and slots with two watched literals each, all slots checked every tick, a flagged clause scanned for a new watch one literal a tick. Around that: VSIDS decisions (a max-tree over every variable's activity), first-UIP conflict analysis walking the trail, backjumping with phase saving, Luby restarts and reduceDB with pool compaction (`sat/cnf2strachey.py` documents each).

The design's asserts `not_sat` and `not_unsat` fail the tick after it knows, so an ordinary run names the answer, on every executor:

```
python3 sat/gencnf.py php 5 4 /tmp/php54.cnf                     # 5 pigeons, 4 holes: unsatisfiable
python3 sat/cnf2strachey.py /tmp/php54.cnf -o /tmp/php54.strachey --slots 48 --pool 1024
cpp/build/strachey compile /tmp/php54.strachey -o /tmp/php54.sti    # 1,446 nodes
cpp/build/strachey run /tmp/php54.sti --ticks 100000               # FAILED at tick 2811 lane 0: assert s.not_unsat failed
make -C platform/ac701 program-large                                # the AC701, 2,048 locals a template
cpp/build/strachey run /tmp/php54.sti --ticks 100000 --device /dev/ttyUSB0   # the board: the same line
```

**Certified answers.** Each tick the design may also emit a word: the clauses each learned clause was derived from, its literals, the variables fixed at level 0, deletions, and at the end the model or the empty clause. `strachey stream` collects the words, from the host or from an engine; on an engine it runs in chunks and reads them from a ring buffer in the design's block RAM between chunks. `sat/lrat.py` turns them into a model or an LRAT proof, and `strachey-satcheck` (`formal/SatCheck.lean`) checks it with Lean's own verified LRAT checker, the one `bv_decide` trusts. Its soundness theorem says that when the check passes the CNF is unsatisfiable, so neither the design, nor the engine, nor the converter has to be trusted:

```
cpp/build/strachey stream /tmp/php54.sti --device /dev/ttyUSB0 -o /tmp/php54.words   # 510 words in 2811 ticks
python3 sat/lrat.py /tmp/php54.cnf /tmp/php54.words -o /tmp/php54.lrat               # s UNSATISFIABLE (52 proof lines)
(cd formal && lake build strachey-satcheck)
formal/.lake/build/bin/strachey-satcheck /tmp/php54.cnf --unsat /tmp/php54.lrat     # s VERIFIED UNSAT
```

For a satisfiable CNF, `lrat.py` writes the model, and `strachey-satcheck x.cnf --sat x.model` evaluates the CNF under it. `tests/m8/run.sh` checks that every executor gives the same answer at the same tick, and certifies 33 random and pigeonhole CNFs against Z3. With `STRACHEY_DEVICE` set, it also checks that the board streams the host's words and that Lean certifies them. On the board the search for php54 takes 0.1 s (2,811 ticks, about 29,000 ticks/s at 80 MHz); loading the image over the UART takes 12 s.

**Size.** The whole step is one process, and its logic touches the assignment memory, so it cannot be split: on the AC701's large build a CNF fits while its step is under 2,048 nodes, about 9 a clause, 11 a learned-clause slot and 9 a variable. That is about 100–130 three-literal clauses with 48 slots (pigeonhole 5/4; random 3-SAT with 20 variables). The host has no such limit (50 variables, 213 clauses: 2,678 nodes). Larger CNFs on the board need the clauses split into instances on several cores (next).

## The prompt on the FPGA (M2)

The AC701 bitstream includes a small RISC-V monitor, so the board can be used on its own over its USB-UART. `make -C platform/ac701 program` loads the bitstream; then:

```
cpp/build/strachey term /dev/ttyUSB0          # Ctrl-] for the menu (send a file, quit)
```

```
strachey> load mod6
strachey> lattice
machine of mod6: 6 reachable states x 2 input combinations, evaluated on the engine in 0.94 ms
  minimal: 6 states (the Myhill-Nerode classes of its input/output behaviour)
SP partitions (Hartmanis-Stearns), besides 0 and 1: 2
  p0   2 blocks  {q0 q2 q4}{q1 q3 q5}
  p1   3 blocks  {q0 q3}{q1 q4}{q2 q5}
  p0 . p1 = 0: a parallel decomposition into machines of 2 and 3 states
strachey> decompose m6split
  ...
m6split: system mod6_hs, 3 processes, 1 input, 1 output, 2 registers
  checked and placed on 4 cores in 513 us: [o] [c2] [c1] []
golden run, 1000 ticks x 2 lanes, seed 1:
  mod6       checksum b673b8a3f4603fc6
  m6split    checksum b673b8a3f4603fc6
  identical
strachey> regex ends (a|b)*abb over ab
```

More of what the prompt does:

```
strachey> load mac
strachey> sym state                       # the step, as terms
next:
  u.acc    = if clr then 0 else u.acc + wrap<Mod[1001]>(a * b)
  w.hit    = 500 <= u.acc
strachey> sym check state                 # those terms against the engine, on random values
sym check: 200 random states and inputs, 200 stepped on the engine: 0 disagree
strachey> load mod6
strachey> decompose m6split
strachey> cert                            # a Lean proof of the decomposition: lake env lean FILE
strachey> exit
```

On the host, `cpp/build/strachey prove x.sti` proves a design's asserts and narrow obligations with Z3, or gives the shortest counterexample.

Type `help` for all the commands. `strachey put FILE --device /dev/ttyUSB0` sends an image compiled on the host, and `strachey script FILE --device ...` replays a script. Without a board, `platform/verilator/build/uart_sim` prints a pty that the same tools can open, and `tests/m2/run.sh` uses it.
