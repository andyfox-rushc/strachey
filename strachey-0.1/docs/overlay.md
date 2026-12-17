# The Strachey FPGA overlay

The overlay is a fixed bitstream: an array of statically scheduled processing
elements (PEs). A Strachey design runs on it with no synthesis and no place-and-route.
The design is compiled to an *image*: per-PE instruction streams, constants and
I/O tables. The image is loaded over the host link in well under a second, and
the design then runs at a few MHz of design clock.

```
 design.strachey ──elaborate──▶ SG ──strachey overlay──▶ image.sgo ──UART──▶ AC701 (strachey_ac701_top)
                              │                     │
                        strachey sim (reference)   strachey ovsim (cycle model)      strachey_fpga (Verilator RTL)
```

All four executions compute the same splitmix64 checksum over every output of
every tick, so a run on the board is checked bit for bit against the reference
semantics (spec Section 5). `--check` does this automatically.

## Quick start on the AC701

```sh
cd fpga
make ac701                 # Vivado: bitstream + reports in fpga/out/ (16 PEs, 100 MHz, 115200 baud)
make program               # load fpga/out/strachey_ac701.bit over the board's USB-JTAG
cd ..
fpga/board.sh COM4 examples/counter.strachey --ticks 10000 --lanes 4 --trace 8 --check
```

* Connect both micro-USB ports: **JTAG** (for `make program`) and **USB UART**
  (a Silicon Labs CP210x; it appears as a COM port in Device Manager).
* `fpga/board.sh` runs the driver with *Windows* Python, because WSL cannot open
  COM ports. It needs `pip install pyserial` there once. Alternatively,
  attach the UART to WSL with `usbipd-win` and run
  `python3 -m strachey fpga design.strachey --port /dev/ttyUSB0`.
* A `.strachey` / `.sg` argument is compiled for whatever overlay the board reports
  (PE count, width, memory sizes). A `.sgo` image must match it.
* LEDs: 0 heartbeat, 1 running, 2 assertion or `narrow` failure, 3 UART activity.
  CPU_RESET resets the overlay.
* Builds run Vivado (Windows) in place on the WSL tree through the mapped
  drive `WSLDRIVE` (default `W:` = `\\wsl.localhost\<distro>`), with TEMP
  inside `fpga/vbuild/`, so nothing is written to C:. Options:
  `make ac701 BOARD_NPE=16 CLK_MHZ=100 BAUD=115200`.

## Simulation without the board

| command | what runs |
|---|---|
| `python3 -m strachey ovsim image.sgo` | slot-level contract model of the overlay; rejects any illegal schedule |
| `make -C fpga && fpga/build/npe8_w64_aw10_iw10/strachey_fpga image.sgo` | the overlay RTL (Verilator), driven directly on its register bus |
| `make -C fpga uartsim` then `fpga/build/uartsim/strachey_uart_sim` | overlay + UART bridge RTL with its serial pins on a pseudo-terminal: `python3 -m strachey fpga design.strachey --port /dev/pts/N` talks to it exactly as to the board |

`make test` builds both simulators and runs model, RTL and UART end-to-end tests.

## Architecture

* **PE** (`fpga/rtl/strachey_pe.v`):
  * a 64-bit datapath;
  * IMEM: one BRAM of 2^IW instructions;
  * register file (RF): 2^AW slots, stored as three BRAM copies, which gives three read ports;
  * an ALU with a single-cycle stage, a 3-stage multiplier pipeline and an iterative divider;
  * one network output register.
* **Crossbar**: every PE's network register is visible to every PE. A write
  `(pe, addr, data)` lands in the destination RF one slot after it is sent.
  The compiler guarantees that no two writes target a PE in the same slot, so
  there is no arbitration and no FIFO.
* **Controller** (`fpga/rtl/strachey_overlay.v`): for each tick it
  1. generates stimulus on chip (splitmix64, reduced to each input's range), writes it into the RFs, and runs all PEs;
  2. waits for them to drain;
  3. reads the outputs, adds them to the checksum and optionally records a trace;
  4. flips the register-bank parity.

  So a run of N ticks needs no host traffic at all.
* **UART bridge** (`fpga/rtl/strachey_uart_bridge.v`): 8N1 at `BAUD`. Commands:
  * `W` + addr(4) + data(8) → write;
  * `R` + addr(4) → 8 bytes;
  * `P` → `p`.

## Instruction timing contract

The contract is defined in `strachey/overlay.py` and checked by `strachey/overlay_sim.py`.
For an instruction issued in slot *s*:

| | occupancy | result written in slot |
|---|---|---|
| ALU ops | 1 | s+1 |
| MUL | 1 (pipelined) | s+3 |
| DIV / MOD | aux+2 | s+aux+2 (aux = quotient bits, exact from the range types) |
| NOP *n* | n | — |

* Operands are sampled after all writes of slots ≤ s.
* A piggybacked remote copy (`ren`) lands in the target PE one slot after the
  local write. SEND lands at s+2.
* Each PE has one RF write port and one network output per slot. The
  scheduler books both.
* Division and modulus by powers of two are lowered to shift and mask.

Opcodes are `NOP END MOV SEND ADD SUB MUL NEG ABS MIN MAX EQ NE LT LE AND OR XOR NOT
MUX MADD MSUB MNEG ANDI SRAI SAT NARROW ASSERT DIV MOD`; `fpga/rtl/strachey_defs.vh` is
generated from the same list. `NARROW x g` fails when the guard `g` holds and
`x` is out of range. Both arms of a mux are evaluated, so an untaken `narrow`
must not fire. `ASSERT` fails when its operand is 0. The first failure stops the
run and reports the tick, the PE and the source name.

## Host register map

The host address is 26 bits: `region[25:22] | pe[21:16] | low[15:0]`. Reads take
2 cycles. Writes are accepted only while the overlay is idle.

| region | contents |
|---|---|
| 0 | control registers (below) |
| 1 | input table: entry e, field f at `e*8+f`. Fields: 0 pe, 1 addr, 2 lo, 3 span, 4 per-lane key, 5 span is a power of 2 |
| 2 | output table: 0 pe, 1 addr, 2 bank flag, 3 per-lane key |
| 3 | trace: `t*NOUT + k` |
| 4 | RF of `pe`, slot `low` |
| 5 | IMEM of `pe`: `instr*4 + part` (3 × 64-bit parts, written in order; part 2 commits) |

Control registers:

| # | name | |
|---|---|---|
| 0 | CTRL | write 1 to start, 2 to reset the run state (tick, parity, failure), 4 to clear the checksum and counters |
| 1 | STATUS | bit 0 busy, bit 2 done, bit 3 failed |
| 2 | NTICKS | |
| 3 | SEED | |
| 4 | TICK | |
| 5 | CSUM | |
| 6 | FAIL_INFO | `pe<<16 \| id` |
| 7 | FAIL_TICK | |
| 8 | NIN | |
| 9 | NOUT | |
| 10 | TRACE_N | |
| 11 | CYC_COMPUTE | |
| 12 | CYC_TOTAL | |
| 13 | CYC_MAXTICK | |
| 14 | CONFIG | `NPE<<32 \| W<<16 \| AW<<8 \| IW` |
| 15 | MAGIC | `0x5354524100010000` ("STRA", version 1.0) |

## Results

Validation:
* Every example (counter, traffic, fir, rns_mac) and the parallel ring
  generator produce reference-identical checksums under all of:
  * the cycle model at 1–16 PEs;
  * the RTL at 1, 4, 8 and 16 PEs;
  * the full UART path through the Python driver.
* Injected `narrow` and assertion failures are reported identically.

The measured compute cycles per tick equal the compiler's static tick
length plus 1 or 2. A ring of 16 cells × 10 mixing rounds (`examples/gen_ring.py 16 10`,
1,232 micro-ops, mostly `Mod[65521]` arithmetic, so the iterative divider dominates) gives:

| PEs | 4 | 8 | 16 |
|---|---|---|---|
| cycles/tick | 1697 | 850 | 432 |
| design clock at 100 MHz | 59 kHz | 118 kHz | 231 kHz |

With 1 PE the ring does not fit (1,024 RF slots). The small examples need 13–26
measured cycles per tick (fir 13, counter 17, traffic 21, rns_mac 26), which is
about 4–8 MHz of design clock at 100 MHz.

AC701 implementation results: see the section below, filled in from `fpga/out/`.
