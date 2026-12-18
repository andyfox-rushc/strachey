// The host graph reducer (spec/strachey-core.md §4.3): runs a portable image.
//
// Every tick, each instance's step template is instantiated into a heap and its root tuple
// is reduced to normal form by demand, with an explicit stack and update-in-place (shared
// nodes are reduced once). This is the same algorithm the FPGA engine implements; by
// Theorem 6 any order and any parallelism give the same result, so instances are spread
// over threads with one barrier per tick (Theorem 4).
#pragma once

#include <functional>
#include <string>
#include <vector>

#include "strachey/image.hpp"

namespace strachey {

struct RunOptions {
    u64 ticks = 1000;
    u64 lanes = 1;
    u64 seed = 1;
    unsigned threads = 1;
    bool check_types = false;   // check every reduced value lies in its type (dynamic Theorem 2)
    u64 trace = 0;              // print inputs and outputs of the first `trace` ticks of lane 0
    // Called after every tick of lane 0 with the system outputs; returning false ends the run
    // there (M8: `strachey stream` collects a design's output words this way).
    std::function<bool(u64 tick, const std::vector<i64>& outs)> observe;
};

struct RunResult {
    u64 checksum = 0;
    bool failed = false;
    std::string failure;
    u64 fail_tick = 0, fail_lane = 0;
    u64 reductions = 0;      // primitive reductions performed
    double seconds = 0;
    std::string trace;
};

RunResult run(const Image& im, const RunOptions& opt);

}  // namespace strachey
