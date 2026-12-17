#include "strachey/sg.hpp"

#include <fstream>
#include <set>
#include <sstream>

namespace strachey::sg {

namespace {

std::vector<std::vector<std::string>> tokenize(const std::string& text) {
    std::vector<std::vector<std::string>> lines;
    std::istringstream in(text);
    for (std::string line; std::getline(in, line);) {
        if (auto h = line.find('#'); h != std::string::npos) line.resize(h);
        std::istringstream ls(line);
        std::vector<std::string> toks;
        for (std::string t; ls >> t;) toks.push_back(t);
        if (!toks.empty()) lines.push_back(std::move(toks));
    }
    return lines;
}

int ref(const std::string& tok) {
    if (tok.size() < 2 || tok[0] != '%') throw Error("expected %id, got " + tok);
    return std::stoi(tok.substr(1));
}

void need(bool ok, const std::string& msg) {
    if (!ok) throw Error(msg);
}

}  // namespace

int Proc::output(const std::string& port) const {
    for (auto& [n, e] : outs)
        if (n == port) return e;
    throw Error(name + ": no output " + port);
}

int Proc::add(Node n) {
    nodes.push_back(std::move(n));
    return static_cast<int>(nodes.size()) - 1;
}

const Proc& Design::proc(const std::string& name) const {
    for (auto& p : procs)
        if (p.name == name) return p;
    throw Error("no proc " + name);
}
Proc& Design::proc(const std::string& name) {
    for (auto& p : procs)
        if (p.name == name) return p;
    throw Error("no proc " + name);
}
const std::string& Design::proc_of(const std::string& inst) const {
    for (auto& [i, p] : system.insts)
        if (i == inst) return p;
    throw Error("no instance " + inst);
}

Design parse(const std::string& text) {
    auto lines = tokenize(text);
    need(!lines.empty() && lines[0] == std::vector<std::string>{"strachey", "1"},
         "not a strachey 1 graph file");
    Design d;
    Proc* cur = nullptr;
    bool in_system = false;
    for (std::size_t k = 1; k < lines.size(); ++k) {
        auto& l = lines[k];
        auto ctx = [&](bool ok) { need(ok, "bad SG line: " + l[0] + (l.size() > 1 ? " " + l[1] : "")); };
        if (l[0] == "proc") {
            ctx(l.size() == 2 && !cur && !in_system);
            d.procs.push_back(Proc{});
            cur = &d.procs.back();
            cur->name = l[1];
        } else if (l[0] == "system") {
            ctx(l.size() == 2 && !cur && !in_system);
            in_system = true;
            d.system.name = l[1];
        } else if (l[0] == "end") {
            ctx(cur || in_system);
            cur = nullptr;
            in_system = false;
        } else if (cur) {
            Proc& p = *cur;
            if (l[0][0] == '%') {
                ctx(l.size() >= 4 && l[1] == "=");
                need(ref(l[0]) == static_cast<int>(p.nodes.size()), p.name + ": node ids must be dense");
                Node n;
                n.type = Type::parse(l[3]);
                const std::string& op = l[2];
                if (op == "input") {
                    ctx(l.size() == 5);
                    n.kind = NodeKind::Input; n.name = l[4];
                    p.inputs.push_back(p.add(n));
                } else if (op == "reg") {
                    ctx(l.size() == 6);
                    n.kind = NodeKind::Reg; n.name = l[4]; n.value = std::stoll(l[5]);
                    p.regs.push_back(p.add(n));
                } else if (op == "const") {
                    ctx(l.size() == 5);
                    n.kind = NodeKind::Const; n.value = std::stoll(l[4]);
                    p.add(n);
                } else {
                    n.kind = NodeKind::Op; n.op = op_from_name(op);
                    for (std::size_t a = 4; a < l.size(); ++a) n.args.push_back(ref(l[a]));
                    p.add(n);
                }
            } else if (l[0] == "mem") {   // mem NAME TYPE SIZE init...
                ctx(l.size() >= 4);
                Mem m;
                m.name = l[1];
                m.type = Type::parse(l[2]);
                const std::size_t n = static_cast<std::size_t>(std::stoll(l[3]));
                ctx(l.size() == 4 + n && n >= 1);
                for (std::size_t k = 0; k < n; ++k) m.init.push_back(std::stoll(l[4 + k]));
                p.mems.push_back(std::move(m));
            } else if (l[0] == "table") {   // table NAME TYPE SIZE values...
                ctx(l.size() >= 4);
                Mem m;
                m.name = l[1];
                m.type = Type::parse(l[2]);
                const std::size_t n = static_cast<std::size_t>(std::stoll(l[3]));
                ctx(l.size() == 4 + n && n >= 1);
                for (std::size_t k = 0; k < n; ++k) m.init.push_back(std::stoll(l[4 + k]));
                p.tables.push_back(std::move(m));
            } else if (l[0] == "write") {   // write NAME %en %addr %val
                ctx(l.size() == 5);
                Write w;
                w.mem = -1;
                for (std::size_t k = 0; k < p.mems.size(); ++k)
                    if (p.mems[k].name == l[1]) w.mem = static_cast<int>(k);
                need(w.mem >= 0, p.name + ": write to unknown memory " + l[1]);
                w.en = ref(l[2]); w.addr = ref(l[3]); w.val = ref(l[4]);
                p.writes.push_back(w);
            } else if (l[0] == "next") {
                ctx(l.size() == 3);
                p.next[ref(l[1])] = ref(l[2]);
            } else if (l[0] == "out") {
                ctx(l.size() == 3);
                p.outs.emplace_back(l[1], ref(l[2]));
            } else if (l[0] == "assert") {
                ctx(l.size() == 3);
                p.asserts.emplace_back(l[1], ref(l[2]));
            } else if (l[0] == "assume") {
                ctx(l.size() == 2);
                p.assumes.push_back(ref(l[1]));
            } else {
                ctx(false);
            }
        } else if (in_system) {
            System& s = d.system;
            if (l[0] == "input") {
                ctx(l.size() == 3);
                s.inputs.emplace_back(l[1], Type::parse(l[2]));
            } else if (l[0] == "inst") {
                ctx(l.size() == 3);
                s.insts.emplace_back(l[1], l[2]);
            } else if (l[0] == "bind") {
                ctx((l.size() == 5 && l[3] == "in") || (l.size() == 6 && l[3] == "reg"));
                Source src;
                src.from_input = l[3] == "in";
                src.a = l[4];
                if (!src.from_input) src.b = l[5];
                s.bind(l[1], l[2], src);
            } else if (l[0] == "out") {
                ctx(l.size() == 4);
                s.outputs.emplace_back(l[1], l[2], l[3]);
            } else {
                ctx(false);
            }
        } else {
            ctx(false);
        }
    }
    need(!cur && !in_system, "unterminated proc or system");
    need(!d.system.name.empty(), "no system");
    validate(d);
    return d;
}

Design read_file(const std::string& path) {
    std::ifstream f(path);
    if (!f) throw Error("cannot read " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return parse(ss.str());
}

std::string write(const Design& d) {
    std::ostringstream o;
    o << "strachey 1\n";
    for (auto& p : d.procs) {
        o << "proc " << p.name << "\n";
        for (auto& m : p.tables) {
            o << "  table " << m.name << " " << m.type.token() << " " << m.init.size();
            for (i64 v : m.init) o << " " << v;
            o << "\n";
        }
        for (auto& m : p.mems) {
            o << "  mem " << m.name << " " << m.type.token() << " " << m.init.size();
            for (i64 v : m.init) o << " " << v;
            o << "\n";
        }
        for (std::size_t i = 0; i < p.nodes.size(); ++i) {
            auto& n = p.nodes[i];
            o << "  %" << i << " = ";
            switch (n.kind) {
            case NodeKind::Input: o << "input " << n.type.token() << " " << n.name; break;
            case NodeKind::Reg: o << "reg " << n.type.token() << " " << n.name << " " << n.value; break;
            case NodeKind::Const: o << "const " << n.type.token() << " " << n.value; break;
            case NodeKind::Op:
                o << op_name(n.op) << " " << n.type.token();
                for (int a : n.args) o << " %" << a;
                break;
            }
            o << "\n";
        }
        for (int r : p.regs)
            if (p.next.count(r)) o << "  next %" << r << " %" << p.next.at(r) << "\n";
        for (auto& [name, e] : p.outs) o << "  out " << name << " %" << e << "\n";
        for (auto& [name, e] : p.asserts) o << "  assert " << name << " %" << e << "\n";
        for (int e : p.assumes) o << "  assume %" << e << "\n";
        for (auto& w : p.writes)
            o << "  write " << p.mems[w.mem].name << " %" << w.en << " %" << w.addr << " %" << w.val << "\n";
        o << "end\n";
    }
    const System& s = d.system;
    o << "system " << s.name << "\n";
    for (auto& [name, t] : s.inputs) o << "  input " << name << " " << t.token() << "\n";
    for (auto& [i, p] : s.insts) o << "  inst " << i << " " << p << "\n";
    // binds in the order they were made (as the front end writes them), then any others
    std::vector<std::pair<std::string, std::string>> order;
    std::set<std::pair<std::string, std::string>> seen;
    for (auto& k : s.bind_order)
        if (s.binds.count(k) && seen.insert(k).second) order.push_back(k);
    for (auto& [k, src] : s.binds)
        if (seen.insert(k).second) order.push_back(k);
    for (auto& key : order) {
        const Source& src = s.binds.at(key);
        o << "  bind " << key.first << " " << key.second;
        if (src.from_input) o << " in " << src.a << "\n";
        else o << " reg " << src.a << " " << src.b << "\n";
    }
    for (auto& [name, i, port] : s.outputs) o << "  out " << name << " " << i << " " << port << "\n";
    o << "end\n";
    return o.str();
}

Proc prune(const Proc& p) {
    std::vector<bool> live(p.nodes.size(), false);
    for (int i : p.inputs) live[i] = true;
    for (int r : p.regs) live[r] = true;
    auto mark = [&](int e) { live[e] = true; };
    for (auto& [r, e] : p.next) mark(e);
    for (auto& [_, e] : p.outs) mark(e);
    for (auto& [_, e] : p.asserts) mark(e);
    for (int e : p.assumes) mark(e);
    for (auto& w : p.writes) { mark(w.en); mark(w.addr); mark(w.val); }
    for (int i = static_cast<int>(p.nodes.size()) - 1; i >= 0; --i)
        if (live[i])
            for (int a : p.nodes[i].args) live[a] = true;
    Proc q;
    q.name = p.name;
    q.tables = p.tables;
    q.mems = p.mems;
    std::vector<int> map(p.nodes.size(), -1);
    for (std::size_t i = 0; i < p.nodes.size(); ++i) {
        if (!live[i]) continue;
        Node n = p.nodes[i];
        for (int& a : n.args) a = map[a];
        map[i] = q.add(n);
        if (n.kind == NodeKind::Input) q.inputs.push_back(map[i]);
        if (n.kind == NodeKind::Reg) q.regs.push_back(map[i]);
    }
    for (auto& [r, e] : p.next) q.next[map[r]] = map[e];
    for (auto& [nm, e] : p.outs) q.outs.emplace_back(nm, map[e]);
    for (auto& [nm, e] : p.asserts) q.asserts.emplace_back(nm, map[e]);
    for (int e : p.assumes) q.assumes.push_back(map[e]);
    for (auto w : p.writes) {
        w.en = map[w.en]; w.addr = map[w.addr]; w.val = map[w.val];
        q.writes.push_back(w);
    }
    return q;
}

void validate(const Design& d) {
    for (auto& p : d.procs) {
        const int n = static_cast<int>(p.nodes.size());
        bool leaves = true;
        for (int i = 0; i < n; ++i) {
            auto& nd = p.nodes[i];
            bool leaf = nd.kind == NodeKind::Input || nd.kind == NodeKind::Reg;
            need(!leaf || leaves, p.name + ": inputs and registers must precede other nodes (W1)");
            if (!leaf) leaves = false;
            if (nd.kind == NodeKind::Op) {
                need(static_cast<int>(nd.args.size()) == arity(nd.op),
                     p.name + " %" + std::to_string(i) + ": wrong arity (W3)");
                for (int a : nd.args)
                    need(a >= 0 && a < i, p.name + " %" + std::to_string(i) + ": operand is not earlier (W2)");
            }
            if (nd.kind == NodeKind::Const || nd.kind == NodeKind::Reg)
                need(nd.type.contains(nd.value), p.name + " %" + std::to_string(i) + ": value outside its type (W5)");
        }
        auto in_range = [&](int e) { return e >= 0 && e < n; };
        // memories: a read's memory exists and its address stays inside it (range inference
        // makes this static); a write's enable is Bool and its value fits the word type
        auto fits_mem = [&](int m, int a, const std::string& what) {
            need(m >= 0 && m < static_cast<int>(p.mems.size()), p.name + ": " + what + " names no memory");
            need(in_range(a), p.name + ": " + what + ": bad address node");
            const Type& at = p.nodes[a].type;
            need(at.kind == Kind::Int && at.lo >= 0 && at.hi < static_cast<i64>(p.mems[m].init.size()),
                 p.name + ": " + what + ": address " + at.token() + " may lie outside " + p.mems[m].name);
        };
        for (auto& m : p.mems)
            for (i64 v : m.init) need(m.type.contains(v), p.name + ": mem " + m.name + ": initial value outside its type");
        for (auto& t : p.tables)
            for (i64 v : t.init) need(t.type.contains(v), p.name + ": table " + t.name + ": value outside its type");
        for (int i = 0; i < n; ++i) {
            auto& nd = p.nodes[i];
            if (nd.kind != NodeKind::Op || nd.op != Op::Tbl) continue;
            const std::string w = p.name + " %" + std::to_string(i);
            need(p.nodes[nd.args[0]].kind == NodeKind::Const, w + ": tbl needs a constant table");
            const i64 t = p.nodes[nd.args[0]].value;
            need(t >= 0 && t < static_cast<i64>(p.tables.size()), w + ": tbl names no table");
            const Type& at = p.nodes[nd.args[1]].type;
            // any carrier range will do (an enum or Bool leaf indexes a table directly)
            need(at.lo >= 0 && at.hi < static_cast<i64>(p.tables[t].init.size()),
                 w + ": index " + at.token() + " may lie outside " + p.tables[t].name);
            need(nd.type == p.tables[t].type, w + ": tbl type differs from the table's");
        }
        for (int i = 0; i < n; ++i) {
            auto& nd = p.nodes[i];
            if (nd.kind != NodeKind::Op || nd.op != Op::MRd) continue;
            need(p.nodes[nd.args[0]].kind == NodeKind::Const, p.name + " %" + std::to_string(i) + ": mrd needs a constant memory");
            const int m = static_cast<int>(p.nodes[nd.args[0]].value);
            fits_mem(m, nd.args[1], "mrd %" + std::to_string(i));
            need(nd.type == p.mems[m].type, p.name + " %" + std::to_string(i) + ": mrd type differs from the memory's");
        }
        for (auto& w : p.writes) {
            fits_mem(w.mem, w.addr, "write " + (w.mem >= 0 && w.mem < static_cast<int>(p.mems.size()) ? p.mems[w.mem].name : "?"));
            need(in_range(w.en) && p.nodes[w.en].type.kind == Kind::Bool, p.name + ": write enable is not Bool");
            need(in_range(w.val) && p.mems[w.mem].type.contains(p.nodes[w.val].type.lo) &&
                     p.mems[w.mem].type.contains(p.nodes[w.val].type.hi),
                 p.name + ": written value does not fit memory " + p.mems[w.mem].name);
        }
        for (auto& [r, e] : p.next)
            need(in_range(r) && in_range(e) && p.nodes[r].kind == NodeKind::Reg, p.name + ": bad next");
        for (auto& [_, e] : p.outs) need(in_range(e), p.name + ": bad out");
        for (auto& [_, e] : p.asserts) need(in_range(e), p.name + ": bad assert");
        for (int e : p.assumes) need(in_range(e), p.name + ": bad assume");
    }
    const System& s = d.system;
    std::set<std::string> sysin;
    for (auto& [name, _] : s.inputs) sysin.insert(name);
    for (auto& [inst, pname] : s.insts) {
        const Proc& p = d.proc(pname);
        for (int in : p.inputs) {
            auto it = s.binds.find({inst, p.nodes[in].name});
            need(it != s.binds.end(), inst + "." + p.nodes[in].name + " is not bound (W9)");
            const Source& src = it->second;
            if (src.from_input) {
                need(sysin.count(src.a) > 0, "unknown system input " + src.a);
            } else {
                const Proc& sp = d.proc(d.proc_of(src.a));
                int e = sp.output(src.b);
                need(sp.nodes[e].kind == NodeKind::Reg,
                     inst + "." + p.nodes[in].name + " reads " + src.a + "." + src.b +
                         ", which is not a register (F3/W8: links must be registered)");
            }
        }
    }
    for (auto& [name, inst, port] : s.outputs) d.proc(d.proc_of(inst)).output(port);
}

}  // namespace strachey::sg
