// ranges: range recovery and re-representation (see ranges.hpp).
#include "strachey/ranges.hpp"

#include <algorithm>
#include <set>
#include <sstream>

namespace strachey {

using namespace sg;

namespace {

using i128 = __int128;

Type tint(i64 lo, i64 hi) {
    Type t;
    t.kind = Kind::Int;
    t.lo = lo;
    t.hi = hi;
    return t;
}

// An abstract value: a finite set (fin, s sorted and unique), or the interval lo..hi.
struct AV {
    bool fin = true;
    std::vector<i64> s;
    i64 lo = 0, hi = -1;

    bool operator==(const AV& o) const { return fin == o.fin && lo == o.lo && hi == o.hi && s == o.s; }
    u64 size() const { return fin ? s.size() : static_cast<u64>(hi - lo) + 1; }
    bool empty() const { return fin && s.empty(); }
};

class Analysis {
public:
    Analysis(const Proc& p, const RangesOptions& o) : p_(p), o_(o) {}

    AV one(i64 v) const { return AV{true, {v}, v, v}; }
    AV range(i128 lo, i128 hi) const {
        if (lo < kWordMin) lo = kWordMin;
        if (hi > kWordMax) hi = kWordMax;
        if (hi < lo) return AV{};
        if (hi - lo + 1 <= o_.max_set) {
            AV a;
            for (i128 v = lo; v <= hi; ++v) a.s.push_back(static_cast<i64>(v));
            a.lo = static_cast<i64>(lo);
            a.hi = static_cast<i64>(hi);
            return a;
        }
        return AV{false, {}, static_cast<i64>(lo), static_cast<i64>(hi)};
    }
    AV top(const Type& t) const { return range(t.lo, t.hi); }
    AV of_set(std::vector<i64> v) const {
        std::sort(v.begin(), v.end());
        v.erase(std::unique(v.begin(), v.end()), v.end());
        if (v.empty()) return AV{};
        if (v.size() > o_.max_set) return range(v.front(), v.back());
        AV a{true, std::move(v), 0, 0};
        a.lo = a.s.front();
        a.hi = a.s.back();
        return a;
    }
    AV join(const AV& a, const AV& b) const {
        if (a.empty()) return b;
        if (b.empty()) return a;
        if (a.fin && b.fin) {
            std::vector<i64> v = a.s;
            v.insert(v.end(), b.s.begin(), b.s.end());
            return of_set(std::move(v));
        }
        return range(std::min(a.lo, b.lo), std::max(a.hi, b.hi));
    }
    AV meet_type(const AV& a, const Type& t) const {   // every node's value lies in its type
        if (a.empty()) return a;
        if (a.fin) {
            std::vector<i64> v;
            for (i64 x : a.s)
                if (t.contains(x)) v.push_back(x);
            return of_set(std::move(v));
        }
        return range(std::max(a.lo, t.lo), std::min(a.hi, t.hi));
    }

    AV eval(const Node& n, const std::vector<AV>& val, const std::vector<AV>& mem) const {
        const Type& t = n.type;
        std::vector<const AV*> x;
        for (int a : n.args) x.push_back(&val[a]);
        for (auto* a : x)
            if (a->empty()) return AV{};   // unreachable (a failed obligation upstream)
        if (n.op == Op::MRd) return mem.at(static_cast<std::size_t>(p_.nodes[n.args[0]].value));
        if (n.op == Op::Tbl) {
            const Mem& tb = p_.tables.at(static_cast<std::size_t>(p_.nodes[n.args[0]].value));
            const AV& ix = *x[1];
            std::vector<i64> v;
            auto at = [&](i64 i) { if (i >= 0 && i < static_cast<i64>(tb.init.size())) v.push_back(tb.init[i]); };
            if (ix.fin) for (i64 i : ix.s) at(i);
            else for (i64 i = std::max<i64>(ix.lo, 0); i <= ix.hi && i < static_cast<i64>(tb.init.size()); ++i) at(i);
            return meet_type(of_set(std::move(v)), t);
        }
        if (n.op == Op::Mux) {
            const AV& c = *x[0];
            const bool can0 = c.fin ? std::binary_search(c.s.begin(), c.s.end(), 0) : (c.lo <= 0 && 0 <= c.hi);
            const bool can1 = c.fin ? !(c.s.size() == 1 && c.s[0] == 0) : true;
            if (!can0) return *x[1];
            if (!can1) return *x[2];
            return join(*x[1], *x[2]);
        }
        // exact, when the operands are small sets
        u64 prod = 1;
        bool fin = true;
        for (auto* a : x) {
            fin = fin && a->fin;
            prod = a->fin ? prod * std::max<u64>(a->s.size(), 1) : o_.max_enum + 1;
            if (prod > o_.max_enum) break;
        }
        if (fin && prod <= o_.max_enum) {
            std::vector<i64> v;
            std::vector<std::size_t> k(x.size(), 0);
            for (;;) {
                i64 a[3] = {0, 0, 0};
                for (std::size_t j = 0; j < x.size(); ++j) a[j] = x[j]->s[k[j]];
                bool ok = true;
                if ((n.op == Op::Div || n.op == Op::Mod) && a[1] == 0) ok = false;   // undefined: never taken
                if (ok) {
                    try { v.push_back(apply(n.op, t, a[0], a[1], a[2])); }
                    catch (const NarrowFailure&) {}   // the run stops there: no value flows on
                }
                std::size_t j = 0;
                for (; j < x.size(); ++j) {
                    if (++k[j] < x[j]->s.size()) break;
                    k[j] = 0;
                }
                if (j == x.size()) break;
            }
            return meet_type(of_set(std::move(v)), t);
        }
        return meet_type(interval(n.op, t, x), t);
    }

private:
    AV interval(Op op, const Type& t, const std::vector<const AV*>& x) const {
        const AV& a = *x[0];
        const AV* bp = x.size() > 1 ? x[1] : nullptr;
        const i128 al = a.lo, ah = a.hi;
        const i128 bl = bp ? bp->lo : 0, bh = bp ? bp->hi : 0;
        auto pow2_above = [](i128 v) { i128 p = 1; while (p <= v) p <<= 1; return p; };
        const i128 m = static_cast<i128>(t.hi) + 1;
        switch (op) {
        case Op::Add: return range(al + bl, ah + bh);
        case Op::Sub: return range(al - bh, ah - bl);
        case Op::Mul: {
            const i128 c[4] = {al * bl, al * bh, ah * bl, ah * bh};
            return range(*std::min_element(c, c + 4), *std::max_element(c, c + 4));
        }
        case Op::Div:
            if (bl > 0) {
                const i64 c[4] = {fdiv(a.lo, bp->lo), fdiv(a.lo, bp->hi), fdiv(a.hi, bp->lo), fdiv(a.hi, bp->hi)};
                return range(*std::min_element(c, c + 4), *std::max_element(c, c + 4));
            }
            break;
        case Op::Mod:
            if (bl > 0) {
                if (al >= 0 && ah < bl) return a;
                return range(0, bh - 1);
            }
            break;
        case Op::Min: return range(std::min(al, bl), std::min(ah, bh));
        case Op::Max: return range(std::max(al, bl), std::max(ah, bh));
        case Op::Eq:
            if (ah < bl || bh < al) return one(0);
            return range(0, 1);
        case Op::Ne:
            if (ah < bl || bh < al) return one(1);
            return range(0, 1);
        case Op::Lt:
            if (ah < bl) return one(1);
            if (al >= bh) return one(0);
            return range(0, 1);
        case Op::Le:
            if (ah <= bl) return one(1);
            if (al > bh) return one(0);
            return range(0, 1);
        case Op::And:
            if (al >= 0 && bl >= 0) return range(0, std::min(ah, bh));
            break;
        case Op::Or:
            if (al >= 0 && bl >= 0) return range(std::max(al, bl), pow2_above(std::max(ah, bh)) - 1);
            break;
        case Op::Xor:
            if (al >= 0 && bl >= 0) return range(0, pow2_above(std::max(ah, bh)) - 1);
            break;
        case Op::MAdd:
            if (ah + bh < m) return range(al + bl, ah + bh);
            break;
        case Op::MSub:
            if (al - bh >= 0) return range(al - bh, ah - bl);
            break;
        case Op::MMul:
            if (ah * bh < m && al >= 0 && bl >= 0) return range(al * bl, ah * bh);
            break;
        case Op::MNeg:
            if (ah == 0) return one(0);
            break;
        case Op::Narrow:
        case Op::Sat: return range(std::max<i128>(al, t.lo), std::min<i128>(ah, t.hi));
        case Op::Neg: return range(-ah, -al);
        case Op::Abs:
            if (al >= 0) return a;
            if (ah <= 0) return range(-ah, -al);
            return range(0, std::max(-al, ah));
        case Op::Not: return range(1 - ah, 1 - al);
        case Op::Val: return a;
        case Op::Wrap:
            if (al >= t.lo && ah <= t.hi) return a;
            break;
        default: break;
        }
        return top(t);
    }

    const Proc& p_;
    const RangesOptions& o_;
};

std::string show(const AV& a) {
    std::ostringstream s;
    if (a.empty()) return "{}";
    if (!a.fin) { s << a.lo << ".." << a.hi; return s.str(); }
    if (a.s.size() > 1 && a.s.back() - a.s.front() + 1 == static_cast<i64>(a.s.size())) {
        s << a.lo << ".." << a.hi;
        return s.str();
    }
    s << "{";
    for (std::size_t i = 0; i < a.s.size(); ++i) s << (i ? "," : "") << a.s[i];
    s << "}";
    return s.str();
}

int add_node(Proc& q, NodeKind k, Op op, const Type& t, std::vector<int> args, i64 value = 0) {
    Node n;
    n.kind = k;
    n.op = op;
    n.type = t;
    n.args = std::move(args);
    n.value = value;
    return q.add(n);
}

}  // namespace

RangesResult ranges(const Design& d, const RangesOptions& o) {
    RangesResult res;
    res.design = d;
    std::ostringstream rep;
    // registers another instance reads (F3 links): their values must stay as they are
    std::set<std::pair<std::string, std::string>> linked;   // (proc, reg name)
    for (auto& [key, src] : d.system.binds)
        if (!src.from_input) {
            const Proc& sp = d.proc(d.proc_of(src.a));
            linked.insert({sp.name, sp.nodes[sp.output(src.b)].name});
        }

    for (Proc& p : res.design.procs) {
        Analysis an(p, o);
        const std::size_t N = p.nodes.size(), R = p.regs.size(), M = p.mems.size();
        std::vector<AV> reg(R), mem(M), val(N);
        std::vector<unsigned> grew(R, 0), mgrew(M, 0);
        for (std::size_t k = 0; k < R; ++k) reg[k] = an.one(p.nodes[p.regs[k]].value);
        for (std::size_t m = 0; m < M; ++m) mem[m] = an.of_set(p.mems[m].init);
        std::vector<int> regidx(N, -1);
        for (std::size_t k = 0; k < R; ++k) regidx[p.regs[k]] = static_cast<int>(k);
        unsigned it = 0;
        for (bool changed = true; changed; ++it) {
            changed = false;
            for (std::size_t i = 0; i < N; ++i) {
                const Node& n = p.nodes[i];
                switch (n.kind) {
                case NodeKind::Input: val[i] = an.top(n.type); break;
                case NodeKind::Const: val[i] = an.one(n.value); break;
                case NodeKind::Reg: val[i] = reg[regidx[i]]; break;
                case NodeKind::Op: val[i] = an.eval(n, val, mem); break;
                }
            }
            for (std::size_t k = 0; k < R; ++k) {
                const int r = p.regs[k];
                if (!p.next.count(r)) continue;
                AV nv = an.join(reg[k], val[p.next.at(r)]);
                if (nv == reg[k]) continue;
                if (++grew[k] > o.widen_after && !nv.fin) nv = an.join(nv, an.top(p.nodes[r].type));
                reg[k] = nv;
                changed = true;
            }
            for (auto& w : p.writes) {
                const AV& en = val[w.en];
                if (en.fin && en.s.size() == 1 && en.s[0] == 0) continue;
                AV nv = an.join(mem[w.mem], val[w.val]);
                if (nv == mem[w.mem]) continue;
                if (++mgrew[w.mem] > o.widen_after && !nv.fin) nv = an.join(nv, an.top(p.mems[w.mem].type));
                mem[w.mem] = nv;
                changed = true;
            }
        }
        res.iterations = std::max(res.iterations, it);

        // ---- decisions
        struct Plan { int kind = 0; Type t; std::vector<i64> syms; };   // 0 keep, 1 abstract, 2 symbolic
        std::vector<Plan> plan(R);
        unsigned nabs = 0, nsym = 0;
        for (std::size_t k = 0; k < R; ++k) {
            const Node& rn = p.nodes[p.regs[k]];
            const AV& a = reg[k];
            Recovered rc{p.name, rn.name, rn.type, a.fin ? a.s : std::vector<i64>{}, a.lo, a.hi, ""};
            const bool word = rn.type.kind == Kind::Int || rn.type.kind == Kind::Mod;
            const bool narrower = a.size() < rn.type.card();
            const bool sparse = a.fin && a.s.size() <= o.max_symbols && a.s.size() >= 2 &&
                                static_cast<u64>(a.hi - a.lo) + 1 > 2 * a.s.size();
            if (word && narrower && !a.empty()) {
                if (o.symbolic && sparse && !linked.count({p.name, rn.name})) {
                    Type e;
                    e.kind = Kind::Enum;
                    e.lo = 0;
                    e.hi = static_cast<i64>(a.s.size()) - 1;
                    e.ename = "R_" + rn.name;
                    for (i64 v : a.s) e.tags.push_back("v" + std::to_string(v));
                    plan[k] = {2, e, a.s};
                    rc.became = e.token();
                    ++nsym;
                } else if (a.lo > rn.type.lo || a.hi < rn.type.hi) {
                    plan[k] = {1, tint(a.lo, a.hi), {}};
                    rc.became = plan[k].t.token();
                    ++nabs;
                }
            }
            res.regs.push_back(std::move(rc));
        }
        rep << p.name << ": " << R << " registers, " << it << " iterations; " << nabs << " narrowed to their range, "
            << nsym << " re-represented as symbols\n";
        for (std::size_t k = 0; k < R; ++k) {
            const auto& rc = res.regs[res.regs.size() - R + k];
            if (plan[k].kind == 0 && reg[k].size() >= p.nodes[p.regs[k]].type.card()) continue;
            rep << "  " << rc.reg << " : " << rc.declared.token() << "  holds " << show(reg[k]);
            if (!rc.became.empty()) rep << "  -> " << (plan[k].kind == 2 ? "enum of " + std::to_string(plan[k].syms.size()) : rc.became);
            rep << "\n";
        }
        for (std::size_t m = 0; m < M; ++m)
            if (mem[m].size() < p.mems[m].type.card())
                rep << "  mem " << p.mems[m].name << " : " << p.mems[m].type.token() << "  holds " << show(mem[m]) << "\n";
        // nodes the analysis finds constant in every reachable state (never a narrow: its
        // obligation stays), and muxes whose condition is fixed
        auto single = [&](std::size_t i) {
            const Node& n = p.nodes[i];
            return n.kind == NodeKind::Op && n.op != Op::Narrow && val[i].fin && val[i].s.size() == 1;
        };
        auto fixed_mux = [&](std::size_t i) -> int {   // the branch taken, or -1
            const Node& n = p.nodes[i];
            if (n.kind != NodeKind::Op || n.op != Op::Mux) return -1;
            const AV& c = val[n.args[0]];
            if (!c.fin || c.s.empty()) return -1;
            const bool any0 = std::binary_search(c.s.begin(), c.s.end(), 0);
            if (!any0) return n.args[1];
            if (c.s.size() == 1) return n.args[2];
            return -1;
        };
        unsigned nconst = 0, nmux = 0, nreg1 = 0;
        for (std::size_t i = 0; i < N; ++i) {
            if (single(i)) ++nconst;
            else if (fixed_mux(i) >= 0) ++nmux;
        }
        for (std::size_t k = 0; k < R; ++k)
            if (reg[k].fin && reg[k].s.size() == 1) ++nreg1;
        rep << "  " << nreg1 << " registers and " << nconst << " nodes constant, " << nmux << " muxes with a fixed choice\n";
        if (nabs + nsym + nconst + nmux + nreg1 == 0) continue;

        // ---- rewrite: leaves first (W1), then decoders, then the rest; next values narrowed
        Proc q;
        q.name = p.name;
        q.tables = p.tables;
        q.mems = p.mems;
        std::vector<int> map(N, -1);
        std::vector<int> regnode(R, -1);
        bool decoded = false;
        Type tbool;
        tbool.kind = Kind::Bool;
        auto decode = [&] {
            decoded = true;
            for (std::size_t k = 0; k < R; ++k)   // a register that never changes is read as a constant
                if (reg[k].fin && reg[k].s.size() == 1 && plan[k].kind != 2)
                    map[p.regs[k]] = add_node(q, NodeKind::Const, Op::Add, p.nodes[p.regs[k]].type, {}, reg[k].s[0]);
            for (std::size_t k = 0; k < R; ++k) {
                if (plan[k].kind != 2) continue;
                const Node& rn = p.nodes[p.regs[k]];
                Mem dt;
                dt.name = "_sym_" + rn.name;
                dt.type = tint(plan[k].syms.front(), plan[k].syms.back());
                dt.init = plan[k].syms;
                q.tables.push_back(dt);
                const i64 ti = static_cast<i64>(q.tables.size() - 1);
                const int c = add_node(q, NodeKind::Const, Op::Add, tint(ti, ti), {}, ti);
                map[p.regs[k]] = add_node(q, NodeKind::Op, Op::Tbl, dt.type, {c, regnode[k]});
            }
        };
        for (std::size_t i = 0; i < N; ++i) {
            Node n = p.nodes[i];
            const bool leaf = n.kind == NodeKind::Input || n.kind == NodeKind::Reg;
            if (!leaf && !decoded) decode();
            if (n.kind == NodeKind::Reg) {
                const int k = regidx[i];
                if (plan[k].kind == 1) n.type = plan[k].t;
                if (plan[k].kind == 2) {
                    n.type = plan[k].t;
                    n.value = std::lower_bound(plan[k].syms.begin(), plan[k].syms.end(), n.value) - plan[k].syms.begin();
                }
                regnode[k] = q.add(n);
                q.regs.push_back(regnode[k]);
                if (plan[k].kind != 2) map[i] = regnode[k];
                continue;
            }
            if (single(i)) { map[i] = add_node(q, NodeKind::Const, Op::Add, n.type, {}, val[i].s[0]); continue; }
            if (const int b = fixed_mux(i); b >= 0 && p.nodes[b].type.lo >= n.type.lo && p.nodes[b].type.hi <= n.type.hi) {
                map[i] = map[b];
                continue;
            }
            for (int& a : n.args) a = map[a];
            map[i] = q.add(n);
            if (n.kind == NodeKind::Input) q.inputs.push_back(map[i]);
        }
        if (!decoded) decode();
        const int yes = add_node(q, NodeKind::Const, Op::Add, tbool, {}, 1);
        for (std::size_t k = 0; k < R; ++k) {
            const int r = p.regs[k];
            if (!p.next.count(r)) continue;
            int e = map[p.next.at(r)];
            if (plan[k].kind == 1) {
                e = add_node(q, NodeKind::Op, Op::Narrow, plan[k].t, {e, yes});
            } else if (plan[k].kind == 2) {
                // the symbol of the next value: compares, then narrowed to the symbols (a value
                // outside them would be symbol |S|, and fail the obligation)
                const auto& sy = plan[k].syms;
                const i64 S = static_cast<i64>(sy.size());
                const Type ti = tint(0, S);
                int acc = add_node(q, NodeKind::Const, Op::Add, tint(S, S), {}, S);
                for (i64 j = S - 1; j >= 0; --j) {
                    const int cv = add_node(q, NodeKind::Const, Op::Add, tint(sy[j], sy[j]), {}, sy[j]);
                    const int eq = add_node(q, NodeKind::Op, Op::Eq, tbool, {e, cv});
                    const int cj = add_node(q, NodeKind::Const, Op::Add, tint(j, j), {}, j);
                    acc = add_node(q, NodeKind::Op, Op::Mux, ti, {eq, cj, acc});
                }
                e = add_node(q, NodeKind::Op, Op::Narrow, plan[k].t, {acc, yes});
            }
            q.next[regnode[k]] = e;
        }
        for (auto& [nm, e] : p.outs) {   // a port that is a register stays the register (F3 links read it)
            const int k = regidx[e];
            q.outs.emplace_back(nm, k >= 0 && plan[k].kind != 2 ? regnode[k] : map[e]);
        }
        for (auto& [nm, e] : p.asserts) q.asserts.emplace_back(nm, map[e]);
        for (int e : p.assumes) q.assumes.push_back(map[e]);
        for (auto w : p.writes) {
            w.en = map[w.en];
            w.addr = map[w.addr];
            w.val = map[w.val];
            q.writes.push_back(w);
        }
        p = prune(q);
    }
    validate(res.design);
    res.report = rep.str();
    return res;
}

}  // namespace strachey
