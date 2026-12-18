#include "strachey/smt.hpp"

#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <map>
#include <sstream>
#include <unistd.h>

namespace strachey::smt {

namespace {

unsigned g_timeout = 60;   // seconds per solver call

std::string lit(i64 v) { return v < 0 ? "(- " + std::to_string(-v) + ")" : std::to_string(v); }   // |v| < 2^59

std::string params(u32 arity) {
    std::string s = "(";
    for (u32 k = 0; k < arity; ++k) s += (k ? " " : "") + std::string("(a") + std::to_string(k) + " Int)";
    return s + ")";
}
std::string args_of(u32 arity) {
    std::string s;
    for (u32 k = 0; k < arity; ++k) s += " a" + std::to_string(k);
    return s;
}

// The definitions for template `tid`: one function per local, one per root element, and
// fail_<tid> (some narrow obligation fails) and ok_<tid> (every assert holds). Their
// parameters are the template's arguments, then the words of the process's memory area
// (memories, spec §6.6): an mrd is a choice among the words of its memory.
void define_template(std::ostringstream& o, const Image& im, u32 tid, const ProcRec* p) {
    const Template& tp = im.templates[tid];
    const u32 NA = tp.arity + (p ? p->mem_words() : 0);
    const std::string A = args_of(NA);
    auto atom = [&](u64 a) -> std::string {
        switch (atom::tag(a)) {
        case Tag::Int: return lit(atom::int_value(a));
        case Tag::Arg: return "a" + std::to_string(atom::payload(a));
        case Tag::Loc: return "(t" + std::to_string(tid) + "_" + std::to_string(atom::payload(a)) + A + ")";
        default: throw Error("smt: unexpected atom " + atom::show(a));
        }
    };
    // which locals the root reaches (the executors evaluate exactly these)
    std::vector<bool> live(tp.locals.size(), false);
    live[tp.root] = true;
    for (std::size_t j = tp.locals.size(); j-- > 0;)
        if (live[j])
            for (std::size_t k = 1; k < tp.locals[j].atoms.size(); ++k)
                if (atom::tag(tp.locals[j].atoms[k]) == Tag::Loc) live[atom::payload(tp.locals[j].atoms[k])] = true;
    std::vector<std::string> fails;
    for (u32 j = 0; j < tp.locals.size(); ++j) {
        const TNode& n = tp.locals[j];
        u64 h = n.atoms[0];
        if (atom::tag(h) != Tag::Pri || !live[j]) continue;
        const Op op = atom::pri_op(h);
        const Type& t = im.types[atom::pri_type(h)];
        std::string x = n.atoms.size() > 1 ? atom(n.atoms[1]) : "", y = n.atoms.size() > 2 ? atom(n.atoms[2]) : "",
                    z = n.atoms.size() > 3 ? atom(n.atoms[3]) : "";
        const std::string lo = lit(t.lo), hi = lit(t.hi), m = lit(t.hi + 1);
        auto b = [](const std::string& c) { return "(ite " + c + " 1 0)"; };
        auto fdiv = [](const std::string& p, const std::string& q) {
            return "(ite (> " + q + " 0) (div " + p + " " + q + ") (div (- " + p + ") (- " + q + ")))";
        };
        std::string e;
        switch (op) {
        case Op::Add: e = "(+ " + x + " " + y + ")"; break;
        case Op::Sub: e = "(- " + x + " " + y + ")"; break;
        case Op::Mul: e = "(* " + x + " " + y + ")"; break;
        case Op::Div: e = fdiv(x, y); break;
        case Op::Mod: e = "(- " + x + " (* " + y + " " + fdiv(x, y) + "))"; break;
        case Op::Min: e = "(ite (< " + x + " " + y + ") " + x + " " + y + ")"; break;
        case Op::Max: e = "(ite (> " + x + " " + y + ") " + x + " " + y + ")"; break;
        case Op::Eq: e = b("(= " + x + " " + y + ")"); break;
        case Op::Ne: e = b("(not (= " + x + " " + y + "))"); break;
        case Op::Lt: e = b("(< " + x + " " + y + ")"); break;
        case Op::Le: e = b("(<= " + x + " " + y + ")"); break;
        case Op::And:
        case Op::Or:
        case Op::Xor: {
            if (t.kind != Kind::Bool) {   // bitwise on non-negative values (M7), through bit-vectors:
                int w = 1;                // the result's range 0..2^w-1 holds both operands for or and
                while (w < 62 && (i64(1) << w) <= t.hi) ++w;   // xor, and the narrower one for and
                const char* f = op == Op::And ? "bvand" : op == Op::Or ? "bvor" : "bvxor";
                std::string iw = "(_ int2bv " + std::to_string(w) + ")";
                e = std::string("(bv2nat (") + f + " (" + iw + " " + x + ") (" + iw + " " + y + ")))";
                break;
            }
            std::string c = op == Op::And ? "(and (= " + x + " 1) (= " + y + " 1))"
                          : op == Op::Or  ? "(or (= " + x + " 1) (= " + y + " 1))"
                                          : "(not (= " + x + " " + y + "))";
            e = b(c);
            break;
        }
        case Op::MAdd: e = "(let ((s (+ " + x + " " + y + "))) (ite (>= s " + m + ") (- s " + m + ") s))"; break;
        case Op::MSub: e = "(let ((s (- " + x + " " + y + "))) (ite (< s 0) (+ s " + m + ") s))"; break;
        case Op::MMul: e = "(mod (* " + x + " " + y + ") " + m + ")"; break;
        case Op::Narrow:
            e = "(ite (< " + x + " " + lo + ") " + lo + " (ite (> " + x + " " + hi + ") " + hi + " " + x + "))";
            fails.push_back("(and (= " + y + " 1) (or (< " + x + " " + lo + ") (> " + x + " " + hi + ")))");
            break;
        case Op::Neg: e = "(- " + x + ")"; break;
        case Op::Abs: e = "(ite (< " + x + " 0) (- " + x + ") " + x + ")"; break;
        case Op::Not: e = "(- 1 " + x + ")"; break;
        case Op::Val: e = x; break;
        case Op::MNeg: e = "(ite (= " + x + " 0) 0 (- " + m + " " + x + "))"; break;
        case Op::Wrap:
            e = t.kind == Kind::Mod ? "(mod " + x + " " + m + ")"
                                    : "(+ " + lo + " (mod (- " + x + " " + lo + ") " + lit(t.hi - t.lo + 1) + "))";
            break;
        case Op::Sat: e = "(ite (< " + x + " " + lo + ") " + lo + " (ite (> " + x + " " + hi + ") " + hi + " " + x + "))"; break;
        case Op::Mux: e = "(ite (= " + x + " 0) " + z + " " + y + ")"; break;
        case Op::MRd: {
            if (!p) throw Error("smt: mrd outside a process");
            const i64 off = atom::int_value(n.atoms[1]);
            u32 size = 0;
            for (std::size_t k = 0; k < p->mem_names.size(); ++k)
                if (static_cast<i64>(p->mem_offset(k)) == off) size = p->mem_sizes[k];
            e = "a" + std::to_string(tp.arity + off + size - 1);
            for (i64 i = static_cast<i64>(size) - 2; i >= 0; --i)
                e = "(ite (= " + y + " " + lit(i) + ") a" + std::to_string(tp.arity + off + i) + " " + e + ")";
            break;
        }
        case Op::Tbl: {   // a table read: the constant words, selected by the index
            const i64 off = atom::int_value(n.atoms[1]);
            u32 size = 0;
            for (auto& tr : im.tables)
                if (static_cast<i64>(tr.offset) == off) size = tr.size;
            if (!size) throw Error("smt: no table at " + std::to_string(off));
            e = lit(im.table_words.at(static_cast<std::size_t>(off + size - 1)));
            for (i64 i = static_cast<i64>(size) - 2; i >= 0; --i)
                e = "(ite (= " + y + " " + lit(i) + ") " + lit(im.table_words.at(static_cast<std::size_t>(off + i))) + " " + e + ")";
            break;
        }
        case Op::Count: throw Error("smt: bad operator");
        }
        o << "(define-fun t" << tid << "_" << j << " " << params(NA) << " Int " << e << ")\n";
    }
    const TNode& root = tp.locals[tp.root];
    for (std::size_t i = 1; i < root.atoms.size(); ++i)
        o << "(define-fun r" << tid << "_" << (i - 1) << " " << params(NA) << " Int " << atom(root.atoms[i]) << ")\n";
    o << "(define-fun fail" << tid << " " << params(NA) << " Bool "
      << (fails.empty() ? std::string("false") : fails.size() == 1 ? fails[0] : "(or " + [&] {
             std::string s;
             for (auto& f : fails) s += " " + f;
             return s;
         }() + ")")
      << ")\n";
    std::string ok = "true";
    if (p && !p->assert_names.empty()) {
        const std::size_t R = p->reg_names.size(), O = p->out_names.size();
        ok = "(and true";
        for (std::size_t a = 0; a < p->assert_names.size(); ++a) ok += " (= (r" + std::to_string(tid) + "_" + std::to_string(R + O + a) + A + ") 1)";
        ok += ")";
    }
    o << "(define-fun ok" << tid << " " << params(NA) << " Bool " << ok << ")\n";
}

std::string sv(u32 u, u32 j, unsigned t) { return "s_" + std::to_string(u) + "_" + std::to_string(j) + "_" + std::to_string(t); }
std::string xv(u32 k, unsigned t) { return "x_" + std::to_string(k) + "_" + std::to_string(t); }

std::string in_range(const std::string& v, const Type& t) {
    return "(and (<= " + lit(t.lo) + " " + v + ") (<= " + v + " " + lit(t.hi) + "))";
}

// The arguments of instance u's step at tick t: its registers, then its inputs, then its
// memory words (state variables after the registers).
std::string inst_args(const Image& im, u32 u, unsigned t) {
    const InstRec& ir = im.insts[u];
    const ProcRec& p = im.procs[ir.proc];
    const u32 R = static_cast<u32>(p.reg_names.size());
    std::string s;
    for (u32 j = 0; j < R; ++j) s += " " + sv(u, j, t);
    for (const SourceRec& src : ir.inputs) s += " " + (src.kind == 0 ? xv(src.a, t) : sv(src.a, src.b, t));
    for (u32 w = 0; w < p.mem_words(); ++w) s += " " + sv(u, R + w, t);
    return s;
}

// The type of memory word w of process p.
const Type& word_type(const Image& im, const ProcRec& p, u32 w) {
    for (std::size_t k = 0; k < p.mem_sizes.size(); ++k)
        if (w < p.mem_offset(k) + p.mem_sizes[k]) return im.types[p.mem_types[k]];
    throw Error("smt: memory word out of range");
}

// --- a minimal reader for the solver's answers: "sat"/"unsat", then ((name value) ...)
std::map<std::string, i64> parse_values(const std::string& text) {
    std::map<std::string, i64> v;
    std::size_t i = 0;
    auto skip = [&] { while (i < text.size() && (text[i] == ' ' || text[i] == '\n' || text[i] == '\r' || text[i] == '\t')) ++i; };
    auto token = [&] {
        skip();
        std::size_t b = i;
        while (i < text.size() && text[i] != ' ' && text[i] != ')' && text[i] != '(' && text[i] != '\n') ++i;
        return text.substr(b, i - b);
    };
    while (i < text.size()) {
        std::size_t open = text.find("(", i);
        if (open == std::string::npos) break;
        i = open + 1;
        skip();
        if (i < text.size() && text[i] == '(') continue;   // the list's own bracket
        std::string name = token();
        skip();
        bool neg = false;
        if (text.compare(i, 3, "(- ") == 0) { neg = true; i += 3; }
        std::string val = token();
        if (val == "true") v[name] = 1;
        else if (val == "false") v[name] = 0;
        else if (!val.empty() && (isdigit(static_cast<unsigned char>(val[0])))) v[name] = neg ? -std::stoll(val) : std::stoll(val);
    }
    return v;
}

}  // namespace

std::string unroll(const Image& im, unsigned ticks, bool from_init) {
    std::ostringstream o;
    o << "(set-logic ALL)\n";
    std::vector<int> proc_of_tid(im.templates.size(), -1);
    for (u32 pi = 0; pi < im.procs.size(); ++pi) proc_of_tid[im.procs[pi].step] = static_cast<int>(pi);
    for (u32 tid = 0; tid < im.templates.size(); ++tid)
        define_template(o, im, tid, proc_of_tid[tid] >= 0 ? &im.procs[proc_of_tid[tid]] : nullptr);
    // states 0..ticks, inputs and bad flags 0..ticks
    for (unsigned t = 0; t <= ticks; ++t) {
        for (u32 u = 0; u < im.insts.size(); ++u) {
            const ProcRec& p = im.procs[im.insts[u].proc];
            for (u32 j = 0; j < p.reg_names.size(); ++j) {
                o << "(declare-const " << sv(u, j, t) << " Int)\n";
                if (t == 0 && from_init) o << "(assert (= " << sv(u, j, 0) << " " << lit(p.init[j]) << "))\n";
                if (t == 0 && !from_init) o << "(assert " << in_range(sv(u, j, 0), im.types[p.reg_types[j]]) << ")\n";
            }
            const u32 R = static_cast<u32>(p.reg_names.size());
            for (u32 w = 0; w < p.mem_words(); ++w) {
                o << "(declare-const " << sv(u, R + w, t) << " Int)\n";
                if (t == 0 && from_init) o << "(assert (= " << sv(u, R + w, 0) << " " << lit(p.mem_init[w]) << "))\n";
                if (t == 0 && !from_init) o << "(assert " << in_range(sv(u, R + w, 0), word_type(im, p, w)) << ")\n";
            }
        }
        for (u32 k = 0; k < im.input_names.size(); ++k) {
            o << "(declare-const " << xv(k, t) << " Int)\n";
            o << "(assert " << in_range(xv(k, t), im.types[im.input_types[k]]) << ")\n";
        }
        if (t > 0)
            for (u32 u = 0; u < im.insts.size(); ++u) {
                const ProcRec& p = im.procs[im.insts[u].proc];
                for (u32 j = 0; j < p.reg_names.size(); ++j)
                    o << "(assert (= " << sv(u, j, t) << " (r" << p.step << "_" << j << inst_args(im, u, t - 1) << ")))\n";
                // memory words: the tick's writes in order, the later one winning
                const u32 R = static_cast<u32>(p.reg_names.size()), W0 = p.root_size() - 4 * p.writes;
                const std::string args = inst_args(im, u, t - 1);
                auto rv = [&](u32 i) { return "(r" + std::to_string(p.step) + "_" + std::to_string(i) + args + ")"; };
                for (u32 w = 0; w < p.mem_words(); ++w) {
                    std::string v = sv(u, R + w, t - 1);
                    for (u32 k = 0; k < p.writes; ++k) {
                        const u32 b = W0 + 4 * k;
                        v = "(ite (and (= " + rv(b) + " 1) (= (+ " + rv(b + 1) + " " + rv(b + 2) + ") " + lit(w) + ")) " +
                            rv(b + 3) + " " + v + ")";
                    }
                    o << "(assert (= " << sv(u, R + w, t) << " " << v << "))\n";
                }
            }
        // named per instance, so a counterexample can say what failed
        for (u32 u = 0; u < im.insts.size(); ++u) {
            const ProcRec& p = im.procs[im.insts[u].proc];
            const std::size_t R = p.reg_names.size(), O = p.out_names.size();
            for (std::size_t a = 0; a < p.assert_names.size(); ++a)
                o << "(define-fun as_" << u << "_" << a << "_" << t << " () Int (r" << p.step << "_" << (R + O + a)
                  << inst_args(im, u, t) << "))\n";
            o << "(define-fun nf_" << u << "_" << t << " () Bool (fail" << p.step << inst_args(im, u, t) << "))\n";
        }
        std::string bad = "(or false";
        for (u32 u = 0; u < im.insts.size(); ++u) {
            const u32 tid = im.procs[im.insts[u].proc].step;
            bad += " (fail" + std::to_string(tid) + inst_args(im, u, t) + ") (not (ok" + std::to_string(tid) + inst_args(im, u, t) + "))";
        }
        o << "(define-fun bad_" << t << " () Bool " << bad << "))\n";
    }
    return o.str();
}

std::string run_solver(const std::string& z3, const std::string& script) {
    char tmpl[] = "/tmp/strachey-smt-XXXXXX";
    int fd = mkstemp(tmpl);
    if (fd < 0) throw Error("smt: cannot create a temporary file");
    {
        std::ofstream f(tmpl);
        f << script;
    }
    close(fd);
    std::string cmd = z3 + " -smt2 -T:" + std::to_string(g_timeout) + " " + tmpl + " 2>&1";
    FILE* p = popen(cmd.c_str(), "r");
    if (!p) { unlink(tmpl); throw Error("smt: cannot run " + z3); }
    std::string out;
    char buf[4096];
    std::size_t n;
    while ((n = fread(buf, 1, sizeof buf, p)) > 0) out.append(buf, n);
    int rc = pclose(p);
    unlink(tmpl);
    if (out.empty() && rc != 0) throw Error("smt: " + z3 + " failed (is Z3 installed?)");
    return out;
}

namespace {

struct Unknown {};   // the solver gave up (time limit, or nonlinear arithmetic it cannot decide)

// Is some bad_t (t in [from, to]) satisfiable, given the script's constraints? If so, read
// the trace ticks 0..to from the model.
bool query(const Image& im, std::string script, unsigned from, unsigned to, const std::string& z3,
           std::vector<Step>* trace, unsigned* first_bad, std::string* complaint) {
    script += "(assert (or false";
    for (unsigned t = from; t <= to; ++t) script += " bad_" + std::to_string(t);
    script += "))\n(check-sat)\n";
    std::string vars;
    for (unsigned t = 0; t <= to; ++t) {
        for (u32 k = 0; k < im.input_names.size(); ++k) vars += " " + xv(k, t);
        for (u32 u = 0; u < im.insts.size(); ++u)
            for (u32 j = 0; j < im.procs[im.insts[u].proc].reg_names.size(); ++j) vars += " " + sv(u, j, t);
        vars += " bad_" + std::to_string(t);
        for (u32 u = 0; u < im.insts.size(); ++u) {
            const ProcRec& p = im.procs[im.insts[u].proc];
            for (std::size_t a = 0; a < p.assert_names.size(); ++a)
                vars += " as_" + std::to_string(u) + "_" + std::to_string(a) + "_" + std::to_string(t);
            vars += " nf_" + std::to_string(u) + "_" + std::to_string(t);
        }
    }
    std::string out = run_solver(z3, script + "(get-value (" + vars + "))\n");
    std::string first = out.substr(0, out.find('\n'));
    if (first == "unsat") return false;
    if (first == "unknown" || first == "timeout") throw Unknown{};
    if (first != "sat") { *complaint = out.substr(0, 400); throw Error("smt: the solver said: " + out.substr(0, 300)); }
    auto v = parse_values(out.substr(out.find('\n')));
    trace->clear();
    *first_bad = to;
    for (unsigned t = 0; t <= to; ++t) {
        Step s;
        for (u32 k = 0; k < im.input_names.size(); ++k) s.inputs.push_back(v[xv(k, t)]);
        for (u32 u = 0; u < im.insts.size(); ++u) {
            std::vector<i64> r;
            for (u32 j = 0; j < im.procs[im.insts[u].proc].reg_names.size(); ++j) r.push_back(v[sv(u, j, t)]);
            s.regs.push_back(r);
        }
        trace->push_back(s);
        if (t >= from && v["bad_" + std::to_string(t)] && t < *first_bad) *first_bad = t;
    }
    trace->resize(*first_bad + 1);
    complaint->clear();
    const std::string T = std::to_string(*first_bad);
    for (u32 u = 0; u < im.insts.size(); ++u) {
        const ProcRec& p = im.procs[im.insts[u].proc];
        for (std::size_t a = 0; a < p.assert_names.size(); ++a)
            if (!v["as_" + std::to_string(u) + "_" + std::to_string(a) + "_" + T])
                *complaint += (complaint->empty() ? "" : ", ") + std::string("assert ") + im.insts[u].name + "." + p.assert_names[a];
        if (v["nf_" + std::to_string(u) + "_" + T])
            *complaint += (complaint->empty() ? "" : ", ") + std::string("a narrow obligation in ") + im.insts[u].name;
    }
    return true;
}

}  // namespace

void set_timeout(unsigned seconds) { g_timeout = seconds ? seconds : 1; }

Result bmc(const Image& im, unsigned k, const std::string& z3) {
    Result r;
    try {
    r.k = k;
    if (k == 0) { r.status = Result::NoFailureWithin; return r; }
    // one tick deeper at a time, so a counterexample is a shortest one
    for (unsigned t = 0; t < k; ++t) {
        unsigned bad_at = 0;
        if (query(im, unroll(im, t, true), t, t, z3, &r.trace, &bad_at, &r.detail)) {
            r.status = Result::Failed;
            r.k = bad_at;
            return r;
        }
        r.k = t + 1;
    }
    r.status = Result::NoFailureWithin;
    } catch (const Unknown&) {
        r.status = Result::Unknown;
        r.detail = "the solver gave up at tick " + std::to_string(r.k) + " (time limit " + std::to_string(g_timeout) +
                   " s; nonlinear arithmetic)";
    }
    return r;
}

Result induction(const Image& im, unsigned max_k, const std::string& z3) {
    Result r;
    for (unsigned k = 1; k <= max_k; ++k) {
        Result base = bmc(im, k, z3);                        // no bad tick in 0..k-1 from the start
        if (base.status == Result::Failed || base.status == Result::Unknown) return base;
        // step: from any typed state, k good ticks are followed by a good one
        std::string s = unroll(im, k, false);
        for (unsigned t = 0; t < k; ++t) s += "(assert (not bad_" + std::to_string(t) + "))\n";
        std::vector<Step> cti;
        unsigned at = 0;
        std::string complaint;
        try {
            if (!query(im, s, k, k, z3, &cti, &at, &complaint)) {
                r.status = Result::Proved;
                r.k = k;
                return r;
            }
        } catch (const Unknown&) {
            r.status = Result::Unknown;
            r.k = k;
            r.detail = "the solver gave up on the induction step at k = " + std::to_string(k) + " (time limit " +
                       std::to_string(g_timeout) + " s; nonlinear arithmetic)";
            return r;
        }
    }
    r.status = Result::Unknown;
    r.k = max_k;
    r.detail = "not " + std::to_string(max_k) + "-inductive: the property may need a stronger invariant or a larger k";
    return r;
}

std::string report(const Image& im, const Result& r) {
    std::ostringstream o;
    auto show = [&](u32 type, i64 v) {
        const Type& t = im.types[type];
        if (t.kind == Kind::Bool) return std::string(v ? "true" : "false");
        if (t.kind == Kind::Enum && v >= 0 && static_cast<std::size_t>(v) < t.tags.size()) return t.tags[v];
        return std::to_string(v);
    };
    // what there is to check: asserts, and the narrow nodes with a guard that is not constant 0
    std::size_t nasrt = 0, nnarrow = 0;
    for (const InstRec& ir : im.insts) {
        const ProcRec& p = im.procs[ir.proc];
        nasrt += p.assert_names.size();
        for (const TNode& n : im.templates[p.step].locals)
            if (atom::tag(n.atoms[0]) == Tag::Pri && atom::pri_op(n.atoms[0]) == Op::Narrow &&
                !(atom::tag(n.atoms[2]) == Tag::Int && atom::int_value(n.atoms[2]) == 0))
                ++nnarrow;
    }
    const std::string what = std::to_string(nasrt) + " assert(s), " + std::to_string(nnarrow) + " narrow obligation(s)";
    switch (r.status) {
    case Result::Proved:
        if (nasrt + nnarrow == 0) { o << "nothing to prove: no asserts and no narrow obligations\n"; break; }
        o << "PROVED: " << what << " hold in every reachable state (" << r.k << "-induction, Z3)\n";
        break;
    case Result::NoFailureWithin:
        o << "no failure within " << r.k << " ticks of the initial state, for any inputs: " << what
          << " (bounded model check, Z3)\n";
        break;
    case Result::Unknown:
        o << "UNKNOWN: " << r.detail << "\n";
        break;
    case Result::Failed: {
        o << "FAILS at tick " << r.k << ": " << r.detail << " (a counterexample, Z3)\n";
        for (std::size_t t = 0; t < r.trace.size(); ++t) {
            const Step& s = r.trace[t];
            o << "  tick " << t << ":";
            for (u32 k = 0; k < s.inputs.size(); ++k) o << " " << im.input_names[k] << "=" << show(im.input_types[k], s.inputs[k]);
            o << "  |";
            for (u32 u = 0; u < s.regs.size(); ++u) {
                const ProcRec& p = im.procs[im.insts[u].proc];
                for (u32 j = 0; j < s.regs[u].size(); ++j)
                    o << " " << im.insts[u].name << "." << p.reg_names[j] << "=" << show(p.reg_types[j], s.regs[u][j]);
            }
            o << "\n";
        }
        break;
    }
    }
    return o.str();
}

}  // namespace strachey::smt
