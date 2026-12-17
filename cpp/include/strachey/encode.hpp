// encode: state assignment for enum registers (M5, docs/plan.md).
//
// An enum register holds its symbol's number (0..n-1): a binary code in declaration order.
// encode chooses, for each enum register, the code that makes the step function's logic
// smallest, and realises it in the graph: the register holds the code, a decoding table gives
// the symbol wherever the register is read, and an encoding table gives the next state's code.
//
// Cost of a code: every next-state and output bit is written as a Boolean function of the
// state's code bits and the other leaves' binary bits, unused codes and unreachable leaf
// values being don't-cares; each is minimised as a sum of products (Quine-McCluskey primes and
// a greedy cover) and the cost is the total number of literals. The candidates are binary,
// Gray and one-hot codes, and the assignments that best embed the face constraints of
// symbolic minimisation (De Micheli; KISS): for each value of the other leaves and each
// function, the states on which it agrees form a group that one implicant could cover if the
// group's codes span a face with no other state's code on it.
//
// Soundness: formal/Strachey/Encode.lean (`encode_outputs`): for any code with a decoder,
// the encoded machine has the original's outputs. The tables are checked (dec (enc s) = s)
// as they are built, and `miter` with the decoders compares the two processes for Z3.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "strachey/sg.hpp"

namespace strachey {

using u32 = std::uint32_t;

struct EncodeOptions {
    std::string force;            // "" (choose), "binary", "gray" or "onehot"
    unsigned max_vars = 12;       // the most Boolean variables a cost is computed over
    u64 max_points = 1u << 14;    // the most points of a process's leaves enumerated
};

struct EncodeResult {
    sg::Design design;
    std::string report;
    // per process, per register index: the decoding table (code -> symbol) of an encoded register
    std::map<std::string, std::map<std::size_t, std::vector<i64>>> decoders;
};

EncodeResult encode(const sg::Design& d, const EncodeOptions& o = {});

// Two-level minimisation: the literals of a sum of products for the function whose on-set and
// care set (over `vars` Boolean variables) are given; everything outside the care set is a
// don't-care.
unsigned sop_literals(const std::vector<u32>& on, const std::vector<u32>& care, unsigned vars);

}  // namespace strachey
