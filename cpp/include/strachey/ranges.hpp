// ranges: range recovery and re-representation (M7, docs/plan.md).
//
// A design translated from an HDL declares every register as a word of its width, Bits[n],
// whatever values it really takes: a state register that is one-hot in eight bits, a counter
// that wraps at 9, an address whose low bits are always zero. ranges recovers what each
// register and memory word can hold, and gives the register a representation of that size.
//
// Recovery is an abstract interpretation of each process (non-relational, sound): every
// node's value is over-approximated by a finite set of at most `max_set` values, or else by
// an interval. A register starts at its initial value, a memory at its initial words; the
// step function is evaluated over the abstract values, the system inputs ranging over their
// types, and each register's next value and each memory's written values are joined in, until
// nothing changes. A set that outgrows max_set becomes its interval, and an interval that keeps
// growing is widened to the type. The result contains every value the register takes in any
// run, from any input sequence.
//
// Re-representation, for a register whose recovered values are fewer than its type's:
//   abstract  the register's type becomes Int[lo..hi], the recovered interval; its next value
//             is narrowed to it (a narrow obligation, which every executor checks and
//             `strachey prove` can discharge).
//   symbolic  when the values are sparse (a one-hot code, say: a few values in a wide range),
//             the register becomes an enum with one symbol per value. A table decodes the
//             symbol wherever the register is read, and the next value is encoded by compares,
//             narrowed to the symbols, so a value outside them fails as an obligation. An enum
//             register is what `encode` (M5) chooses a code for, and a small domain is what
//             `tabulate` needs.
// Every node keeps its value in every run (the obligations hold, since recovery is sound),
// so the checksum is unchanged.
#pragma once

#include <string>
#include <vector>

#include "strachey/sg.hpp"

namespace strachey {

struct RangesOptions {
    unsigned max_set = 64;           // the largest finite set kept for one node
    u64 max_enum = 1u << 12;         // the most operand combinations enumerated for one node
    unsigned widen_after = 16;       // iterations a register may grow before it is widened
    unsigned max_symbols = 16;       // a register with at most this many values may become an enum
    bool symbolic = true;            // sparse registers become enums
};

// One register's recovered values: a sorted set, or (when `set` is empty) the interval lo..hi.
struct Recovered {
    std::string proc, reg;
    Type declared;
    std::vector<i64> set;
    i64 lo = 0, hi = 0;
    std::string became;   // "" (kept), the new type's text
};

struct RangesResult {
    sg::Design design;
    std::vector<Recovered> regs;
    std::string report;
    unsigned iterations = 0;
};

RangesResult ranges(const sg::Design& d, const RangesOptions& o = {});

}  // namespace strachey
