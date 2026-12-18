# Strachey Programmer's Manual

*18 December 2026. The PDF is built from `docs/manual.md` by `docs/make_manual_pdf.py`. Every command shown was run as printed, and its output is copied from that run. The examples are in `examples/manual/`, and `tests/manual/run.sh` reruns them and checks the outputs quoted here.*

## 1. What Strachey is

Strachey is a language for synchronous hardware, with tools that run it, prove things about it, and put it on an FPGA. A design is a set of **processes**. Each process has registers, and computes their next values from their current values and its inputs. All processes step together, once per **tick**. Processes talk only through registers, so the order in which they are computed within a tick never matters.

The compiler turns a design into a **portable image** (`.sti`). The same image runs on five **executors**:

| executor | command | what it is |
|---|---|---|
| host | `strachey run x.sti` | the C++ graph reducer, multi-threaded |
| Lean oracle | `strachey-oracle x.sti` | the image's meaning in Lean 4 (`formal/Strachey/Sti.lean`), executed |
| engine RTL | `engine_sim_* x.sti` | the FPGA engine's Verilog, in Verilator |
| FPGA | `strachey run x.sti --device /dev/ttyUSB0` | the engine on an AMD AC701 board |
| FPGA prompt | `strachey term /dev/ttyUSB0` | a monitor on the board: load, step, inspect, analyse |

Each executor feeds the design the same pseudo-random inputs, and folds its outputs into a 64-bit **checksum**. Runs with the same arguments print the same checksum on every executor, and this is how the executors are tested against each other.

The FPGA runs designs on a **graph-reduction engine**, a set of reduction cores. The image is data for the cores, so a new design needs no synthesis or place-and-route, and loads in seconds.

This manual covers four things in turn: writing programs (sections 2–3), running them (section 4), proving properties (section 5), and bringing in Verilog and VHDL (section 6). Commands are run from the repository's root.

## 2. Getting started

### 2.1 Building the tools

```
make cpp                       # the strachey tool: cpp/build/strachey
make oracle                    # the Lean oracle: formal/.lake/build/bin/strachey-oracle
make verilator                 # the engine's RTL models: platform/verilator/build/engine_sim_*
(cd formal && lake build strachey-satcheck)   # the SAT certificate checker (section 5.5)
```

You need a C++20 compiler, Lean 4 with `lake`, and Verilator 5. `strachey prove` uses Z3. `strachey verilog` and `vhdl` use Yosys, and VHDL also needs the ghdl-yosys-plugin; the OSS CAD Suite has both. Set `STRACHEY_YOSYS` if Yosys is not on the PATH. The AC701's bitstream is built with Vivado (section 4.4).

### 2.2 A first program

`examples/manual/counter.strachey`:

```
-- The manual's first program: a counter that counts the ticks on which `en` is true,
-- wrapping from 9 back to 0, and says when it wraps.
type Digit = Int[0..9]

proc counter(en: Bool) -> (q: Digit, carry: Bool) {
  reg n: Digit = 0
  next n = if en then wrap<Digit>(n + 1) else n
  q = n
  carry = en and n == 9
}

system counter_top(en: Bool) -> (q: Digit, carry: Bool) {
  inst c = counter(en)
  q = c.q
  carry = c.carry
}
```

The design has four parts:

- **`type Digit = Int[0..9]`.** This names a type: the integers 0 to 9. Every integer type in Strachey is a range, and the compiler tracks ranges through every operation.
- **`proc counter`.** This is a process, with one input and two outputs.
  - `reg n: Digit = 0` declares a register and its initial value.
  - `next n = ...` gives the register's value at the next tick.
  - `q = n` and `carry = ...` define the outputs, from the current state and inputs.
  - `n + 1` has type `Int[1..10]`, which does not fit in `Digit`. The conversion `wrap<Digit>` says what to do: wrap around, so 10 becomes 0.
- **`system counter_top`.** A system is the top level. It creates instances of processes with `inst`, and connects them. Its inputs are the design's inputs, which the executors drive.
- **Comments** start with `--` and run to the end of the line.

To compile the design and run it for 12 ticks, printing each tick:

```
$ cpp/build/strachey compile examples/manual/counter.strachey -o /tmp/counter.sti
$ cpp/build/strachey run /tmp/counter.sti --ticks 12 --trace 12
tick 0: en=1 | q=0 carry=0
tick 1: en=1 | q=1 carry=0
tick 2: en=0 | q=2 carry=0
tick 3: en=0 | q=2 carry=0
tick 4: en=0 | q=2 carry=0
tick 5: en=1 | q=2 carry=0
tick 6: en=1 | q=3 carry=0
tick 7: en=0 | q=4 carry=0
tick 8: en=0 | q=4 carry=0
tick 9: en=0 | q=4 carry=0
tick 10: en=1 | q=4 carry=0
tick 11: en=0 | q=5 carry=0
checksum f92864f193cf597d  ticks=12 lanes=1 seed=1  threads=1  reductions=60  0.000s
```

### 2.3 How a design runs

These rules hold on every executor:

- **A tick.** At tick *t*, each process reads its registers (their values at the start of the tick) and its inputs. It computes its outputs and its registers' next values. Then every register takes its next value at once. So the trace's `q` at tick *t* is the count before that tick's increment. In the trace above, `q` stays 0 at tick 0 although `en` is 1.
- **Inputs.** Unless held at the prompt, a system's inputs are drawn afresh every tick: uniformly over their types, from a generator seeded by `--seed`. The trace prints `Bool` values as 0 and 1, and enums as their numbers (section 3.1).
- **Lanes.** `--lanes N` runs N independent copies, each from the initial state with its own inputs; `--ticks` is per lane.
- **The checksum.** It is a hash of every output at every tick of every lane. Two runs with the same arguments print the same checksum, on any executor, exactly when their outputs agree.
- **Failures.** An `assert` that is false, or a `narrow` whose value is outside its type (section 3.4), stops the run. The executor prints `FAILED at tick T lane L:` and what failed. All executors report the same first failure.

## 3. The language

### 3.1 Declarations and types

A source file is a sequence of declarations:

| declaration | meaning |
|---|---|
| `type T = ...` | a name for a type |
| `enum E { A, B, C }` | an enumeration; its constants are written `E.A` |
| `const K = expr` | a named constant, computed at compile time |
| `fn f(x: T, y) -> R = expr` | a pure function, inlined where it is used |
| `proc p(inputs) -> (outputs) { ... }` | a process |
| `machine m(inputs) -> (outputs) { ... }` | a process written as states and transitions (3.7) |
| `system s(inputs) -> (outputs) { ... }` | the top level: instances and their connections (3.8) |
| `circuit c = ...` | a process built from others with combinators (3.9) |

The types are:

| type | values | notes |
|---|---|---|
| `Bool` | `true`, `false` | `and`, `or`, `xor`, `not` |
| `Int[lo..hi]` | the integers lo..hi | arithmetic produces wider ranges (3.3) |
| `Mod[m]` | the integers mod m | `+`, `-`, `*` wrap around mod m; no ordering (use `val(x)`) |
| `Bits[n]` | n-bit words (`Mod[2^n]`) | HDL operators: `&`, `\|`, `xor`, `~`, `<<`, `>>`, `x[i]`, `x[h..l]`, `cat` |
| an enum | its constants | compared with `==` and `!=`, chosen with `case`; `val(x)` gives its number |

Every value lies in −2^59..2^59−1. A type may also say how its values are encoded, with `as`: `Int[-2048..2047] as twos`, `Phase as onehot`, or `Mod[1001] as rns(7, 11, 13)`. An encoding never changes what a design means. `as rns` is applied now, by splitting the register into residues (3.8). The other encodings are checked and reported, and take effect in a native lowering.

### 3.2 Expressions

From the loosest-binding operator to the tightest:

| operators | |
|---|---|
| `if c then a else b`, `let x = e in body` | conditional; local name |
| `or` | Bool, or bitwise on non-negative Int |
| `xor` | |
| `and` | |
| `==  !=  <  <=  >  >=` | compare (not chained) |
| `\|` | Bits: bitwise or |
| `&` | Bits: bitwise and |
| `<<  >>` | Bits: shifts |
| `+  -` | |
| `*  /  %` | `/` and `%` round toward minus infinity |
| `-x  not x  ~x` | negate, logical not, Bits complement |
| `x ^ k` | a power |

There are also some primary forms:

- **Primaries:** literals (`42`, `true`), names, function calls `f(a, b)`, and `(e)`.
- **Indexing:**
  - `m[i]` reads a memory or table.
  - `x[i]` selects a bit of a Bits value.
  - `x[h..l]` takes a slice of a Bits value.
- **Fields:** `E.K` is an enum constant, and `u.q` is output `q` of instance `u`.
- **Built-in functions:** `min(a, b)`, `max(a, b)`, `abs(x)`, `val(x)` (a Mod, Bits or enum value as an Int), and `cat(x, y)` (concatenate Bits).
- **Case:** `case e of { E.A -> v1, E.B -> v2, _ -> v3 }` chooses on an enum.
- **Conversions:** each takes a target type T.
  - `wrap<T>(e)` wraps around modulo T's size.
  - `sat<T>(e)` clamps to T's range.
  - `narrow<T>(e)` asserts that `e` is already in T. This is a proof obligation, checked when the design runs and provable with `strachey prove`.

As an example, `examples/manual/tour.strachey` declares the following:

```
const K = 2 ^ 4
fn sq(x) = x * x
fn clamp(x: Int[-100..100]) -> Int[0..15] = sat<Int[0..15]>(x)
proc p(a: Int[0..9], m: Mod[12]) -> (q: Int[0..15], r: Mod[12], s: Int[0..81]) {
  q = clamp(let y = a - 3 in y * K)
  r = m * 5 + 7
  s = sq(a)
}
```

```
tick 0: a=3 m=11 | q=0 r=2 s=9
tick 1: a=7 m=0 | q=15 r=7 s=49
tick 2: a=6 m=3 | q=15 r=10 s=36
```

`m * 5 + 7` is computed mod 12: at tick 0, 11·5 + 7 = 62 = 2 (mod 12).

### 3.3 Ranges and the three conversions

The compiler gives every expression the range of values it can take, and requires each value to fit where it is stored. With `n: Int[0..9]` and `a: Int[0..9]`:

```
next n = n + a
strachey: line 3: next n: Int[0..18] does not fit Int[0..9]; the value may lie outside the
target. Use wrap<T>(e), sat<T>(e), or narrow<T>(e) to assert it is in range (a proof obligation)
```

Choose the conversion that says what you mean:

| conversion | when the value is outside T | use it for |
|---|---|---|
| `wrap<T>(e)` | wraps around | counters, modular arithmetic, HDL-style overflow |
| `sat<T>(e)` | clamps to the nearest end | saturating arithmetic; making a divisor nonzero |
| `narrow<T>(e)` | the run fails here | values you believe are in range: an obligation to prove |

The type of a divisor must exclude 0:

```
q = 9 / a
strachey: line 2: division by a value of type Int[0..9], which may be 0; narrow or sat the
divisor to a range excluding 0
```

**Every node is evaluated every tick.** Both branches of an `if` are computed, and then one is chosen. So a guard does not protect a `narrow`: `if y > 0 then x % narrow<Int[1..255]>(y) else x` fails whenever `y` is 0. Write `x % sat<Int[1..255]>(y)` instead. The clamped value is computed and then not used (section 3.10's GCD does this).

### 3.4 Processes

A process's body holds the following statements, in any order:

| statement | |
|---|---|
| `reg r: T = v` | a register and its initial value |
| `next r = e` | its next value (a register with no `next` keeps its value) |
| `let x = e` | a name for a value within the tick |
| `out = e` | an output; every output is defined |
| `mem m: T[N] = v` or `= [v0, v1, ...]` | a memory of N words (3.5) |
| `write m[i] = e when c` | a memory write (`when c` is optional) |
| `table t: T[N] = [ ... ]` or `= f` | a read-only table (3.6) |
| `assert name: e` | a property that must hold at every tick (section 5) |

Outputs may depend on inputs directly (combinational). But a process may read another instance's output only if that output is a register (3.8).

`assume e` is accepted by the parser, but no tool uses it yet: neither `run` nor `prove` restricts inputs by it. To constrain inputs, give them a narrower type, or make the property conditional: `assert p: not cond or prop`.

### 3.5 Memories

`examples/fifo.strachey` holds a 16-word FIFO and a register file with two write ports:

```
type Word = Int[0..255]
type Ptr = Int[0..15]

proc fifo(push: Bool, pop: Bool, d: Word) -> (q: Word, count: Int[0..16]) {
  mem buf: Word[16] = 0
  reg wp: Ptr = 0
  reg rp: Ptr = 0
  reg n: Int[0..16] = 0
  reg out: Word = 0
  let can_push = push and n < 16
  let can_pop = pop and n > 0
  write buf[wp] = d when can_push
  next wp = wrap<Ptr>(wp + (if can_push then 1 else 0))
  next rp = wrap<Ptr>(rp + (if can_pop then 1 else 0))
  next n = narrow<Int[0..16]>(n + (if can_push then 1 else 0) - (if can_pop then 1 else 0))
  next out = if can_pop then buf[rp] else out
  q = out
  count = n
  assert not_both_ends: not (n == 0 and can_pop)
}
```

Two rules govern memories:

- A read `buf[rp]` sees the memory as it was at the start of the tick, before that tick's writes.
- Of two writes to one word in the same tick, the later statement wins.

On the FPGA a memory lives in block RAM: a read is one node, and a write is one record per tick.

### 3.6 Tables

A table is read-only, and filled at compile time from a list, or from a function of the index. `examples/crc.strachey` computes a CRC-8 two ways, and asserts that they agree:

```
type Byte = Bits[8]
fn bit(c: Byte) -> Byte = (c << 1) xor (if c[7] then 7 else 0)
fn step(c: Byte) -> Byte = bit(bit(bit(bit(bit(bit(bit(bit(c))))))))
fn step_at(k: Int[0..255]) -> Byte = step(wrap<Byte>(k))

proc crc_tab(d: Byte) -> (crc: Byte) {
  table t: Byte[256] = step_at
  reg c: Byte = 0
  next c = t[val(c xor d)]
  crc = c
}
```

Each executor keeps one copy of every table, shared by all instances. A table read is one node.

### 3.7 Machines

A `machine` is a process written as states and transitions. `examples/manual/traffic.strachey` is a pedestrian crossing:

```
enum Light { Red, Amber, Green }

machine crossing(walk: Bool) -> (car: Light, ped: Bool) {
  state Go, Slow, Stop
  reg t: Int[0..7] = 0                  -- ticks spent in the current state (saturating)
  reg want: Bool = false                -- a pedestrian is waiting
  reg wait: Int[0..15] = 0              -- how long they have waited
  let to_slow = state == Go and want and t >= 4
  let to_stop = state == Slow and t >= 1
  let to_go = state == Stop and t >= 3
  Go   -> Slow when to_slow
  Slow -> Stop when to_stop
  Stop -> Go   when to_go
  next t = if to_slow or to_stop or to_go then 0 else sat<Int[0..7]>(t + 1)
  next want = if state == Stop then false else want or walk
  next wait = if want and state != Stop then sat<Int[0..15]>(wait + 1) else 0
  car = case state of { Go -> Light.Green, Slow -> Light.Amber, _ -> Light.Red }
  ped = state == Stop
  assert never_both: not (ped and car == Light.Green)
  assert served: wait <= 6                -- nobody waits more than 6 ticks for the red light
}

system traffic(walk: Bool) -> (car: Light, ped: Bool) {
  inst x = crossing(walk)
  car = x.car
  ped = x.ped
}
```

How a machine is written:

- `state` lists the states. The first is the initial state.
- The machine has a register `state`, of an enum named after the machine (`crossing_state`). Within the machine, bare state names refer to its states.
- Each transition is `Src -> Dst when cond`. The first one that matches wins, and with no match the state stays. A transition from `_` applies in every state.
- The rest of the body is an ordinary process: registers, lets, outputs and asserts.
- A machine can instead give its transitions as a state table, with a column per input value. `six` in `examples/machines.strachey` does this:

```
machine six(inc: Bool) -> (q: Int[0..5], carry: Bool) {
  state S0, S1, S2, S3, S4, S5
  table inc {
    S0: S0, S1
    S1: S1, S2
    ...
  }
```

Here is a run (enums print as their numbers: `car` is 0 for Red, 1 for Amber, 2 for Green):

```
$ cpp/build/strachey compile examples/manual/traffic.strachey -o /tmp/traffic.sti
$ cpp/build/strachey run /tmp/traffic.sti --ticks 12 --trace 12 --seed 3
tick 0: walk=1 | car=2 ped=0
tick 1: walk=1 | car=2 ped=0
...
tick 4: walk=1 | car=2 ped=0
tick 5: walk=1 | car=1 ped=0
tick 6: walk=1 | car=1 ped=0
tick 7: walk=0 | car=0 ped=1
...
tick 10: walk=0 | car=0 ped=1
tick 11: walk=0 | car=2 ped=0
```

### 3.8 Systems and instances

A `system` creates instances and connects them:

- **Arguments.** `inst u = p(a, b)` passes arguments by position, and `inst u = p(b = y, a = x)` by name.
- **Connections.** An argument can be a system input, or another instance's output: `inst w = watch(u.s)`.
- **Registered links.** An output read by another instance must be a register of its process. So the order in which instances are evaluated never matters, and instances can run on different cores of the FPGA, or on different threads of the host, with no handshakes.
- **Decomposition.** `decompose u by {mod 7, mod 11, mod 13}` replaces instance `u`, whose state is `Mod[1001]`, with three independent residue processes. The result is proved in Lean (`formal/Strachey/Crt.lean`). `examples/mac.strachey` and `examples/mac_split.strachey` differ only by this line.

If an instance reads an output that is not a register, the compiler says:

```
strachey: system s: v.x reads u.q, which is not a registered output. Processes may only
communicate through registers (spec 3.3); make q a reg in p
```

The two mac examples print the same checksum:

```
$ cpp/build/strachey run /tmp/mac.sti --ticks 10000 --lanes 2
checksum 91f89cc2444cfa30  ticks=10000 lanes=2 seed=1  threads=1  reductions=120000  0.004s
$ cpp/build/strachey run /tmp/mac_split.sti --ticks 10000 --lanes 2
checksum 91f89cc2444cfa30  ticks=10000 lanes=2 seed=1  threads=1  reductions=640000  0.011s
```

### 3.9 Circuits

`circuit` builds a process from others with μFP's combinators:

| combinator | builds |
|---|---|
| `f ; g` | f in series with g |
| `f \|\| g` | f and g side by side |
| `map(n, f)` | n copies side by side |
| `row(n, f)` | n copies in a chain, carry through |
| `col(n, f)` | n copies stacked |
| `loop(f, s0)` | f's last output fed back to its last input through a register |
| `delay<T>(v)` | one register |

Their laws are proved in `formal/Strachey/Mu.lean`. For example, `circuit add8 = row(8, fa)` is an 8-bit ripple-carry adder made from a full adder `fa`, and `loop(fa, false)` is the same cell folded in time: a bit-serial adder. See `examples/mufp.strachey`.

### 3.10 A larger example: Euclid's algorithm

`examples/manual/gcd.strachey` is a sequential unit with a start signal, a busy flag, and checks on its own answer:

```
type W = Int[0..255]
type Pos = Int[1..255]
type Steps = Int[0..12]

proc gcd(go: Bool, a: Pos, b: Pos) -> (g: W, done: Bool) {
  reg x: W = 0
  reg y: W = 0
  reg a0: Pos = 1                       -- the operands, kept to check the answer
  reg b0: Pos = 1
  reg busy: Bool = false
  reg steps: Steps = 0
  let start = go and not busy
  let more = busy and y > 0
  let r = x % sat<Pos>(y)                -- sat, not narrow: computed even when y = 0
  next x = if start then a else if more then y else x
  next y = if start then b else if more then r else y
  next a0 = if start then a else a0
  next b0 = if start then b else b0
  next busy = if start then true else if busy and y == 0 then false else busy
  -- Lamé: 8-bit operands need at most 12 remainder steps, so this can never overflow
  next steps = if start then 0 else if more then narrow<Steps>(steps + 1) else steps
  g = x
  done = busy and y == 0
  assert divides: not (busy and y == 0) or (a0 % sat<Pos>(x) == 0 and b0 % sat<Pos>(x) == 0)
  assert positive: not (busy and y == 0) or x > 0
}
```

The run below loads 231 and 207 at tick 0, steps through the remainders 24, 15, 9, 6 and 3, and reports `done` at tick 7 with g = 3:

```
$ cpp/build/strachey run /tmp/gcd.sti --ticks 12 --trace 12 --seed 2
tick 0: go=1 a=231 b=207 | g=0 done=0
tick 1: go=1 a=92 b=151 | g=231 done=0
tick 2: go=0 a=42 b=161 | g=207 done=0
tick 3: go=1 a=3 b=24 | g=24 done=0
tick 4: go=1 a=193 b=173 | g=15 done=0
tick 5: go=1 a=132 b=167 | g=9 done=0
tick 6: go=0 a=104 b=99 | g=6 done=0
tick 7: go=0 a=70 b=137 | g=3 done=1
...
$ cpp/build/strachey run /tmp/gcd.sti --ticks 1000000 --lanes 4 --threads 4
checksum e16ae64fae031f09  ticks=1000000 lanes=4 seed=1  threads=4  reductions=128000000  2.463s
```

Four million ticks of random operands run with no failure. So the answer divides both operands every time, and the step count stays within Lamé's bound. Section 5.3 discusses what this does and does not prove.

## 4. Running programs

### 4.1 On the host

`strachey compile x.strachey [--top S] -o x.sti` compiles a design; `--top` chooses the system when a file has several. `strachey run x.sti` then takes these options:

| option | |
|---|---|
| `--ticks N` | ticks per lane (default 1000) |
| `--lanes N` | independent runs (default 1) |
| `--seed N` | the input generator's seed (default 1) |
| `--threads N` or `auto` | spread instances over threads |
| `--trace N` | print the inputs and outputs of the first N ticks of lane 0 |
| `--check` | also check that every computed value lies in its type |

`strachey dump x.sti` prints an image in a readable form: its types, templates (each process's step as graph nodes) and instances.

### 4.2 The Lean oracle and the engine RTL

The Lean oracle runs an image with the definitions that the proofs are about:

```
formal/.lake/build/bin/strachey-oracle /tmp/traffic.sti --ticks 100000 --lanes 4
```

The engine's Verilog runs in Verilator as `platform/verilator/build/engine_sim_N`, for N = 1, 2, 4 or 8 cores. There are also models of each board: `engine_sim_ac701` and `engine_sim_ac701l` for the AC701's two builds, and `engine_sim_tang20k`. Each takes the same options, prints the same checksum line, and adds the cycle count.

### 4.3 On the FPGA

The AC701 board is reached through its USB-UART. Under WSL, attach it with `usbipd attach --wsl --busid <id>`, after which it appears as `/dev/ttyUSB0`. There are two bitstreams:

| build | load it with | per core | for |
|---|---|---|---|
| normal | `make -C platform/ac701 program` | code 2,048 nodes; 1,024 locals a template | most designs; M2's prompt transcript |
| large | `make -C platform/ac701 program-large` | code 4,096 nodes; 2,048 locals a template | larger processes (picorv32 whole, SAT designs) |

Both have 4 cores at 80 MHz, and 2,048 words of state (registers and memories) per core. `make -C platform/ac701 bit` and `bit-large` rebuild them with Vivado. Then:

```
$ cpp/build/strachey run /tmp/traffic.sti --ticks 100000 --lanes 4
checksum 50c8e4b1150d5505  ticks=100000 lanes=4 seed=1  threads=1  reductions=13200000  0.235s
$ cpp/build/strachey run /tmp/traffic.sti --ticks 100000 --lanes 4 --device /dev/ttyUSB0
checksum 50c8e4b1150d5505  ticks=100000 lanes=4 seed=1  device=/dev/ttyUSB0 cores=4  reductions=13200000  cycles=33600532  0.426s
$ cpp/build/strachey run /tmp/gcd.sti --ticks 1000000 --lanes 4 --device /dev/ttyUSB0
checksum e16ae64fae031f09  ticks=1000000 lanes=4 seed=1  device=/dev/ttyUSB0 cores=4  reductions=128000000  cycles=445372012  5.571s
```

The board prints the host's checksum. The loader places instances on cores, and processes on different cores run in parallel.

If a process is too large for one template, the loader splits it into pieces, each computing some of the registers. The outputs are unchanged. `--pieces K` asks for up to K pieces, to spread one large process over K cores; `strachey split` does the same to an image file. A design that still does not fit is refused, with a message that names the table that overflowed. Logic that reads a memory stays whole with that memory.

### 4.4 The prompt on the board

The board runs a small monitor with a prompt. `strachey term /dev/ttyUSB0` opens it interactively; Ctrl-] opens the menu. `strachey put x.sti --device /dev/ttyUSB0 --name N` stores an image on the board, and `strachey script FILE --device /dev/ttyUSB0` runs a file of prompt commands and prints the transcript. This session was run by `strachey script`:

```
$ cpp/build/strachey put /tmp/traffic.sti --device /dev/ttyUSB0 --name crossing
stored crossing (1784 bytes)
strachey> load crossing
crossing: system traffic, 1 process, 1 input, 2 outputs, 4 registers
  checked and placed on 4 cores in 585 us: [x] [] [] []
strachey> set walk true
strachey> watch x.state x.t x.want
strachey> step 3
tick 0: walk=true  -> car=Green ped=false  | x.state=Go x.t=1 x.want=true
tick 1: walk=true  -> car=Green ped=false  | x.state=Go x.t=2 x.want=true
tick 2: walk=true  -> car=Green ped=false  | x.state=Go x.t=3 x.want=true
strachey> set walk false
strachey> step 6
tick 3: walk=false  -> car=Green ped=false  | x.state=Go x.t=4 x.want=true
tick 4: walk=false  -> car=Green ped=false  | x.state=Slow x.t=0 x.want=true
tick 5: walk=false  -> car=Amber ped=false  | x.state=Slow x.t=1 x.want=true
tick 6: walk=false  -> car=Amber ped=false  | x.state=Stop x.t=0 x.want=true
tick 7: walk=false  -> car=Red ped=true  | x.state=Stop x.t=1 x.want=false
tick 8: walk=false  -> car=Red ped=true  | x.state=Stop x.t=2 x.want=false
strachey> run 100000 4
checksum 50c8e4b1150d5505  ticks=100000 lanes=4 seed=1  cores=4  reductions=13200000  cycles=33600532
  420.00 ms at 80 MHz: 952365 ticks/s
```

The prompt's commands:

| command | |
|---|---|
| `ls`, `load N`, `show`, `info` | images on the board; load one; describe it; the engine's sizes |
| `set I V`, `stim on [SEED]` / `off` | hold an input, or use the random stimulus |
| `step [N]`, `peek [names]`, `poke R V`, `watch names`, `reset` | step and inspect |
| `run [TICKS [LANES [SEED]]]` | a full run on the board: checksum and speed |
| `sym [N] [state]`, `sym check` | the step as symbolic terms; checked against the engine |
| `machine`, `lattice` | the design's state machine, read off the engine and minimised; its decompositions |
| `decompose N [parallel\|serial]`, `cert` | build a decomposition, check it on the engine, print its Lean proof |
| `regex N EXPR [over SYMBOLS]` | the minimal machine of a regular expression, loaded |

## 5. Proving properties

### 5.1 Properties are asserts

A property is an `assert` in a process, or a `narrow` (an obligation that a value is in range). There are three ways to check one, from weakest to strongest:

1. **Run it.** Every executor checks every assert and obligation at every tick, the FPGA included. A long run over many lanes is a test.
2. **Bounded model checking.** `strachey prove x.sti --bmc K` asks Z3 whether any inputs make a property fail within K ticks of the initial state. If so, it prints the shortest such run.
3. **Induction.** `strachey prove x.sti --induction K` tries to prove that the properties hold in every reachable state, by k-induction for k = 1..K. If the properties hold for k consecutive ticks, they must hold at the next.

`prove` prints one of three verdicts:

- `PROVED`, with the k that worked.
- `FAILS at tick T`, with a counterexample.
- `UNKNOWN`, with the reason: the property is not k-inductive, or the solver gave up.

### 5.2 A worked example: the crossing

The first version of the crossing (`examples/manual/traffic_v1.strachey`) stated "a request is served promptly" like this:

```
assert served: not (want and state == Go and t == 7)
```

Random runs find the bug, and bounded model checking gives the shortest way to reach it:

```
$ cpp/build/strachey run /tmp/traffic_v1.sti --ticks 100000 --lanes 4
FAILED at tick 1268 lane 0: assert x.served failed
$ cpp/build/strachey prove /tmp/traffic_v1.sti --bmc 12
traffic: FAILS at tick 7: assert x.served (a counterexample, Z3)
  tick 0: walk=false  | x.state=Go x.t=0 x.want=false
  ...
  tick 5: walk=false  | x.state=Go x.t=5 x.want=false
  tick 6: walk=true  | x.state=Go x.t=6 x.want=false
  tick 7: walk=false  | x.state=Go x.t=7 x.want=true
```

The light is green for 7 ticks with nobody waiting. A request then arrives, so `want` is true while `t` is 7. The request is served at the very next tick, so it is the property that is wrong, not the design. (`--induction` on this version says only `UNKNOWN: not 4-inductive`. Use `--bmc` to find bugs, and `--induction` to prove their absence.)

The property in section 3.7 states what was meant: count the ticks a request waits, and bound them. It holds:

```
$ cpp/build/strachey prove /tmp/traffic.sti --bmc 20
traffic: no failure within 20 ticks of the initial state, for any inputs: 2 assert(s),
0 narrow obligation(s) (bounded model check, Z3)
$ cpp/build/strachey prove /tmp/traffic.sti --induction 10
traffic: PROVED: 2 assert(s), 0 narrow obligation(s) hold in every reachable state (8-induction, Z3)
```

`examples/fifo.strachey` is proved the same way, assert and `narrow` together:

```
memories: PROVED: 1 assert(s), 1 narrow obligation(s) hold in every reachable state (1-induction, Z3)
```

### 5.3 When induction fails

`UNKNOWN: not k-inductive` means the property holds in every state that k-induction looked at, but not inductively on its own. Some state that the design can never reach breaks it. The cure is a stronger invariant: another assert that rules out those unreachable states (section 6.5 has an example). Other causes need other approaches:

- **The solver gave up.** `UNKNOWN: the solver gave up ... nonlinear arithmetic` means Z3 cannot decide the arithmetic in the property. The GCD unit's `%` by a variable, and the CRC's table of a nonlinear function, are like this.
- **Test what cannot be proved.** Such properties can still be tested on every executor, at the FPGA's speed: four million ticks of GCD on the board took 5.6 s.
- **Write a strong invariant.** The GCD's `divides` property is not inductive in any case. It needs the invariant "gcd(x, y) = gcd(a0, b0)", which a k-inductive tool cannot express without the gcd function.

### 5.4 Proofs about the structure of a design

Some properties are about how a design can be split, rather than what it computes:

- **Residue decomposition.** `decompose u by {...}` and `as rns(...)` apply a transformation that is proved in Lean once and for all (`Crt.lean`, `Repr.lean`).
- **Hartmanis–Stearns decomposition on the board.** The prompt reads a design's state machine off the engine, and looks for its decompositions. For each decomposition it builds, it prints a Lean proof about that particular machine:

```
strachey> load mod6
strachey> lattice
machine of mod6: 6 reachable states x 2 input combinations, evaluated on the engine in 0.93 ms
  minimal: 6 states (the Myhill-Nerode classes of its input/output behaviour)
SP partitions (Hartmanis-Stearns), besides 0 and 1: 2
  p0   2 blocks  {q0 q2 q4}{q1 q3 q5}
  p1   3 blocks  {q0 q3}{q1 q4}{q2 q5}
  p0 . p1 = 0: a parallel decomposition into machines of 2 and 3 states
strachey> decompose m6split
  ...
golden run, 1000 ticks x 2 lanes, seed 1:
  mod6       checksum b673b8a3f4603fc6
  m6split    checksum b673b8a3f4603fc6
  identical
strachey> cert
-- Strachey certificate: m6split is the parallel decomposition of mod6 (made by strachey-mon).
...
theorem decomposition :
    ∀ s is i, (q1 (M.run s is), q2 (M.run s is)) = (N1.run (q1 s) is, N2.run (q2 s) is) ∧
      M.ω (M.run s is) i = out (N1.run (q1 s) is) (N2.run (q2 s) is) i :=
  Machine.parallel_two M N1 N2 q1 q2 out
    (by unfold Machine.IsHom; decide) (by unfold Machine.IsHom; decide) (by decide)
```

Save the certificate to a file, and check it with `cd formal && lake env lean FILE`. The certificate above passes.

### 5.5 Certified answers: a SAT solver

`sat/cnf2strachey.py` compiles a CNF formula into a Strachey design that decides it. The design runs MiniSat's search, with one step per tick, and it runs on the board. Its answer comes with a certificate: a model, or an LRAT proof of unsatisfiability. The certificate is checked by Lean's verified LRAT checker in `formal/SatCheck.lean`, so neither the design nor the FPGA has to be trusted. The README's section on M8 has the full commands; in short:

```
python3 sat/gencnf.py php 5 4 /tmp/php54.cnf
python3 sat/cnf2strachey.py /tmp/php54.cnf -o /tmp/php54.strachey --slots 48 --pool 1024
cpp/build/strachey compile /tmp/php54.strachey -o /tmp/php54.sti
cpp/build/strachey stream /tmp/php54.sti --device /dev/ttyUSB0 -o /tmp/php54.words   # large build
python3 sat/lrat.py /tmp/php54.cnf /tmp/php54.words -o /tmp/php54.lrat
formal/.lake/build/bin/strachey-satcheck /tmp/php54.cnf --unsat /tmp/php54.lrat    # s VERIFIED UNSAT
```

### 5.6 What is proved, and what is checked

`formal/README.md` lists every Lean file and what it proves. The parts that are proved include:

- the meaning of images;
- decomposition;
- the elaborator's sharing and folding;
- representations;
- memories;
- tables;
- state assignment;
- μFP's laws.

These parts are checked by tests rather than proved:

- the C++ tools themselves;
- the engine's RTL;
- process splitting;
- range recovery.

The tests check them against the Lean oracle, and against each other.

## 6. From Verilog and VHDL

### 6.1 Translating a design

`strachey verilog` reads a synchronous Verilog or SystemVerilog design through Yosys, and writes it as Strachey source over `Bits[n]`. `strachey vhdl` does the same for VHDL, through ghdl-yosys-plugin. Each flip-flop becomes a `reg`, each memory a `mem`, and each logic cell a `let`. The clock becomes the tick, and resets are ordinary inputs. `examples/manual/pwm.v` is a PWM generator:

```
module pwm (
    input  wire       clk,
    input  wire       rst,
    input  wire       load,
    input  wire [7:0] duty_in,
    output reg        out,
    output reg [15:0] wraps,
    output wire [7:0] level
);
    reg [7:0] duty;
    reg [7:0] count;
    assign level = duty;
    always @(posedge clk) begin
        if (rst) begin
            duty <= 8'd0; count <= 8'd0; out <= 1'b0; wraps <= 16'd0;
        end else begin
            if (load) duty <= duty_in;
            count <= count + 8'd1;
            out <= count < duty;
            if (count == 8'hff) wraps <= wraps + 16'd1;
        end
    end
endmodule
```

```
$ export STRACHEY_YOSYS=$HOME/tools/oss-cad-suite/bin/yosys
$ cpp/build/strachey verilog examples/manual/pwm.v --top pwm -o /tmp/pwm.strachey --harness /tmp/pwm_tb.cpp
pwm: 3 inputs, 3 outputs, clock clk; 2 cells $add; 1 cells $eq; 1 cells $lt; 6 cells $mux; 33 register bits; 4 registers
```

The translation (`/tmp/pwm.strachey`, abridged):

```
proc pwm(rst: Bits[1], load: Bits[1], duty_in: Bits[8])
    -> (v_out: Bits[1], wraps: Bits[16], level: Bits[8]) {
  reg v_out_2: Bits[1] = 0
  reg wraps_2: Bits[16] = 0
  reg level_2: Bits[8] = 0
  reg count: Bits[8] = 0
  let c_add = (count + wrap<Bits[8]>(1))
  let c_lt_c = val(count) < val(level_2)
  ...
  let c_mux_2 = (if load[0] then duty_in else level_2)
  let c_mux_3 = (if rst[0] then wrap<Bits[8]>(0) else c_mux_2)
  ...
  next level_2 = c_mux_3
  next count = c_mux
  v_out = v_out_2
  wraps = wraps_2
  level = level_2
}

system top(rst: Bits[1], load: Bits[1], duty_in: Bits[8])
    -> (v_out: Bits[1], wraps: Bits[16], level: Bits[8]) { ... }
```

Names that are Strachey keywords are renamed: `out` became `v_out`. A register that drives an output directly takes the output's name, which is why `duty` became `level_2`.

### 6.2 Co-simulation against the original RTL

`--harness tb.cpp` writes a Verilator testbench for the **original** Verilog. It drives the same inputs as the executors, and prints the same checksum line. So the translation is checked against the source it came from:

```
$ verilator --cc --exe --build -Wno-fatal -Wno-lint --x-initial 0 -CFLAGS -I$PWD/cpp/include \
    --top-module pwm -Mdir /tmp/pwm_obj examples/manual/pwm.v /tmp/pwm_tb.cpp -o vpwm
$ /tmp/pwm_obj/vpwm --ticks 100000 --lanes 2
checksum ae5dd00a05dc25a4  ticks=100000 lanes=2 seed=1  (Verilator, the original RTL)
$ cpp/build/strachey compile /tmp/pwm.strachey -o /tmp/pwm.sti
$ cpp/build/strachey run /tmp/pwm.sti --ticks 100000 --lanes 2
checksum ae5dd00a05dc25a4  ticks=100000 lanes=2 seed=1  threads=1  reductions=3800000  0.085s
```

### 6.3 Running a translation everywhere

A translation is an ordinary image:

```
$ formal/.lake/build/bin/strachey-oracle /tmp/pwm.sti --ticks 100000 --lanes 2
checksum ae5dd00a05dc25a4  ticks=100000 lanes=2 seed=1  lean oracle
$ platform/verilator/build/engine_sim_ac701l /tmp/pwm.sti --ticks 100000 --lanes 2
checksum ae5dd00a05dc25a4  ticks=100000 lanes=2 seed=1  cores=4  reductions=3800000  cycles=16987684 ...
$ cpp/build/strachey run /tmp/pwm.sti --ticks 100000 --lanes 2 --device /dev/ttyUSB0
checksum ae5dd00a05dc25a4  ticks=100000 lanes=2 seed=1  device=/dev/ttyUSB0 cores=4  reductions=3800000  cycles=16987684  0.219s
```

So the original Verilog, the host, the Lean oracle, the engine's RTL and the FPGA all agree.

### 6.4 Options

| option | |
|---|---|
| `--top T` | the top module |
| `-P name=value` | set a parameter |
| `--tie input=value` | hold an input constant (it is removed from the ports) |
| `--harness tb.cpp` | the Verilator testbench for the original |
| `--json netlist.json` | keep Yosys's netlist |
| `-o x.strachey` | the translation |

### 6.5 Adding properties to a translated design

A translation is Strachey source, so properties can be added in Strachey. `examples/manual/pwm_check.strachey` adds a monitor process and a system that connects it to the PWM. It is appended to a translation with `rst` tied low:

```
proc monitor(load: Bits[1], duty_in: Bits[8], o: Bits[1], w: Bits[16], lv: Bits[8]) -> (ok: Bool) {
  reg prev: Bits[16] = 0
  reg duty: Bits[8] = 0                 -- the duty cycle the PWM holds now
  reg duty1: Bits[8] = 0                -- ... and a tick ago, when `o` was computed
  next prev = w
  next duty = if load[0] then duty_in else duty
  next duty1 = duty
  ok = true
  assert wraps_step: w == prev or w == prev + wrap<Bits[16]>(1)
  assert off_at_zero: not (val(duty1) == 0 and o[0])
  assert same_duty: duty == lv          -- the monitor's copy is the PWM's: makes the rest inductive
}

system checked(load: Bits[1], duty_in: Bits[8]) -> (v_out: Bits[1], wraps: Bits[16], level: Bits[8]) {
  inst u = pwm(load, duty_in)
  inst m = monitor(load, duty_in, u.v_out, u.wraps, u.level)
  ...
}
```

```
$ cpp/build/strachey verilog examples/manual/pwm.v --top pwm --tie rst=0 -o /tmp/pwm0.strachey
$ cat /tmp/pwm0.strachey examples/manual/pwm_check.strachey > /tmp/pwmc.strachey
$ cpp/build/strachey compile /tmp/pwmc.strachey --top checked -o /tmp/pwmc.sti
$ cpp/build/strachey prove /tmp/pwmc.sti --induction 4
checked: PROVED: 3 assert(s), 0 narrow obligation(s) hold in every reachable state (1-induction, Z3)
$ cpp/build/strachey run /tmp/pwmc.sti --ticks 200000 --lanes 4 --device /dev/ttyUSB0
checksum 4c69c9add75b60da  ticks=200000 lanes=4 seed=1  device=/dev/ttyUSB0 cores=4  ...
```

Without `same_duty`, `prove` reports `UNKNOWN: not 4-inductive`. The monitor's copy of the duty cycle and the PWM's own register could disagree in an unreachable state, and induction cannot rule that out. Exposing the register as an output (`level`) and asserting that the two copies are equal makes all three properties 1-inductive. This is the usual way to strengthen an invariant (section 5.3).

### 6.6 VHDL

```
$ cpp/build/strachey vhdl tests/m7/count.vhd --top count -o /tmp/count.strachey --harness /tmp/count_tb.cpp
count: 3 inputs, 4 outputs, clock clk; ... 1 memories; 32 memory bits; 8 register bits; 1 registers
$ cpp/build/strachey compile /tmp/count.strachey -o /tmp/count.sti
$ cpp/build/strachey run /tmp/count.sti --ticks 50000 --lanes 2 --device /dev/ttyUSB0
checksum 712e0f399be7cc9a  ticks=50000 lanes=2 seed=1  device=/dev/ttyUSB0 cores=4  ...
```

Verilator does not read VHDL, so the VHDL harness is built against GHDL's own synthesis written as Verilog. It prints the same checksum:

```
$ ghdl --synth --out=verilog tests/m7/count.vhd -e count > /tmp/count_ghdl.v
$ verilator --cc --exe --build -Wno-fatal -Wno-lint --x-initial 0 -CFLAGS -I$PWD/cpp/include \
    --top-module count -Mdir /tmp/count_obj /tmp/count_ghdl.v /tmp/count_tb.cpp -o vcount
$ /tmp/count_obj/vcount --ticks 50000 --lanes 2
checksum 712e0f399be7cc9a  ticks=50000 lanes=2 seed=1  (Verilator, the original RTL)
```

### 6.7 Larger designs

Two features help with large designs:

- **Range recovery.** `strachey compile --ranges` (or `strachey ranges`) finds the values each register can actually hold, and narrows its type. A one-hot state register becomes an enum. The obligations this adds can be proved with `prove`.
- **Splitting.** A process too large for one template is split by the loader (4.3).

picorv32, a RISC-V CPU running a C program from its RAM, translates to a process of 1,641 nodes. It agrees with its RTL on every executor, and runs on the AC701 at 28,000 cycles/s whole (large build), or 54,600 cycles/s in pieces on 3 or 4 cores. The `examples/attention.sv` attention block (SystemVerilog: packed arrays, enums, functions, signed division) is a mid-sized example; the README shows how to run it.

### 6.8 What the translator accepts

These constructs are accepted:

- one clock, rising edges, flip-flops with or without reset (Yosys's `async2sync` samples an asynchronous reset at the clock);
- memories: read and write ports, byte enables, initial contents;
- every Yosys word-level cell for arithmetic, comparison, logic, reduction, shifts, multiplexers, `/` and `%` (signed and unsigned);
- packed arrays;
- SystemVerilog `always_ff` / `always_comb`, enums and functions.

These are refused, each with a message:

- latches;
- a second clock, or a falling edge;
- ports wider than 48 bits (wider flip-flops are fine: they are split into several registers);
- combinational loops.

Yosys's SystemVerilog reader does not accept `return` in functions: assign to the function's name instead.

## 7. Reference

### 7.1 Commands

| command | |
|---|---|
| `strachey compile x.strachey [--top S] [--ranges] [--encode] [--tabulate] -o x.sti` | compile |
| `strachey run x.sti [options]` | run on the host (4.1) |
| `strachey run x.sti --device PATH [--pieces K]` | run on the FPGA (4.3) |
| `strachey prove x.sti [--bmc K] [--induction K] [--timeout S]` | prove asserts and obligations (5) |
| `strachey dump x.sti` | print an image |
| `strachey split x.sti [--pieces K] -o y.sti` | split large processes |
| `strachey decompose x.sg --inst U --by 7,11,13 -o y.sg` | residue decomposition of an instance |
| `strachey encode`, `strachey tabulate` | state assignment; logic into tables (both checked with `--miter`) |
| `strachey ranges x.strachey [-o y.sg]` | range recovery |
| `strachey repr x.strachey` | each value's representation and width |
| `strachey verilog a.v ... --top T`, `strachey vhdl a.vhd --top T` | translate HDL (6) |
| `strachey term PATH`, `put`, `script` | the board's prompt (4.4) |
| `strachey stream x.sti [--device PATH] -o words` | collect a design's output words `w` (5.5) |
| `strachey repl` | a prompt on the host |
| `strachey-oracle x.sti [--ticks N] [--lanes N] [--seed N]` | the Lean oracle |
| `strachey-satcheck x.cnf --unsat x.lrat` or `--sat x.model` | check a SAT certificate in Lean |

### 7.2 Messages and what to do

| message | cause and remedy |
|---|---|
| `Int[a..b] does not fit Int[c..d]` | a value may be out of range: `wrap`, `sat` or `narrow` it (3.3) |
| `division by a value of type ... which may be 0` | give the divisor a type excluding 0, with `sat` (3.3) |
| `... reads u.q, which is not a registered output` | make the output a register of its process (3.8) |
| `FAILED at tick T lane L: assert u.p failed` | the property failed: `--trace` the run, or `prove --bmc` for the shortest failing run |
| `narrow obligation failed in u: value V` | a `narrow` met a value outside its type; check guarded `narrow`s (3.3) |
| `image does not fit this engine: X needs N, the engine has M` | too large for the bitstream: try the large build, `--pieces`, or a smaller design |
| `UNKNOWN: not k-inductive` | strengthen the invariant with more asserts, or raise k (5.3) |
| `UNKNOWN: the solver gave up ... nonlinear arithmetic` | Z3 cannot decide it: test it on the executors instead (5.3) |
