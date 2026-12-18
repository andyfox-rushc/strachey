// split: one process becomes several, each computing some of its registers (M7).
//
// A process's step is a function of its registers and inputs at the start of the tick. Cut
// its registers into groups, and give each group a process of its own whose step computes
// that group's next values from the same arguments: its own registers, the original inputs,
// and the other groups' registers, read through registered links (F3), which deliver exactly
// the start-of-tick values the original step read. Each piece holds the cone of its own root
// atoms, so logic that two groups need is computed in both. Nothing is delayed and nothing
// is approximated: the split system has the same outputs as the original on every tick.
//
// Memories stay whole: a memory, its writes and every root atom whose cone reads it belong to
// one piece (only the owner of a memory reads it). Outputs, asserts and obligations go to a
// piece like registers do, by their cones.
//
// The pieces are chosen greedily: the memory-bound groups first, then the other root atoms,
// largest cone first, each into the piece that it adds the fewest locals to and still fits.
// Each piece is an ordinary process, so the result is an ordinary image: it runs on every
// executor, and the loader places the pieces on different cores, which is how one large
// process uses several cores.
#pragma once

#include <string>

#include "strachey/image.hpp"

namespace strachey {

struct SplitOptions {
    u32 max_locals = 1024;   // locals a piece's step may have (the engine's local heap, 2^HA)
    u32 max_args = 256;      // arguments a piece may have (2^AA)
    u32 pieces = 1;          // at least this many pieces for a large process, to use more cores
    bool force = false;      // split every process, not only those over the limits
};

struct SplitResult {
    Image image;
    std::string report;   // one line per process split
    bool changed = false;
};

// Throws Error if a process cannot be split to fit: a memory's group alone is too large.
SplitResult split(const Image& im, const SplitOptions& o = {});

// Whether the image's every template fits these limits (the loader's test).
bool fits(const Image& im, const SplitOptions& o);

}  // namespace strachey
