# The Strachey engine: host bus and memory map (interface 0.1)

The engine (`strachey_engine.v`) is a word-addressed bus slave: 26-bit address, 64-bit data, reads valid two cycles after the address. Platforms reach it through `rtl/link/strachey_uart_bridge.v` (`'W' a[4] d[8]`, `'R' a[4] → d[8]`, `'P' → 'p'`, little-endian). Simulation can also drive it directly (`platform/verilator/engine_sim.cpp`).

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

**State vector.** Indices `0 … nin−1` are the system inputs, which the controller draws every tick. After them come each instance's registers, starting at its `sbase`. Every core holds a copy. At each tick barrier, the controller broadcasts each register's next value from its owner core into all the copies.

**Job list** for one core: word 0 is the job count. Each job is then:
1. `tid[15:0] · nreg[31:16] · nin[47:32] · nout[63:48]`;
2. `sbase[23:0] · obase[47:24] · nasrt[63:48]`;
3. the instance id;
4. `nreg + nin` argument state indices: the registers, then the inputs. An input points at a system input, or at another instance's register, which keeps the link registered (F3).

Jobs appear in increasing instance order, so a core's first failure is its lowest instance.

**Control registers (region 0)**

| # | name | |
|---|---|---|
| 0 | MAGIC | `0x5354524500000001` ("STRE", interface 0.1) |
| 1 | NCORES | |
| 2 | WIDTHS | table address bits: `TA · JA<<8 · SA<<16 · OA<<24 · HA<<32 · AA<<40 · XA<<48` |
| 3 | WIDTHS2 | `CA · RA<<8` |
| 8–13 | TICKS, LANES, SEED, NSTATE, NIN, NOUT | written by the host before a run |
| 16 | CTRL | write 1: start |
| 17 | STATUS | bit 0 running, bit 1 done, bit 2 failed |
| 18 | CHECKSUM | the golden checksum (spec §4.4) |
| 19–22 | FAIL_TICK, FAIL_LANE, FAIL_INFO, FAIL_VALUE | FAIL_INFO = `inst[15:0] · idx[31:16] · narrow[32]` |
| 23 | CYCLES | clock cycles of the last run |
| 24 | REDUCTIONS | cumulative primitive reductions, summed over cores |
| 25, 26 | TICK, LANE | progress |
