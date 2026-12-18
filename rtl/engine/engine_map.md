# The Strachey engine: host bus and memory map (interface 0.3)

The engine (`strachey_engine.v`) is a word-addressed bus slave: 26-bit address, 64-bit data, reads valid two cycles after the address. It has two masters, arbitrated by `rtl/link/strachey_bus_arb.v` (the host link has priority):

- **The host link**, `rtl/link/strachey_uart_bridge.v`. Frames start with DLE (0x10): `DLE 'W' a[4] d[8]`, `DLE 'R' a[4] → d[8]`, `DLE 'P' → 'p'`, little-endian. Every other byte on the line is console input for the prompt, and the prompt's output shares the transmitter between frames.
- **The monitor**, `rtl/soc/strachey_monitor.v`: a PicoRV32 (RV32IM) running `firmware/` (`strachey-mon`, the `strachey>` prompt). The engine appears at `0x2000_0000 + 8·word`. Write the low half and then the high half; reading the low half latches the high half. The monitor's devices are at `0x1000_0000`: console data and status, cycle counter, a count of host-link writes (so the prompt knows when the host has changed the engine), and the clock frequency.

Simulation can also drive the engine directly (`platform/verilator/engine_sim.cpp`).

**Build parameters.** The RTL is the same on every FPGA; a platform layer chooses only these, and an image runs on any choice that holds it (the loader refuses one that does not, naming what is too small). Images, checksums and results never depend on them; cycle counts do.

| parameter | meaning | AC701 | DE10-Nano | Tang Primer 20K |
|---|---|---|---|---|
| `NCORES` | reduction cores | 4 (8 tested) | 1 | 1 |
| `CA RA TA JA SA OA HA AA XA` | address bits of the code, root, type, job, state, output, local, argument and port tables | 11 11 8 11 11 10 10 8 8 | 11 11 8 11 11 10 10 8 8 | 9 9 6 9 9 8 8 6 5 |
| `NBG` | background units (stimulus and checksum), a power of two | 4 | 2 | 1 |
| `DIVB` | dividers' quotient bits per step: 4 (radix 16), or 1–2 on a small FPGA | 4 | 4 | 1 |
| clock | | 80 MHz | 50 MHz | 27 MHz |

The tops are `platform/ac701/strachey_ac701_top.v`, `platform/de10nano/strachey_de10nano_top.v` and `platform/gowin/strachey_gowin_top.v`; `platform/verilator/Makefile` builds a model of each (`AC701`, `DE10`, `TANG`), and `tests/m6/run.sh` runs the same images and prompt session on them. `engine_sim_ac701` is the AC701's engine alone, with its parameters, and `engine_sim_ac701l` is the AC701's large build (`make -C platform/ac701 bit-large`: CA=12, HA=11, for M7; built at 80 MHz with 263 of 365 BRAM tiles). The template descriptor's 12-bit `nlocals` limits any build to 4,095 locals a template.

**Splitting (M7).** A process whose step has more locals than 2^HA, or more arguments than 2^AA, is split by the loader (`cpp/src/split.cpp`). Each piece computes some of the registers and reads the others' registers through registered links, so the outputs are unchanged. `--pieces K` (`strachey run --device`, `engine_sim`) asks for up to K pieces, to use K cores. Shared logic is duplicated, so the loader asks for fewer pieces while the code store overflows. picorv32 (1,641 locals) runs on the AC701's engine in 2 pieces, or in 3 on 3 cores.

**Vivado and the shared code store.** `strachey_codebank` (CODE, ROOT and the type tables, one copy for two cores) carries `keep_hierarchy`, and `keep` on its address muxes. Without them Vivado 2025.2, optimising across the module boundary, dropped the loader's address from the ROOT port's mux, so on the AC701 an image's root tuples were stored at the wrong words. Every simulation of the RTL was right; the fault was found by simulating the synthesised netlist with traffic recorded on the board (2026-12-18). Every AC701 bitstream since M4 had it. The Tang Primer 20K's Yosys netlist is already simulated this way (`make -C platform/gowin netsim`, one of M1's executors); the DE10-Nano's is not yet.

The host loader, `Device::load` in `cpp/src/device.cpp`, writes these tables from a `.sti` image. **Load-time adaptation** happens here, as spec §6.4 requires. The loader reads the engine's core count and table sizes, places instances on cores, and lays out the tables. The image itself is never changed.

Address bits 25:22 select a region. The offset is bits 21:0.

| region | contents | offset |
|---|---|---|
| 0 | control and status registers | register number |
| 1 | CODE: template spine nodes, broadcast to every core | `4·node + atom` (atom 0 is the head, atoms 1–3 the operands) |
| 2 | ROOT: root-tuple atoms of every template, broadcast | atom index |
| 3 | TDESC: template descriptors, broadcast | template id; value `cbase[19:0] · nlocals[31:20] · rbase[51:32] · nroot[63:52]` |
| 4 | TYPE: type ranges, broadcast | `2·t` → lo, `2·t+1` → hi |
| 5 | JOB: one core's job list | bits 21:16 = core, 15:0 = word |
| 6 | INIT: initial value of each state word | state index |
| 7 | OWN: the core that computes each register | state index |
| 8 | OUTT: system output k | k; value `core[15:0] · slot[47:16]` |
| 9 | INPUT: system input k | `2·k` → lo, `2·k+1` → card |
| 10 | STATE: the state vector | state index; a read returns a shadow copy (a memory word: the owner core's copy), a write goes to every core's copy |
| 11 | OUTV: the system outputs of the last tick run | k |

**State vector.** Indices `0 … nin−1` are the system inputs, which the controller draws every tick. After them come each instance's registers, starting at its `sbase`, up to NSTATE. Every core holds a copy. Between ticks one pass, one word a cycle, copies the outputs out and writes the state into every copy: the next tick's stimulus into the inputs, and each register's next value from its owner core.

**Memories** (image 0.2, spec §6.6) follow, at indices `NSTATE … NSTATE+NMEM−1`: each instance's memory area starts at its `mbase`. Only the owner core uses them: its `mrd` nodes read its own copy, and its root stage applies the instance's writes to that copy, in order, after the instance's reads. The commit between ticks copies registers only, so a memory costs nothing between ticks. INIT and OWN cover memory words too; the controller writes the initial words into every copy at the start of each lane. After a failing tick, memory words may already hold that tick's writes (the registers do not).

**Job list** for one core: word 0 is the job count. Each job is then:
1. `tid[15:0] · nreg[31:16] · nin[47:32] · nout[63:48]`;
2. `sbase[23:0] · obase[47:24] · nasrt[63:48]`;
3. `inst[15:0] · mbase[39:16] · nwr[49:40]`: the instance id, its memory area and its number of memory writes (the last 4·nwr atoms of the root tuple);
4. `nreg + nin` argument state indices: the registers, then the inputs. An input points at a system input, or at another instance's register, which keeps the link registered (F3).

Jobs appear in increasing instance order, so a core's first failure is its lowest instance.

**Control registers (region 0)**

| # | name | |
|---|---|---|
| 0 | MAGIC | `0x5354524500000003` ("STRE", interface 0.3) |
| 1 | NCORES | |
| 2 | WIDTHS | table address bits: `TA · JA<<8 · SA<<16 · OA<<24 · HA<<32 · AA<<40 · XA<<48` |
| 3 | WIDTHS2 | `CA · RA<<8` |
| 8–14 | TICKS, LANES, SEED, NSTATE, NIN, NOUT, NMEM | written by the host before a run; NSTATE counts inputs and registers, NMEM the memory words after them |
| 16 | CTRL | bit 0 start (from the initial state, tick 0); bit 1 continue (from the current state and TICK, LANE); bit 2 hold the inputs (no stimulus: the inputs are what STATE holds); bit 3 stop at the next tick boundary |
| 17 | STATUS | bit 0 running, bit 1 done, bit 2 failed |
| 18 | CHECKSUM | the golden checksum (spec §4.4); writable, so a continued run extends it |
| 19–22 | FAIL_TICK, FAIL_LANE, FAIL_INFO, FAIL_VALUE | FAIL_INFO = `inst[15:0] · idx[31:16] · narrow[32]` |
| 23 | CYCLES | clock cycles of the last run |
| 24 | REDUCTIONS | cumulative primitive reductions, summed over cores |
| 25, 26 | TICK, LANE | progress; writable. When a run ends, TICK is the number of ticks done in the last lane |

**Stepping.** The prompt's `step`, `set`, `peek` and `poke` are built from these: poke STATE, then CTRL = continue (+ hold) with TICKS = 1, then read STATE and OUTV. `machine` uses the same step to evaluate a design's transition function from every reachable state and input.

Interface 0.1 (M1) had no regions 10 and 11, CTRL was start only, and frames had no DLE prefix. Interface 0.2 (M2) had no NMEM, and job word 2 was the instance id alone.
