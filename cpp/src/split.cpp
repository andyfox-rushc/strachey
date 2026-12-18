// split: one process becomes several, each computing some of its registers (see split.hpp).
#include "strachey/split.hpp"

#include <algorithm>
#include <map>
#include <numeric>
#include <sstream>

namespace strachey {

namespace {

// One root item: a register's next value, an output, an assert, an obligation, or all the
// writes to one memory class (they stay together, in statement order).
struct Item {
    enum Kind { Next, Out, Assert, Oblig, Writes } kind;
    u32 index = 0;               // register, output, assert or obligation number; memory class for Writes
    std::vector<char> loc;       // its cone: locals it needs
    std::vector<char> arg;       // arguments it reads
    u32 nloc = 0;
    int mclass = -1;             // the memory class it is bound to, or -1
};

struct Piece {
    std::vector<char> loc, arg;
    u32 nloc = 0, narg = 0;
    std::vector<u32> items;
    int mclass = -1;
};

u32 count(const std::vector<char>& v) { return static_cast<u32>(std::count(v.begin(), v.end(), 1)); }

// how many locals and arguments `it` adds to `p`
std::pair<u32, u32> added(const Piece& p, const Item& it) {
    u32 l = 0, a = 0;
    for (std::size_t j = 0; j < it.loc.size(); ++j) l += it.loc[j] && !p.loc[j];
    for (std::size_t j = 0; j < it.arg.size(); ++j) a += it.arg[j] && !p.arg[j];
    return {l, a};
}

void add(Piece& p, const Item& it, u32 id) {
    for (std::size_t j = 0; j < it.loc.size(); ++j) p.loc[j] |= it.loc[j];
    for (std::size_t j = 0; j < it.arg.size(); ++j) p.arg[j] |= it.arg[j];
    p.nloc = count(p.loc);
    p.narg = count(p.arg);
    p.items.push_back(id);
}

struct Split {   // how one process is cut
    std::vector<Item> items;
    std::vector<Piece> pieces;
    std::vector<int> mem_class;   // memory -> class
};

Split plan(const Image& im, const ProcRec& p, const SplitOptions& o) {
    const Template& tp = im.templates[p.step];
    const u32 N = static_cast<u32>(tp.locals.size()), A = tp.arity;
    const u32 R = static_cast<u32>(p.reg_names.size()), O = static_cast<u32>(p.out_names.size());
    const u32 As = static_cast<u32>(p.assert_names.size()), M = static_cast<u32>(p.mem_names.size());
    const auto& ra = tp.locals[tp.root].atoms;

    // the memory each mrd reads, by its offset
    auto mem_of_offset = [&](u64 off) -> int {
        for (u32 k = 0; k < M; ++k)
            if (atom::int_value(off) == static_cast<i64>(p.mem_offset(k))) return static_cast<int>(k);
        throw Error("split: " + p.name + ": no memory at offset " + std::to_string(atom::int_value(off)));
    };
    std::vector<int> mrd(N, -1);
    for (u32 j = 0; j < N; ++j) {
        const u64 h = tp.locals[j].atoms[0];
        if (j != tp.root && atom::tag(h) == Tag::Pri && atom::pri_op(h) == Op::MRd) mrd[j] = mem_of_offset(tp.locals[j].atoms[1]);
    }

    Split s;
    // memory classes: memories read together by one root atom share a piece
    std::vector<int> uf(M);
    std::iota(uf.begin(), uf.end(), 0);
    auto find = [&](int x) { while (uf[x] != x) x = uf[x] = uf[uf[x]]; return x; };

    auto cone = [&](Item& it, const std::vector<u64>& atoms) {
        it.loc.assign(N, 0);
        it.arg.assign(A, 0);
        std::vector<u32> stack;
        for (u64 a : atoms) {
            if (atom::tag(a) == Tag::Loc) stack.push_back(static_cast<u32>(atom::payload(a)));
            else if (atom::tag(a) == Tag::Arg) it.arg[atom::payload(a)] = 1;
        }
        while (!stack.empty()) {
            const u32 j = stack.back();
            stack.pop_back();
            if (it.loc[j]) continue;
            it.loc[j] = 1;
            for (std::size_t k = 1; k < tp.locals[j].atoms.size(); ++k) {
                const u64 a = tp.locals[j].atoms[k];
                if (atom::tag(a) == Tag::Loc) stack.push_back(static_cast<u32>(atom::payload(a)));
                else if (atom::tag(a) == Tag::Arg) it.arg[atom::payload(a)] = 1;
            }
        }
        it.nloc = count(it.loc);
    };
    auto mems_read = [&](const Item& it) {
        std::vector<int> ms;
        for (u32 j = 0; j < N; ++j)
            if (it.loc[j] && mrd[j] >= 0) ms.push_back(mrd[j]);
        return ms;
    };

    std::size_t at = 1;
    auto one = [&](Item::Kind k, u32 index) {
        Item it{k, index, {}, {}, 0, -1};
        cone(it, {ra[at++]});
        s.items.push_back(std::move(it));
    };
    for (u32 i = 0; i < R; ++i) one(Item::Next, i);
    for (u32 i = 0; i < O; ++i) one(Item::Out, i);
    for (u32 i = 0; i < As; ++i) one(Item::Assert, i);
    for (u32 i = 0; i < p.obligations; ++i) one(Item::Oblig, i);
    // writes, grouped by memory for now
    std::vector<std::vector<u64>> wr(M);
    for (u32 w = 0; w < p.writes; ++w, at += 4) {
        const int k = mem_of_offset(ra[at + 1]);
        wr[k].insert(wr[k].end(), {ra[at], ra[at + 2], ra[at + 3]});
    }
    for (auto& it : s.items) {
        auto ms = mems_read(it);
        for (std::size_t i = 1; i < ms.size(); ++i) uf[find(ms[i])] = find(ms[0]);
    }
    std::vector<Item> wits;
    for (u32 k = 0; k < M; ++k) {
        if (wr[k].empty()) continue;
        Item it{Item::Writes, k, {}, {}, 0, -1};
        cone(it, wr[k]);
        for (int m : mems_read(it)) uf[find(m)] = find(static_cast<int>(k));
        wits.push_back(std::move(it));
    }
    s.mem_class.resize(M);
    for (u32 k = 0; k < M; ++k) s.mem_class[k] = find(static_cast<int>(k));
    for (auto& it : s.items) {
        auto ms = mems_read(it);
        if (!ms.empty()) it.mclass = s.mem_class[ms[0]];
    }
    // one Writes item per class (the classes' writes stay in statement order when built)
    {
        std::map<int, Item> byc;
        for (auto& it : wits) {
            const int c = s.mem_class[it.index];
            auto f = byc.find(c);
            if (f == byc.end()) { it.index = static_cast<u32>(c); it.mclass = c; byc.emplace(c, std::move(it)); }
            else {
                for (u32 j = 0; j < N; ++j) f->second.loc[j] |= it.loc[j];
                for (u32 j = 0; j < A; ++j) f->second.arg[j] |= it.arg[j];
                f->second.nloc = count(f->second.loc);
            }
        }
        for (auto& [c, it] : byc) s.items.push_back(std::move(it));
    }

    // ---- the pieces: one per memory class, holding every item bound to it
    const u32 total = N - 1;   // the root tuple is rebuilt per piece
    u32 largest = 0;
    for (auto& it : s.items) largest = std::max(largest, it.nloc);
    u32 budget = o.max_locals - 1;   // a piece's root tuple is a local too
    if (o.pieces > 1) budget = std::min(budget, std::max(largest, total / o.pieces + total / (8 * o.pieces) + 1));
    auto fresh = [&] { Piece pc; pc.loc.assign(N, 0); pc.arg.assign(A, 0); return pc; };
    std::map<int, u32> piece_of_class;
    for (u32 i = 0; i < s.items.size(); ++i) {
        const int c = s.items[i].mclass;
        if (c < 0) continue;
        auto f = piece_of_class.find(c);
        if (f == piece_of_class.end()) {
            f = piece_of_class.emplace(c, static_cast<u32>(s.pieces.size())).first;
            s.pieces.push_back(fresh());
            s.pieces.back().mclass = c;
        }
        add(s.pieces[f->second], s.items[i], i);
    }
    for (auto& pc : s.pieces) {
        if (pc.nloc + 1 > o.max_locals || pc.narg > o.max_args) {
            std::string ms;
            for (u32 k = 0; k < M; ++k)
                if (s.mem_class[k] == pc.mclass) ms += (ms.empty() ? "" : ", ") + p.mem_names[k];
            throw Error("split: " + p.name + ": the logic that reads or writes " + ms + " needs " +
                        std::to_string(pc.nloc + 1) + " locals and " + std::to_string(pc.narg) +
                        " arguments, more than one piece may have (" + std::to_string(o.max_locals) + ", " +
                        std::to_string(o.max_args) + ")");
        }
    }
    // ---- the other items, largest cone first, each where it adds least
    std::vector<u32> order;
    for (u32 i = 0; i < s.items.size(); ++i)
        if (s.items[i].mclass < 0) order.push_back(i);
    std::stable_sort(order.begin(), order.end(), [&](u32 a, u32 b) { return s.items[a].nloc > s.items[b].nloc; });
    for (u32 i : order) {
        const Item& it = s.items[i];
        int best = -1;
        std::tuple<u32, u32, u32> bk{};
        for (u32 g = 0; g < s.pieces.size(); ++g) {
            auto [l, a] = added(s.pieces[g], it);
            if (s.pieces[g].nloc + l > budget || s.pieces[g].narg + a > o.max_args) continue;
            std::tuple<u32, u32, u32> k{l, a, s.pieces[g].nloc};
            if (best < 0 || k < bk) { best = static_cast<int>(g); bk = k; }
        }
        if (best < 0 || (std::get<0>(bk) == it.nloc && it.nloc > 0 && s.pieces.size() < o.pieces)) {
            if (it.nloc + 1 > o.max_locals || count(it.arg) > o.max_args)
                throw Error("split: " + p.name + ": one root atom alone needs " + std::to_string(it.nloc + 1) +
                            " locals and " + std::to_string(count(it.arg)) + " arguments");
            best = static_cast<int>(s.pieces.size());
            s.pieces.push_back(fresh());
        }
        add(s.pieces[best], it, i);
    }
    // ---- merge pieces while there are more than asked for and two fit together
    while (s.pieces.size() > std::max<u32>(o.pieces, 1)) {
        int ba = -1, bb = -1;
        u32 bu = 0;
        for (u32 a = 0; a < s.pieces.size(); ++a)
            for (u32 b = a + 1; b < s.pieces.size(); ++b) {
                u32 u = 0, g = 0;
                for (u32 j = 0; j < N; ++j) u += s.pieces[a].loc[j] | s.pieces[b].loc[j];
                for (u32 j = 0; j < A; ++j) g += s.pieces[a].arg[j] | s.pieces[b].arg[j];
                if (u + 1 > o.max_locals || g > o.max_args) continue;
                if (ba < 0 || u < bu) { ba = static_cast<int>(a); bb = static_cast<int>(b); bu = u; }
            }
        if (ba < 0) break;
        Piece& pa = s.pieces[ba];
        Piece& pb = s.pieces[bb];
        for (u32 j = 0; j < N; ++j) pa.loc[j] |= pb.loc[j];
        for (u32 j = 0; j < A; ++j) pa.arg[j] |= pb.arg[j];
        pa.nloc = count(pa.loc);
        pa.narg = count(pa.arg);
        pa.items.insert(pa.items.end(), pb.items.begin(), pb.items.end());
        if (pa.mclass < 0) pa.mclass = pb.mclass;
        else if (pb.mclass >= 0) pa.mclass = -2;   // holds several classes; the items record which
        s.pieces.erase(s.pieces.begin() + bb);
    }
    // a piece that ended up empty (possible only for a process with no root items) is dropped
    s.pieces.erase(std::remove_if(s.pieces.begin(), s.pieces.end(), [](const Piece& pc) { return pc.items.empty(); }),
                   s.pieces.end());
    for (auto& pc : s.pieces) std::sort(pc.items.begin(), pc.items.end());
    return s;
}

bool over(const Image& im, const ProcRec& p, const SplitOptions& o) {
    const Template& tp = im.templates[p.step];
    return tp.locals.size() > o.max_locals || tp.arity > o.max_args;
}

}  // namespace

bool fits(const Image& im, const SplitOptions& o) {
    for (auto& p : im.procs)
        if (over(im, p, o)) return false;
    return true;
}

SplitResult split(const Image& im, const SplitOptions& o) {
    SplitResult res;
    std::ostringstream rep;
    const u32 NP = static_cast<u32>(im.procs.size());
    std::vector<Split> plans(NP);
    std::vector<bool> cut(NP, false);
    for (u32 q = 0; q < NP; ++q) {
        const ProcRec& p = im.procs[q];
        if (!o.force && !over(im, p, o) && o.pieces <= 1) continue;
        plans[q] = plan(im, p, o);
        if (plans[q].pieces.size() > 1) cut[q] = true;
    }
    if (std::none_of(cut.begin(), cut.end(), [](bool b) { return b; })) {
        res.image = im;
        return res;
    }

    Image out;
    out.types = im.types;
    out.tables = im.tables;
    out.table_words = im.table_words;
    out.system = im.system;
    out.input_names = im.input_names;
    out.input_types = im.input_types;
    out.provenance = im.provenance;

    // per process: its new process ids, and where each register and output went
    struct Where { u32 piece = 0, index = 0; };
    std::vector<std::vector<u32>> newproc(NP);
    std::vector<std::vector<Where>> regw(NP), outw(NP);
    // per split process and piece: the arguments after its own registers (original arg indices)
    std::vector<std::vector<std::vector<u32>>> extra(NP);

    for (u32 q = 0; q < NP; ++q) {
        const ProcRec& p = im.procs[q];
        const Template& tp = im.templates[p.step];
        if (!cut[q]) {
            ProcRec np = p;
            np.step = static_cast<u32>(out.templates.size());
            out.templates.push_back(tp);
            newproc[q] = {static_cast<u32>(out.procs.size())};
            out.procs.push_back(std::move(np));
            regw[q].resize(p.reg_names.size());
            for (u32 i = 0; i < regw[q].size(); ++i) regw[q][i] = {0, i};
            outw[q].resize(p.out_names.size());
            for (u32 i = 0; i < outw[q].size(); ++i) outw[q][i] = {0, i};
            extra[q] = {{}};
            continue;
        }
        const Split& s = plans[q];
        const u32 R = static_cast<u32>(p.reg_names.size()), N = static_cast<u32>(tp.locals.size());
        const u32 G = static_cast<u32>(s.pieces.size());
        regw[q].resize(R);
        outw[q].resize(p.out_names.size());
        extra[q].resize(G);
        // first pass: where each register and output goes
        for (u32 g = 0; g < G; ++g) {
            u32 nr = 0, no = 0;
            for (u32 i : s.pieces[g].items) {
                const Item& it = s.items[i];
                if (it.kind == Item::Next) regw[q][it.index] = {g, nr++};
                if (it.kind == Item::Out) outw[q][it.index] = {g, no++};
            }
        }
        const auto& ra = tp.locals[tp.root].atoms;
        const u32 O = static_cast<u32>(p.out_names.size()), As = static_cast<u32>(p.assert_names.size());
        rep << p.name << ": " << N << " locals -> " << G << " pieces of";
        u32 sum = 0;
        for (u32 g = 0; g < G; ++g) {
            const Piece& pc = s.pieces[g];
            ProcRec np;
            np.name = p.name + "#" + std::to_string(g);
            // own registers, then the other arguments it reads: inputs and other pieces' registers
            std::vector<u32> own;
            for (u32 i : pc.items)
                if (s.items[i].kind == Item::Next) own.push_back(s.items[i].index);
            std::vector<i64> argmap(tp.arity, -1);
            for (u32 r = 0; r < own.size(); ++r) argmap[own[r]] = r;
            u32 na = static_cast<u32>(own.size());
            for (u32 a = 0; a < tp.arity; ++a)
                if (pc.arg[a] && argmap[a] < 0) { argmap[a] = na++; extra[q][g].push_back(a); }
            for (u32 r : own) {
                np.reg_names.push_back(p.reg_names[r]);
                np.reg_types.push_back(p.reg_types[r]);
                np.init.push_back(p.init[r]);
            }
            for (u32 a : extra[q][g]) {
                if (a < R) { np.in_names.push_back(p.reg_names[a]); np.in_types.push_back(p.reg_types[a]); }
                else { np.in_names.push_back(p.in_names[a - R]); np.in_types.push_back(p.in_types[a - R]); }
            }
            // memories: those of the classes its write or read items are bound to
            std::vector<char> holds(p.mem_names.size(), 0);
            for (u32 i : pc.items)
                if (s.items[i].mclass >= 0)
                    for (u32 k = 0; k < p.mem_names.size(); ++k)
                        if (s.mem_class[k] == s.items[i].mclass) holds[k] = 1;
            if (g == 0)   // a memory nothing reads or writes stays with the first piece
                for (u32 k = 0; k < p.mem_names.size(); ++k) {
                    bool used = false;
                    for (auto& pp : s.pieces)
                        for (u32 i : pp.items) used |= s.items[i].mclass == s.mem_class[k];
                    if (!used) holds[k] = 1;
                }
            std::map<i64, i64> offmap;
            for (u32 k = 0; k < p.mem_names.size(); ++k) {
                if (!holds[k]) continue;
                offmap[p.mem_offset(k)] = static_cast<i64>(np.mem_init.size());
                np.mem_names.push_back(p.mem_names[k]);
                np.mem_types.push_back(p.mem_types[k]);
                np.mem_sizes.push_back(p.mem_sizes[k]);
                const u32 b = p.mem_offset(k);
                np.mem_init.insert(np.mem_init.end(), p.mem_init.begin() + b, p.mem_init.begin() + b + p.mem_sizes[k]);
            }
            // the template: the piece's locals in their original order
            Template nt;
            nt.name = tp.name + "#" + std::to_string(g);
            nt.arity = na;
            std::vector<i64> locmap(N, -1);
            auto remap = [&](u64 a) -> u64 {
                if (atom::tag(a) == Tag::Loc) return atom::make(Tag::Loc, static_cast<u64>(locmap.at(atom::payload(a))));
                if (atom::tag(a) == Tag::Arg) return atom::make(Tag::Arg, static_cast<u64>(argmap.at(atom::payload(a))));
                return a;
            };
            auto reoff = [&](u64 a) { return atom::integer(offmap.at(atom::int_value(a))); };
            for (u32 j = 0; j < N; ++j) {
                if (!pc.loc[j] || j == tp.root) continue;
                TNode n = tp.locals[j];
                const bool is_mrd = atom::tag(n.atoms[0]) == Tag::Pri && atom::pri_op(n.atoms[0]) == Op::MRd;
                for (std::size_t k = 1; k < n.atoms.size(); ++k)
                    n.atoms[k] = (is_mrd && k == 1) ? reoff(n.atoms[k]) : remap(n.atoms[k]);
                locmap[j] = static_cast<i64>(nt.locals.size());
                nt.locals.push_back(std::move(n));
            }
            TNode root;
            root.atoms.push_back(0);
            auto put = [&](Item::Kind k, std::size_t base) {
                for (u32 i : pc.items)
                    if (s.items[i].kind == k) {
                        root.atoms.push_back(remap(ra[base + s.items[i].index]));
                        if (k == Item::Assert) np.assert_names.push_back(p.assert_names[s.items[i].index]);
                        if (k == Item::Out) { np.out_names.push_back(p.out_names[s.items[i].index]); np.out_types.push_back(p.out_types[s.items[i].index]); }
                        if (k == Item::Oblig) ++np.obligations;
                    }
            };
            put(Item::Next, 1);
            put(Item::Out, 1 + R);
            put(Item::Assert, 1 + R + O);
            put(Item::Oblig, 1 + R + O + As);
            // writes to the memories it holds, in statement order
            for (u32 w = 0; w < p.writes; ++w) {
                const std::size_t b = 1 + R + O + As + p.obligations + 4 * static_cast<std::size_t>(w);
                if (!offmap.count(atom::int_value(ra[b + 1]))) continue;
                root.atoms.insert(root.atoms.end(), {remap(ra[b]), reoff(ra[b + 1]), remap(ra[b + 2]), remap(ra[b + 3])});
                ++np.writes;
            }
            root.atoms[0] = atom::make(Tag::Con, root.atoms.size() - 1);
            nt.root = static_cast<u32>(nt.locals.size());
            nt.locals.push_back(std::move(root));
            rep << (g ? ", " : " ") << nt.locals.size();
            sum += static_cast<u32>(nt.locals.size());
            np.step = static_cast<u32>(out.templates.size());
            out.templates.push_back(std::move(nt));
            newproc[q].push_back(static_cast<u32>(out.procs.size()));
            out.procs.push_back(std::move(np));
        }
        rep << " (" << sum << " in all)\n";
    }

    // instances: a split process's instance becomes one instance per piece, in its place
    const u32 NI = static_cast<u32>(im.insts.size());
    std::vector<u32> first(NI);
    for (u32 u = 0, n = 0; u < NI; ++u) {
        first[u] = n;
        n += static_cast<u32>(newproc[im.insts[u].proc].size());
    }
    auto source = [&](const SourceRec& sr) -> SourceRec {
        if (sr.kind == 0) return sr;
        const u32 q = im.insts[sr.a].proc;
        const Where w = regw[q][sr.b];
        return {1, first[sr.a] + w.piece, w.index};
    };
    for (u32 u = 0; u < NI; ++u) {
        const InstRec& ir = im.insts[u];
        const u32 q = ir.proc;
        const u32 R = static_cast<u32>(im.procs[q].reg_names.size());
        for (u32 g = 0; g < newproc[q].size(); ++g) {
            InstRec ni;
            ni.name = cut[q] ? ir.name + "#" + std::to_string(g) : ir.name;
            ni.proc = newproc[q][g];
            if (!cut[q]) {
                for (auto& sr : ir.inputs) ni.inputs.push_back(source(sr));
            } else {
                for (u32 a : extra[q][g])
                    ni.inputs.push_back(a < R ? SourceRec{1, first[u] + regw[q][a].piece, regw[q][a].index}
                                              : source(ir.inputs[a - R]));
            }
            out.insts.push_back(std::move(ni));
        }
    }
    for (auto& oc : im.outputs) {
        const Where w = outw[im.insts[oc.inst].proc][oc.out];
        out.outputs.push_back({oc.name, first[oc.inst] + w.piece, w.index});
    }
    std::string r = rep.str(), pv = r;
    if (!pv.empty()) pv.pop_back();
    std::replace(pv.begin(), pv.end(), '\n', ';');
    out.provenance.push_back("split: " + pv);
    verify(out);
    res.image = std::move(out);
    res.report = r;
    res.changed = true;
    return res;
}

}  // namespace strachey
