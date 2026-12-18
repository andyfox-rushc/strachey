// tabulate: cones of nodes over small finite domains become table reads (tabulate.hpp).
#include "strachey/tabulate.hpp"

#include <algorithm>
#include <map>
#include <optional>
#include <set>
#include <sstream>

namespace strachey {

using sg::Node;
using sg::NodeKind;
using sg::Proc;

namespace {

Type tint(i64 lo, i64 hi) {
    Type t;
    t.kind = Kind::Int;
    t.lo = lo;
    t.hi = hi;
    return t;
}

bool pow2(u64 c) { return c && !(c & (c - 1)); }

// the engine's cycles for a node (fast operators finish in one; see strachey_core.v)
unsigned cycles(const Node& n) {
    if (n.kind != NodeKind::Op) return 0;
    switch (n.op) {
    case Op::Mul: return 6;
    case Op::MMul: case Op::Div: case Op::Mod: return 40;
    case Op::Wrap: return 3;
    case Op::Tbl: case Op::MRd: return 3;
    default: return 1;
    }
}

struct Tab {
    int node = -1;                 // the node replaced
    std::vector<int> leaves;       // in index order (most significant first)
    std::vector<int> bound;        // Curtis: the bound set (empty: one table over all leaves)
    std::vector<i64> words;        // the one table, or g
    std::vector<i64> hwords;       // Curtis: h, scaled by |B|
    u64 mu = 0;
    bool constant = false;         // every word is the same: the cone is a constant
    unsigned cone_cycles = 0;
    std::size_t cone_nodes = 0;
};

class Tabulator {
public:
    Tabulator(const Proc& p, const TabulateOptions& o) : p_(p), o_(o), n_(static_cast<int>(p.nodes.size())) {}

    Proc run(u64& budget, std::ostringstream& rep) {
        const u64 budget0 = budget;   // given back if the process stays as it was
        supports();
        // uses: by another node, or by the root tuple
        std::vector<std::vector<int>> users(n_);
        std::vector<bool> rooted(n_, false);
        for (int i = 0; i < n_; ++i)
            for (int a : p_.nodes[i].args) users[a].push_back(i);
        for (auto& [r, e] : p_.next) rooted[e] = true;
        for (auto& [_, e] : p_.outs) rooted[e] = true;
        for (auto& [_, e] : p_.asserts) rooted[e] = true;
        for (int e : p_.assumes) rooted[e] = true;
        for (auto& w : p_.writes) rooted[w.en] = rooted[w.addr] = rooted[w.val] = true;
        // candidates: the tops of tabulable regions, largest first
        std::vector<int> work;
        for (int i = 0; i < n_; ++i) {
            if (!candidate(i)) continue;
            bool top = rooted[i];
            for (int u : users[i]) top = top || !candidate(u);
            if (top) work.push_back(i);
        }
        // the largest cones first, so that the smaller ones can share their indexes
        std::vector<unsigned> cc(n_, 0);
        for (int i : work)
            for (int j : cone(i)) cc[i] += cycles(p_.nodes[j]);
        std::stable_sort(work.begin(), work.end(), [&](int a, int b) { return cc[a] < cc[b]; });
        std::set<int> seen(work.begin(), work.end());
        std::vector<Tab> tabs;
        while (!work.empty()) {
            const int i = work.back();
            work.pop_back();
            std::optional<Tab> t = realise(i, budget);
            if (t) {
                if (!t->constant) budget -= t->words.size() + t->hwords.size();
                if (t->bound.empty()) built_.insert(t->leaves);
                else {
                    built_.insert(t->bound);
                    built_.insert(std::vector<int>(t->leaves.begin() + static_cast<long>(t->bound.size()), t->leaves.end()));
                }
                tabs.push_back(std::move(*t));
                continue;
            }
            for (int a : p_.nodes[i].args)   // too big or not worth it: try the operands
                if (candidate(a) && seen.insert(a).second) work.push_back(a);
        }
        if (tabs.empty()) return p_;
        std::sort(tabs.begin(), tabs.end(), [](const Tab& a, const Tab& b) { return a.node < b.node; });
        Proc q = rebuild(tabs);
        Proc r = sg::prune(q);
        unsigned before = 0, after = 0;
        for (auto& n : p_.nodes) before += cycles(n);
        for (auto& n : r.nodes) after += cycles(n);
        if (after >= before) {   // no better as a whole (cones shared with the rest stay)
            budget = budget0;
            rep << "proc " << p_.name << ": " << tabs.size() << " cone" << (tabs.size() == 1 ? "" : "s")
                << " could become tables, but not with fewer cycles (about " << before << " -> " << after
                << "): left as it is\n";
            return p_;
        }
        rep << "proc " << p_.name << ": " << tabs.size() << " table read" << (tabs.size() == 1 ? "" : "s") << ", "
            << count_ops(p_) << " -> " << count_ops(r) << " nodes, about " << before << " -> " << after << " cycles\n";
        for (auto& t : tabs) {
            rep << "  %" << t.node << " (" << t.cone_nodes << " nodes) over";
            for (int l : t.leaves) rep << " " << leaf_name(l);
            if (t.constant) rep << ": the constant " << t.words[0] << "\n";
            else if (t.bound.empty()) rep << ": " << t.words.size() << " words\n";
            else {
                rep << ": Curtis, bound set {";
                for (std::size_t k = 0; k < t.bound.size(); ++k) rep << (k ? ", " : "") << leaf_name(t.bound[k]);
                rep << "}, column multiplicity " << t.mu << ", " << t.hwords.size() << " + " << t.words.size()
                    << " words\n";
            }
        }
        return r;
    }

private:
    const Proc& p_;
    const TabulateOptions& o_;
    const int n_;
    std::vector<std::optional<std::vector<int>>> supp_;   // leaves a node depends on, if few
    std::vector<u64> dom_;                                  // their joint domain size
    std::set<std::vector<int>> built_;                      // the indexes already made
    mutable u64 work_ = 0;                                  // node evaluations so far
    static constexpr u64 kWork = u64(1) << 28;              // and the most per process

    static std::size_t count_ops(const Proc& p) {
        std::size_t c = 0;
        for (auto& n : p.nodes) c += n.kind == NodeKind::Op;
        return c;
    }

    std::string leaf_name(int l) const {
        const Node& n = p_.nodes[l];
        return n.name.empty() ? "%" + std::to_string(l) : n.name;
    }

    bool leaf(int i) const {
        const Node& n = p_.nodes[i];
        return n.kind == NodeKind::Input || n.kind == NodeKind::Reg ||
               (n.kind == NodeKind::Op && (n.op == Op::MRd || n.op == Op::Narrow));
    }

    bool candidate(int i) const {
        return p_.nodes[i].kind == NodeKind::Op && !leaf(i) && supp_[i] && !supp_[i]->empty();
    }

    void supports() {
        supp_.assign(n_, std::nullopt);
        dom_.assign(n_, 0);
        for (int i = 0; i < n_; ++i) {
            const Node& n = p_.nodes[i];
            if (n.kind == NodeKind::Const) { supp_[i] = std::vector<int>{}; dom_[i] = 1; continue; }
            if (leaf(i)) {
                const u64 c = n.type.card();
                if (c <= o_.enumerate) { supp_[i] = std::vector<int>{i}; dom_[i] = c; }
                continue;
            }
            std::set<int> s;
            bool ok = true;
            for (int a : n.args) {
                if (!supp_[a]) { ok = false; break; }
                s.insert(supp_[a]->begin(), supp_[a]->end());
            }
            if (!ok || s.size() > o_.max_leaves) continue;
            u64 d = 1;
            for (int l : s) {
                d *= p_.nodes[l].type.card();
                if (d > o_.enumerate) { ok = false; break; }
            }
            if (!ok) continue;
            supp_[i] = std::vector<int>(s.begin(), s.end());
            dom_[i] = d;
        }
    }

    std::vector<int> cone(int i) const {   // the non-leaf nodes under i (i included), in order
        std::vector<bool> in(n_, false);
        in[i] = true;
        std::vector<int> c;
        for (int j = i; j >= 0; --j) {
            if (!in[j]) continue;
            c.push_back(j);
            for (int a : p_.nodes[j].args)
                if (!leaf(a) && p_.nodes[a].kind == NodeKind::Op) in[a] = true;
        }
        std::reverse(c.begin(), c.end());
        return c;
    }


    // the cone's truth table over the leaves `ls` (in index order, the last varying fastest),
    // with the cone compiled once into slots: the leaves, then the cone's nodes
    std::vector<i64> truth(const std::vector<int>& c, const std::vector<int>& ls) const {
        struct Ins { Op op; const Type* t; int a[3]; i64 k[3]; };
        std::map<int, int> slot;
        for (std::size_t k = 0; k < ls.size(); ++k) slot[ls[k]] = static_cast<int>(k);
        std::vector<Ins> prog;
        for (int j : c) {
            const Node& n = p_.nodes[j];
            Ins in{n.op, &n.type, {-1, -1, -1}, {0, 0, 0}};
            for (std::size_t k = 0; k < n.args.size(); ++k) {
                const Node& a = p_.nodes[n.args[k]];
                if (a.kind == NodeKind::Const) in.k[k] = a.value;
                else in.a[k] = slot.at(n.args[k]);
            }
            slot[j] = static_cast<int>(ls.size() + prog.size());
            prog.push_back(in);
        }
        u64 dom = 1;
        for (int l : ls) dom *= p_.nodes[l].type.card();
        work_ += dom * prog.size();
        std::vector<i64> v(ls.size() + prog.size(), 0), tt;
        tt.reserve(dom);
        std::vector<u64> d(ls.size(), 0);
        for (u64 q = 0; q < dom; ++q) {
            for (std::size_t k = 0; k < ls.size(); ++k) v[k] = p_.nodes[ls[k]].type.lo + static_cast<i64>(d[k]);
            for (std::size_t s = 0; s < prog.size(); ++s) {
                const Ins& in = prog[s];
                i64 x[3];
                for (int k = 0; k < 3; ++k) x[k] = in.a[k] >= 0 ? v[in.a[k]] : in.k[k];
                i64 r = in.op == Op::Tbl ? p_.tables.at(static_cast<std::size_t>(x[0])).init.at(static_cast<std::size_t>(x[1]))
                                         : apply(in.op, *in.t, x[0], x[1], x[2]);
                if (!in.t->contains(r)) throw Error("value outside its type");
                v[ls.size() + s] = r;
            }
            tt.push_back(v.back());
            for (std::size_t k = ls.size(); k-- > 0;) {   // the next point, mixed radix
                if (++d[k] < p_.nodes[ls[k]].type.card()) break;
                d[k] = 0;
            }
        }
        return tt;
    }

    // index order: a leaf whose size is not a power of two goes first (never a multiplier)
    std::vector<int> order(std::vector<int> ls) const {
        std::stable_sort(ls.begin(), ls.end(), [&](int a, int b) {
            return !pow2(p_.nodes[a].type.card()) && pow2(p_.nodes[b].type.card());
        });
        return ls;
    }

    // the cycles of an index over ls (doublings for powers of two, else a multiply); an index
    // another table already uses costs nothing more
    unsigned index_cycles(const std::vector<int>& ls) const {
        if (built_.count(ls)) return 0;
        unsigned c = 0;
        for (std::size_t k = 0; k < ls.size(); ++k) {
            const u64 card = p_.nodes[ls[k]].type.card();
            if (p_.nodes[ls[k]].type.lo != 0) c += 1;
            if (k == 0) continue;
            if (pow2(card)) { for (u64 m = card; m > 1; m >>= 1) ++c; }
            else c += 6;
            c += 1;
        }
        return c;
    }

    // the offsets into a truth table over `all` of every assignment of `part`, in part's order
    std::vector<u64> offsets(const std::vector<int>& all, const std::vector<int>& part) const {
        std::map<int, u64> stride;
        u64 s = 1;
        for (std::size_t k = all.size(); k-- > 0;) { stride[all[k]] = s; s *= p_.nodes[all[k]].type.card(); }
        std::vector<u64> off{0};
        for (int l : part) {   // part's last leaf varies fastest
            std::vector<u64> nx;
            for (u64 o : off)
                for (u64 dgt = 0; dgt < p_.nodes[l].type.card(); ++dgt) nx.push_back(o + dgt * stride[l]);
            off = std::move(nx);
        }
        return off;
    }

    std::optional<Tab> realise(int i, u64 budget) const {
        Tab t;
        t.node = i;
        const std::vector<int> c = cone(i);
        t.cone_nodes = c.size();
        for (int j : c) t.cone_cycles += cycles(p_.nodes[j]);
        const std::vector<int>& S = *supp_[i];
        try {
            if (dom_[i] <= o_.max_words) {   // one table over all the leaves
                t.leaves = order(S);
                // a constant needs no table: evaluate first, then judge the cost
                if (dom_[i] > budget || work_ > kWork) return std::nullopt;
                t.words = truth(c, t.leaves);
                t.constant = std::all_of(t.words.begin(), t.words.end(), [&](i64 w) { return w == t.words[0]; });
                if (!t.constant && t.cone_cycles <= index_cycles(t.leaves) + 3) return std::nullopt;
                return t;
            }
            // Curtis: the bound set A with the smallest tables (|A| + μ·|B|), from one truth table
            if (S.size() < 2 || t.cone_cycles <= 3 + 1 + 3 || work_ + dom_[i] * c.size() > kWork) return std::nullopt;
            const std::vector<int> all = order(S);
            const std::vector<i64> tt = truth(c, all);
            std::optional<Tab> best;
            for (unsigned mask = 1; mask + 1 < (1u << S.size()); ++mask) {
                std::vector<int> A, Bs;
                u64 ca = 1, cb = 1;
                for (std::size_t k = 0; k < S.size(); ++k) {
                    const u64 card = p_.nodes[S[k]].type.card();
                    if (mask >> k & 1) { A.push_back(S[k]); ca *= card; }
                    else { Bs.push_back(S[k]); cb *= card; }
                }
                if (ca > o_.max_words || cb > o_.max_words) continue;
                A = order(A);
                Bs = order(Bs);
                const std::vector<u64> oa = offsets(all, A), ob = offsets(all, Bs);
                // the partition matrix, column by column (one column per value of A)
                std::map<std::vector<i64>, u64> cls;
                std::vector<std::vector<i64>> cols;
                std::vector<i64> h;
                bool too_many = false;
                for (u64 a : oa) {
                    std::vector<i64> col;
                    col.reserve(ob.size());
                    for (u64 b : ob) col.push_back(tt[a + b]);
                    auto [it, fresh] = cls.emplace(col, cls.size());
                    if (fresh) {
                        cols.push_back(std::move(col));
                        if (cols.size() * cb > o_.max_words) { too_many = true; break; }
                    }
                    h.push_back(static_cast<i64>(it->second * cb));
                }
                if (too_many) continue;
                const u64 words = h.size() + cols.size() * cb;
                if (words > budget || (best && words >= best->words.size() + best->hwords.size())) continue;
                Tab u = t;
                u.bound = A;
                u.leaves = A;
                u.leaves.insert(u.leaves.end(), Bs.begin(), Bs.end());
                u.hwords = std::move(h);
                u.mu = cols.size();
                for (auto& col : cols) u.words.insert(u.words.end(), col.begin(), col.end());
                best = std::move(u);
            }
            if (!best) return std::nullopt;
            std::vector<int> B(best->leaves.begin() + static_cast<long>(best->bound.size()), best->leaves.end());
            if (best->mu == 1) {   // every column is the same: the cone does not depend on A at all
                best->leaves = B;
                best->bound.clear();
                best->hwords.clear();
                best->constant = std::all_of(best->words.begin(), best->words.end(),
                                             [&](i64 w) { return w == best->words[0]; });
                if (!best->constant && best->cone_cycles <= index_cycles(B) + 3) return std::nullopt;
                return best;
            }
            if (best->cone_cycles <= index_cycles(best->bound) + index_cycles(B) + 3 + 1 + 3) return std::nullopt;
            return best;
        } catch (const Error&) {   // some point of the domain has no value (it fails): keep the cone
            return std::nullopt;
        }
    }

    Proc rebuild(const std::vector<Tab>& tabs) const {
        Proc q;
        q.name = p_.name;
        q.mems = p_.mems;
        q.tables = p_.tables;
        std::vector<int> map(n_, -1);
        std::map<std::vector<int>, int> index_memo;
        auto cnst = [&](i64 v) {
            Node c;
            c.kind = NodeKind::Const;
            c.type = tint(v, v);
            c.value = v;
            return q.add(c);
        };
        auto op = [&](Op o, std::vector<int> args, Type t) {
            Node n;
            n.kind = NodeKind::Op;
            n.op = o;
            n.args = std::move(args);
            n.type = t;
            return q.add(n);
        };
        auto index = [&](const std::vector<int>& ls) -> std::pair<int, u64> {   // node, size
            u64 size = 1;
            for (int l : ls) size *= p_.nodes[l].type.card();
            auto it = index_memo.find(ls);
            if (it != index_memo.end()) return {it->second, size};
            int acc = -1;
            u64 hi = 0;   // acc's range is 0..hi
            for (int l : ls) {
                const Type& lt = p_.nodes[l].type;
                const u64 card = lt.card();
                int d = map[l];
                // a Bool, enum or Mod leaf is used as it is: operators see carrier values only
                if (lt.lo != 0) d = op(Op::Sub, {d, cnst(lt.lo)}, tint(0, lt.hi - lt.lo));
                if (acc < 0) { acc = d; hi = card - 1; continue; }
                if (pow2(card)) {
                    for (u64 m = card; m > 1; m >>= 1) { acc = op(Op::Add, {acc, acc}, tint(0, i64(2 * hi))); hi *= 2; }
                } else {
                    acc = op(Op::Mul, {acc, cnst(i64(card))}, tint(0, i64(hi * card)));
                    hi *= card;
                }
                acc = op(Op::Add, {acc, d}, tint(0, i64(hi + card - 1)));
                hi += card - 1;
            }
            index_memo[ls] = acc;
            return {acc, size};
        };
        auto table = [&](const std::string& name, const Type& t, const std::vector<i64>& w) {
            sg::Mem m;
            m.name = name;
            m.type = t;
            m.init = w;
            q.tables.push_back(m);
            return static_cast<i64>(q.tables.size() - 1);
        };
        std::size_t next_tab = 0;
        for (int i = 0; i < n_; ++i) {
            if (next_tab < tabs.size() && tabs[next_tab].node == i) {
                const Tab& t = tabs[next_tab++];
                const Type& rt = p_.nodes[i].type;
                const std::string nm = "_tab" + std::to_string(i);
                if (t.constant) {
                    Node c;
                    c.kind = NodeKind::Const;
                    c.type = rt;
                    c.value = t.words[0];
                    map[i] = q.add(c);
                } else if (t.bound.empty()) {
                    auto [ix, size] = index(t.leaves);
                    const i64 k = table(nm, rt, t.words);
                    map[i] = op(Op::Tbl, {cnst(k), ix}, rt);
                } else {
                    std::vector<int> B(t.leaves.begin() + static_cast<long>(t.bound.size()), t.leaves.end());
                    auto [ia, sa] = index(t.bound);
                    auto [ib, sb] = index(B);
                    const i64 hmax = static_cast<i64>((t.mu - 1) * sb);
                    const i64 kh = table(nm + "_h", tint(0, hmax), t.hwords);
                    const int h = op(Op::Tbl, {cnst(kh), ia}, tint(0, hmax));
                    const int g_ix = op(Op::Add, {h, ib}, tint(0, hmax + static_cast<i64>(sb) - 1));
                    const i64 kg = table(nm + "_g", rt, t.words);
                    map[i] = op(Op::Tbl, {cnst(kg), g_ix}, rt);
                }
                continue;
            }
            Node n = p_.nodes[i];
            for (int& a : n.args) a = map[a];
            map[i] = q.add(n);
            if (n.kind == NodeKind::Input) q.inputs.push_back(map[i]);
            if (n.kind == NodeKind::Reg) q.regs.push_back(map[i]);
        }
        for (auto& [r, e] : p_.next) q.next[map[r]] = map[e];
        for (auto& [nm, e] : p_.outs) q.outs.emplace_back(nm, map[e]);
        for (auto& [nm, e] : p_.asserts) q.asserts.emplace_back(nm, map[e]);
        for (int e : p_.assumes) q.assumes.push_back(map[e]);
        for (auto w : p_.writes) {
            w.en = map[w.en]; w.addr = map[w.addr]; w.val = map[w.val];
            q.writes.push_back(w);
        }
        return q;
    }
};

}  // namespace

TabulateResult tabulate(const sg::Design& d, const TabulateOptions& o) {
    TabulateResult r;
    r.design = d;
    u64 budget = o.budget;
    std::ostringstream rep;
    for (auto& p : r.design.procs) {
        Tabulator t(p, o);
        p = t.run(budget, rep);
    }
    rep << "table words: " << (o.budget - budget) << " of " << o.budget << "\n";
    r.report = rep.str();
    sg::validate(r.design);
    return r;
}

sg::Design miter(const Proc& p, const Proc& q, const std::map<std::size_t, std::vector<i64>>& decoders) {
    if (p.inputs.size() != q.inputs.size() || p.regs.size() != q.regs.size() || p.outs.size() != q.outs.size())
        throw Error("miter: " + p.name + " and " + q.name + " have different ports");
    Proc m;
    m.name = p.name + "_miter";
    m.mems = p.mems;
    m.tables = p.tables;
    std::vector<int> mp(p.nodes.size()), mq(q.nodes.size());
    // inputs (shared) and registers first (W1)
    for (std::size_t k = 0; k < p.inputs.size(); ++k) {
        mp[p.inputs[k]] = mq[q.inputs[k]] = m.add(p.nodes[p.inputs[k]]);
        m.inputs.push_back(mp[p.inputs[k]]);
    }
    for (int r : p.regs) { mp[r] = m.add(p.nodes[r]); m.regs.push_back(mp[r]); }
    for (int r : q.regs) {
        Node n = q.nodes[r];
        n.name = "q_" + n.name;
        mq[r] = m.add(n);
        m.regs.push_back(mq[r]);
    }
    auto copy = [&](const Proc& s, std::vector<int>& mm, i64 table_shift) {
        for (std::size_t i = 0; i < s.nodes.size(); ++i) {
            const Node& n0 = s.nodes[i];
            if (n0.kind == NodeKind::Input || n0.kind == NodeKind::Reg) continue;
            Node n = n0;
            for (int& a : n.args) a = mm[a];
            if (n.kind == NodeKind::Op && n.op == Op::Tbl && table_shift) {   // the table's index, renumbered
                Node c = m.nodes[n.args[0]];
                c.value += table_shift;
                c.type = tint(c.value, c.value);
                n.args[0] = m.add(c);
            }
            mm[i] = m.add(n);
        }
    };
    if (!q.mems.empty()) throw Error("miter: processes with memories are not supported");
    copy(p, mp, 0);
    const i64 shift = static_cast<i64>(m.tables.size());
    m.tables.insert(m.tables.end(), q.tables.begin(), q.tables.end());
    copy(q, mq, shift);
    Type tb;   // Bool
    auto eq = [&](int a, int b) {
        Node n;
        n.kind = NodeKind::Op;
        n.op = Op::Eq;
        n.args = {a, b};
        n.type = tb;
        return m.add(n);
    };
    for (std::size_t k = 0; k < p.regs.size(); ++k) {
        m.next[mp[p.regs[k]]] = mp[p.next_of(p.regs[k])];
        m.next[mq[q.regs[k]]] = mq[q.next_of(q.regs[k])];
        int qv = mq[q.regs[k]];
        auto dk = decoders.find(k);
        if (dk != decoders.end()) {   // an encoded register: compare its decoded symbol
            sg::Mem t;
            t.name = "_miter_dec" + std::to_string(k);
            t.type = p.nodes[p.regs[k]].type;
            t.init = dk->second;
            m.tables.push_back(t);
            const i64 ti = static_cast<i64>(m.tables.size() - 1);
            Node c;
            c.kind = NodeKind::Const;
            c.type = tint(ti, ti);
            c.value = ti;
            Node rd;
            rd.kind = NodeKind::Op;
            rd.op = Op::Tbl;
            rd.args = {m.add(c), qv};
            rd.type = t.type;
            qv = m.add(rd);
        }
        m.asserts.emplace_back("same_" + p.nodes[p.regs[k]].name, eq(mp[p.regs[k]], qv));
    }
    for (std::size_t k = 0; k < p.outs.size(); ++k) {
        m.outs.emplace_back(p.outs[k].first, mp[p.outs[k].second]);
        m.asserts.emplace_back("same_out_" + p.outs[k].first, eq(mp[p.outs[k].second], mq[q.outs[k].second]));
    }
    for (int e : p.assumes) m.assumes.push_back(mp[e]);
    for (auto& [nm, e] : p.asserts) m.asserts.emplace_back(nm, mp[e]);
    for (auto& [nm, e] : q.asserts) m.asserts.emplace_back("q_" + nm, mq[e]);
    sg::Design d;
    d.procs.push_back(m);
    d.system.name = m.name + "_sys";
    for (int i : m.inputs) d.system.inputs.emplace_back(m.nodes[i].name, m.nodes[i].type);
    d.system.insts.emplace_back("u", m.name);
    for (int i : m.inputs) d.system.bind("u", m.nodes[i].name, sg::Source{true, m.nodes[i].name, ""});
    for (auto& [nm, _] : m.outs) d.system.outputs.emplace_back(nm, "u", nm);
    sg::validate(d);
    return d;
}

}  // namespace strachey
