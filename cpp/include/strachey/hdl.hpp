// M7: the HDL front end. A synchronous Verilog (or VHDL, through ghdl-yosys-plugin) design is
// read by Yosys, flattened to a netlist of word-level cells (proc; flatten; memory -nomap
// -nordff; async2sync; dffunmap) and written as JSON; this translates that netlist into
// Strachey source over Bits[n] (spec §2): one proc with a register per flip-flop, a memory per
// Yosys memory, and a `let` per cell, in dependency order, plus a system around it.
//
// The design must have at most one clock (positive edge, a top-level input; it becomes the tick)
// and no latches; widths are at most 48 bits (Bits[n]). Asynchronous resets are kept exact for
// inputs that change once a cycle (async2sync). `x` and `z` become 0, and uninitialised
// flip-flops and memories start at 0: the co-simulation harness runs Verilator the same way.
#pragma once
#include <map>
#include <string>
#include <vector>

namespace strachey::hdl {

struct Port {
    std::string verilog;   // the name in the HDL (and in the Verilated model)
    std::string name;      // the name in the Strachey source
    int width = 1;
};

struct Translation {
    std::string source;          // Strachey source: the proc, and a system `top` around it
    std::string top;             // the system's name
    std::vector<Port> inputs;    // system inputs, in order (the stimulus index k)
    std::vector<Port> outputs;   // system outputs, in order
    std::map<std::string, long long> tied;   // inputs held constant (--tie), by HDL name
    std::string clock;           // the clock input's HDL name ("" if none)
    std::string report;          // counts: registers, memories, cells by type
};

struct Options {
    std::map<std::string, long long> tie;   // input = constant, removed from the system inputs
    std::string name;                        // Strachey proc name (default: the module's)
};

// Translate Yosys's JSON netlist (write_json) of the flattened module `top`.
Translation translate(const std::string& json, const std::string& top, const Options& opt);

// The Yosys script that prepares a design for `translate`.
std::string yosys_script(const std::vector<std::string>& files, const std::string& top,
                         const std::map<std::string, std::string>& params, const std::string& json_out,
                         bool vhdl);

// C++ source of a Verilator harness for the original RTL: the same stimulus and checksum as the
// executors (spec §4.4), so `strachey run` on the translation and this harness on the RTL must
// print the same checksum line.
std::string harness(const Translation& t, const std::string& vtop);

}  // namespace strachey::hdl
