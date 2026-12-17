#include "strachey/image.hpp"

#include <cstring>
#include <fstream>
#include <map>
#include <sstream>

namespace strachey {

// ---------------------------------------------------------------------- atoms

std::string atom::show(u64 a) {
    std::ostringstream o;
    switch (tag(a)) {
    case Tag::Int: o << int_value(a); break;
    case Tag::Arg: o << "$" << payload(a); break;
    case Tag::Loc: o << "@" << payload(a); break;
    case Tag::Fun: o << "fun#" << payload(a); break;
    case Tag::Pri: o << op_name(pri_op(a)) << ":t" << pri_type(a); break;
    case Tag::Con: o << "con/" << payload(a); break;
    case Tag::Ptr: o << "ptr" << payload(a); break;
    default: o << "?" << std::hex << a;
    }
    return o.str();
}

u32 Image::intern(const Type& t) {
    for (u32 i = 0; i < types.size(); ++i)
        if (types[i] == t) return i;
    types.push_back(t);
    return static_cast<u32>(types.size() - 1);
}

// ---------------------------------------------------------------- SG -> image

Image compile(const sg::Design& d) {
    using sg::NodeKind;
    Image im;
    std::map<std::string, u32> proc_id;
    for (const sg::Proc& p : d.procs) {
        ProcRec pr;
        pr.name = p.name;
        Template tp;
        tp.name = "step_" + p.name;
        const u32 R = static_cast<u32>(p.regs.size());
        tp.arity = R + static_cast<u32>(p.inputs.size());
        std::vector<u64> at(p.nodes.size());
        std::vector<u64> obligations;
        for (u32 r = 0; r < R; ++r) {
            const sg::Node& n = p.nodes[p.regs[r]];
            at[p.regs[r]] = atom::make(Tag::Arg, r);
            pr.reg_names.push_back(n.name);
            pr.reg_types.push_back(im.intern(n.type));
            pr.init.push_back(n.value);
        }
        for (u32 k = 0; k < p.inputs.size(); ++k) {
            const sg::Node& n = p.nodes[p.inputs[k]];
            at[p.inputs[k]] = atom::make(Tag::Arg, R + k);
            pr.in_names.push_back(n.name);
            pr.in_types.push_back(im.intern(n.type));
        }
        std::vector<u64> tbl_off;   // a table's offset in the pool, as an INT atom (equal tables are shared)
        for (const sg::Mem& t : p.tables) {
            const u32 ty = im.intern(t.type);
            u32 off = static_cast<u32>(im.table_words.size());
            bool found = false;
            for (auto& tr : im.tables)
                if (tr.type == ty && tr.size == t.init.size() &&
                    std::equal(t.init.begin(), t.init.end(), im.table_words.begin() + tr.offset)) {
                    off = tr.offset;
                    found = true;
                    break;
                }
            if (!found) {
                im.tables.push_back({p.name + "." + t.name, ty, off, static_cast<u32>(t.init.size())});
                im.table_words.insert(im.table_words.end(), t.init.begin(), t.init.end());
            }
            tbl_off.push_back(atom::integer(off));
        }
        std::vector<u64> mem_off;   // a memory's offset in the area, as an INT atom
        for (std::size_t k = 0; k < p.mems.size(); ++k) {
            const sg::Mem& m = p.mems[k];
            mem_off.push_back(atom::integer(pr.mem_words()));
            pr.mem_names.push_back(m.name);
            pr.mem_types.push_back(im.intern(m.type));
            pr.mem_sizes.push_back(static_cast<u32>(m.init.size()));
            pr.mem_init.insert(pr.mem_init.end(), m.init.begin(), m.init.end());
        }
        for (std::size_t i = 0; i < p.nodes.size(); ++i) {
            const sg::Node& n = p.nodes[i];
            if (n.kind == NodeKind::Const) {
                at[i] = atom::integer(n.value);
            } else if (n.kind == NodeKind::Op) {
                TNode tn;
                tn.atoms.push_back(atom::pri(n.op, im.intern(n.type)));
                for (int a : n.args) tn.atoms.push_back(at[a]);
                if (n.op == Op::MRd) tn.atoms[1] = mem_off.at(static_cast<std::size_t>(p.nodes[n.args[0]].value));
                if (n.op == Op::Tbl) tn.atoms[1] = tbl_off.at(static_cast<std::size_t>(p.nodes[n.args[0]].value));
                at[i] = atom::make(Tag::Loc, tp.locals.size());
                tp.locals.push_back(std::move(tn));
                if (n.op == Op::Narrow) obligations.push_back(at[i]);
            }
        }
        TNode root;
        for (int r : p.regs) root.atoms.push_back(at[p.next_of(r)]);
        for (auto& [name, e] : p.outs) {
            root.atoms.push_back(at[e]);
            pr.out_names.push_back(name);
            pr.out_types.push_back(im.intern(p.nodes[e].type));
        }
        for (auto& [name, e] : p.asserts) {
            root.atoms.push_back(at[e]);
            pr.assert_names.push_back(name);
        }
        for (u64 o : obligations) root.atoms.push_back(o);
        pr.obligations = static_cast<u32>(obligations.size());
        for (const sg::Write& w : p.writes) {
            root.atoms.push_back(at[w.en]);
            root.atoms.push_back(mem_off.at(static_cast<std::size_t>(w.mem)));
            root.atoms.push_back(at[w.addr]);
            root.atoms.push_back(at[w.val]);
        }
        pr.writes = static_cast<u32>(p.writes.size());
        root.atoms.insert(root.atoms.begin(), atom::make(Tag::Con, root.atoms.size()));
        tp.root = static_cast<u32>(tp.locals.size());
        tp.locals.push_back(std::move(root));
        pr.step = static_cast<u32>(im.templates.size());
        im.templates.push_back(std::move(tp));
        proc_id[p.name] = static_cast<u32>(im.procs.size());
        im.procs.push_back(std::move(pr));
    }

    const sg::System& s = d.system;
    im.system = s.name;
    std::map<std::string, u32> in_id, inst_id;
    for (auto& [name, t] : s.inputs) {
        in_id[name] = static_cast<u32>(im.input_names.size());
        im.input_names.push_back(name);
        im.input_types.push_back(im.intern(t));
    }
    for (auto& [inst, pname] : s.insts) inst_id[inst] = static_cast<u32>(inst_id.size());
    for (auto& [inst, pname] : s.insts) {
        InstRec ir;
        ir.name = inst;
        ir.proc = proc_id.at(pname);
        const sg::Proc& p = d.proc(pname);
        for (int in : p.inputs) {
            const sg::Source& src = s.binds.at({inst, p.nodes[in].name});
            SourceRec sr;
            if (src.from_input) {
                sr.kind = 0; sr.a = in_id.at(src.a);
            } else {
                const sg::Proc& sp = d.proc(d.proc_of(src.a));
                int e = sp.output(src.b);
                u32 r = 0;
                while (sp.regs[r] != e) ++r;
                sr.kind = 1; sr.a = inst_id.at(src.a); sr.b = r;
            }
            ir.inputs.push_back(sr);
        }
        im.insts.push_back(std::move(ir));
    }
    for (auto& [name, inst, port] : s.outputs) {
        const sg::Proc& p = d.proc(d.proc_of(inst));
        u32 k = 0;
        while (p.outs[k].first != port) ++k;
        im.outputs.push_back(OutRec{name, inst_id.at(inst), k});
    }
    im.provenance.push_back("compiler: strachey (C++) 0.1, from SG");
    verify(im);
    return im;
}

// ------------------------------------------------------------------ checking

void verify(const Image& im) {
    auto need = [](bool ok, const std::string& m) { if (!ok) throw Error("image: " + m); };
    const u32 T = static_cast<u32>(im.types.size());
    for (auto& t : im.types) need(t.lo >= kWordMin && t.hi <= kWordMax && t.lo <= t.hi, "type outside the engine word");
    for (auto& tp : im.templates) {
        need(tp.root < tp.locals.size(), tp.name + ": bad root");
        for (u32 j = 0; j < tp.locals.size(); ++j) {
            auto& n = tp.locals[j];
            need(!n.atoms.empty(), tp.name + ": empty node");
            u64 h = n.atoms[0];
            if (atom::tag(h) == Tag::Pri) {
                need(atom::pri_type(h) < T, tp.name + ": bad type id");
                need(static_cast<u8>(atom::pri_op(h)) < static_cast<u8>(Op::Count), tp.name + ": bad op");
                need(static_cast<int>(n.atoms.size()) - 1 == arity(atom::pri_op(h)), tp.name + ": wrong arity");
            } else if (atom::tag(h) == Tag::Con) {
                need(atom::payload(h) == n.atoms.size() - 1, tp.name + ": wrong constructor arity");
            } else {
                need(false, tp.name + ": FUN heads are reserved (M2)");
            }
            for (std::size_t k = 1; k < n.atoms.size(); ++k) {
                u64 a = n.atoms[k];
                switch (atom::tag(a)) {
                case Tag::Int: break;
                case Tag::Arg: need(atom::payload(a) < tp.arity, tp.name + ": argument out of range"); break;
                case Tag::Loc: need(atom::payload(a) < j, tp.name + ": operand is not an earlier local (F2)"); break;
                default: need(false, tp.name + ": bad operand atom " + atom::show(a));
                }
            }
        }
        need(atom::tag(tp.locals[tp.root].atoms[0]) == Tag::Con, tp.name + ": root is not a tuple");
    }
    for (auto& p : im.procs) {
        need(p.step < im.templates.size(), p.name + ": bad template");
        const Template& tp = im.templates[p.step];
        need(tp.arity == p.reg_names.size() + p.in_names.size(), p.name + ": arity mismatch");
        need(atom::payload(tp.locals[tp.root].atoms[0]) == p.root_size(), p.name + ": root tuple size mismatch");
        for (std::size_t r = 0; r < p.init.size(); ++r)
            need(p.reg_types[r] < T && im.types[p.reg_types[r]].contains(p.init[r]), p.name + ": bad initial value");
        // memories: every read and write stays inside the memory it names. The engines do not
        // check addresses at run time, so this load-time check is what keeps an instance inside
        // its own memory area.
        need(p.mem_types.size() == p.mem_names.size() && p.mem_sizes.size() == p.mem_names.size(),
             p.name + ": memory table sizes differ");
        u64 words = 0;
        for (std::size_t k = 0; k < p.mem_sizes.size(); ++k) {
            need(p.mem_types[k] < T && p.mem_sizes[k] >= 1, p.name + ": bad memory " + p.mem_names[k]);
            words += p.mem_sizes[k];
        }
        need(words == p.mem_init.size(), p.name + ": memory initial values");
        for (std::size_t k = 0, w = 0; k < p.mem_sizes.size(); ++k)
            for (u32 i = 0; i < p.mem_sizes[k]; ++i, ++w)
                need(im.types[p.mem_types[k]].contains(p.mem_init[w]), p.name + ": memory initial value outside its type");
        auto range = [&](u64 a, const std::vector<u64>& lty) -> std::pair<i64, i64> {   // an operand's value range
            switch (atom::tag(a)) {
            case Tag::Int: return {atom::int_value(a), atom::int_value(a)};
            case Tag::Arg: {
                const u64 i = atom::payload(a);
                const u32 t = i < p.reg_types.size() ? p.reg_types[i] : p.in_types.at(i - p.reg_types.size());
                return {im.types.at(t).lo, im.types.at(t).hi};
            }
            case Tag::Loc: {
                const u32 t = static_cast<u32>(lty.at(atom::payload(a)));
                return {im.types.at(t).lo, im.types.at(t).hi};
            }
            default: return {1, 0};
            }
        };
        auto memory_at = [&](u64 off, std::pair<i64, i64> addr, const std::string& what) -> u32 {   // memory index
            need(atom::tag(off) == Tag::Int, p.name + ": " + what + ": the memory is not a constant");
            const i64 o = atom::int_value(off);
            for (std::size_t k = 0; k < p.mem_sizes.size(); ++k)
                if (o == static_cast<i64>(p.mem_offset(k))) {
                    need(addr.first >= 0 && addr.first <= addr.second && addr.second < static_cast<i64>(p.mem_sizes[k]),
                         p.name + ": " + what + ": the address may lie outside " + p.mem_names[k]);
                    return static_cast<u32>(k);
                }
            need(false, p.name + ": " + what + ": no memory at offset " + std::to_string(o));
            return 0;
        };
        std::vector<u64> lty(tp.locals.size(), 0);   // each local's result type
        for (std::size_t j = 0; j < tp.locals.size(); ++j) {
            const TNode& n = tp.locals[j];
            if (atom::tag(n.atoms[0]) != Tag::Pri) continue;
            lty[j] = atom::pri_type(n.atoms[0]);
            if (atom::pri_op(n.atoms[0]) == Op::Tbl) {   // a table read: at a table's start, inside it
                const std::string what = p.name + ": tbl @" + std::to_string(j);
                need(atom::tag(n.atoms[1]) == Tag::Int, what + ": the table is not a constant");
                const i64 o = atom::int_value(n.atoms[1]);
                const TableRec* tr = nullptr;
                for (auto& t : im.tables)
                    if (o == static_cast<i64>(t.offset)) tr = &t;
                need(tr != nullptr, what + ": no table at offset " + std::to_string(o));
                const auto ix = range(n.atoms[2], lty);
                need(ix.first >= 0 && ix.first <= ix.second && ix.second < static_cast<i64>(tr->size),
                     what + ": the index may lie outside " + tr->name);
                need(atom::pri_type(n.atoms[0]) == tr->type, what + ": type differs from the table's");
                continue;
            }
            if (atom::pri_op(n.atoms[0]) != Op::MRd) continue;
            const u32 k = memory_at(n.atoms[1], range(n.atoms[2], lty), "mrd @" + std::to_string(j));
            need(atom::pri_type(n.atoms[0]) == p.mem_types[k], p.name + ": mrd @" + std::to_string(j) + ": type differs from the memory's");
        }
        const auto& ra = tp.locals[tp.root].atoms;
        for (u32 w = 0; w < p.writes; ++w) {
            const std::size_t b = ra.size() - 4 * static_cast<std::size_t>(p.writes - w);
            const std::string what = "write " + std::to_string(w);
            const u32 k = memory_at(ra[b + 1], range(ra[b + 2], lty), what);
            const auto en = range(ra[b], lty), v = range(ra[b + 3], lty);
            need(en.first >= 0 && en.second <= 1, p.name + ": " + what + ": the enable is not Bool");
            const Type& mt = im.types[p.mem_types[k]];
            need(v.first <= v.second && mt.contains(v.first) && mt.contains(v.second),
                 p.name + ": " + what + ": the value may not fit " + p.mem_names[k]);
        }
    }
    for (auto& ir : im.insts) {
        need(ir.proc < im.procs.size(), ir.name + ": bad proc");
        const ProcRec& p = im.procs[ir.proc];
        need(ir.inputs.size() == p.in_names.size(), ir.name + ": input count");
        for (auto& s : ir.inputs) {
            if (s.kind == 0) need(s.a < im.input_names.size(), ir.name + ": bad system input");
            else need(s.kind == 1 && s.a < im.insts.size() && s.b < im.procs[im.insts[s.a].proc].reg_names.size(),
                      ir.name + ": bad registered link (F3)");
        }
    }
    for (auto& o : im.outputs)
        need(o.inst < im.insts.size() && o.out < im.procs[im.insts[o.inst].proc].out_names.size(), "bad output " + o.name);
}

// --------------------------------------------------------- binary container

u32 crc32(const u8* data, std::size_t n) {
    static u32 table[256];
    static bool init = false;
    if (!init) {
        for (u32 i = 0; i < 256; ++i) {
            u32 c = i;
            for (int k = 0; k < 8; ++k) c = (c & 1) ? 0xEDB88320u ^ (c >> 1) : c >> 1;
            table[i] = c;
        }
        init = true;
    }
    u32 c = 0xFFFFFFFFu;
    for (std::size_t i = 0; i < n; ++i) c = table[(c ^ data[i]) & 0xff] ^ (c >> 8);
    return c ^ 0xFFFFFFFFu;
}

namespace {

struct Writer {
    std::vector<u8> b;
    void u32_(u32 v) { for (int i = 0; i < 4; ++i) b.push_back(static_cast<u8>(v >> (8 * i))); }
    void u64_(u64 v) { for (int i = 0; i < 8; ++i) b.push_back(static_cast<u8>(v >> (8 * i))); }
    void i64_(i64 v) { u64_(static_cast<u64>(v)); }
    void str(const std::string& s) { u32_(static_cast<u32>(s.size())); b.insert(b.end(), s.begin(), s.end()); }
    void strs(const std::vector<std::string>& v) { u32_(static_cast<u32>(v.size())); for (auto& s : v) str(s); }
    void u32s(const std::vector<u32>& v) { u32_(static_cast<u32>(v.size())); for (u32 x : v) u32_(x); }
};

struct Reader {
    const std::vector<u8>& b;
    std::size_t p, end;
    void need(std::size_t n) { if (p + n > end) throw Error("image: truncated section"); }
    u32 u32_() { need(4); u32 v = 0; for (int i = 0; i < 4; ++i) v |= u32(b[p++]) << (8 * i); return v; }
    u64 u64_() { need(8); u64 v = 0; for (int i = 0; i < 8; ++i) v |= u64(b[p++]) << (8 * i); return v; }
    i64 i64_() { return static_cast<i64>(u64_()); }
    u32 count() { u32 n = u32_(); if (n > end - p) throw Error("image: bad count"); return n; }
    std::string str() { u32 n = count(); need(n); std::string s(b.begin() + p, b.begin() + p + n); p += n; return s; }
    std::vector<std::string> strs() { u32 n = count(); std::vector<std::string> v; for (u32 i = 0; i < n; ++i) v.push_back(str()); return v; }
    std::vector<u32> u32s() { u32 n = count(); std::vector<u32> v; for (u32 i = 0; i < n; ++i) v.push_back(u32_()); return v; }
};

constexpr u32 tag4(const char (&s)[5]) { return u32(u8(s[0])) | u32(u8(s[1])) << 8 | u32(u8(s[2])) << 16 | u32(u8(s[3])) << 24; }
constexpr u32 kTYPE = tag4("TYPE"), kSCMB = tag4("SCMB"), kPROC = tag4("PROC"), kSYST = tag4("SYST"),
              kIOPT = tag4("IOPT"), kPROV = tag4("PROV"), kMEMS = tag4("MEMS");
constexpr u32 kMajor = 0;
// 0.2 adds memories (the MEMS section, mrd, writes in the root tuple). An image without
// memories is written as 0.1, byte for byte as before.
bool has_memories(const Image& im) {
    for (auto& p : im.procs)
        if (!p.mem_names.empty() || p.writes) return true;
    return false;
}
constexpr u32 kTABS = tag4("TABS");
// 0.3 adds tables (the TABS section, tbl). Each version is written only when it is needed.
u32 minor_version(const Image& im) { return !im.tables.empty() ? 3 : has_memories(im) ? 2 : 1; }

}  // namespace

std::vector<u8> encode(const Image& im) {
    std::vector<std::pair<u32, Writer>> secs;
    {
        Writer w;
        w.u32_(static_cast<u32>(im.types.size()));
        for (auto& t : im.types) {
            w.u32_(static_cast<u32>(t.kind)); w.i64_(t.lo); w.i64_(t.hi); w.str(t.ename); w.strs(t.tags);
        }
        secs.emplace_back(kTYPE, std::move(w));
    }
    {
        Writer w;
        w.u32_(static_cast<u32>(im.templates.size()));
        for (auto& tp : im.templates) {
            w.str(tp.name); w.u32_(tp.arity); w.u32_(tp.root);
            w.u32_(static_cast<u32>(tp.locals.size()));
            for (auto& n : tp.locals) { w.u32_(static_cast<u32>(n.atoms.size())); for (u64 a : n.atoms) w.u64_(a); }
        }
        secs.emplace_back(kSCMB, std::move(w));
    }
    {
        Writer w;
        w.u32_(static_cast<u32>(im.procs.size()));
        for (auto& p : im.procs) {
            w.str(p.name); w.u32_(p.step);
            w.strs(p.reg_names); w.u32s(p.reg_types);
            w.u32_(static_cast<u32>(p.init.size())); for (i64 v : p.init) w.i64_(v);
            w.strs(p.in_names); w.u32s(p.in_types);
            w.strs(p.out_names); w.u32s(p.out_types);
            w.strs(p.assert_names); w.u32_(p.obligations);
        }
        secs.emplace_back(kPROC, std::move(w));
    }
    {
        Writer w;
        w.str(im.system);
        w.u32_(static_cast<u32>(im.insts.size()));
        for (auto& ir : im.insts) {
            w.str(ir.name); w.u32_(ir.proc);
            w.u32_(static_cast<u32>(ir.inputs.size()));
            for (auto& s : ir.inputs) { w.u32_(s.kind); w.u32_(s.a); w.u32_(s.b); }
        }
        secs.emplace_back(kSYST, std::move(w));
    }
    {
        Writer w;
        w.strs(im.input_names); w.u32s(im.input_types);
        w.u32_(static_cast<u32>(im.outputs.size()));
        for (auto& o : im.outputs) { w.str(o.name); w.u32_(o.inst); w.u32_(o.out); }
        secs.emplace_back(kIOPT, std::move(w));
    }
    if (has_memories(im)) {   // per process: its memories, their initial words, its write count
        Writer w;
        w.u32_(static_cast<u32>(im.procs.size()));
        for (auto& p : im.procs) {
            w.strs(p.mem_names); w.u32s(p.mem_types); w.u32s(p.mem_sizes);
            w.u32_(static_cast<u32>(p.mem_init.size())); for (i64 v : p.mem_init) w.i64_(v);
            w.u32_(p.writes);
        }
        secs.emplace_back(kMEMS, std::move(w));
    }
    if (!im.tables.empty()) {   // the table pool: each table's name, type, offset, size; the words
        Writer w;
        w.u32_(static_cast<u32>(im.tables.size()));
        for (auto& t : im.tables) { w.str(t.name); w.u32_(t.type); w.u32_(t.offset); w.u32_(t.size); }
        w.u32_(static_cast<u32>(im.table_words.size()));
        for (i64 v : im.table_words) w.i64_(v);
        secs.emplace_back(kTABS, std::move(w));
    }
    {
        Writer w;
        w.strs(im.provenance);
        secs.emplace_back(kPROV, std::move(w));
    }
    Writer body;
    for (auto& [tag, w] : secs) {
        body.u32_(tag); body.u32_(static_cast<u32>(w.b.size()));
        body.b.insert(body.b.end(), w.b.begin(), w.b.end());
        while (body.b.size() % 8) body.b.push_back(0);
    }
    Writer h;
    h.b = {'S', 'T', 'I', 0};
    h.b.push_back(kMajor & 0xff); h.b.push_back(kMajor >> 8);
    const u32 minor = minor_version(im);
    h.b.push_back(minor & 0xff); h.b.push_back(minor >> 8);
    h.u32_(0);                                       // flags
    h.u32_(static_cast<u32>(secs.size()));
    h.u32_(crc32(body.b.data(), body.b.size()));
    h.u64_(32 + body.b.size());
    h.u32_(0);                                       // reserved
    h.b.insert(h.b.end(), body.b.begin(), body.b.end());
    return h.b;
}

Image decode(const std::vector<u8>& b) {
    if (b.size() < 32 || std::memcmp(b.data(), "STI\0", 4) != 0) throw Error("not a .sti image");
    Reader hr{b, 4, 32};
    u32 ver = hr.u32_();
    if ((ver & 0xffff) != kMajor) throw Error("unsupported .sti major version");
    hr.u32_();
    u32 nsec = hr.u32_();
    u32 crc = hr.u32_();
    u64 len = hr.u64_();
    if (len != b.size()) throw Error("image: length mismatch");
    if (crc32(b.data() + 32, b.size() - 32) != crc) throw Error("image: CRC mismatch (corrupt image)");
    Image im;
    std::size_t p = 32;
    for (u32 s = 0; s < nsec; ++s) {
        Reader sh{b, p, b.size()};
        u32 tag = sh.u32_(), n = sh.u32_();
        std::size_t start = sh.p;
        if (start + n > b.size()) throw Error("image: section overruns file");
        Reader r{b, start, start + n};
        if (tag == kTYPE) {
            u32 c = r.count();
            for (u32 i = 0; i < c; ++i) {
                Type t; t.kind = static_cast<Kind>(r.u32_()); t.lo = r.i64_(); t.hi = r.i64_(); t.ename = r.str(); t.tags = r.strs();
                im.types.push_back(t);
            }
        } else if (tag == kSCMB) {
            u32 c = r.count();
            for (u32 i = 0; i < c; ++i) {
                Template tp; tp.name = r.str(); tp.arity = r.u32_(); tp.root = r.u32_();
                u32 nl = r.count();
                for (u32 j = 0; j < nl; ++j) {
                    TNode tn; u32 na = r.count();
                    for (u32 k = 0; k < na; ++k) tn.atoms.push_back(r.u64_());
                    tp.locals.push_back(std::move(tn));
                }
                im.templates.push_back(std::move(tp));
            }
        } else if (tag == kPROC) {
            u32 c = r.count();
            for (u32 i = 0; i < c; ++i) {
                ProcRec pr; pr.name = r.str(); pr.step = r.u32_();
                pr.reg_names = r.strs(); pr.reg_types = r.u32s();
                u32 ni = r.count(); for (u32 k = 0; k < ni; ++k) pr.init.push_back(r.i64_());
                pr.in_names = r.strs(); pr.in_types = r.u32s();
                pr.out_names = r.strs(); pr.out_types = r.u32s();
                pr.assert_names = r.strs(); pr.obligations = r.u32_();
                im.procs.push_back(std::move(pr));
            }
        } else if (tag == kSYST) {
            im.system = r.str();
            u32 c = r.count();
            for (u32 i = 0; i < c; ++i) {
                InstRec ir; ir.name = r.str(); ir.proc = r.u32_();
                u32 ni = r.count();
                for (u32 k = 0; k < ni; ++k) { SourceRec sr; sr.kind = static_cast<u8>(r.u32_()); sr.a = r.u32_(); sr.b = r.u32_(); ir.inputs.push_back(sr); }
                im.insts.push_back(std::move(ir));
            }
        } else if (tag == kIOPT) {
            im.input_names = r.strs(); im.input_types = r.u32s();
            u32 c = r.count();
            for (u32 i = 0; i < c; ++i) { OutRec o; o.name = r.str(); o.inst = r.u32_(); o.out = r.u32_(); im.outputs.push_back(o); }
        } else if (tag == kPROV) {
            im.provenance = r.strs();
        } else if (tag == kMEMS) {
            u32 c = r.count();
            if (c != im.procs.size()) throw Error("image: MEMS does not match PROC");
            for (auto& p : im.procs) {
                p.mem_names = r.strs(); p.mem_types = r.u32s(); p.mem_sizes = r.u32s();
                u32 nw = r.count();
                for (u32 k = 0; k < nw; ++k) p.mem_init.push_back(r.i64_());
                p.writes = r.u32_();
            }
        } else if (tag == kTABS) {
            u32 c = r.count();
            for (u32 i = 0; i < c; ++i) {
                TableRec t; t.name = r.str(); t.type = r.u32_(); t.offset = r.u32_(); t.size = r.u32_();
                im.tables.push_back(t);
            }
            u32 nw = r.count();
            for (u32 k = 0; k < nw; ++k) im.table_words.push_back(r.i64_());
        }   // unknown sections are skipped (forward compatibility)
        p = start + n;
        while (p % 8) ++p;
    }
    verify(im);
    return im;
}

// ---------------------------------------------------------------- text dump

std::string dump(const Image& im) {
    std::ostringstream o;
    o << "sti " << kMajor << "." << minor_version(im) << "  system " << im.system << "\n";
    o << "types\n";
    for (u32 i = 0; i < im.types.size(); ++i) o << "  t" << i << " " << im.types[i].token() << "\n";
    for (auto& t : im.tables) {
        o << "table " << t.name << " t" << t.type << " [" << t.size << "] at " << t.offset;
        for (u32 i = 0; i < t.size; ++i) o << " " << im.table_words[t.offset + i];
        o << "\n";
    }
    for (u32 t = 0; t < im.templates.size(); ++t) {
        auto& tp = im.templates[t];
        o << "template " << t << " " << tp.name << " arity " << tp.arity << " root @" << tp.root << "\n";
        for (u32 j = 0; j < tp.locals.size(); ++j) {
            o << "  @" << j << " =";
            for (u64 a : tp.locals[j].atoms) o << " " << atom::show(a);
            o << "\n";
        }
    }
    for (auto& p : im.procs) {
        o << "proc " << p.name << " step " << p.step << "\n";
        for (std::size_t r = 0; r < p.reg_names.size(); ++r)
            o << "  reg " << p.reg_names[r] << " t" << p.reg_types[r] << " init " << p.init[r] << "\n";
        for (std::size_t k = 0; k < p.in_names.size(); ++k) o << "  in " << p.in_names[k] << " t" << p.in_types[k] << "\n";
        for (std::size_t k = 0; k < p.out_names.size(); ++k) o << "  out " << p.out_names[k] << " t" << p.out_types[k] << "\n";
        for (auto& a : p.assert_names) o << "  assert " << a << "\n";
        o << "  obligations " << p.obligations << "\n";
        for (std::size_t k = 0; k < p.mem_names.size(); ++k) {
            o << "  mem " << p.mem_names[k] << " t" << p.mem_types[k] << " [" << p.mem_sizes[k] << "] at " << p.mem_offset(k)
              << " init";
            for (u32 i = 0; i < p.mem_sizes[k]; ++i) o << " " << p.mem_init[p.mem_offset(k) + i];
            o << "\n";
        }
        if (p.writes) o << "  writes " << p.writes << "\n";
    }
    for (std::size_t k = 0; k < im.input_names.size(); ++k)
        o << "input " << im.input_names[k] << " t" << im.input_types[k] << "\n";
    for (auto& ir : im.insts) {
        o << "inst " << ir.name << " " << im.procs[ir.proc].name;
        for (auto& s : ir.inputs) {
            if (s.kind == 0) o << " in:" << im.input_names[s.a];
            else o << " reg:" << im.insts[s.a].name << "." << im.procs[im.insts[s.a].proc].reg_names[s.b];
        }
        o << "\n";
    }
    for (auto& out : im.outputs)
        o << "output " << out.name << " " << im.insts[out.inst].name << "."
          << im.procs[im.insts[out.inst].proc].out_names[out.out] << "\n";
    for (auto& s : im.provenance) o << "prov " << s << "\n";
    return o.str();
}

void write_file(const std::string& path, const std::vector<u8>& bytes) {
    std::ofstream f(path, std::ios::binary);
    if (!f) throw Error("cannot write " + path);
    f.write(reinterpret_cast<const char*>(bytes.data()), static_cast<std::streamsize>(bytes.size()));
}

std::vector<u8> read_file(const std::string& path) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw Error("cannot read " + path);
    return std::vector<u8>((std::istreambuf_iterator<char>(f)), std::istreambuf_iterator<char>());
}

}  // namespace strachey
