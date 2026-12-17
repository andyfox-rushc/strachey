// SG: the Strachey core graph text format written by the prototype front end
// (strachey-0.1: `python3 -m strachey compile x.strachey -o x.sg`).
//
// In M1 the prototype's tested elaborator produces SG, and the C++ tools take it from
// there: SG -> .sti (compile.hpp), decompose (decompose.hpp). The C++ front end replaces
// the Python one in M3.
#pragma once

#include <map>
#include <string>
#include <utility>
#include <vector>

#include "strachey/core.hpp"

namespace strachey::sg {

enum class NodeKind : std::uint8_t { Input, Reg, Const, Op };

struct Node {
    NodeKind kind = NodeKind::Op;
    Op op = Op::Add;          // when kind == Op
    Type type;
    std::vector<int> args;    // operand node ids (all smaller than this node's id)
    std::string name;         // input / reg name
    i64 value = 0;            // const value / reg initial value
};

// A memory of a process (M3, in the engine's block RAM since M4): `size` words of `type`.
// A read is an `mrd` node whose first operand is a Const holding the memory's index here and
// whose second is the address; a read sees the memory as it was at the start of the tick.
struct Mem {
    std::string name;
    Type type;
    std::vector<i64> init;     // one initial value per word
};

// A write, applied after the tick's reads, in the order of `writes` (the later one wins).
struct Write {
    int mem = 0;               // index into Proc::mems
    int en = 0, addr = 0, val = 0;   // node ids: Bool enable, Int address, value
};

// A table (M5): read-only words shared by every instance, `init` its contents. A read is a
// `tbl` node whose first operand is a Const holding the table's index here.
struct Proc {
    std::string name;
    std::vector<Mem> tables;
    std::vector<Mem> mems;
    std::vector<Write> writes;
    std::vector<Node> nodes;
    std::vector<int> inputs;                           // node ids, in order
    std::vector<int> regs;                             // node ids, in order
    std::map<int, int> next;                           // reg node -> next-value node
    std::vector<std::pair<std::string, int>> outs;     // name -> node
    std::vector<std::pair<std::string, int>> asserts;  // name -> node
    std::vector<int> assumes;

    int next_of(int reg) const {
        auto it = next.find(reg);
        return it == next.end() ? reg : it->second;
    }
    int output(const std::string& port) const;         // node id; throws if absent
    int add(Node n);                                   // append, return id
};

struct Source {   // where an instance input comes from (F3: system input or a register)
    bool from_input = true;
    std::string a;   // system input name, or source instance name
    std::string b;   // source instance's output port (which must alias a register)
};

struct System {
    std::string name;
    std::vector<std::pair<std::string, Type>> inputs;
    std::vector<std::pair<std::string, std::string>> insts;   // instance -> proc
    std::map<std::pair<std::string, std::string>, Source> binds;   // (instance, port) -> source
    std::vector<std::pair<std::string, std::string>> bind_order;   // the order binds are written in
    void bind(const std::string& inst, const std::string& port, const Source& src) {
        if (!binds.count({inst, port})) bind_order.push_back({inst, port});
        binds[{inst, port}] = src;
    }
    std::vector<std::tuple<std::string, std::string, std::string>> outputs;   // name, inst, port
};

struct Design {
    std::vector<Proc> procs;
    System system;

    const Proc& proc(const std::string& name) const;
    Proc& proc(const std::string& name);
    const std::string& proc_of(const std::string& inst) const;
};

Design parse(const std::string& text);
Design read_file(const std::string& path);
std::string write(const Design& d);
void validate(const Design& d);
Proc prune(const Proc& p);        // drop nodes nothing observes (keeps every input port)   // F1-F4 subset: operand order, arity, registered links

}  // namespace strachey::sg
