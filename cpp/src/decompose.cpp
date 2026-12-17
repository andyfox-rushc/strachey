#include "strachey/decompose.hpp"

#include <map>
#include <numeric>
#include <set>
#include <sstream>

namespace strachey {

namespace {

using sg::Node;
using sg::NodeKind;
using sg::Proc;

[[noreturn]] void refuse(const std::string& why) { throw Error("decompose: " + why); }

Type mod_type(i64 m) {
    Type t;
    t.kind = Kind::Mod; t.lo = 0; t.hi = m - 1;
    return t;
}
Type int_type(i64 lo, i64 hi) {
    Type t;
    t.kind = Kind::Int; t.lo = lo; t.hi = hi;
    return t;
}

i64 inverse_mod(i64 a, i64 m) {   // a^-1 mod m, for gcd(a, m) = 1
    i64 t = 0, nt = 1, r = m, nr = fmod(a, m);
    while (nr) {
        i64 q = r / nr;
        std::tie(t, nt) = std::make_tuple(nt, t - q * nt);
        std::tie(r, nr) = std::make_tuple(nr, r - q * nr);
    }
    return fmod(t, m);
}

// Which nodes depend (transitively) on a register.
std::vector<bool> state_dependent(const Proc& p) {
    std::vector<bool> dep(p.nodes.size(), false);
    for (std::size_t i = 0; i < p.nodes.size(); ++i) {
        const Node& n = p.nodes[i];
        if (n.kind == NodeKind::Reg) dep[i] = true;
        for (int a : n.args) dep[i] = dep[i] || dep[a];
    }
    return dep;
}

// Lane j: P with every state-dependent node projected through q : Mod[m] -> Mod[d].
Proc project(const Proc& p, i64 m, i64 d, const std::vector<bool>& dep, const std::string& name) {
    Proc q;
    q.name = name;
    q.tables = p.tables;   // a state-independent table read is copied as is
    const Type tm = mod_type(m), td = mod_type(d);
    std::vector<int> copy(p.nodes.size(), -1);   // node as-is (state-independent nodes only)
    std::vector<int> proj(p.nodes.size(), -1);   // node's image under q (Mod[m]-typed nodes)

    // leaves first (W1): inputs, then registers
    for (int i : p.inputs) {
        copy[i] = q.add(p.nodes[i]);
        q.inputs.push_back(copy[i]);
    }
    for (int i : p.regs) {
        Node r = p.nodes[i];
        r.type = td;
        r.value = fmod(r.value, d);
        proj[i] = q.add(r);
        q.regs.push_back(proj[i]);
    }
    // image of a state-independent Mod[m] value: fold constants, otherwise insert wrap
    auto image = [&](int i) {
        if (proj[i] >= 0) return proj[i];
        const Node& n = p.nodes[i];
        Node k;
        k.type = td;
        if (n.kind == NodeKind::Const) {
            k.kind = NodeKind::Const;
            k.value = fmod(n.value, d);
        } else if (n.kind == NodeKind::Op && n.op == Op::Wrap) {
            // q(wrap<Mod[m]>(x)) = wrap<Mod[d]>(x), as d | m: skip the Mod[m] datapath entirely
            k.kind = NodeKind::Op; k.op = Op::Wrap; k.args = {copy[n.args[0]]};
        } else {
            k.kind = NodeKind::Op; k.op = Op::Wrap; k.args = {copy[i]};   // Mod[m] -> Mod[d], d | m
        }
        return proj[i] = q.add(k);
    };

    for (std::size_t i = 0; i < p.nodes.size(); ++i) {
        const Node& n = p.nodes[i];
        if (n.kind == NodeKind::Input || n.kind == NodeKind::Reg) continue;
        const std::string where = p.name + " %" + std::to_string(i);
        if (!dep[i]) {   // independent of the state: unchanged
            Node c = n;
            for (int& a : c.args) a = copy[a];
            copy[i] = q.add(c);
            continue;
        }
        if (!(n.type == tm))
            refuse(where + " (" + op_name(n.op) + " : " + n.type.token() +
                   ") depends on the state but is not in Mod[" + std::to_string(m) +
                   "]: the state is observed, so q is not a homomorphism here (needs a table certificate, M5)");
        Node c;
        c.kind = NodeKind::Op; c.op = n.op; c.type = td;
        switch (n.op) {
        case Op::MAdd: case Op::MSub: case Op::MMul: case Op::MNeg:   // ring operations: q commutes
            for (int a : n.args) c.args.push_back(image(a));
            break;
        case Op::Wrap:   // a state-dependent operand is itself Mod[m], so wrap is the identity
            proj[i] = image(n.args[0]);
            continue;
        case Op::Mux:
            if (dep[n.args[0]]) refuse(where + ": mux select depends on the state");
            c.args = {copy[n.args[0]], image(n.args[1]), image(n.args[2])};
            break;
        default:
            refuse(where + ": operator " + std::string(op_name(n.op)) + " does not commute with reduction mod d");
        }
        proj[i] = q.add(c);
    }
    for (int r : p.regs) q.next[proj[r]] = proj[p.next_of(r)];
    for (auto& [name_, e] : p.outs) q.outs.emplace_back(name_, proj[e]);
    return sg::prune(q);
}

}  // namespace

DecomposeResult decompose(const sg::Design& din, const std::string& inst, const std::vector<i64>& moduli) {
    sg::Design d = din;
    const std::string pname = d.proc_of(inst);
    const Proc& p = d.proc(pname);

    // ---- preconditions
    if (p.regs.empty()) refuse(inst + " has no state");
    if (!p.mems.empty()) refuse(inst + " has memories: decomposing them is not supported yet");
    const Type& t0 = p.nodes[p.regs[0]].type;
    if (t0.kind != Kind::Mod) refuse(inst + ": state is " + t0.token() + ", not Mod[m]");
    const i64 m = t0.modulus();
    for (int r : p.regs)
        if (!(p.nodes[r].type == t0)) refuse(inst + ": registers must all be " + t0.token());
    if (!p.asserts.empty() || !p.assumes.empty()) refuse(inst + ": asserts/assumes inside a decomposed process (M5)");
    for (auto& [port, e] : p.outs)
        if (p.nodes[e].kind != NodeKind::Reg) refuse(inst + "." + port + " is not a register output");
    for (int in : p.inputs)   // M1: the decomposed process reads only system inputs
        if (!d.system.binds.at({inst, p.nodes[in].name}).from_input)
            refuse(inst + "." + p.nodes[in].name + " reads a process register (M5)");
    if (moduli.size() < 2) refuse("need at least two moduli");
    i64 prod = 1;
    for (std::size_t a = 0; a < moduli.size(); ++a) {
        if (moduli[a] < 2) refuse("moduli must be >= 2");
        if (m % moduli[a]) refuse(std::to_string(moduli[a]) + " does not divide " + std::to_string(m) +
                                  ": q is not a homomorphism");
        for (std::size_t b = a + 1; b < moduli.size(); ++b)
            if (std::gcd(moduli[a], moduli[b]) != 1)
                refuse(std::to_string(moduli[a]) + " and " + std::to_string(moduli[b]) + " are not coprime");
        prod *= moduli[a];
    }
    if (prod != m)
        refuse("the product of the moduli is " + std::to_string(prod) + ", not " + std::to_string(m) +
               ": the kernels do not meet in the identity partition (Theorem 7 needs meet = bottom)");

    // ---- lanes
    const auto dep = state_dependent(p);
    std::vector<std::string> lane_inst;
    std::vector<Proc> lanes;
    for (i64 dj : moduli) {
        std::string ln = pname + "__mod" + std::to_string(dj);
        lanes.push_back(project(p, m, dj, dep, ln));
        lane_inst.push_back(inst + "__mod" + std::to_string(dj));
    }

    // ---- CRT reconstruction, as a node-builder usable inside any process:
    //   x = wrap<Mod[m]>( sum_j val(r_j) * e_j ),  e_j = M_j * (M_j^-1 mod d_j),  M_j = m / d_j
    auto build_crt = [&](Proc& q, const std::vector<int>& residues) {
        int acc = -1;
        i64 hi = 0;
        for (std::size_t j = 0; j < moduli.size(); ++j) {
            const i64 dj = moduli[j], Mj = m / dj, ej = Mj * inverse_mod(Mj, dj);
            Node v; v.kind = NodeKind::Op; v.op = Op::Val; v.type = int_type(0, dj - 1); v.args = {residues[j]};
            int iv = q.add(v);
            Node c; c.kind = NodeKind::Const; c.type = int_type(ej, ej); c.value = ej;
            int ic = q.add(c);
            Node mu; mu.kind = NodeKind::Op; mu.op = Op::Mul; mu.type = int_type(0, (dj - 1) * ej); mu.args = {iv, ic};
            int im = q.add(mu);
            if (acc < 0) { acc = im; hi = (dj - 1) * ej; continue; }
            hi += (dj - 1) * ej;
            Node ad; ad.kind = NodeKind::Op; ad.op = Op::Add; ad.type = int_type(0, hi); ad.args = {acc, im};
            acc = q.add(ad);
        }
        Node w; w.kind = NodeKind::Op; w.op = Op::Wrap; w.type = t0; w.args = {acc};
        return q.add(w);
    };

    // ---- the reconstruction process keeps the instance's name and output ports, so system
    //      outputs are untouched; it reads the lanes' registers (registered links, F3).
    Proc rec;
    rec.name = pname + "__crt";
    std::vector<std::vector<int>> rin(p.outs.size());
    for (std::size_t o = 0; o < p.outs.size(); ++o)
        for (i64 dj : moduli) {
            Node in; in.kind = NodeKind::Input; in.type = mod_type(dj);
            in.name = p.outs[o].first + "__mod" + std::to_string(dj);
            rin[o].push_back(rec.add(in));
            rec.inputs.push_back(rin[o].back());
        }
    for (std::size_t o = 0; o < p.outs.size(); ++o) rec.outs.emplace_back(p.outs[o].first, build_crt(rec, rin[o]));

    // ---- consumers: an instance that read inst.port (a register) now reads the lane
    //      registers and reconstructs locally, so its link stays registered.
    std::map<std::string, std::string> rewritten_proc;   // consumer instance -> its new proc
    std::vector<Proc> new_procs;
    for (auto& [cinst, cproc] : d.system.insts) {
        if (cinst == inst) continue;
        const Proc& cp = d.proc(cproc);
        std::set<int> hit;
        for (int in : cp.inputs) {
            auto& src = d.system.binds.at({cinst, cp.nodes[in].name});
            if (!src.from_input && src.a == inst) hit.insert(in);
        }
        if (hit.empty()) continue;
        Proc np;
        np.name = cproc + "__via_" + inst;
        np.mems = cp.mems;
        np.tables = cp.tables;
        std::vector<int> map(cp.nodes.size(), -1);
        std::map<int, std::vector<int>> residues;
        for (int in : cp.inputs) {
            if (!hit.count(in)) {
                map[in] = np.add(cp.nodes[in]);
                np.inputs.push_back(map[in]);
                continue;
            }
            for (i64 dj : moduli) {
                Node r; r.kind = NodeKind::Input; r.type = mod_type(dj);
                r.name = cp.nodes[in].name + "__mod" + std::to_string(dj);
                residues[in].push_back(np.add(r));
                np.inputs.push_back(residues[in].back());
            }
        }
        for (int r : cp.regs) { map[r] = np.add(cp.nodes[r]); np.regs.push_back(map[r]); }
        for (int in : hit) map[in] = build_crt(np, residues[in]);
        for (std::size_t i = 0; i < cp.nodes.size(); ++i) {
            const Node& n = cp.nodes[i];
            if (n.kind == NodeKind::Input || n.kind == NodeKind::Reg) continue;
            Node c = n;
            for (int& a : c.args) a = map[a];
            map[i] = np.add(c);
        }
        for (auto& [r, e] : cp.next) np.next[map[r]] = map[e];
        for (auto& [nm, e] : cp.outs) np.outs.emplace_back(nm, map[e]);
        for (auto& [nm, e] : cp.asserts) np.asserts.emplace_back(nm, map[e]);
        for (int e : cp.assumes) np.assumes.push_back(map[e]);
        for (auto w : cp.writes) {
            w.en = map[w.en]; w.addr = map[w.addr]; w.val = map[w.val];
            np.writes.push_back(w);
        }
        rewritten_proc[cinst] = np.name;
        new_procs.push_back(std::move(np));
    }

    // ---- rebuild the system
    sg::System s = d.system;
    s.insts.clear();
    s.binds.clear();
    s.bind_order.clear();
    const sg::System& old = d.system;
    std::set<std::string> used_procs;
    for (auto& [i, pn] : old.insts) {
        if (i == inst) {
            for (std::size_t j = 0; j < moduli.size(); ++j) {
                s.insts.emplace_back(lane_inst[j], lanes[j].name);
                used_procs.insert(lanes[j].name);
                for (int in : p.inputs) {   // lanes read exactly what u read
                    const std::string& port = p.nodes[in].name;
                    s.bind(lane_inst[j], port, old.binds.at({inst, port}));
                }
            }
            s.insts.emplace_back(inst, rec.name);
            used_procs.insert(rec.name);
            for (std::size_t o = 0; o < p.outs.size(); ++o)
                for (std::size_t j = 0; j < moduli.size(); ++j) {
                    sg::Source src; src.from_input = false; src.a = lane_inst[j]; src.b = p.outs[o].first;
                    s.bind(inst, p.outs[o].first + "__mod" + std::to_string(moduli[j]), src);
                }
            continue;
        }
        std::string np = rewritten_proc.count(i) ? rewritten_proc[i] : pn;
        s.insts.emplace_back(i, np);
        used_procs.insert(np);
        const Proc& cp = d.proc(pn);
        for (int in : cp.inputs) {
            const std::string& port = cp.nodes[in].name;
            sg::Source src = old.binds.at({i, port});
            if (!src.from_input && src.a == inst) {
                for (i64 dj : moduli) {
                    sg::Source ls; ls.from_input = false;
                    ls.a = inst + "__mod" + std::to_string(dj); ls.b = src.b;
                    s.bind(i, port + "__mod" + std::to_string(dj), ls);
                }
            } else {
                s.bind(i, port, src);
            }
        }
    }

    sg::Design out;
    out.system = s;
    for (auto& pr : d.procs)
        if (used_procs.count(pr.name)) out.procs.push_back(pr);
    for (auto& l : lanes) out.procs.push_back(l);
    out.procs.push_back(rec);
    for (auto& np : new_procs) out.procs.push_back(sg::prune(np));
    sg::validate(out);

    std::ostringstream cert;
    cert << "decompose " << inst << " (" << pname << ", state Mod[" << m << "]) by {";
    for (std::size_t j = 0; j < moduli.size(); ++j) cert << (j ? ", " : "") << "mod " << moduli[j];
    cert << "}\n"
         << "  method: homomorphism push (every state-dependent node is a ring operation, wrap or state-independent mux)\n"
         << "  lemmas: Strachey.Crt.reduce_isHom, Strachey.Machine.IsHom.run, Strachey.Machine.decompose_by\n"
         << "  meet: moduli pairwise coprime with product " << m << ", so the kernels meet in the identity (CRT)\n";
    for (std::size_t j = 0; j < moduli.size(); ++j) {
        const i64 Mj = m / moduli[j];
        cert << "  e" << moduli[j] << " = " << Mj << " * " << inverse_mod(Mj, moduli[j]) << " = "
             << Mj * inverse_mod(Mj, moduli[j]) << "\n";
    }
    return {std::move(out), cert.str()};
}

}  // namespace strachey
