// tabulate: logic decomposition into tables (M5, docs/plan.md).
//
// A node whose value depends only on a few leaves (inputs, registers, memory words, narrowed
// values) with a small joint domain is a finite function of them. tabulate replaces the cone
// under such a node by one `tbl` read, indexed by the leaves in mixed radix:
//
//     idx = ((d_1 · c_2 + d_2) · c_3 + d_3) ...      d_j = leaf_j - lo_j,  c_j = |leaf_j|
//
// and the table's word idx is the cone's value at those leaves, computed with the same
// operators the executors use (`apply`). When the joint domain is larger than a table may be,
// the cone is split by an Ashenhurst-Curtis decomposition: for a bound set A and free set B
// of the leaves, the partition matrix has a row per value of B and a column per value of A;
// its column multiplicity μ is the number of distinct columns. Then
//
//     f(a, b) = g(h(a) + idx_B(b))      h(a) = |B| · (the class of a's column)
//
// with tables h (|A| words) and g (μ·|B| words). The bound set is chosen to make the tables
// smallest. Soundness: `formal/Strachey/Tabulate.lean` (`mixed_index_lt`,
// `mixed_index_injective`, `curtis_sound`); and every table word is computed from the cone it
// replaces, at every point of the leaves' joint domain, so a table equals its cone exactly.
//
// Obligations stay: a `narrow` is a leaf, never inside a table, so its check is kept.
#pragma once

#include <map>
#include <string>
#include <vector>

#include "strachey/sg.hpp"

namespace strachey {

struct TabulateOptions {
    u64 max_words = 256;     // the largest table
    u64 budget = 1024;       // all table words of the design (ROOT holds them and the root tuples)
    u64 enumerate = 1u << 16;   // the largest joint domain considered (for a Curtis split)
    unsigned max_leaves = 8;
};

struct TabulateResult {
    sg::Design design;
    std::string report;
};

TabulateResult tabulate(const sg::Design& d, const TabulateOptions& o = {});

// A design whose one process runs processes p (of a) and q (of b) side by side on the same
// inputs and asserts, at every tick, that their registers and outputs are equal. Its asserts
// hold at every tick exactly when the two processes are equivalent from their initial states
// (by induction, with the registers equal); `strachey prove` checks it.
// An encoded register of q (encode.hpp) is compared through its decoding table, given by index.
sg::Design miter(const sg::Proc& p, const sg::Proc& q,
                 const std::map<std::size_t, std::vector<i64>>& decoders = {});

}  // namespace strachey
