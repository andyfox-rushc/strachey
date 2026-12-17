// Symbolic verification of a portable image with an SMT solver (M2).
//
// The image's step templates are translated to SMT-LIB over the integers, exactly: Bool is
// 0/1, division and modulus floor as in core.hpp, the modular operators and wrap/sat/narrow as
// written. A *bad* tick is one where an assert of some instance is false or a narrow obligation
// fails (its guard holds and its value is out of range): the failures every executor reports.
//
//   bmc        no bad tick within k ticks of the initial state, any inputs
//   induction  k-induction: bmc(k) and, from any typed state, k good ticks imply a good one;
//              together they prove that no reachable state is bad
#pragma once

#include <string>
#include <vector>

#include "strachey/image.hpp"

namespace strachey::smt {

// The SMT-LIB definitions of the image's templates and of `bad`, then the system unrolled
// `ticks` ticks, starting from the initial state or from any state whose registers lie in
// their types. Declares x_<k>_<t> (inputs), s_<u>_<j>_<t> (registers) and bad_<t>.
std::string unroll(const Image& im, unsigned ticks, bool from_init);

struct Step {                       // one tick of a counterexample
    std::vector<i64> inputs;        // system inputs, in image order
    std::vector<std::vector<i64>> regs;   // per instance
};

struct Result {
    enum Status { Proved, Failed, NoFailureWithin, Unknown } status = Unknown;
    unsigned k = 0;                 // the bound, or the induction depth that proved it
    std::vector<Step> trace;        // Failed: ticks 0..k, the last one bad
    std::string detail;             // what failed, or the solver's complaint
};

// Run `z3` (path or name) on a script; returns its standard output.
std::string run_solver(const std::string& z3, const std::string& script);

void set_timeout(unsigned seconds);   // per solver call (default 60): then the answer is Unknown
Result bmc(const Image& im, unsigned k, const std::string& z3 = "z3");
Result induction(const Image& im, unsigned max_k, const std::string& z3 = "z3");

// A readable account of a result, with values shown in their types (enum tags, Bool).
std::string report(const Image& im, const Result& r);

}  // namespace strachey::smt
