// encode: state assignment for enum registers (encode.hpp).
#include "strachey/encode.hpp"

#include <algorithm>
#include <bit>
#include <functional>
#include <map>
#include <set>
#include <sstream>
#include <unordered_set>

namespace strachey {

using sg::Node;
using sg::NodeKind;
using sg::Proc;

namespace {

unsigned bits_for(u64 card) {   // bits of a binary code for card values
    unsigned b = 0;
    while ((u64(1) << b) < card) ++b;
    return b;
}

Type tint(i64 lo, i64 hi) {
    Type t;
    t.kind = Kind::Int;
    t.lo = lo;
    t.hi = hi;
    return t;
}

struct Code {
    std::string name;
    std::vector<u32> code;   // per state
    unsigned width = 0;
    unsigned cost = 0;
    u64 face_penalty = 0;
};

}  // namespace

// ------------------------------------------------------------------ two-level minimisation

unsigned sop_literals(const std::vector<u32>& on, const std::vector<u32>& care, unsigned vars) {
    if (on.empty()) return 0;
    const u32 all = vars >= 32 ? ~u32(0) : (u32(1) << vars) - 1;
    std::unordered_set<u32> onset(on.begin(), on.end()), careset(care.begin(), care.end());
    if (onset.size() == careset.size()) return 0;   // the constant 1 over the care set
    // primes: merge cubes (value, don't-care mask) that differ in one variable; start from every
    // minterm that is on or a don't-care
    struct Cube { u32 v, m; };
    auto key = [](u32 v, u32 m) { return (u64(m) << 32) | v; };
    std::vector<Cube> level;
    for (u32 x = 0; x <= all; ++x) {
        if (careset.count(x) && !onset.count(x)) continue;   // off
        level.push_back({x, 0});
        if (x == all) break;
    }
    std::vector<Cube> primes;
    while (!level.empty()) {
        std::unordered_set<u64> here, merged, nextk;
        for (auto& c : level) here.insert(key(c.v, c.m));
        std::vector<Cube> next;
        for (auto& c : level)
            for (unsigned b = 0; b < vars; ++b) {
                const u32 bit = u32(1) << b;
                if ((c.m & bit) || (c.v & bit)) continue;
                if (!here.count(key(c.v | bit, c.m))) continue;
                merged.insert(key(c.v, c.m));
                merged.insert(key(c.v | bit, c.m));
                if (nextk.insert(key(c.v, c.m | bit)).second) next.push_back({c.v, c.m | bit});
            }
        for (auto& c : level)
            if (!merged.count(key(c.v, c.m))) primes.push_back(c);
        level = std::move(next);
    }
    auto covers = [](const Cube& c, u32 x) { return (x & ~c.m) == c.v; };
    // a greedy cover of the on-set: essential primes first, then the prime covering most
    std::vector<u32> todo(onset.begin(), onset.end());
    std::sort(todo.begin(), todo.end());
    std::vector<bool> used(primes.size(), false);
    std::set<u32> left(todo.begin(), todo.end());
    unsigned lits = 0;
    auto take = [&](std::size_t k) {
        used[k] = true;
        lits += vars - static_cast<unsigned>(std::popcount(primes[k].m));
        for (auto it = left.begin(); it != left.end();)
            it = covers(primes[k], *it) ? left.erase(it) : std::next(it);
    };
    for (u32 x : todo) {
        if (!left.count(x)) continue;
        std::size_t only = primes.size(), n = 0;
        for (std::size_t k = 0; k < primes.size(); ++k)
            if (covers(primes[k], x)) { ++n; only = k; }
        if (n == 1 && !used[only]) take(only);
    }
    while (!left.empty()) {
        std::size_t best = primes.size(), bn = 0;
        unsigned bl = 0;
        for (std::size_t k = 0; k < primes.size(); ++k) {
            if (used[k]) continue;
            std::size_t n = 0;
            for (u32 x : left) n += covers(primes[k], x);
            const unsigned l = vars - static_cast<unsigned>(std::popcount(primes[k].m));
            if (n > bn || (n == bn && n && l < bl)) { best = k; bn = n; bl = l; }
        }
        if (best == primes.size()) throw Error("sop: on-set not covered (internal)");
        take(best);
    }
    return lits;
}

namespace {

class Encoder {
public:
    Encoder(const Proc& p, const sg::Design& d, const EncodeOptions& o) : p_(p), d_(d), o_(o) {}

    // the encoded process, or p itself; the report and decoders are appended
    Proc run(std::ostringstream& rep, std::map<std::size_t, std::vector<i64>>& decs) {
        std::vector<std::size_t> cand;
        for (std::size_t k = 0; k < p_.regs.size(); ++k) {
            const Node& r = p_.nodes[p_.regs[k]];
            if (r.type.kind == Kind::Enum && r.type.card() >= 3) cand.push_back(k);
        }
        if (cand.empty()) return p_;
        if (!p_.mems.empty() || !p_.writes.empty()) {
            rep << "proc " << p_.name << ": has memories: left as it is\n";
            return p_;
        }
        if (!table()) {
            rep << "proc " << p_.name << ": " << points_ << " points of its leaves, more than "
                << o_.max_points << ": left as it is\n";
            return p_;
        }
        std::map<std::size_t, Code> chosen;
        for (std::size_t k : cand) {
            const int r = p_.regs[k];
            const std::string rn = p_.name + "." + p_.nodes[r].name;
            if (observed(r)) {
                rep << rn << ": another instance reads it: left in binary\n";
                continue;
            }
            std::vector<Code> cs = candidates(r);
            bool fits = true;
            for (auto& c : cs) {
                if (!cost(r, c)) { c.cost = ~0u; if (c.name == "binary") fits = false; }
            }
            if (!fits) {
                rep << rn << ": more than " << o_.max_vars << " Boolean variables: left in binary\n";
                continue;
            }
            const Code* best = &cs[0];
            for (auto& c : cs) {
                if (!o_.force.empty() ? c.name == o_.force : c.cost < best->cost) best = &c;
            }
            rep << rn << " (" << p_.nodes[r].type.card() << " states):";
            for (auto& c : cs) {
                rep << " " << c.name << " " << (c.cost == ~0u ? std::string("-") : std::to_string(c.cost));
            }
            rep << " literals; " << best->name << " [";
            for (std::size_t i = 0; i < best->code.size(); ++i)
                rep << (i ? " " : "") << p_.nodes[r].type.tags[i] << "=" << best->code[i];
            rep << "]\n";
            if (best->name != "binary") chosen[k] = *best;
        }
        if (chosen.empty()) return p_;
        return realise(chosen, decs);
    }

private:
    const Proc& p_;
    const sg::Design& d_;
    const EncodeOptions& o_;
    std::vector<int> leaves_;                 // inputs, registers, memory words, narrowed values
    std::vector<int> roots_;                  // next values, outputs, asserts (node ids)
    std::vector<std::vector<i64>> rootv_;     // per point, the roots' values
    std::vector<std::vector<i64>> leafv_;     // per point, the leaves' values
    u64 points_ = 0;

    bool leaf(int i) const {
        const Node& n = p_.nodes[i];
        return n.kind == NodeKind::Input || n.kind == NodeKind::Reg ||
               (n.kind == NodeKind::Op && (n.op == Op::MRd || n.op == Op::Narrow));
    }

    // is register r an output that a registered link of the system reads? (F3 keeps it a register)
    bool observed(int r) const {
        std::set<std::string> insts;
        for (auto& [inst, proc] : d_.system.insts)
            if (proc == p_.name) insts.insert(inst);
        for (auto& [port, e] : p_.outs) {
            if (e != r) continue;
            for (auto& [k, src] : d_.system.binds)
                if (!src.from_input && insts.count(src.a) && src.b == port) return true;
        }
        return false;
    }

    // the step function's truth table over every point of the leaves
    bool table() {
        for (int i = 0; i < static_cast<int>(p_.nodes.size()); ++i)
            if (leaf(i)) leaves_.push_back(i);
        for (int r : p_.regs) roots_.push_back(p_.next_of(r));
        for (auto& [_, e] : p_.outs) roots_.push_back(e);
        for (auto& [_, e] : p_.asserts) roots_.push_back(e);
        points_ = 1;
        for (int l : leaves_) {
            points_ *= p_.nodes[l].type.card();
            if (points_ > o_.max_points) return false;
        }
        std::vector<i64> v(p_.nodes.size(), 0);
        std::vector<u64> dg(leaves_.size(), 0);
        for (u64 q = 0; q < points_; ++q) {
            for (std::size_t k = 0; k < leaves_.size(); ++k) v[leaves_[k]] = p_.nodes[leaves_[k]].type.lo + i64(dg[k]);
            std::vector<i64> lv(leaves_.size());
            for (std::size_t k = 0; k < leaves_.size(); ++k) lv[k] = v[leaves_[k]];
            bool ok = true;
            for (std::size_t i = 0; i < p_.nodes.size() && ok; ++i) {
                const Node& n = p_.nodes[i];
                if (n.kind == NodeKind::Const) { v[i] = n.value; continue; }
                if (n.kind != NodeKind::Op || leaf(int(i))) continue;
                i64 x[3] = {0, 0, 0};
                for (std::size_t k = 0; k < n.args.size(); ++k) x[k] = v[n.args[k]];
                try {
                    v[i] = n.op == Op::Tbl ? p_.tables.at(std::size_t(x[0])).init.at(std::size_t(x[1]))
                                           : apply(n.op, n.type, x[0], x[1], x[2]);
                } catch (const std::exception&) {
                    ok = false;   // no value here (outside a leaf's reachable values): a don't-care
                }
            }
            if (ok) {
                std::vector<i64> rv;
                for (int e : roots_) rv.push_back(v[e]);
                rootv_.push_back(std::move(rv));
                leafv_.push_back(std::move(lv));
            }
            for (std::size_t k = leaves_.size(); k-- > 0;) {
                if (++dg[k] < p_.nodes[leaves_[k]].type.card()) break;
                dg[k] = 0;
            }
        }
        return true;
    }

    std::vector<Code> candidates(int r) {
        const unsigned n = static_cast<unsigned>(p_.nodes[r].type.card());
        const unsigned w = bits_for(n);
        std::vector<Code> cs;
        Code b{"binary", {}, w, 0, 0}, g{"gray", {}, w, 0, 0}, h{"onehot", {}, n, 0, 0};
        for (u32 i = 0; i < n; ++i) {
            b.code.push_back(i);
            g.code.push_back(i ^ (i >> 1));
            h.code.push_back(u32(1) << i);
        }
        cs.push_back(b);
        cs.push_back(g);
        cs.push_back(h);
        // face constraints: groups of states on which a function agrees, for one value of the
        // other leaves (weighted by how often they occur)
        std::size_t ri = 0;
        while (leaves_[ri] != r) ++ri;
        std::map<std::vector<i64>, std::vector<std::size_t>> by_rest;   // other leaves -> points
        for (std::size_t q = 0; q < leafv_.size(); ++q) {
            std::vector<i64> rest = leafv_[q];
            rest.erase(rest.begin() + long(ri));
            by_rest[rest].push_back(q);
        }
        std::map<u64, u64> groups;   // state set (bit mask) -> weight
        for (auto& [_, qs] : by_rest)
            for (std::size_t f = 0; f < roots_.size(); ++f) {
                std::map<i64, u64> cls;
                for (std::size_t q : qs) cls[rootv_[q][f]] |= u64(1) << (leafv_[q][ri] - p_.nodes[r].type.lo);
                for (auto& [__, m] : cls) {
                    const int c = std::popcount(m);
                    if (c >= 2 && u64(c) < n) ++groups[m];
                }
            }
        // every assignment of n states to distinct w-bit codes, if few enough, ranked by face penalty
        u64 count = 1;
        for (unsigned i = 0; i < n; ++i) count *= (u64(1) << w) - i;
        if (count <= 50000 && !groups.empty()) {
            std::vector<Code> ranked;
            std::vector<u32> code(n);
            std::vector<bool> taken(u64(1) << w, false);
            auto penalty = [&]() {
                u64 pen = 0;
                for (auto& [m, wt] : groups) {
                    u32 andv = ~u32(0), orv = 0;
                    for (unsigned s = 0; s < n; ++s)
                        if (m >> s & 1) { andv &= code[s]; orv |= code[s]; }
                    const u32 free = andv ^ orv;   // the face: bits where the group's codes differ
                    for (unsigned s = 0; s < n; ++s)
                        if (!(m >> s & 1) && (code[s] & ~free) == (andv & ~free)) pen += wt;
                }
                return pen;
            };
            std::function<void(unsigned)> go = [&](unsigned s) {
                if (s == n) {
                    Code c{"faces", code, w, 0, penalty()};
                    ranked.push_back(std::move(c));
                    return;
                }
                for (u32 x = 0; x < (u32(1) << w); ++x) {
                    if (taken[x]) continue;
                    taken[x] = true;
                    code[s] = x;
                    go(s + 1);
                    taken[x] = false;
                }
            };
            go(0);
            std::stable_sort(ranked.begin(), ranked.end(),
                             [](const Code& a, const Code& b) { return a.face_penalty < b.face_penalty; });
            // keep one code per class under permuting and complementing the bits (the same
            // logic up to renaming the wires), the 8 best classes
            std::vector<unsigned> perm(w);
            auto canon = [&](const std::vector<u32>& cd) {
                std::vector<u32> best;
                for (unsigned i = 0; i < w; ++i) perm[i] = i;
                do {
                    for (u32 flip = 0; flip < (u32(1) << w); ++flip) {
                        std::vector<u32> t;
                        for (u32 x : cd) {
                            u32 y = 0;
                            for (unsigned i = 0; i < w; ++i) y |= ((x >> perm[i]) & 1) << i;
                            t.push_back(y ^ flip);
                        }
                        if (best.empty() || t < best) best = t;
                    }
                } while (std::next_permutation(perm.begin(), perm.end()));
                return best;
            };
            std::set<std::vector<u32>> classes;
            for (auto& c : cs) classes.insert(canon(c.code));
            std::size_t kept = 0;
            for (std::size_t k = 0; k < ranked.size() && kept < 8; ++k) {
                if (!classes.insert(canon(ranked[k].code)).second) continue;
                ranked[k].name = "faces" + (kept ? std::to_string(kept + 1) : std::string());
                cs.push_back(ranked[k]);
                ++kept;
            }
        }
        return cs;
    }

    // the literals of every next-state and output bit under code c for register r
    bool cost(int r, Code& c) {
        std::vector<unsigned> width;
        unsigned vars = 0;
        for (int l : leaves_) {
            width.push_back(l == r ? c.width : bits_for(p_.nodes[l].type.card()));
            vars += width.back();
        }
        if (vars > o_.max_vars) return false;
        const int next_r = p_.next_of(r);
        std::vector<u32> care;
        std::vector<std::vector<u32>> on;   // per output bit
        std::vector<unsigned> obits;
        for (std::size_t f = 0; f < roots_.size(); ++f) {
            const bool st = roots_[f] == next_r && f < p_.regs.size() && p_.regs[f] == r;
            obits.push_back(st ? c.width : bits_for(p_.nodes[roots_[f]].type.card()));
        }
        for (unsigned b : obits) on.resize(on.size() + b);
        for (std::size_t q = 0; q < leafv_.size(); ++q) {
            u32 x = 0;
            for (std::size_t k = 0; k < leaves_.size(); ++k) {
                const Node& l = p_.nodes[leaves_[k]];
                const u32 val = leaves_[k] == r ? c.code[std::size_t(leafv_[q][k] - l.type.lo)] : u32(leafv_[q][k] - l.type.lo);
                x = (x << width[k]) | val;
            }
            care.push_back(x);
            std::size_t ob = 0;
            for (std::size_t f = 0; f < roots_.size(); ++f) {
                const Node& rt = p_.nodes[roots_[f]];
                const bool st = obits[f] == c.width && roots_[f] == next_r && f < p_.regs.size() && p_.regs[f] == r;
                const u32 val = st ? c.code[std::size_t(rootv_[q][f] - p_.nodes[r].type.lo)] : u32(rootv_[q][f] - rt.type.lo);
                for (unsigned b = 0; b < obits[f]; ++b, ++ob)
                    if (val >> b & 1) on[ob].push_back(x);
            }
        }
        unsigned total = 0;
        for (auto& o : on) total += sop_literals(o, care, vars);
        c.cost = total;
        return true;
    }

    Proc realise(const std::map<std::size_t, Code>& chosen, std::map<std::size_t, std::vector<i64>>& decs) const {
        Proc q;
        q.name = p_.name;
        q.tables = p_.tables;
        std::vector<int> map(p_.nodes.size(), -1), regnode(p_.nodes.size(), -1);
        std::map<std::size_t, std::pair<i64, i64>> tabs;   // reg index -> (dec table, enc table)
        auto cnst = [&](const Type& t, i64 v) {
            Node c;
            c.kind = NodeKind::Const;
            c.type = t;
            c.value = v;
            return q.add(c);
        };
        auto tbl = [&](i64 t, int ix, const Type& ty) {
            Node n;
            n.kind = NodeKind::Op;
            n.op = Op::Tbl;
            n.args = {cnst(tint(t, t), t), ix};
            n.type = ty;
            return q.add(n);
        };
        bool decoded = false;
        auto decode_all = [&]() {   // after the leaves (W1): the decoders
            decoded = true;
            for (auto& [k, c] : chosen) {
                const int r = p_.regs[k];
                map[r] = tbl(tabs[k].first, regnode[r], p_.nodes[r].type);
            }
        };
        for (std::size_t i = 0; i < p_.nodes.size(); ++i) {
            Node n = p_.nodes[i];
            const bool lf = n.kind == NodeKind::Input || n.kind == NodeKind::Reg;
            if (!lf && !decoded) decode_all();
            if (n.kind == NodeKind::Reg) {
                const std::size_t k = std::size_t(std::find(p_.regs.begin(), p_.regs.end(), int(i)) - p_.regs.begin());
                auto it = chosen.find(k);
                if (it != chosen.end()) {
                    const Code& c = it->second;
                    const u32 maxc = *std::max_element(c.code.begin(), c.code.end());
                    std::vector<i64> dec(maxc + 1, 0), enc;
                    for (std::size_t s = 0; s < c.code.size(); ++s) {
                        dec[c.code[s]] = i64(s) + n.type.lo;
                        enc.push_back(c.code[s]);
                    }
                    for (std::size_t s = 0; s < c.code.size(); ++s)   // dec (enc s) = s
                        if (dec[std::size_t(enc[s])] != i64(s) + n.type.lo) throw Error("encode: codes are not distinct");
                    sg::Mem dt, et;
                    dt.name = "_dec_" + n.name; dt.type = n.type; dt.init = dec;
                    et.name = "_enc_" + n.name; et.type = tint(0, maxc); et.init = enc;
                    q.tables.push_back(dt);
                    q.tables.push_back(et);
                    tabs[k] = {i64(q.tables.size() - 2), i64(q.tables.size() - 1)};
                    decs[k] = dec;
                    Node rn = n;
                    rn.type = tint(0, maxc);
                    rn.value = c.code[std::size_t(n.value - n.type.lo)];
                    regnode[i] = q.add(rn);
                    q.regs.push_back(regnode[i]);
                    continue;
                }
            }
            for (int& a : n.args) a = map[a];
            map[i] = q.add(n);
            if (n.kind == NodeKind::Input) q.inputs.push_back(map[i]);
            if (n.kind == NodeKind::Reg) { q.regs.push_back(map[i]); regnode[i] = map[i]; }
        }
        if (!decoded) decode_all();
        for (std::size_t k = 0; k < p_.regs.size(); ++k) {
            const int r = p_.regs[k];
            if (!p_.next.count(r)) continue;
            int e = map[p_.next.at(r)];
            auto it = chosen.find(k);
            if (it != chosen.end()) {
                const u32 maxc = *std::max_element(it->second.code.begin(), it->second.code.end());
                e = tbl(tabs.at(k).second, e, tint(0, maxc));
            }
            q.next[regnode[r]] = e;
        }
        for (auto& [nm, e] : p_.outs) q.outs.emplace_back(nm, map[e]);
        for (auto& [nm, e] : p_.asserts) q.asserts.emplace_back(nm, map[e]);
        for (int e : p_.assumes) q.assumes.push_back(map[e]);
        return sg::prune(q);
    }
};

}  // namespace

EncodeResult encode(const sg::Design& d, const EncodeOptions& o) {
    EncodeResult r;
    r.design = d;
    std::ostringstream rep;
    for (auto& p : r.design.procs) {
        Encoder e(p, d, o);
        std::map<std::size_t, std::vector<i64>> decs;
        Proc q = e.run(rep, decs);
        if (!decs.empty()) r.decoders[p.name] = decs;
        p = std::move(q);
    }
    r.report = rep.str();
    sg::validate(r.design);
    return r;
}

}  // namespace strachey
