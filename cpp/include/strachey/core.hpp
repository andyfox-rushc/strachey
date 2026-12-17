// Strachey core: types, primitive operators and the conformance hashes.
//
// The operator semantics are a line-for-line port of strachey-0.1/runtime/stracheyrun.c,
// which is itself cross-checked against the reference interpreter (strachey-0.1/strachey/
// prims.py). Spec: spec/strachey-core.md §2, §3.1, §4.4.
#pragma once

#include <cstdint>
#include <stdexcept>
#include <string>
#include <vector>

namespace strachey {

using i64 = std::int64_t;
using u64 = std::uint64_t;
using i128 = __int128;

struct Error : std::runtime_error {
    using std::runtime_error::runtime_error;
};

// ------------------------------------------------------------------ types (§2)

enum class Kind : std::uint8_t { Bool = 0, Int = 1, Mod = 2, Enum = 3 };

struct Type {
    Kind kind = Kind::Bool;
    i64 lo = 0, hi = 1;              // carrier range: Bool 0..1, Mod 0..m-1, Enum 0..n-1
    std::string ename;               // enum name
    std::vector<std::string> tags;   // enum constants

    i64 modulus() const { return hi + 1; }
    u64 card() const { return static_cast<u64>(hi - lo) + 1; }
    bool contains(i64 v) const { return lo <= v && v <= hi; }
    std::string token() const;                     // SG text form: bool, int[lo,hi], mod[m], enum[E:A,B]
    static Type parse(const std::string& token);   // inverse of token()
    bool operator==(const Type& o) const {
        return kind == o.kind && lo == o.lo && hi == o.hi && ename == o.ename && tags == o.tags;
    }
};

// The portable engine word (spec §2): every value lies in [-2^59, 2^59).
constexpr i64 kWordMin = -(i64(1) << 59);
constexpr i64 kWordMax = (i64(1) << 59) - 1;

// ---------------------------------------------------------- operators (§3.1)

// The numbering is part of the .sti format (PRI atoms). Append only.
enum class Op : std::uint8_t {
    Add, Sub, Mul, Div, Mod, Min, Max, Eq, Ne, Lt, Le, And, Or, Xor,
    MAdd, MSub, MMul, Narrow,              // binary
    Neg, Abs, Not, Val, MNeg, Wrap, Sat,   // unary
    Mux,                                   // ternary
    MRd,                                   // memory read (M4): mrd(memory, address), see below
    Tbl,                                   // table read (M5): tbl(table, index), a read-only word
    Count
};

int arity(Op op);
const char* op_name(Op op);
Op op_from_name(const std::string& name);   // throws Error for leaves / unknown names

inline i64 fdiv(i64 a, i64 b) {
    i64 q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return q;
}
inline i64 fmod(i64 a, i64 b) {
    i64 r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) r += b;
    return r;
}

struct NarrowFailure {
    i64 value;
};

// mrd (memories, spec §6.6) is the one operator that is not a function of its operands: it
// reads word x + y of the instance's memory area, as the memory stood at the start of the tick.
// Its first operand is a memory's offset in that area, its second the address. Executors
// evaluate it themselves; apply() refuses it.
//
// Value of `op` with result type `t` on operands x, y, z (unused operands ignored).
// A failing narrow obligation (guard true, value out of range) throws NarrowFailure.
inline i64 apply(Op op, const Type& t, i64 x, i64 y, i64 z) {
    const i64 lo = t.lo, hi = t.hi, m = hi + 1;
    switch (op) {
    case Op::Add: return x + y;
    case Op::Sub: return x - y;
    case Op::Mul: return x * y;
    case Op::Div: return fdiv(x, y);
    case Op::Mod: return fmod(x, y);
    case Op::Min: return x < y ? x : y;
    case Op::Max: return x > y ? x : y;
    case Op::Eq: return x == y;
    case Op::Ne: return x != y;
    case Op::Lt: return x < y;
    case Op::Le: return x <= y;
    case Op::And: return x & y;
    case Op::Or: return x | y;
    case Op::Xor: return x ^ y;
    case Op::MAdd: { i64 s = x + y; return s >= m ? s - m : s; }
    case Op::MSub: { i64 s = x - y; return s < 0 ? s + m : s; }
    case Op::MMul:
        return m <= (i64(1) << 31) ? (x * y) % m : static_cast<i64>((i128)x * y % m);
    case Op::Narrow:
        if (x < lo || x > hi) {
            if (y) throw NarrowFailure{x};
            return x < lo ? lo : hi;
        }
        return x;
    case Op::Neg: return -x;
    case Op::Abs: return x < 0 ? -x : x;
    case Op::Not: return 1 - x;
    case Op::Val: return x;
    case Op::MNeg: return x ? m - x : 0;
    case Op::Wrap: return t.kind == Kind::Mod ? fmod(x, m) : lo + fmod(x - lo, hi - lo + 1);
    case Op::Sat: return x < lo ? lo : x > hi ? hi : x;
    case Op::Mux: return x ? y : z;
    case Op::MRd: throw Error("mrd reads the instance's memory: it has no value from its operands alone");
    case Op::Tbl: throw Error("tbl reads a table: it has no value from its operands alone");
    case Op::Count: break;
    }
    throw Error("bad operator");
}

// ------------------------------------------------------ conformance (§4.4)

inline u64 splitmix64(u64 x) {
    x += 0x9E3779B97F4A7C15ull;
    u64 z = x;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ull;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBull;
    return z ^ (z >> 31);
}

// Stimulus for system input `idx` at `tick` in `lane`, reduced into type t.
inline i64 stimulus(u64 seed, u64 tick, u64 idx, u64 lane, const Type& t) {
    u64 h = splitmix64(seed ^ splitmix64(tick ^ splitmix64(idx ^ splitmix64(lane))));
    return t.lo + static_cast<i64>(h % t.card());
}

// Contribution of output k's value v at tick in lane to the (additive) checksum.
inline u64 mix_output(u64 tick, u64 k, u64 lane, i64 v) {
    return splitmix64(static_cast<u64>(v) ^ splitmix64(tick ^ splitmix64(k ^ splitmix64(lane ^ 0x5157))));
}

}  // namespace strachey
