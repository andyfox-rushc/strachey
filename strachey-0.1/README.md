# Strachey: interpreted, typed, provable hardware designs

Strachey is a small functional language for synchronous hardware. It is designed to be **interpreted on an FPGA overlay**, so a design change needs no place-and-route, and to be **executed and proved on a host**.

* **Types are value sets, not bit vectors.** `Int[lo..hi]`, `Mod[m]`, `Bool` and enums. Arithmetic is exact, every range is inferred, and overflow cannot happen. Number representation (binary, residue/RNS, …) is a separate, verified refinement.
* **The core graph (`.sg`) has a formal semantics.** One typed SSA pass per clock. Causality is structural, and the theorems (determinism, type soundness, parallel = sequential, representation refinement) are in `docs/strachey-spec.md`.
* **Processes are parallel threads.** Processes communicate only through registers, so each tick every process runs independently, with one barrier per tick.
* **Proofs.** `strachey check` exhaustively proves assertions and `narrow` obligations for all input sequences, or prints a shortest counterexample.

The full design is in [`docs/strachey-spec.md`](docs/strachey-spec.md). It covers the language, the semantics with proofs, the FPGA overlay execution model and cost model, the host runtime model, HDL translation, and limitations.

## Quick start

Requires Python ≥ 3.8 and a C compiler.

```sh
make                                              # builds runtime/stracheyrun
python3 -m strachey compile examples/counter.strachey -o examples/counter.sg
python3 -m strachey sim     examples/counter.strachey --ticks 2000 --trace 10   # reference semantics
./runtime/stracheyrun       examples/counter.sg  --ticks 2000 --trace 10   # fast host runtime
python3 -m strachey check   examples/rns_mac.strachey    # proves RNS datapath == binary datapath
python3 -m strachey stats   examples/traffic.strachey    # size, depth, FPGA overlay cost estimate
make test                                         # tests, incl. overlay RTL + UART simulation
```

The `checksum` printed by `strachey sim` and by `stracheyrun` is identical for the same `--ticks`, `--lanes` and `--seed`, at any `-j` thread count.

```sh
python3 examples/gen_ring.py 64 40 > ring.strachey     # 64 parallel cells
python3 -m strachey compile ring.strachey -o ring.sg
./runtime/stracheyrun ring.sg --ticks 4000 -j 8 --lanes 64
```

## Example

```strachey
type Digit = Int[0..9]

proc digit(inc: Bool) -> (q: Digit, carry: Bool) {
  reg d: Digit = 0
  reg c: Bool  = false
  next d = if inc then (if d == 9 then 0 else narrow<Digit>(d + 1)) else d
  next c = inc and d == 9
  q = d
  carry = c
}

system bcd4(tick: Bool) -> (d0: Digit, d1: Digit, d2: Digit, d3: Digit) {
  inst u0 = digit(tick)
  inst u1 = digit(u0.carry)      -- processes link through registers only
  inst u2 = digit(u1.carry)
  inst u3 = digit(u2.carry)
  d0 = u0.q  d1 = u1.q  d2 = u2.q  d3 = u3.q
}
```

```
$ python3 -m strachey check examples/counter.strachey
PROVED: 0 assert(s) and 1 narrow obligation(s) hold in all 11234 reachable states
```

## Running on the FPGA (AMD AC701)

```sh
make -C fpga ac701 && make -C fpga program        # bitstream (Vivado), then JTAG
fpga/board.sh COM4 examples/counter.strachey --ticks 10000 --check    # driver via Windows Python
```

No synthesis per design: the bitstream is a fixed overlay, and a design is compiled to an image and loaded over the UART. See [`docs/overlay.md`](docs/overlay.md).

## Layout

| path | |
|---|---|
| `docs/strachey-spec.md` | the design specification |
| `strachey/` | front end, reference interpreter and model checker (Python, no dependencies) |
| `runtime/stracheyrun.c` | x86 host runtime: independent graph verifier, vectorised lanes, threads |
| `examples/` | BCD counter, traffic controller, RNS multiply-accumulate with CRT proof, FIR filter, ring generator |
| `tests/test_strachey.py` | cross-checks (C against reference), proofs, negative tests |
| `strachey/overlay.py`, `strachey/overlay_sim.py` | overlay compiler (scheduler, image) and slot-level contract model |
| `strachey/board.py` | host driver for the board over UART (`python3 -m strachey fpga`) |
| `fpga/rtl/` | overlay RTL: PE, controller, hash, UART bridge, AC701 top |
| `fpga/vivado/` | AC701 constraints, build and JTAG program scripts |
| `fpga/sim/` | Verilator harnesses: bus-level and UART-over-pty |
| `tests/test_overlay.py` | overlay model, RTL and end-to-end UART tests |
| `docs/overlay.md` | overlay architecture, timing contract, register map, AC701 bring-up |

## Status

Implemented: the language subset in spec Section 2, the SG core, the reference interpreter, the explicit-state model checker, the C host runtime, and the FPGA overlay (compiler, RTL, UART host link, AMD AC701 build; see [`docs/overlay.md`](docs/overlay.md)).

Design only: RNS lanes in the overlay PEs, representation selection and RNS lowering (Section 4.2), SMT/BTOR2 export (Section 6.3), Lean mechanisation (Section 6.4), the HDL-to-Strachey translator (Section 9), memories, and multi-clock systems.
