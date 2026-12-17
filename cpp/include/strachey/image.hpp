// The portable image `.sti` (spec/strachey-core.md §6).
//
// One image runs unchanged on every executor: it contains nothing that depends on core
// count, heap size, LUT size or clock. Each process's step function is a supercombinator
// template; executors instantiate it once per tick per instance and reduce it.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

#include "strachey/core.hpp"
#include "strachey/sg.hpp"

namespace strachey {

using u8 = std::uint8_t;
using u32 = std::uint32_t;

// ------------------------------------------------------------------ atoms (§6.3)

enum class Tag : u8 { Int = 0, Arg = 1, Loc = 2, Fun = 3, Pri = 4, Con = 5, Ptr = 6 };

namespace atom {
constexpr u64 kPayloadMask = (u64(1) << 60) - 1;
inline u64 make(Tag t, u64 payload) { return (u64(static_cast<u8>(t)) << 60) | (payload & kPayloadMask); }
inline u64 integer(i64 v) { return make(Tag::Int, static_cast<u64>(v)); }
inline Tag tag(u64 a) { return static_cast<Tag>(a >> 60); }
inline u64 payload(u64 a) { return a & kPayloadMask; }
inline i64 int_value(u64 a) {   // sign-extend 60 bits
    return static_cast<i64>(a << 4) >> 4;
}
// PRI payload: op in bits 0..7, result-type id in bits 8..39.
inline u64 pri(Op op, u32 type) { return make(Tag::Pri, u64(static_cast<u8>(op)) | (u64(type) << 8)); }
inline Op pri_op(u64 a) { return static_cast<Op>(payload(a) & 0xff); }
inline u32 pri_type(u64 a) { return static_cast<u32>(payload(a) >> 8); }
std::string show(u64 a);
}  // namespace atom

// One application node of a template: atoms[0] is the head (PRI, CON or FUN), the rest
// are its operands (INT, ARG or LOC).
struct TNode {
    std::vector<u64> atoms;
};

struct Template {
    std::string name;
    u32 arity = 0;
    std::vector<TNode> locals;   // LOC j refers to locals[j]; operands refer only to earlier locals
    u32 root = 0;                // index of the root local (a CON node)
};

// A process: its step template maps (registers..., inputs...) to the root tuple
//   (next_0..next_{R-1}, out_0..out_{O-1}, assert_0..assert_{A-1}, obligation_0..,
//    write_0..write_{W-1}).
// Obligations are the narrow nodes: listing them in the root makes every executor evaluate
// them, whatever its reduction order (spec §4.3).
//
// Memories (spec §6.6, image 0.2): each instance has a memory area, the process's memories one
// after another (memory k at offset mem_offset(k)). `mrd off a` reads word off + a of the area
// as it was at the start of the tick. A write is four root atoms (enable, offset, address,
// value); after the tick's reads, each enabled write sets word offset + address, in order.
struct ProcRec {
    std::string name;
    u32 step = 0;   // template id
    std::vector<std::string> reg_names, in_names, out_names, assert_names;
    std::vector<u32> reg_types, in_types, out_types;
    std::vector<i64> init;
    u32 obligations = 0;
    std::vector<std::string> mem_names;
    std::vector<u32> mem_types, mem_sizes;
    std::vector<i64> mem_init;   // the whole area's initial words
    u32 writes = 0;

    u32 mem_offset(std::size_t k) const {
        u32 o = 0;
        for (std::size_t j = 0; j < k; ++j) o += mem_sizes[j];
        return o;
    }
    u32 mem_words() const { return static_cast<u32>(mem_init.size()); }
    u32 root_size() const {
        return static_cast<u32>(reg_names.size() + out_names.size() + assert_names.size()) + obligations + 4 * writes;
    }
};

struct SourceRec {
    u8 kind = 0;   // 0: system input `a`;  1: state component `b` of instance `a`
    u32 a = 0, b = 0;
};

struct InstRec {
    std::string name;
    u32 proc = 0;
    std::vector<SourceRec> inputs;
};

struct OutRec {
    std::string name;
    u32 inst = 0, out = 0;   // instance and its output index
};

// Tables (M5, image 0.3): read-only words shared by every instance, in one pool. `tbl off a`
// reads word off + a of the pool; off is the start of a table and a stays inside it.
struct TableRec {
    std::string name;
    u32 type = 0, offset = 0, size = 0;
};

struct Image {
    std::vector<Type> types;
    std::vector<TableRec> tables;
    std::vector<i64> table_words;
    std::vector<Template> templates;
    std::vector<ProcRec> procs;
    std::string system;
    std::vector<std::string> input_names;
    std::vector<u32> input_types;
    std::vector<InstRec> insts;
    std::vector<OutRec> outputs;
    std::vector<std::string> provenance;

    u32 intern(const Type& t);   // type id, adding it if new
};

Image compile(const sg::Design& d);                 // SG -> image
std::vector<u8> encode(const Image& im);            // image -> .sti bytes
Image decode(const std::vector<u8>& bytes);         // .sti bytes -> image (CRC and F-rules checked)
void verify(const Image& im);                       // independent load-time checks (§6.4)
std::string dump(const Image& im);                  // canonical text form
void write_file(const std::string& path, const std::vector<u8>& bytes);
std::vector<u8> read_file(const std::string& path);
u32 crc32(const u8* data, std::size_t n);

}  // namespace strachey
