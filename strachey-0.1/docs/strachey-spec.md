# Strachey: a typed functional design language for interpreted FPGA execution

*Design specification, version 0.1 (2026-12-14). It covers the language, the core graph, the formal semantics, verification, the FPGA overlay execution model, and the x86 host runtime.*

Everything this document marks as **implemented** exists in this repository and is exercised by `make test`. The rest is marked **design**.

---

## 0. Short answers to the questions in `idea.txt`

| Question | Answer |
|---|---|
| Can an FPGA *interpret* a design, so there is no place-and-route per design change? | Yes. A fixed **overlay** (an array of small word-level processing elements plus a statically scheduled network) is synthesised **once**. A design is compiled to a *schedule*, which is loaded into the overlay's instruction and constant memories. Loading takes milliseconds, and the compile is a list-scheduling pass of linear-time steps that runs in seconds. (Sections 7.1–7.3.) |
| Can processes map to parallel threads? | Yes, *if* processes talk only through registers (Section 3.3). Then every process in a clock tick reads only state from the previous tick, so all processes run in parallel with one barrier per tick. The result is provably the same for any schedule and any number of threads (Theorem 4). The host runtime does exactly this and the tests check it. |
| High-level types without committing to a binary number system? | Yes. Strachey types are mathematical sets: `Int[lo..hi]`, `Mod[m]`, `Bool`, enums. Arithmetic is exact, with no overflow ever; each node's range is inferred. *Representation* (two's complement, RNS, one-hot, …) is a separate, later mapping, and its correctness reduces to per-operator lemmas (Theorem 5). The RNS example is a design whose datapath never exists in binary. |
| A graph with formally defined, provably correct semantics? | The core graph (SG) is a typed SSA dataflow graph with a 12-line operational semantics (Section 5). Causality, determinism, type soundness, parallel-composition and representation-refinement theorems are stated with proofs (Section 5.6). |
| Executable on a host? | Yes, at two levels, both **implemented**. A reference interpreter (`strachey/ref.py`) is the executable semantics. A fast C runtime (`runtime/stracheyrun.c`) uses vectorised lanes and threads. They agree bit for bit (`tests/test_strachey.py`). |
| Prove properties on the graph? | **Implemented**: an exhaustive explicit-state model checker proves `assert`s and `narrow` obligations for *all* input sequences, or returns a shortest counterexample. **Design**: SMT/BTOR2 export for k-induction on large state spaces, and mechanisation of the semantics in Lean (Section 6). |
| Native speed on the FPGA? | Not by interpretation; this is a real tension, not a detail. An interpreted cycle costs many overlay cycles, roughly `max(ops/PEs, depth × hop)`, so expect **~0.5–20 MHz design clocks** against 100–500 MHz for placed-and-routed logic. What interpretation buys is *turnaround*: ms to load against hours to route, and full observability. For native speed the *same graph* lowers directly to RTL, because each node is an operator and each register a flop. That path does need P&R, but it keeps the semantics and the proofs (Section 7.6). |

---

## 1. Design decisions

1. **Synchronous dataflow semantics** (as in Lustre/SCADE and Lava/Clash). A design is a set of equations over streams. `reg` is the only stateful construct. There are no delta cycles, no sensitivity lists and no event queue, so the meaning of a design is a pure function and simulation equals synthesis by construction.
2. **Causality is structural.** Every combinational cycle must pass through a register. In the core graph this is *syntactic*: operands have smaller ids than their users. Checking it is linear and trivial, and it makes one topological pass per cycle a complete evaluation.
3. **Types are value sets, not bit vectors.** `Int[lo..hi]` is an interval of integers, and `+` on it is *exact*. The result type is computed by interval arithmetic, so overflow is impossible by construction. Narrowing to a smaller type is never implicit. It must use `wrap<T>` (modular), `sat<T>` (clamp) or `narrow<T>` (an *assertion* that the value fits, which becomes a proof obligation).
4. **Representation is a separate layer.** Choosing an encoding is a refinement step with a correctness condition per operator. This is where the residue number system (RNS) enters (Section 4).
5. **Registered process boundaries.** Inside a `proc`, composition is combinational: sub-instances are inlined. Between processes in a `system`, links must come from registers. That one rule makes parallel execution trivially race-free and deterministic (Section 3.3).
6. **One small core.** About 30 primitive operators, each total on its typed domain except `narrow`, which is guarded. The FPGA processing element, the C runtime, the reference interpreter and the model checker all implement the same table (`strachey/prims.py`).

---

## 2. The surface language (implemented)

### 2.1 Example

```strachey
type Digit = Int[0..9]

proc digit(inc: Bool) -> (q: Digit, carry: Bool) {
  reg d: Digit = 0
  reg c: Bool  = false
  let wraps = inc and d == 9
  next d = if inc then (if d == 9 then 0 else narrow<Digit>(d + 1)) else d
  next c = wraps
  q = d
  carry = c
}

system bcd4(tick: Bool) -> (d0: Digit, d1: Digit, d2: Digit, d3: Digit) {
  inst u0 = digit(tick)
  inst u1 = digit(u0.carry)     -- legal: carry is a register
  inst u2 = digit(u1.carry)
  inst u3 = digit(u2.carry)
  d0 = u0.q  d1 = u1.q  d2 = u2.q  d3 = u3.q
}
```

`d + 1` has type `Int[1..10]`, which does not fit `Digit`. The designer states, with `narrow`, that in this branch it does. `strachey check` then *proves* it over all 11,234 reachable states.

### 2.2 Declarations

| Form | Meaning |
|---|---|
| `type N = T` | type alias |
| `enum E { A, B, C }` | finite tagged set; constants `E.A` |
| `const N = e` | compile-time integer (usable in types: `Int[0..N-1]`) |
| `fn f(x: T, y) -> R = e` | pure function; inlined at each call. Parameter and result types are optional (generic). No recursion. |
| `proc P(inputs) -> (outputs) { … }` | synchronous process |
| `system S(inputs) -> (outputs) { … }` | parallel composition of process instances |

### 2.3 Process statements (an unordered set of equations)

| Statement | Meaning |
|---|---|
| `reg r: T = c` | state element; `r` denotes its *current* value; `c` is the reset value |
| `next r = e` | value of `r` in the next cycle (default: hold) |
| `let x = e` | local name for a combinational value |
| `o = e` | output port `o` |
| `inst u = Q(a, b)` or `Q(x = a, y = b)` | inline instance of process `Q`; outputs read as `u.out` |
| `assert name: e` | Bool invariant, required every cycle |
| `assume e` | Bool assumption about the environment (used by verification) |

Statement order is irrelevant. Names are resolved on demand. A name needed while it is being defined is a **combinational cycle**, reported with its path. A cycle through `reg` is fine.

### 2.4 Expressions

`if c then a else b`, `let x = e in b`, `and or xor not`, `== != < <= > >=`, `+ - * / %`, unary `-`, `^` (constants only), `min max abs val`, `wrap<T>(e)`, `sat<T>(e)`, `narrow<T>(e)`, function calls, `u.port`, `E.Member`, integer literals, `true`, `false`.

* `/` and `%` are **floor** division and modulo. The divisor's type must exclude 0, so division by zero is a *type error*, not a runtime event.
* On `Mod[m]`, `+ - *` and unary `-` are ring operations. Mixing `Int` with `Mod[m]` applies the ring map ℤ → ℤ/m. That map is a homomorphism, so the result does not depend on where the map is applied. `Mod` has no order: `<` is a type error, so use `val(x)`.
* `wrap<Mod[k]>(x: Mod[m])` is allowed only if `k | m`, which is exactly when it is a well-defined function on residues (CRT projection).

### 2.5 Types

`Bool`, `Int[lo..hi]` (any integers, bounds may be negative or huge), `Mod[m]`, enum names, aliases. Subtyping is interval inclusion on `Int`, so widening is implicit and narrowing never is.

### 2.6 Grammar (EBNF)

```
program  = { decl [";"] }
decl     = "type" ID "=" type | "enum" ID "{" ID {"," ID} "}" | "const" ID "=" expr
         | "fn" ID "(" [param {"," param}] ")" ["->" type] "=" expr
         | ("proc"|"system") ID ports "->" ports "{" { stmt [";"] } "}"
param    = ID [":" type]
ports    = "(" [ID ":" type {"," ID ":" type}] ")"
stmt     = "reg" ID ":" type "=" expr | "let" ID "=" expr | "next" ID "=" expr
         | "inst" ID "=" ID "(" [arg {"," arg}] ")" | "assert" ID ":" expr
         | "assume" expr | ID "=" expr
arg      = [ID "="] expr
type     = "Int" "[" expr ".." expr "]" | "Mod" "[" expr "]" | ID
expr     = "if" expr "then" expr "else" expr | "let" ID "=" expr "in" expr | or
or       = xor {"or" xor}      xor = and {"xor" and}     and = cmp {"and" cmp}
cmp      = add [("=="|"!="|"<"|"<="|">"|">=") add]
add      = mul {("+"|"-") mul}  mul = un {("*"|"/"|"%") un}
un       = ("-"|"not") un | pow      pow = prim ["^" un]
prim     = INT | "true" | "false" | "(" expr ")" | ("wrap"|"sat"|"narrow") "<" type ">" "(" expr ")"
         | ID "(" [expr {"," expr}] ")" | ID "." ID | ID
```

---

## 3. The core graph, SG (implemented)

### 3.1 Process graphs

A process graph *P* is a finite sequence of typed nodes `%0 … %(n-1)`, plus four tables:

```
%i = input  T name              %i = reg T name init         %i = const T v
%i = op     T %a [%b [%c]]      (op from the table in 5.2)
next %r %e        out name %e        assert name %e        assume %e
```

**Well-formedness**, checked by `ProcGraph.validate` *and independently* by the C loader:

* **W1 (leaves first):** all `input`/`reg` nodes precede all other nodes.
* **W2 (causality):** every operand id is smaller than the node's id. *Every combinational path is therefore acyclic, and every cycle in the full graph passes through a `next` edge into a register.*
* **W3 (arity):** each operator has its fixed arity.
* **W4 (typing):** for each operator node, `infer(op, operand types)` exists and `infer ⊑ declared`. The declared type may be wider than the inferred one, never narrower.
* **W5 (constants):** `const` values and `reg` inits lie in their types.
* **W6 (next):** `type(e) ⊑ type(r)` for each `next r e`; a register without `next` holds.
* **W7:** `assert`/`assume` nodes are `Bool`.

### 3.2 Systems

```
system S
  input x T                          inst u P
  bind u port in x                   bind u port reg v port'
  out name u port
end
```

**W8 (registered links):** in `bind u p reg v p'`, output `p'` of `v` must be (an alias of) a `reg` node. **W9:** every instance input is bound exactly once, and types satisfy ⊑.

A lone `proc` used as the top becomes a one-instance system.

### 3.3 Why registered links

If process *A* could read a combinational output of *B* within the same tick, the processes would have to be evaluated in dependency order. Cycles *A → B → A* would need a global fixed point, and parallel execution would need fine-grained synchronisation. W8 removes all of that. In tick *t*, every process reads only (i) system inputs at *t* and (ii) register values at *t*, which were all fixed at the end of tick *t − 1*. Processes are then independent within a tick (Theorem 4).

Combinational composition is still available: instantiate inside a `proc` and it is inlined into one process. The rule is a familiar discipline ("register your block outputs") that the type checker enforces.

### 3.4 Text format

`.sg` files are line-oriented, `#` starts a comment, and node ids are dense and ordered. Type tokens are `bool`, `int[lo,hi]`, `mod[m]` and `enum[Name:A,B,C]`. See `examples/*.sg` after running `python3 -m strachey compile`. The format is the interchange point: the front end writes it; the reference interpreter, model checker, C runtime and (by design) the FPGA loader read it.

---

## 4. Types versus representations

### 4.1 Abstract values

| Type | Value set ⟦T⟧ | Canonical carrier |
|---|---|---|
| `Bool` | {false, true} | 0, 1 |
| `Int[lo..hi]` | {x ∈ ℤ │ lo ≤ x ≤ hi} | x |
| `Mod[m]` | ℤ/mℤ | the representative in 0..m−1 |
| `enum E {…k}` | k tags | 0..k−1 |

The semantics (Section 5) is defined on these mathematical values. The reference interpreter uses Python's unbounded integers. The C runtime uses `int64`, and its loader *proves* that safe: every range is within ±2⁶², so by W4 every intermediate value fits.

### 4.2 Representations (design)

A *representation* for type T is an injective map ρ_T : ⟦T⟧ → B_T, where B_T is a set of bit patterns. Examples:

* **two's complement** on `Int[lo..hi]` with width ⌈log₂ max(|lo|, hi+1)⌉ + 1;
* **offset binary**: x − lo in ⌈log₂(hi − lo + 1)⌉ bits;
* **RNS(m₁,…,m_k)**: x ↦ (x mod m₁, …, x mod m_k), injective on any window of size ≤ M = ∏mᵢ for pairwise-coprime mᵢ; signed values use offset or symmetric residues;
* **one-hot / Gray** for enums and counters.

Each operator *o* at types (T₁…T_n → T) needs an implementation ô over the chosen representations with

> **(R_o)** ρ_T(o(v₁,…,v_n)) = ô(ρ_T₁(v₁), …, ρ_Tn(v_n)) for all vᵢ ∈ ⟦Tᵢ⟧.

For RNS, `add`, `sub`, `mul` and `neg` satisfy R_o channel-wise. That is the Chinese Remainder Theorem, and it holds **provided the exact result's range fits in a window of size M**. Range inference gives exactly this side condition statically: a node may stay in an RNS region iff its inferred interval has width < M. Order comparisons, division, `sat` and `narrow` do *not* have channel-wise implementations. At those nodes the compiler inserts a conversion (CRT reconstruction or base extension), so choosing representations becomes an optimisation that minimises conversions subject to the window constraints.

Planned surface syntax (not yet parsed):

```strachey
repr Acc    as rns(7, 11, 13)      -- or: twos, offset, onehot, gray
repr Sample as twos
```

`examples/rns_mac.strachey` already writes the RNS channels out by hand as `Mod[7]`, `Mod[11]`, `Mod[13]` processes. The model checker proves the CRT reconstruction equal to a direct `Mod[1001]` accumulator for every input sequence: an exhaustive proof that the residue datapath is correct. This connects directly to the sibling `vhdl_packages_for_residue_arithmetic` work. Strachey would be the place where *which* values live in RNS is decided and verified, and those VHDL packages would supply the channel operators ô.

---

## 5. Formal semantics

### 5.1 Notation

For a process graph *P*, let `In`, `Reg` and `N` be its input, register and node index sets. A *state* is σ : Reg → ℤ with σ(r) ∈ ⟦type(r)⟧. An *input valuation* is ι : In → ℤ, also typed. A *valuation* is v : N → ℤ.

### 5.2 Primitive operators

All are total on their typed domains, except that `narrow` with a true guard and an out-of-range value is ⊥. Here *t* is the node's own result type.

| op | v(%i) | | op | v(%i) |
|---|---|---|---|---|
| add, sub, mul | a+b, a−b, a·b | | eq, ne, lt, le | [a=b], [a≠b], [a<b], [a≤b] |
| neg, abs | −a, │a│ | | and, or, xor, not | a∧b, a∨b, a⊕b, ¬a |
| div, mod | ⌊a/b⌋, a − b⌊a/b⌋ | | mux | b if a else c |
| min, max | min(a,b), max(a,b) | | val | a |
| madd, msub, mmul, mneg | (a+b) mod m, (a−b) mod m, (a·b) mod m, (−a) mod m | | wrap | Int: lo + ((a−lo) mod (hi−lo+1)); Mod: a mod m |
| sat | max(lo, min(hi, a)) | | narrow | a if a∈⟦t⟧; else clamp(a) if ¬b; else ⊥ |

`narrow`'s second operand *b* is the **path condition** under which the narrowing was written. The elaborator conjoins the conditions of enclosing `if`s. A `let`-bound or named definition is unconditional. Because hardware evaluates both arms of a multiplexer every cycle, an unguarded `narrow` in the untaken arm would otherwise be a false alarm. The model checker found exactly this in the first version of the BCD example.

### 5.3 One cycle

```
eval(P, σ, ι)(i) =  ι(i)                          if %i = input
                    σ(i)                          if %i = reg
                    c                             if %i = const c
                    op_t(eval(a), eval(b), ...)   if %i = op t %a %b ...
step(P, σ, ι)    =  ( σ' , o )  where  v = eval(P, σ, ι)
                    σ'(r) = v(next(r))    (next(r) = r if unassigned)
                    o(name) = v(e)        for each  out name %e
```

`eval` is well defined by course-of-values recursion on node ids (W2). It is exactly the single left-to-right pass that both runtimes perform.

### 5.4 Obligations and properties

At each cycle the *obligations* are: every `narrow` node with v(b)=1 has its operand in range, and every `assert` node is 1. The *assumptions* are that every `assume` node is 1. A run **satisfies P** if at every tick where all assumptions so far have held, all obligations hold.

### 5.5 Streams and systems

Given input streams ι₀ι₁…, a process denotes the output stream o₀o₁… with (σ_{t+1}, o_t) = step(P, σ_t, ι_t) and σ₀ = init. This is the unique solution of the equation system, in the sense of Theorem 1.

For a system with instances u ∈ U, the global state is Σ = (σ_u)_{u∈U}, and

```
ι_u(p)  = x_t            if  bind u p in x
        = σ_v(r_v,p')    if  bind u p reg v p'      (r_v,p' the register behind p')
(σ'_u, o_u) = step(P_u, σ_u, ι_u)        for all u, simultaneously.
```

### 5.6 Theorems

**Theorem 1 (existence, uniqueness, determinism).** For a well-formed *P*, every state σ and input ι, `eval(P,σ,ι)` is a unique valuation (unless an obligation fails), and the stream semantics has exactly one solution.
*Proof.* By W2, node *i*'s value depends only on values of nodes < *i*. Strong induction on *i* gives existence and uniqueness. Totality comes from the table, since `div`/`mod` divisors exclude 0 by W4. Streams follow by induction on *t*. ∎

The surface-level counterpart is that any equation system the elaborator accepts denotes the same function as its graph. The elaborator rejects exactly the systems with a register-free dependency cycle. Those are the systems that might have zero or several solutions, which is the Lustre causality condition.

**Theorem 2 (type soundness, "no overflow").** If σ and ι are well typed, then for every node, eval(i) ∈ ⟦type(i)⟧, and σ' is well typed.
*Proof.* Induction on *i*. For each operator, the inference rule in `prims.result_type` bounds the result over the operand box. `add`, `sub`, `min` and `max` are monotone in each argument, so the extremes are at the corners. `mul` and `div` are monotone in each argument on each sign-orthant, and the divisor's orthant is fixed (it excludes 0), so the extremes are among the four corners. `mod`'s bound follows from 0 ≤ a mod b < b (b > 0) or b < a mod b ≤ 0 (b < 0). `wrap`, `sat` and `narrow` land in *t* by definition (`narrow`'s ⊥ case is excluded by assumption). W4 then lifts the inferred bound to the declared type, and W6 lifts it to registers. ∎
The reference interpreter *checks this at every node of every cycle*, and `stracheyrun --check-types` does the same. This is a dynamic test of the theorem and of both implementations of the rules.

**Theorem 3 (finite-width implementation is exact).** If all node types lie within [−2^62, 2^62], then evaluating with 64-bit two's-complement arithmetic gives the same values as evaluating over ℤ.
*Proof.* By Theorem 2 every result fits. Each operator's intermediate (for example a·b before `mmul`'s reduction, or x−lo in `wrap`) is bounded by the product or sum of two values below 2^62. For `mmul` with m > 2³¹ the runtime uses 128-bit intermediates. ∎ The C loader enforces the premise.

**Theorem 4 (parallel = sequential = any schedule).** For a well-formed system, the global step is the same function of (Σ, x_t) for every order, interleaving, or parallel execution of the per-instance steps, provided each instance reads register values from Σ and writes only its own σ'_u.
*Proof.* By W8, ι_u depends only on Σ and x_t, never on any σ'_v or any v-node of the current tick. Each instance's step is then a function of inputs no other step writes. The writes target disjoint locations (σ'_u). So the steps commute, and any schedule computes the same tuple (σ'_u)_u. ∎
The host runtime realises Σ and Σ' as two register banks selected by tick parity, with one barrier per tick. `tests/test_strachey.py` runs the same designs on 1, 2, 4, 5 and 12 threads and gets identical checksums.

**Theorem 5 (representation refinement).** Let ρ assign a representation to every node such that every operator satisfies (R_o) for the chosen representations, with conversion nodes inserted where needed. Then the represented execution simulates the abstract one: ρ(eval(P,σ,ι)(i)) = êval(P, ρσ, ρι)(i) for all *i*, and the same holds for all streams.
*Proof.* Induction on *i* using (R_o) at each node, then induction on *t*. ∎
The effect is that the proof burden for a new number system is local, one lemma per operator. Those lemmas are discharged once per library: exhaustively for small widths, or by an SMT solver or a proof assistant. Every design then inherits them.

---

## 6. Proving properties

### 6.1 The transition system

A system denotes a finite transition system 𝒯 = (S, S₀, X, →). S is the product of the register types, S₀ = {inits}, X is the product of the input types, and Σ →ₓ Σ' iff the global step maps (Σ, x) to Σ', the assumptions hold on (Σ, x), and no obligation fails. Every type is finite (Section 4.1), so 𝒯 is finite.

### 6.2 Explicit-state checking (implemented: `python3 -m strachey check`)

Breadth-first search over 𝒯 explores every input from every reachable state. It proves every `assert` and guarded `narrow` obligation invariant, or returns a shortest counterexample trace. Results on the examples:

| design | reachable states | transitions | result |
|---|---|---|---|
| `traffic.strachey` | 28 | 112 | 2 safety asserts proved |
| `counter.strachey` (4 parallel digits) | 11,234 | 22,468 | `narrow` obligation proved |
| `rns_mac.strachey` (RNS = binary, CRT) | 1,001 | 128,128 | equivalence proved |
| `fir.strachey` | > 200,000 | | inconclusive (expected; see 6.3) |

### 6.3 Symbolic checking (design)

SG maps one-to-one onto BTOR2 / SMT-LIB QF_BV, or QF_LIA, which suits Strachey better because values are integers with interval bounds. Inputs and regs become state variables, each node a definition, `next` the transition relation, `assert` the `bad` properties, `assume` the constraints. Bounded model checking and k-induction (for example with a Btor2 checker, Bitwuzla or Z3) then handle datapaths like the FIR filter. The integer semantics avoids the bit-width proof clutter of RTL-level checking. No solver was available in this environment, so the exporter was not built or tested.

### 6.4 Mechanised semantics (design)

Section 5 is small enough to mechanise directly: about 30 operator clauses, `eval` by well-founded recursion, and `step`. The plan:

1. Define `Ty`, `Op`, `Node`, `eval` and `step` in Lean 4.
2. Prove Theorems 1–4 once.
3. Prove a *checker* correct: a Lean function `wf : Graph → Bool` with `wf g = true → TypeSound g`.
4. Extract or translate `wf` and `eval` to the C loader and interpreter, or keep them as the oracle for differential testing, as `ref.py` is used today.

Kôika, a Coq-verified rule-based HDL, shows this route is practical.

---

## 7. FPGA execution model (implemented as a first version: see [`overlay.md`](overlay.md))

The implemented overlay follows this section with these simplifications: a full
crossbar between up to 16 PEs instead of a mesh; 64-bit PEs without RNS lanes; an
iterative divider for `mod` and `div`; and stimulus and checksum generated on chip.
The compiler (`strachey/overlay.py`), the slot-level contract model
(`strachey/overlay_sim.py`) and the RTL (`fpga/rtl/`) produce checksums identical to the
reference interpreter.

### 7.1 Overlay architecture

A one-time-synthesised bitstream contains:

* **Processing elements (PEs)**, a grid of *P* units (for example 256–1024 on a mid-range device). Each has:
  * an instruction memory (BRAM, for example 512–2,048 slots) holding one scheduled micro-op per PE cycle: `op, dst, srcA, srcB, srcC, imm/modulus`;
  * a register file (LUTRAM/BRAM) holding node slots for the current tick and the two register banks;
  * an ALU implementing the Section 5.2 table on W-bit words (for example W = 32 or 48 using DSP slices), with multi-word sequencing for wider ranges;
  * **RNS lanes**: the ALU can be split into k narrow modular channels (for example 4 × 12-bit) that execute `madd`/`mmul` in parallel, which is cheap because each channel is carry-free. Here the residue-arithmetic VHDL packages would become PE hardware.
* **A statically scheduled interconnect** (time-multiplexed mesh or Benes network). Every transfer's cycle and route are fixed at compile time, so there is no arbitration and no flow control, and latency is deterministic.
* **I/O tiles** with the *representation converters* at the periphery (binary↔RNS, pins↔`Int`), plus trace and readback ports. Every node value is observable, which placed-and-routed designs cannot offer.

### 7.2 Mapping a SG design

1. **Partition:** each system instance (or a group of small ones) gets a PE cluster. Theorem 4 means clusters need no communication *within* a tick except their own internal operand transport. Registered values cross clusters once per tick, at the barrier.
2. **Schedule:** list-schedule each process's DAG onto its PEs, prioritised by longest path to a sink, with operand-transport latencies on the interconnect.
3. **Allocate:** node slots to register-file entries (interval colouring), and transfers to network time slots.
4. **Emit:** instruction words, constant tables and register inits into a single image. **Loading** is a DMA of that image into BRAMs.

Every step is polynomial, roughly O(n log n) in the number of nodes. Compile time is seconds for 10⁵-node designs and load time is milliseconds, against tens of minutes to hours for synthesis and P&R.

### 7.3 Executing a tick

All PEs step through their schedule slots. At the end of the tick a global barrier, which is just the schedule length (a fixed cycle count, since everything is static), swaps register banks. Different clusters may have different schedule lengths. The tick length is the maximum over clusters, or clusters with multicycle constraints run as separate clock domains (Section 10).

### 7.4 Cost model

For a process with *N* operator nodes, depth *D* (longest operator chain), level widths w_ℓ, *p* PEs and per-level transport latency *h*:

```
cycles/tick  ≈  Σ_ℓ ⌈w_ℓ / p⌉  +  h·D           (list-schedule bound, ≥ max(N/p, D))
design clock ≈  f_PE / cycles/tick
```

`python3 -m strachey stats` prints this estimate. Examples at p = 16 and f_PE = 400 MHz: a BCD digit has depth 6, about 18 cycles, about 22 MHz. A ring cell with 40 chained mixing rounds has depth 164 and gets about 0.8 MHz. Depth, not size, dominates: deep combinational chains are the worst case for any interpreter, and the remedy is the same as for native hardware (pipeline them with `reg`). Realistic expectation: **0.5–20 MHz** design clocks. That is 10–1000× below native, but about 100× above a single host core, with no P&R in the loop.

### 7.5 Why this is credible

Processor-based hardware emulators (for example Cadence Palladium) have long executed scheduled netlists on large arrays of simple processors. That is the same execution model, applied to *bit-level* gate netlists. Strachey's word-level, range-typed operators pack far more work into each PE cycle, and the type information (exact ranges) lets a PE use only the width it needs.

### 7.6 The native path

When the design is right and speed matters, the same SG lowers to RTL: one operator instance per node, widths from the range types, `reg` to flops, `mux` to multiplexers. RNS-represented regions go through the residue packages. That path needs P&R, but the semantics, assertions and proofs are unchanged. Equivalence can be checked by co-simulating against `stracheyrun` (same checksums) or formally with Yosys. Prototype on the overlay, then ship native.

---

## 8. Host x86 runtime model (implemented: `runtime/stracheyrun.c`)

### 8.1 Pipeline

```
.sg ──load──▶ verify W1–W9, type rules, ±2^62 bounds ──▶ tapes ──▶ run (threads × lanes)
```

1. **Load and verify.** The loader re-checks every well-formedness rule and re-derives every node's range independently of the Python front end (`verify_node`). A graph that passes is safe to run with no overflow checks (Theorem 3). Tampered graphs are rejected (tested): a narrowed range, a forward reference, or a link from a combinational output.
2. **Lower.** Each process becomes a *tape*: its non-leaf nodes in id order, which is a topological order, so no scheduling is needed. Constants are written once.
3. **Data layout.** Node-major, lane-minor: `v[node·L + lane]`. **Lanes** are L independent copies of the design with independent stimulus. Each tape instruction is a dense loop over L int64s, which the compiler vectorises (AVX2/AVX-512 with `-march=native`), and dispatch overhead is paid once per L design-cycles.
4. **Registers** are double-banked, `bank[t&1]` read and `bank[¬t&1]` written. This makes Theorem 4's Σ/Σ' split literal: no copying, and no lock.
5. **Threads.** Instances are statically partitioned over T threads (largest first, to the least-loaded thread). Each tick, a thread steps its instances, then waits at a sense-reversing spin barrier. The barrier is the only synchronisation per tick.
6. **Determinism.** Stimulus is a stateless hash `splitmix64(seed, tick, input, lane)`. The output checksum is a commutative sum of `hash(value, tick, output, lane)`. Results are therefore independent of thread count and partition, and identical to the reference interpreter's. Failures (`assert`, `narrow`) are recorded with an atomic minimum on the tick, so all threads agree on when to stop.

### 8.2 One tick of one instance

```
for each input j:  slot ← system-input hash  |  producer.bank[t&1][reg]
for each reg r:    slot ← bank[t&1][r]
for each tape op:  for lane in 0..L-1: d[lane] = op(x[lane], y[lane], z[lane])
check asserts / narrow guards
for each reg r:    bank[~t&1][r] ← slot(next(r))
fold outputs into checksum / trace
```

### 8.3 Measured (this machine: WSL2, 8 logical CPUs, gcc -O3 -march=native)

Ring benchmark: 64 cells × 40 mixing rounds, 13,376 operator nodes per tick.

| threads | lanes | design-cycles/s | node evaluations/s |
|---|---|---|---|
| 1 | 1 | 1.7 × 10⁴ | 2.2 × 10⁸ |
| 8 | 1 | 4.3 × 10⁴ | 5.7 × 10⁸ |
| 1 | 8 | 5.8 × 10⁴ | 7.8 × 10⁸ |
| 8 | 64 | 1.9 × 10⁵ | 2.5 × 10⁹ |

The reference interpreter on the same design runs at about 70 cycles/s. Thread scaling is sub-linear: the barrier and memory traffic dominate at L = 1, and the measurements were taken under WSL. The lane dimension is the more efficient lever on a host. On the FPGA overlay the roles reverse: PEs are plentiful and lanes are not.

### 8.4 Extensions to the host model (design)

* **Specialising compiler:** emit C or LLVM per process (straight-line code, constants folded, lanes as vector types) for another estimated 3–10× over the tape interpreter. This is the approach Verilator and ESSENT take for RTL.
* **Activity skipping:** skip a process whose inputs and registers did not change (common in control logic).
* **Stimulus and observation** beyond random: file and socket inputs, VCD output of any node (every node is a named slot).

---

## 9. From VHDL/Verilog to Strachey (design)

The synthesisable synchronous subset translates directly:

| HDL construct | Strachey |
|---|---|
| entity/module | `proc` |
| `process(clk) … if rising_edge(clk)` | `reg` + `next` equations; sequential assignments → SSA `let`s in statement order |
| combinational process / `assign` | `let` equations |
| `if`/`case` | `mux` trees with path conditions |
| VHDL `integer range a to b` | `Int[a..b]` (VHDL already has range types) |
| `unsigned(n)` / `signed(n)` arithmetic | `Int[0..2ⁿ−1]` / `Int[−2ⁿ⁻¹..2ⁿ⁻¹−1]` with `wrap<>` on results (faithful to HDL modular semantics); range analysis then removes `wrap`s it proves redundant |
| enumeration types | `enum` |
| component instance | inline `inst`, or a system-level instance if all its outputs are registered (the translator checks W8) |
| synchronous reset | an input in the `next` equations |
| `'X'`, `'Z'`, multiple drivers, tristates | rejected inside designs; allowed only in periphery I/O tiles |
| asynchronous reset, latches, multiple clocks | not in the core (Section 10) |

The translator is not implemented. A practical route is to reuse an existing front end (GHDL's or Yosys's elaborated netlist, `yosys -p "proc; opt; write_rtlil"`) and lift its word-level cells to SG. That loses the high-level types, so the range types would be recovered by range analysis plus designer annotations.

---

## 10. Limitations and open problems

* **Single clock per system.** Multi-clock designs need either (a) separate systems joined by typed FIFO channels with Kahn-process-network semantics, which are still deterministic and still parallel, or (b) a clock calculus as in Lustre/Signal. Option (a) fits the overlay best.
* **Vectors, records and generic processes** are not in the surface language yet. All can be elaborated away (static unrolling and flattening) without touching the core.
* **Fixed point** is planned as sugar, `Fix[lo..hi, 2^-f]` = `Int` plus a static scale.
* **Memories** need a core primitive (`mem` with read/write ports and a defined read-during-write order) mapped to BRAM in the overlay and arrays on the host. The semantics extend directly, because a memory is a register of function type.
* **Representation selection** (Section 4.2) is specified but not implemented.
* **Explicit-state checking** does not scale past roughly 10⁶ states, so symbolic checking (Section 6.3) is the next step.
* **Interpretation speed:** see Section 7.4. It is a prototyping and verification engine; the native path is for production.

## 11. Related work

Synchronous languages (Lustre/SCADE, Esterel, Signal) for semantics and causality. Functional HDLs (Lava, Clash) and IRs (FIRRTL/CIRCT) for the graph view. Bluespec and Kôika for rule-based and verified HDLs. Verilator and ESSENT for levelised compiled simulation. Processor-based emulators and CGRA/overlay research for interpreted execution on reconfigurable fabric. BTOR2 and its model checkers for word-level verification. Residue number systems for carry-free arithmetic.

---

## Appendix A: repository map

| path | role |
|---|---|
| `strachey/syntax.py` | lexer and parser (Section 2.6 grammar) |
| `strachey/elab.py` | elaboration: equations → SG, range inference, causality, inlining, CSE, constant folding, path conditions |
| `strachey/prims.py` | **the operator table**: typing rules and semantics |
| `strachey/graph.py` | SG data structures, well-formedness W1–W9, `.sg` reader/writer, stats |
| `strachey/ref.py` | reference interpreter (executable Section 5), stimulus and checksum |
| `strachey/check.py` | explicit-state model checker |
| `runtime/stracheyrun.c` | x86 runtime: independent verifier, tapes, lanes, threads |
| `tests/test_strachey.py` | cross-checks, proofs, negative tests |
| `strachey/overlay.py`, `strachey/overlay_sim.py` | overlay compiler and contract model (Section 7) |
| `strachey/board.py`, `fpga/` | board driver, overlay RTL, AC701 build (see `overlay.md`) |
| `examples/` | `counter`, `traffic`, `rns_mac`, `fir`, `gen_ring.py` |
