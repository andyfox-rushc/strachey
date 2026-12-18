# Strachey core, version 0.1 (M0 draft)

*2026-12-16. It defines FCore (the functional core every tool reaches), its synchronous meaning, partitions and the decomposition theorem, and a first draft of the portable image format `.sti`. It is the reference for the Lean development in `formal/`, the C++ reducer in `cpp/` and the engine in `rtl/engine/`. Scope: everything M1 needs; later features are marked **reserved**.*

---

## 1. Layers

```
surface Strachey ─┐
regex / grammar  ─┼─▶  FCore  ──compile──▶  .sti image  ──▶  any executor
HDL (Yosys)      ─┘      ▲                                   (Lean oracle, C++ reducer,
                         └── proved transformations           engine on any FPGA)
                             (decompose, minimise, encode, μFP laws)
```

FCore is deliberately small. Its meaning is a total function per clock tick, so every executor must compute exactly the same values. An executor may use any reduction order and any degree of parallelism (§4.3).

## 2. Types

| type | value set ⟦T⟧ | notes |
|---|---|---|
| `Bool` | {false, true} | carrier 0, 1 |
| `Int[lo..hi]` | {x ∈ ℤ │ lo ≤ x ≤ hi} | exact; no overflow ever (range inference, as in Strachey 0.1) |
| `Mod[m]` | ℤ/mℤ, m ≥ 1 | canonical representative 0 … m−1 |
| `enum E {K₀,…,K_{n−1}}` | n named constants | symbolic: no encoding implied; carrier 0 … n−1 |
| `(T₁, …, T_k)` | ⟦T₁⟧ × … × ⟦T_k⟧ | products |
| `Sym T` | terms over the operators of T | **reserved** (M2) |
| `Bits[n]` | ℤ/2ⁿℤ with HDL operators | M3: `Mod[2ⁿ]` with `&`, `|`, `xor`, `~`, shifts, slices and `cat` |

Every M1 type is **finite**. This makes partitions, their properties and model checking decidable by enumeration, and it is used throughout §5.

**Engine word.** All executors represent integer values exactly. The portable contract is that every value of every type lies in [−2⁵⁹, 2⁵⁹). The compiler rejects designs whose inferred ranges exceed this, so the 60-bit atoms of §6 are exact on every FPGA. (Strachey 0.1 used ±2⁶²; the 3 bits go to atom tags.)

### 2.1 Representations (M3)

A type says which values are allowed. Its *representation* says how a value is encoded, and is written `T as R` wherever a type is written (`type Acc = Mod[1001] as rns(7, 11, 13)`, `reg p: Level as twos`). A type without one is **abstract**: the tools choose. A representation never changes what a design means. Each one is exact on its type's values (`formal/Strachey/Repr.lean`), and the ring maps also commute with the arithmetic (`twos_refine`, `rns_refine`).

| `R` | encoding of x ∈ lo..hi | width | allowed on | proof |
|---|---|---|---|---|
| `twos` [`(w)`] | two's complement | narrowest holding lo..hi, or w | `Int`, `Mod` | `twos_toInt`, `twos_refine` |
| `binary` [`(w)`] | unsigned binary | ⌈log₂(hi+1)⌉, or w | lo ≥ 0 | `binary_exact` |
| `offset` [`(w)`] | x − lo in binary | ⌈log₂(hi−lo+1)⌉, or w | `Int`, `Mod`, enums | `offset_exact` |
| `gray` | reflected Gray code of x − lo | ⌈log₂(hi−lo+1)⌉ | `Int`, `Mod`, enums | `gray_injective`, `gray_lt` |
| `onehot` | bit x − lo alone | hi − lo + 1 (≤ 64) | `Int`, `Mod`, enums | `onehot_injective`, `onehot_lt` |
| `rns(m₁, …, m_k)` | (x mod mᵢ)ᵢ | Σ⌈log₂ mᵢ⌉ | `Mod[m]`, pairwise coprime mᵢ ≥ 2, ∏mᵢ = m | `rns_refine`, Crt.lean |

Every representation is checked against its type when the source is elaborated, including those of types no process uses. For an abstract type the tools choose the narrowest of binary (or two's complement when lo < 0) and offset, preferring the first on a tie because it is a ring map. `strachey repr x.strachey` lists the encoding and width of every port, register and memory, declared or chosen, and the design's state in bits.

**What a representation does today.** Residues are realised: every instance whose registers (its own, or those of processes it inlines) are `as rns(…)` is split by the proved decomposition (§5.4), exactly as `decompose u by {mod m₁, …}` in the source would split it, and the same restrictions apply. Asking for both on one instance is an error. The binary encodings do not change the graph or the image: every executor computes on exact values, and the encodings take effect in a native lowering.

**Recovered ranges (M7).** A translated HDL design declares every register as `Bits[n]`. `ranges` (`strachey ranges`, `compile --ranges`) recovers the values each register and memory word can actually hold, by a sound, non-relational abstract interpretation of each process to a fixpoint. Each value is a finite set, or an interval once the set grows too large, and an interval that keeps growing is widened to the type. The inputs range over their types. Three rewrites follow:
- A register with fewer values than its type gets their interval as its type.
- A sparse register gets an enum of its values, decoded by a table where it is read. M5's `encode` can then choose its code.
- A node that is constant in every reachable state becomes a constant, and a mux whose condition is fixed becomes its branch.

The next value of a re-represented register is a `narrow` to its new type. That narrow is an obligation like any other: every executor checks it, and `prove` can discharge it. Since the recovery is sound, the obligations hold, and the design's outputs are unchanged.

## 3. Syntax (M1 fragment)

```
program  ::= decl*
decl     ::= type N = T
           | fun f(x₁: T₁, …, x_n: T_n): T = e                 -- a supercombinator
           | proc P(in: I) -> (out: O) { state s: S = v ; step = e }
           | system Y(in: I) -> (out: O) { inst u = P(src, …) … ; out … }
           | decompose P.s by { q₁, …, q_k }                    -- §5.4

e ::= x | c                                    variable, literal (Int, Mod, Bool, enum constant)
    | op(e, …)                                 primitive operator (§3.1)
    | f(e, …)                                  supercombinator call
    | let x = e in e
    | if e then e else e
    | case e of { K → e ; … ; _ → e }          on enums
    | (e, …) | e.i                             tuples, projection
```

A process's `step` has type `(S, I) → (S, O)`: it maps the current state and inputs to the next state and outputs. `proc` syntax with several named registers, inputs and outputs is sugar for tuples.

**Well-formedness** (checked by every loader, independently, as in Strachey 0.1):

* **F1 (typing):** every expression is well typed with the rules of Strachey 0.1 (`strachey-0.1/strachey/prims.py`); declared types may widen inferred ranges, never narrow them.
* **F2 (no recursion):** the call graph of supercombinators is acyclic. This is the functional form of the old W2 causality rule. It guarantees that evaluation within a tick terminates.
* **F3 (registered links):** in a `system`, an instance input is a system input or a *state component* of an instance. It is never a combinational output. This is W8, and it makes processes independent within a tick.
* **F4 (finiteness):** all types are finite, and within the engine word.

### 3.0 Circuits: μFP combinators (M3)

`circuit N = c` builds a process from processes with Sheeran's combinators. Their meaning is that of `Mu.lean` (`seq`, `par`, `vmap`, `row`, `col`, `mu`, `delay`), where the laws are proved.

```
c ::= P                    a process or another circuit
    | c ; c                serial: the left's outputs feed the right's inputs, by position (binds tighter)
    | c || c               parallel: the left's ports, then the right's
    | map(n, c)            n copies; each port p becomes p_0 … p_{n−1}, port by port
    | row(n, c)            n cells in a chain: c's first input is the carry in and its last output the
                           carry out; the row has the carry in, the other inputs as vectors, the other
                           outputs as vectors, then the carry out
    | col(n, c)            n cells stacked (c has as many outputs as inputs)
    | loop(c, s₀)          μ: c's last output feeds its last input through a register, initially s₀
    | delay<T>(v)          one register of type T, initially v: (x: T) -> (y: T)
    | (c)
```

A circuit is an ordinary process that inlines its components (combinational composition inside a process, §3.3 of the 0.1 spec), so nothing after the front end knows about circuits. Each nested combinator becomes a process `N__k`. A circuit is rejected when a serial composition's arities differ, when two of its ports would have one name, when `col`'s cell is not square, when `loop` leaves no outputs, when a count is outside 1..4096, and when circuits are defined in terms of themselves. Types are checked as for any instance: a serial link must fit the input it feeds.

### 3.1 Primitive operators

These are exactly the operators of Strachey 0.1, with the same typing rules and semantics:

* integer: `add sub mul neg abs div mod min max`;
* memory: `mrd` (image 0.2, §6.6);
* table: `tbl` (image 0.3, §6.7);
* comparison: `eq ne lt le`;
* boolean: `and or xor not`;
* choice: `mux`;
* modular: `madd msub mmul mneg`;
* conversion: `val wrap sat narrow`.

**`and`, `or`, `xor` (M7).** These are bitwise on non-negative integers. On Bool's carriers 0 and 1 they are the logical operators, as in Strachey 0.1. Typing allows Bool operands (result Bool) or non-negative `Int` operands: the result is `Int[0..min(hi)]` for `and`, and `Int[0..2ᵏ−1]` for `or` and `xor`, with 2ᵏ the smallest power of two above both ranges. The surface language keeps `and`, `or` and `xor` for Bool. The front end uses the bitwise form for `Bits[n]`'s `&`, `|` and `xor`, one node each instead of a sum over the bits. Lean proves both readings: `Bits.and_native` and `Bits.and_bool`, and the same for `or` and `xor`. Images made before M7 use these operators on Bool only, so their meaning is unchanged.

`narrow` is the only partial operator. Each use is a proof obligation (spec 0.1 §5.4). One table, shared by all executors: the C++ reducer, the Lean definitions and the engine's ALU are each tested against it.

## 4. Meaning

### 4.1 Expressions and functions

⟦e⟧ρ ∈ ⟦T⟧ is defined by structural recursion on e, given an environment ρ. Supercombinator calls are well founded by F2. Every closed, well-formed expression has exactly one value (or fails a `narrow` obligation).

### 4.2 Processes and systems (synchronous)

A process denotes a **machine** M = (S, I, O, s₀, δ, ω), where (δ(s,i), ω(s,i)) = ⟦step⟧(s,i). Given input stream i₀ i₁ …, the state stream is s_{t+1} = δ(s_t, i_t) and the outputs are o_t = ω(s_t, i_t).

A system is the synchronous product of its instances. Each instance's inputs at tick t are system inputs at t, or state components at t (F3). All instances step **simultaneously**: Σ_{t+1} = (δ_u(σ_u, ι_u))_u.

**Theorem 4 (from 0.1, carried over).** By F3, the per-instance steps of one tick read only Σ_t and the inputs, and write disjoint state. So any order, interleaving or parallel execution gives the same Σ_{t+1}.

### 4.3 Reduction (what executors do)

Executors evaluate a tick by **graph reduction**. They instantiate `step(σ_u, ι_u)` for every instance and reduce it to a normal form `(s′, o)`. The rules:

```
f(v₁,…,v_n)            →  body_f[v₁/x₁ … v_n/x_n]          (template instantiation)
op(c₁,…,c_n)           →  ⟦op⟧(c₁,…,c_n)                    (constants)
let x = v in e         →  e[v/x]          (by sharing: x is a pointer, not a copy)
if true/false …        →  then / else branch
case K_j of {…}        →  the K_j branch
(v₁,…,v_k).i           →  v_i
```

**Theorem 6 (any order, any parallelism).**
* The rules are orthogonal: no two of them overlap.
* By F2 and the finiteness of the template DAG, every reduction sequence terminates.
* Hence reduction is confluent and strongly normalising.
* So every reduction strategy (lazy, eager, speculative, or any number of cores reducing different redexes at once) reaches the same normal form, which equals ⟦·⟧ of §4.1.

This is what lets one image run on 1 or N reduction cores with identical results. It is proved in Lean in M1 (statement) and M3 (full).

*Note:* reducing both arms of an `if` speculatively is safe, because reduction terminates. A `narrow` obligation counts only on the taken path (the path condition of 0.1 §5.2).

### 4.4 Observation and conformance

* **Stimulus:** `splitmix64(seed, tick, input, lane)`, reduced to the input's range.
* **Checksum:** the commutative sum of `hash(value, tick, output, lane)`.

Both are exactly as in Strachey 0.1 (`strachey-0.1/strachey/ref.py`). Every executor must print the same checksum for the same (image, ticks, lanes, seed). This **golden checksum** is the conformance test.

---

## 5. Partitions, lattices and decomposition

### 5.1 Partitions of any value set

For any type T, a **partition** π of ⟦T⟧ is an equivalence relation, written s ≡_π s′. Partitions are ordered by refinement: π ≤ π′ iff every block of π lies inside a block of π′. With this order they form a **complete lattice**:

* the meet π ∧ π′ is the intersection of the relations;
* the join π ∨ π′ is the transitive closure of the union;
* **0** is the identity partition (every value alone);
* **1** has a single block.

In FCore a partition is presented by a **quotient function** q : T → B, with s ≡ s′ iff q(s) = q(s′). For example: `fun q7(s: Mod[1001]): Mod[7] = wrap<Mod[7]>(s)`.

Partitions are of **any** value set, not just states: a machine's states, the numbers of an arithmetic unit, or the inputs of a combinational function.

### 5.2 Substitution property and partition pairs

Let M = (S, I, O, s₀, δ, ω) be a machine.

* **SP (substitution property)** (Hartmanis–Stearns): π on S has SP iff s ≡_π s′ ⇒ δ(s,i) ≡_π δ(s′,i) for every i. The SP partitions are closed under ∧ and ∨, so they form a sublattice.
* **Partition pair:** (π, π′) is a partition pair iff s ≡_π s′ ⇒ δ(s,i) ≡_π′ δ(s′,i). π has SP iff (π, π) is a pair. The pairs form a lattice (the "pair algebra"); its m and M operators give serial decompositions (**M2**).
* **For arithmetic** (Farr): for an operator ⊕ on T, a partition is a *congruence* if it respects ⊕ in every argument. For `Mod[n]` with + and ×, the congruences are exactly "mod d" for d ∣ n. Their lattice is the divisor lattice of n, ordered upside down: mod d ≤ mod d′ iff d′ ∣ d. **0** = mod n and **1** = mod 1. A machine whose δ is built from congruence-respecting operators inherits SP for those partitions.

### 5.3 The decomposition theorem (parallel)

**Theorem 7.** Let π₁, …, π_k be SP partitions of S with π₁ ∧ … ∧ π_k = **0**. For each j define the quotient machine M_j = M/π_j, with states S/π_j and δ_j([s]_j, i) = [δ(s,i)]_j; this is well defined by SP. Let h(s) = ([s]₁, …, [s]_k). Then:

1. h is injective;
2. h(δ(s,i)) = (δ₁(h(s)₁, i), …, δ_k(h(s)_k, i)) for all s, i: the parallel composition M₁ ‖ … ‖ M_k simulates M through h;
3. there is a reconstruction r : image(h) → S with r ∘ h = id, so ω(s,i) = ω(r(h(s)), i).

So M is realised exactly by k machines running **in parallel**, with no communication between them, plus the fixed map r at the outputs.

*Proof.*
1. Injectivity: h(s) = h(s′) gives s ≡_{π_j} s′ for all j, so s ≡ s′ in the meet, which is **0**, so s = s′.
2. Simulation: by the definition of δ_j and SP, by induction on ticks.
3. Reconstruction: r exists because h is injective. ∎

This theorem is mechanised in Lean in M1, over Mathlib's lattice of equivalence relations (`Setoid`). The **serial** form (partition pairs, a cascade M₁ → M₂) comes in M2. The **logic** form (Ashenhurst: partitions of a function's inputs, with column multiplicity) comes in M5.

**Instance (CRT).** S = `Mod[1001]` with δ(s,(a,b,c)) = if c then 0 else s + a·b. The partitions mod 7, 11 and 13 are congruences for + and ×, hence SP. Their meet is mod lcm(7,11,13) = mod 1001 = **0**. So the accumulator is realised by three independent channels `Mod[7]`, `Mod[11]` and `Mod[13]`, and r is the CRT map.

### 5.4 `decompose`: imposing a structure

```
decompose P.s by { q₁, …, q_k }
```

Here the qⱼ are quotient functions on P's state type. The tools:

1. **Check SP** for each qⱼ, and derive δⱼ in FCore. There are two methods:
   * *homomorphism push*: rewrite qⱼ(δ(s,i)) by pushing qⱼ through the operators that respect it (e.g. `wrap<Mod[7]>` distributes over `madd` and `mmul`). The result mentions only qⱼ(s), and it is δⱼ by construction.
   * *table*: for small finite S, tabulate δⱼ and check SP by enumeration.

   Either way, a certificate is checked: by enumeration, or by a Lean lemma for families such as "mod d, d ∣ n".
2. **Check the meet is 0:** by enumeration (injectivity of h on ⟦S⟧), or by lemma (pairwise coprime moduli whose product is n).
3. **Emit** k processes, one per qⱼ, plus the reconstruction r at the outputs: a table, or a closed form such as the CRT.

The decomposed design and the original have **equal checksums** (Theorem 7 plus §4.4). The test suite checks this on every executor.

### 5.5 Combinational decomposition: tables (M5)

§5.3 splits a machine's *state*; this splits its *step function*. A node whose value depends only on leaves ℓ₁ … ℓₖ (inputs, registers, memory words, narrowed values) is a function of them on the finite domain ⟦ℓ₁⟧ × … × ⟦ℓₖ⟧. `strachey tabulate` replaces such a cone by one table read (§6.7) at the mixed-radix index idx = ((d₁·c₂ + d₂)·c₃ + d₃)…, with dⱼ = ℓⱼ − lo(ℓⱼ) and cⱼ = |⟦ℓⱼ⟧|. Word idx of the table is the cone's value at that point, computed with `apply`. The index lies inside the table and different points have different indexes (`horner_lt`, `horner_injective`), so the table equals the cone at every point. A `narrow` is a leaf, never inside a table, so every obligation is still checked.

When the domain is too large for one table, the leaves are split into a bound set A and a free set B (Ashenhurst, Curtis). The **partition matrix** of f has a row for each value of B and a column for each value of A. Its **column multiplicity** μ is the number of distinct columns, the index of the partition of ⟦A⟧ that f's columns induce. Then f(a, b) = g(h(a) + idx_B(b)): h is a table over A holding (the class of a's column)·|B|, and g a table of μ·|B| words (`curtis_sound`). f factors through k codes exactly when μ ≤ k (`curtis_iff`, Ashenhurst's condition), so the classes are the fewest codes any decomposition over that bound set can use. The tool chooses the bound set whose two tables are smallest.

**State assignment.** An enum register carries its symbol's number, a binary code in declaration order. `strachey encode` may give it any injective code `enc` instead: the register holds `enc s`, a decoding table `dec` gives `s` back wherever the register is read, and an encoding table gives the next state's code. Because `dec ∘ enc = id`, the encoded machine has the original's outputs on every input sequence (`Machine.encode_outputs`). The tool picks the code whose next-state and output bits have the fewest literals as minimised sums of products (§2.1's representations, chosen by the tools).

---

## 6. The portable image `.sti` (draft)

The image is the unit of portability: it is produced once by the host compiler and runs unchanged on every executor. It **must not** contain anything that depends on the executor: core count, heap size, LUT size or clock.

### 6.1 Container

* Little-endian. `header` then a sequence of sections.
* **Header** (32 bytes):
  * magic `"STI\0"`;
  * `u16` major, `u16` minor (this draft: 0.1);
  * `u32` flags (0);
  * `u32` section count;
  * `u32` CRC-32 (IEEE) of everything after the header;
  * `u64` total length;
  * `u32` reserved.
* **Section:**
  * `u32` four-character tag;
  * `u32` payload length;
  * payload, padded to 8 bytes.

  Unknown tags are skipped (forward compatibility). The CRC is checked before loading.

### 6.2 Sections

| tag | contents |
|---|---|
| `TYPE` | type table: kind (bool, int, mod, enum, tuple), parameters (lo, hi, m, constructor names), component types |
| `SCMB` | supercombinator templates (§6.3): arity, local count, body |
| `CNST` | constant pool (wide literals, enum names) |
| `PROC` | per process: state type, initial state, input types, the `step` combinator id |
| `SYST` | instances, their process ids, and input sources (system input k, or state component c of instance u) |
| `IOPT` | system inputs and outputs: names, types (stimulus ranges), observation order for the checksum |
| `SYMB` | names → (instance, state component or output), for the prompt (`peek u3.acc`) |
| `DCMP` | decomposition records (which instances came from which `decompose`, and r). Informational: executors may display it, never need it |
| `PROV` | provenance: source digest, compiler version, Lean theorem names that justified transformations |

### 6.3 Templates and atoms

A template is a small graph, as in the Reduceron:
* a **spine**, which is an application node;
* zero or more **locals** (let-bound application nodes, shared);
* a fixed **arity**.

Each application node is a short array of 64-bit **atoms**, with the tag in bits 63:60 and the payload in 59:0:

| tag | atom | payload |
|---|---|---|
| 0 | `INT` | signed 60-bit value |
| 1 | `ARG` | argument index |
| 2 | `LOC` | local node index within this template |
| 3 | `FUN` | supercombinator id |
| 4 | `PRI` | primitive op id (§3.1) + result-type id |
| 5 | `CON` | constructor: tuple arity, or enum tag |
| 6 | `PTR` | heap pointer (*run time only; never in images*) |
| 7–15 | | reserved |

Instantiating a template copies its nodes into the heap, replacing `ARG` with the argument atoms and `LOC` with fresh `PTR`s. A hardware core can do this in one wide memory access per node, which is the Reduceron's central trick. Template size limits are **not** in the image: an engine with narrow memory ports splits a node over several cycles, and gets the same result more slowly.

### 6.4 Loading

1. Verify the CRC.
2. Re-check F1–F4 independently (as Strachey 0.1's C loader re-checked W1–W9).
3. Place instances on cores. **This is load-time adaptation**, free to the engine, because by Theorem 4 instances are independent within a tick.
   * *Splitting (M7).* The loader may split a process whose step does not fit one template of the engine, by locals or by arguments, and may split one further to use more cores. Each piece is a process that computes a subset of the registers. It reads the other pieces' registers through registered links (F3). By §4.2 these hold exactly the start-of-tick values the original step read, so every tick's outputs are unchanged. Each piece holds the cone of its own root atoms, so logic that two pieces need is in both. A memory, its writes and every root atom whose cone reads it stay in one piece. The pieces' instances are named `u#0`, `u#1`, …, which a failure message names in place of `u`. Image tools can do the same ahead of time (`strachey split`), and the result is an ordinary image.
4. Size the heap. If the engine's heap cannot hold the worst-case tick (the image's declared bound), the load is refused with a message at the prompt, never silently.

A canonical **text dump** (`strachey dump x.sti`) exists for diffing and review. It is part of the conformance tests.

### 6.5 Version 0.1 as implemented

`cpp/src/image.cpp` is the reference encoder and decoder for 0.1. It fixes these points the draft left open:

* **Step template.** Each process has one template, `step_<proc>`. Its arguments are the registers, in order, then the inputs, in order. Its root is a `CON` tuple:
  `(next_0 … next_{R−1}, out_0 … out_{O−1}, assert_0 … assert_{A−1}, obligation_0 …)`.
  The obligations are the `narrow` nodes. Listing them in the root means that every executor evaluates them, so every executor reports the same failure, whatever its reduction order. A failure is reported for the first tick, and within it for the first instance.
* **`PRI` payload.** Bits 0–7 hold the operator (the §3.1 numbering, append-only). Bits 8–39 hold the result-type id.
* **Operands.** A template node's head is `PRI` or `CON` (`FUN` is reserved for M2). Its operands are `INT`, `ARG` or `LOC`, and a `LOC` operand must name an *earlier* local, which is F2 at the image level.
* **Sections emitted.** 0.1 emits `TYPE`, `SCMB`, `PROC`, `SYST`, `IOPT` and `PROV`:
  * `CNST` is not needed, because every constant fits an `INT` atom;
  * `SYMB` is not needed, because names travel in `PROC` and `SYST`;
  * a decomposition's certificate travels in the SG header comment and in `PROV`, not in `DCMP`.
* **Heap bound.** The bound is not stored, because it is computable at load from `SCMB`. One instantiation of a template needs Σ (node size) words. A core needs this for the largest template it is given, since a core reduces its instances one at a time.

### 6.6 Memories (image 0.2)

A memory (`mem NAME: T[N] = init`, M3) has the meaning of one register of function type: reads see the memory as it was at the start of the tick, and a tick's writes apply in statement order, so of two writes to one word the later wins (`formal/Strachey/Mem.lean`). In M3 the front end desugared each memory into N registers, a mux tree per read and N muxes per write. Image 0.2 carries memories directly, so that an engine can keep them in block RAM:

* **Memory area.** Each process has a list of memories (name, word type, size, initial words). An instance's *memory area* is the process's memories one after another; memory k starts at offset Σ_{j<k} size_j. The area is part of the instance's state, after its registers, but it is not among the template's arguments.
* **`mrd`** (operator 26, arity 2). `mrd:T off a` is word `off + a` of the instance's memory area at the start of the tick. `off` is an `INT` atom, the offset of a memory, and `a` the address. T is the memory's word type. `mrd` is the one operator that is not a function of its operands; every executor evaluates it against the area.
* **Writes.** The root tuple ends with 4·W atoms, four per write in statement order: (enable, offset, address, value). After the tick's root tuple is evaluated, each write whose enable is non-zero sets word `offset + address` of the area to the value. The registers' next values, outputs, asserts and obligations keep their places, so `next_i`, `out_k` and the failure indices are unchanged.
* **Section `MEMS`**, after `PROC`, one record per process: `strs` names, `u32s` word types, `u32s` sizes, the area's initial words (`u32` count, then `i64` each), and `u32` W. An image with memories has version 0.2; an image without them is written as 0.1, byte for byte as before, and has no `MEMS`.
* **Load-time checks.** Every `mrd` and write must name the start of a memory, and the address operand's type range must lie inside it. A write's enable must be Bool, and its value's type range inside the memory's word type. The engines do not check addresses at run time, so these checks are what keep an instance inside its own memory area.
* **Registered links (F3)** still name registers only. A memory word is never another instance's input, so an instance's memory is read and written only by the instance itself.

The Lean semantics (`formal/Strachey/Sti.lean`: `nodeValue`, `writeMem`, `Image.next`) is the reference. `Strachey.Mem.writeMem_eq` proves that applying the writes to the array in order is the function-update semantics, which the M3 desugaring also met (`applyWrites_eq`, `readTree_eq`).

### 6.7 Tables (image 0.3)

A table (`table NAME: T[N] = init`, M5) is N read-only words of type T. `init` is a list of N constants, one constant for every word, or the name of a one-argument function, in which case word k is f(k), elaborated and folded at compile time (`examples/crc.strachey` fills a CRC table from the bitwise step). A table is not state: it cannot be written, and `strachey repr` does not count it. A read `t[a]` with a constant index is folded to the word itself.

* **Table pool.** An image has one pool of table words, shared by every process and instance. The compiler gives each table an offset in it, and shares one copy between tables with the same type and words.
* **`tbl`** (operator 27, arity 2). `tbl:T off a` is word `off + a` of the pool. `off` is an `INT` atom, the start of a table, and `a` the index, whose type range must lie inside the table. T is the table's type. Like `mrd`, `tbl` is evaluated against data outside its operands, but that data never changes, so `tbl` is a function of its index.
* **Section `TABS`**, before `PROV`: `u32` count, then for each table `str` name, `u32` type, `u32` offset, `u32` size; then the pool (`u32` count, then `i64` each). An image with tables has version 0.3 and is otherwise as in 0.2. Without tables, an image is written as 0.1 or 0.2, as before.
* **Load-time checks.** Every table lies inside the pool, and its words lie inside its type. Every `tbl` names the start of a table, its index range lies inside it, and its result type is the table's.
* **Engine.** The loader places the pool in the code bank's ROOT memory after the root tuples, and relocates each `tbl`'s offset as it writes the code. A core reads a table word as it reads a memory word, from a block RAM that the pipeline does not otherwise use while it evaluates nodes. So a table costs no new memory, and it takes ROOT words that root tuples would otherwise use (2048 on the AC701 build).

The Lean semantics reads `tbl` from `Image.tables` (`nodeValue`).

---

## 7. What M1 implements

* **Lean:**
  * types, operators and the F-fragment;
  * the tick semantics;
  * Theorem 7 (general);
  * the CRT instance;
  * a statement of Theorem 6.
* **C++:** a parser for §3 (the M1 fragment) → FCore → `.sti` → reducer, plus the checksum discipline and `decompose` (homomorphism push with an enumeration certificate).
* **RTL:** a reduction engine with 1–4 cores in Verilator, executing `.sti` templates; the platform layers `verilator` and `ac701`.
* **Conformance:** `mac` (both decomposed and not) and `counter` give equal golden checksums on every executor.
