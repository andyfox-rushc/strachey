// The Strachey front end: lexer, parser (with machines, state tables and case) and
// elaborator. A port of strachey-0.1/strachey/{syntax,elab,prims}.py; see front.hpp.
#include "strachey/front.hpp"

#include "strachey/decompose.hpp"

#include <algorithm>
#include <cerrno>
#include <cstdlib>
#include <fstream>
#include <functional>
#include <map>
#include <numeric>
#include <memory>
#include <optional>
#include <set>
#include <sstream>

namespace strachey::front {
namespace {

[[noreturn]] void serr(int line, const std::string& msg) {
    throw Error(line ? "line " + std::to_string(line) + ": " + msg : msg);
}

std::string repr(const std::string& s) {   // Python's repr of a str, for messages
    if (s.find('\'') != std::string::npos && s.find('"') == std::string::npos) return "\"" + s + "\"";
    return "'" + s + "'";
}

// ------------------------------------------------------------------- lexer --

enum class TK { Int, Id, Kw, Sym, Eof };
struct Tok {
    TK kind;
    std::string text;
    int line;
};

const std::set<std::string> kKeywords = {
    "type", "enum", "const", "fn", "proc", "system", "reg", "let", "in", "next", "inst",
    "assert", "assume", "if", "then", "else", "and", "or", "xor", "not", "true", "false",
    "wrap", "sat", "narrow"};

bool is_alpha(char c) { return (c >= 'A' && c <= 'Z') || (c >= 'a' && c <= 'z') || c == '_'; }
bool is_digit(char c) { return c >= '0' && c <= '9'; }

std::vector<Tok> lex(const std::string& s) {
    std::vector<Tok> toks;
    std::size_t pos = 0;
    int line = 1;
    while (pos < s.size()) {
        char c = s[pos];
        if (c == ' ' || c == '\t' || c == '\r' || c == '\n') {
            if (c == '\n') line++;
            pos++;
            continue;
        }
        if (c == '-' && pos + 1 < s.size() && s[pos + 1] == '-') {
            while (pos < s.size() && s[pos] != '\n') pos++;
            continue;
        }
        std::size_t st = pos;
        if (is_digit(c)) {
            while (pos < s.size() && is_digit(s[pos])) pos++;
            toks.push_back({TK::Int, s.substr(st, pos - st), line});
            continue;
        }
        if (is_alpha(c)) {
            while (pos < s.size() && (is_alpha(s[pos]) || is_digit(s[pos]) || s[pos] == '\'')) pos++;
            std::string t = s.substr(st, pos - st);
            toks.push_back({kKeywords.count(t) ? TK::Kw : TK::Id, t, line});
            continue;
        }
        static const char* two[] = {"..", "->", "==", "!=", "<<", ">>", "<=", ">="};
        bool done = false;
        for (const char* t : two)
            if (s.compare(pos, 2, t) == 0) {
                toks.push_back({TK::Sym, t, line});
                pos += 2;
                done = true;
                break;
            }
        if (done) continue;
        if (std::string("-+*/%^()[]{},:=<>.;&|~").find(c) != std::string::npos) {
            toks.push_back({TK::Sym, std::string(1, c), line});
            pos++;
            continue;
        }
        serr(line, "unexpected character " + repr(std::string(1, c)));
    }
    toks.push_back({TK::Eof, "", line});
    return toks;
}

// --------------------------------------------------------------------- AST --

struct Expr;
struct TyAst;
using E = std::shared_ptr<const Expr>;
using T = std::shared_ptr<const TyAst>;

enum class EK { Num, Bool, Var, Field, Bin, Un, If, Let, Call, Conv, Index };

struct Expr {
    explicit Expr(EK kind) : k(kind) {}
    EK k;
    int line = 0;
    i64 v = 0;              // Num, Bool
    std::string name;       // Var, Field base, Let name, Call name
    std::string field;      // Field
    std::string op;         // Bin, Un, Conv kind
    E a, b, c;              // operands: Bin l r; Un e; If c t e; Let e body; Conv e
    std::vector<E> args;    // Call
    T ty;                   // Conv
};

E mk(Expr x) { return std::make_shared<const Expr>(std::move(x)); }
E num(i64 v, int line) { Expr x(EK::Num); x.v = v; x.line = line; return mk(x); }
E boollit(bool v, int line) { Expr x(EK::Bool); x.v = v; x.line = line; return mk(x); }
E var(const std::string& n, int line) { Expr x(EK::Var); x.name = n; x.line = line; return mk(x); }
E field(const std::string& b, const std::string& f, int line) {
    Expr x(EK::Field); x.name = b; x.field = f; x.line = line; return mk(x);
}
E bin(const std::string& op, E l, E r, int line) {
    Expr x(EK::Bin); x.op = op; x.a = l; x.b = r; x.line = line; return mk(x);
}
E un(const std::string& op, E e, int line) { Expr x(EK::Un); x.op = op; x.a = e; x.line = line; return mk(x); }
E ifx(E c, E t, E e, int line) { Expr x(EK::If); x.a = c; x.b = t; x.c = e; x.line = line; return mk(x); }

enum class TyK { Name, Int, Mod, Bits };
struct TyAst {
    TyK k;
    std::string name;
    E lo, hi;   // Int; Mod uses lo for the modulus
    int line = 0;
    // `T as R` (M3): the representation chosen for T's values; empty = abstract (the tools
    // choose). It never changes what a design means (formal/Strachey/Repr.lean).
    std::string repr;
    std::vector<E> rargs;
};

struct Port {
    std::string name;
    T ty;
};

template <class V>
struct OMap {   // a Python dict: insertion order, and re-assignment keeps the position
    std::vector<std::string> keys;
    std::map<std::string, V> m;
    void set(const std::string& k, V v) {
        if (!m.count(k)) keys.push_back(k);
        m[k] = std::move(v);
    }
    const V* get(const std::string& k) const {
        auto it = m.find(k);
        return it == m.end() ? nullptr : &it->second;
    }
    bool has(const std::string& k) const { return m.count(k) != 0; }
};

struct RegD { std::string name; T ty; E init; int line; };
struct NamedE { std::string name; E e; int line; };
struct InstD {
    std::string name, proc;
    std::vector<E> args;
    OMap<E> kwargs;
    int line;
};

// mem NAME: T[N] = init: a memory of N words (M3); init is one value or a list of N
struct MemD {
    std::string name; T ty; E size; std::vector<E> init; bool list = false; int line = 0;
    bool table = false;   // table NAME: T[N] = [...] (M5): read-only words shared by all instances
};
// write NAME[addr] = value [when cond]
struct WriteD { std::string name; E addr, value, cond; int line = 0; };

struct ProcDecl {
    std::string name;
    std::vector<Port> inputs, outputs;
    std::vector<RegD> regs;
    std::vector<MemD> mems;
    std::vector<WriteD> writes;
    struct Decomp { std::string inst; std::vector<E> moduli; int line; };
    std::vector<Decomp> decomps;   // decompose INST by {mod d, ...} (systems; spec §3, §5)
    std::vector<NamedE> lets, nexts, assigns, asserts;
    std::vector<InstD> insts;
    std::vector<std::pair<E, int>> assumes;
    bool is_system = false;
    int line = 0;
};

struct FnDecl {
    std::string name;
    std::vector<std::pair<std::string, T>> params;   // type may be null
    T ret;
    E body;
    int line = 0;
};

// circuit NAME = cexpr (M3): μFP's combinators on processes (formal/Strachey/Mu.lean)
struct CExpr {
    enum K { Name, Seq, Par, Map, Row, Col, Loop, Delay } k = Name;
    std::string name;                  // Name
    std::shared_ptr<const CExpr> a, b; // Seq, Par: a b; Map, Row, Col, Loop: a
    E n;                               // Map, Row, Col: the count; Loop, Delay: the initial value
    T ty;                              // Delay
    int line = 0;
};
using CE = std::shared_ptr<const CExpr>;
struct CircuitDecl { std::string name; CE e; int line = 0; };

struct Program {
    OMap<T> types;
    OMap<std::vector<std::string>> enums;
    OMap<E> consts;
    OMap<std::shared_ptr<FnDecl>> fns;
    OMap<std::shared_ptr<ProcDecl>> procs;
    OMap<std::shared_ptr<CircuitDecl>> circuits;
};

// ------------------------------------------------------------ desugaring --

E case_of(E scrut, const std::vector<std::pair<E, E>>& arms, int line) {
    // nested ifs; the last arm is the fallback (its pattern is not tested)
    if (arms.empty()) serr(line, "a case needs an arm");
    E e = arms.back().second;
    for (std::size_t i = arms.size() - 1; i-- > 0;) {
        if (!arms[i].first) serr(line, "_ must be the last arm");
        e = ifx(bin("==", scrut, arms[i].first, line), arms[i].second, e, line);
    }
    return e;
}

std::vector<E> values_of(const Program& prog, const T& ty, int line) {
    if (ty->k == TyK::Name && ty->name == "Bool") return {boollit(false, line), boollit(true, line)};
    if (ty->k == TyK::Name && prog.enums.has(ty->name)) {
        std::vector<E> r;
        for (auto& m : *prog.enums.get(ty->name)) r.push_back(field(ty->name, m, line));
        return r;
    }
    if (ty->k == TyK::Name && prog.types.has(ty->name)) return values_of(prog, *prog.types.get(ty->name), line);
    if (ty->k == TyK::Int && ty->lo->k == EK::Num && ty->hi->k == EK::Num && ty->hi->v - ty->lo->v < 64) {
        std::vector<E> r;
        for (i64 v = ty->lo->v; v <= ty->hi->v; ++v) r.push_back(num(v, line));
        return r;
    }
    serr(line, "a state table's inputs must be Bool, an enum or a small Int[lo..hi]");
}

E subst_states(const E& e, const std::vector<std::string>& states, const std::string& ename) {
    // in a machine body a bare state name stands for that state
    auto is_state = [&](const std::string& n) {
        for (auto& s : states)
            if (s == n) return true;
        return false;
    };
    auto f = [&](const E& x) { return subst_states(x, states, ename); };
    switch (e->k) {
    case EK::Var: return is_state(e->name) ? field(ename, e->name, e->line) : e;
    case EK::Bin: return bin(e->op, f(e->a), f(e->b), e->line);
    case EK::Un: return un(e->op, f(e->a), e->line);
    case EK::If: return ifx(f(e->a), f(e->b), f(e->c), e->line);
    case EK::Let: {
        Expr x = *e;
        x.a = f(e->a);
        if (!is_state(e->name)) x.b = f(e->b);
        return mk(x);
    }
    case EK::Call: {
        Expr x = *e;
        for (auto& a : x.args) a = f(a);
        return mk(x);
    }
    case EK::Conv: {
        Expr x = *e;
        x.a = f(e->a);
        return mk(x);
    }
    case EK::Index: {
        Expr x = *e;
        x.a = f(e->a);
        if (e->b) x.b = f(e->b);
        return mk(x);
    }
    default: return e;
    }
}

// ------------------------------------------------------------------ parser --

class Parser {
public:
    explicit Parser(const std::string& src) : toks_(lex(src)) {}

    Program program() {
        Program p;
        while (t().kind != TK::Eof) {
            int line = t().line;
            if (opt("type")) {
                std::string n = ident(); eat("="); p.types.set(n, type());
            } else if (opt("enum")) {
                std::string n = ident(); eat("{");
                std::vector<std::string> ms{ident()};
                while (opt(",")) ms.push_back(ident());
                eat("}");
                p.enums.set(n, ms);
            } else if (opt("const")) {
                std::string n = ident(); eat("="); p.consts.set(n, expr());
            } else if (opt("fn")) {
                auto f = std::make_shared<FnDecl>();
                f->name = ident(); f->line = line;
                eat("(");
                if (!at(")"))
                    while (true) {
                        std::string pn = ident();
                        T pt = opt(":") ? type() : nullptr;
                        f->params.emplace_back(pn, pt);
                        if (!opt(",")) break;
                    }
                eat(")");
                if (opt("->")) f->ret = type();
                eat("=");
                f->body = expr();
                p.fns.set(f->name, f);
            } else if (at("proc") || at("system")) {
                auto d = proc();
                p.procs.set(d->name, d);
            } else if (t().kind == TK::Id && t().text == "machine") {
                auto d = machine(p);
                p.procs.set(d->name, d);
            } else if (at_id("circuit") && peek().kind == TK::Id && peek(2).text == "=") {
                i_++;
                auto c = std::make_shared<CircuitDecl>();
                c->name = ident(); c->line = line;
                eat("=");
                c->e = cexpr();
                if (p.procs.has(c->name) || p.circuits.has(c->name))
                    serr(line, "circuit " + c->name + ": the name is taken");
                p.circuits.set(c->name, c);
            } else {
                err("expected a declaration");
            }
            opt(";");
        }
        return p;
    }

private:
    std::vector<Tok> toks_;
    std::size_t i_ = 0;

    const Tok& t() const { return toks_[i_]; }
    const Tok& peek(int k = 1) const { return toks_[std::min(i_ + k, toks_.size() - 1)]; }
    [[noreturn]] void err(const std::string& msg) const {
        serr(t().line, msg + " (at " + repr(t().text) + ")");
    }
    bool at(const std::string& s) const { return t().text == s && (t().kind == TK::Kw || t().kind == TK::Sym); }
    void eat(const std::string& s) {
        if (!at(s)) err("expected " + repr(s));
        i_++;
    }
    bool opt(const std::string& s) {
        if (at(s)) { i_++; return true; }
        return false;
    }
    std::string ident() {
        if (t().kind != TK::Id) err("expected identifier");
        return toks_[i_++].text;
    }
    bool at_id(const std::string& s) const { return t().kind == TK::Id && t().text == s; }

    std::vector<Port> ports() {
        eat("(");
        std::vector<Port> ps;
        if (!at(")"))
            while (true) {
                std::string n = ident(); eat(":");
                ps.push_back({n, type()});
                if (!opt(",")) break;
            }
        eat(")");
        return ps;
    }

    std::shared_ptr<ProcDecl> proc() {
        auto d = std::make_shared<ProcDecl>();
        d->is_system = t().text == "system";
        d->line = t().line;
        i_++;
        d->name = ident();
        d->inputs = ports();
        eat("->");
        d->outputs = ports();
        eat("{");
        while (!opt("}")) proc_stmt(*d);
        return d;
    }

    void proc_stmt(ProcDecl& d) {
        int line = t().line;
        if (opt("reg")) {
            std::string n = ident(); eat(":"); T ty = type(); eat("=");
            d.regs.push_back({n, ty, expr(), line});
        } else if (opt("let")) {
            std::string n = ident(); eat("=");
            d.lets.push_back({n, expr(), line});
        } else if (opt("next")) {
            std::string n = ident(); eat("=");
            d.nexts.push_back({n, expr(), line});
        } else if (opt("inst")) {
            InstD in;
            in.name = ident(); eat("="); in.proc = ident(); in.line = line;
            call_args(in.args, in.kwargs);
            d.insts.push_back(std::move(in));
        } else if (opt("assert")) {
            std::string n = ident(); eat(":");
            d.asserts.push_back({n, expr(), line});
        } else if (opt("assume")) {
            d.assumes.emplace_back(expr(), line);
        } else if ((at_id("mem") || at_id("table")) && peek().kind == TK::Id && peek(2).text == ":") {
            MemD m;
            m.table = t().text == "table";
            i_++;
            m.name = ident(); m.line = line;
            eat(":");
            m.ty = type();
            eat("["); m.size = expr(); eat("]");
            eat("=");
            if (opt("[")) {
                m.list = true;
                m.init.push_back(expr());
                while (opt(",")) m.init.push_back(expr());
                eat("]");
            } else {
                m.init.push_back(expr());
            }
            d.mems.push_back(std::move(m));
        } else if (at_id("decompose") && peek().kind == TK::Id && peek(2).text == "by") {
            i_ += 3;
            ProcDecl::Decomp dc;
            dc.inst = toks_[i_ - 2].text;
            dc.line = line;
            eat("{");
            while (true) {
                if (at_id("mod")) i_++;
                dc.moduli.push_back(expr());
                if (!opt(",")) break;
            }
            eat("}");
            d.decomps.push_back(std::move(dc));
        } else if (at_id("write") && peek().kind == TK::Id && peek(2).text == "[") {
            i_++;
            WriteD w;
            w.name = ident(); w.line = line;
            eat("["); w.addr = expr(); eat("]");
            eat("=");
            w.value = expr();
            if (at_id("when")) {
                i_++;
                w.cond = expr();
            }
            d.writes.push_back(std::move(w));
        } else if (t().kind == TK::Id) {
            std::string n = ident(); eat("=");
            d.assigns.push_back({n, expr(), line});
        } else {
            err("expected a process statement");
        }
        opt(";");
    }

    struct Trans { std::string src, dst; E cond; int line; };

    std::shared_ptr<ProcDecl> machine(Program& prog) {
        int line = t().line;
        i_++;
        auto d = std::make_shared<ProcDecl>();
        d->name = ident();
        d->line = line;
        d->inputs = ports();
        eat("->");
        d->outputs = ports();
        eat("{");
        if (!at_id("state")) err("a machine starts with its states: state S0, S1, ...");
        i_++;
        std::vector<std::string> states{ident()};
        while (opt(",")) states.push_back(ident());
        opt(";");
        std::set<std::string> uniq(states.begin(), states.end());
        if (uniq.size() != states.size()) serr(line, "a state is named twice");
        std::string ename = d->name + "_state";
        if (prog.enums.has(ename)) serr(line, ename + " is already declared");
        prog.enums.set(ename, states);
        std::vector<Trans> trans;
        E table;
        while (!opt("}")) {
            int tl = t().line;
            if (at_id("table") && peek().text != "=") {
                if (table) err("a machine has one state table");
                table = state_table(prog, d->inputs, states, ename, tl);
            } else if (t().kind == TK::Id && peek().text == "->") {
                std::string src = ident();
                eat("->");
                std::string dst = ident();
                E cond;
                if (at_id("when")) {
                    i_++;
                    cond = expr();
                }
                for (auto& x : {src, dst})
                    if (x != "_" && !uniq.count(x)) serr(tl, x + " is not a state of " + d->name);
                if (dst == "_") serr(tl, "a transition goes to a state, not _");
                trans.push_back({src, dst, cond, tl});
                opt(";");
            } else {
                proc_stmt(*d);
            }
        }
        if (table && !trans.empty()) serr(line, "a machine has transitions or a state table, not both");
        auto sub = [&](const E& e) { return subst_states(e, states, ename); };
        auto st = [&](const std::string& n) { return field(ename, n, line); };
        E cur = var("state", line);
        E nxt;
        if (table) {
            nxt = table;
        } else {
            std::vector<std::pair<E, E>> arms;
            for (auto& sname : states) {
                E e = st(sname);
                std::vector<const Trans*> ts;
                for (auto& tr : trans)
                    if (tr.src == sname || tr.src == "_") ts.push_back(&tr);
                for (auto it = ts.rbegin(); it != ts.rend(); ++it)
                    e = (*it)->cond ? ifx(sub((*it)->cond), st((*it)->dst), e, (*it)->line) : st((*it)->dst);
                arms.emplace_back(st(sname), e);
            }
            nxt = case_of(cur, arms, line);
        }
        auto tyname = std::make_shared<TyAst>(TyAst{TyK::Name, ename, nullptr, nullptr, line, "", {}});
        d->regs.insert(d->regs.begin(), RegD{"state", tyname, st(states[0]), line});
        d->nexts.push_back({"state", sub(nxt), line});
        for (auto* v : {&d->lets, &d->assigns, &d->nexts, &d->asserts})
            for (auto& x : *v) x.e = sub(x.e);
        for (auto& a : d->assumes) a.first = sub(a.first);
        for (auto& w : d->writes) {
            w.addr = sub(w.addr);
            w.value = sub(w.value);
            if (w.cond) w.cond = sub(w.cond);
        }
        return d;
    }

    E state_table(const Program& prog, const std::vector<Port>& ins, const std::vector<std::string>& states,
                  const std::string& ename, int line) {
        // table x { ... } or table (x, y) { ... }: columns in mixed radix, the first input fastest
        i_++;
        std::vector<std::string> names;
        if (opt("(")) {
            names.push_back(ident());
            while (opt(",")) names.push_back(ident());
            eat(")");
        } else {
            names.push_back(ident());
        }
        std::vector<std::vector<E>> doms;
        for (auto& n : names) {
            const Port* p = nullptr;
            for (auto& q : ins)
                if (q.name == n) p = &q;   // the last port of that name, as a dict would keep
            if (!p) serr(line, n + " is not an input");
            doms.push_back(values_of(prog, p->ty, line));
        }
        std::size_t cols = 1;
        for (auto& dv : doms) cols *= dv.size();
        eat("{");
        auto is_state = [&](const std::string& x) {
            for (auto& s : states)
                if (s == x) return true;
            return false;
        };
        std::map<std::string, std::vector<std::string>> rows;
        while (!opt("}")) {
            int rl = t().line;
            std::string src = ident();
            if (!is_state(src)) serr(rl, src + " is not a state");
            if (rows.count(src)) serr(rl, src + " has two rows");
            eat(":");
            std::vector<std::string> row{ident()};
            while (opt(",")) row.push_back(ident());
            opt(";");
            if (row.size() != cols)
                serr(rl, "row " + src + " has " + std::to_string(row.size()) + " entries; the inputs have " +
                             std::to_string(cols) + " combinations");
            for (auto& x : row)
                if (!is_state(x)) serr(rl, x + " is not a state");
            rows[src] = row;
        }
        std::string missing;
        for (auto& x : states)
            if (!rows.count(x)) missing += (missing.empty() ? "" : ", ") + x;
        if (!missing.empty()) serr(line, "the table has no row for " + missing);
        auto st = [&](const std::string& n) { return field(ename, n, line); };
        std::vector<std::size_t> radix{1};
        for (std::size_t k = 0; k + 1 < doms.size(); ++k) radix.push_back(radix.back() * doms[k].size());
        std::function<E(const std::vector<std::string>&, int, std::size_t)> sel =
            [&](const std::vector<std::string>& row, int k, std::size_t idx) -> E {
            if (k < 0) return st(row[idx]);
            std::vector<std::pair<E, E>> arms;
            for (std::size_t j = 0; j < doms[k].size(); ++j)
                arms.emplace_back(doms[k][j], sel(row, k - 1, idx + j * radix[k]));
            return case_of(var(names[k], line), arms, line);
        };
        std::vector<std::pair<E, E>> arms;
        for (auto& sname : states) arms.emplace_back(st(sname), sel(rows[sname], int(doms.size()) - 1, 0));
        return case_of(var("state", line), arms, line);
    }

    // case EXPR of { P -> E, ..., _ -> E }
    E case_expr(int line) {
        E scrut = expr();
        if (!at_id("of")) err("expected 'of'");
        i_++;
        eat("{");
        std::vector<std::pair<E, E>> arms;
        E deflt;
        while (!opt("}")) {
            if (deflt) err("_ must be the last arm of a case");
            if (at_id("_")) {
                i_++;
                eat("->");
                deflt = expr();
            } else {
                E pat = primary();
                eat("->");
                arms.emplace_back(pat, expr());
            }
            if (!opt(",")) opt(";");
        }
        if (deflt) arms.emplace_back(nullptr, deflt);
        return case_of(scrut, arms, line);
    }

    void call_args(std::vector<E>& args, OMap<E>& kwargs) {
        eat("(");
        if (!at(")"))
            while (true) {
                if (t().kind == TK::Id && peek().text == "=") {
                    std::string k = ident(); eat("=");
                    kwargs.set(k, expr());
                } else {
                    args.push_back(expr());
                }
                if (!opt(",")) break;
            }
        eat(")");
    }

    // cexpr := cpar ; cpar := cseq ('||' cseq)* ; cseq := cterm (';' cterm)*  (';' binds
    // tighter, as ⨾ does in Mu.lean)
    CE cexpr() {
        CE l = cseq();
        while (at("|") && peek().text == "|") {
            int line = t().line;
            i_ += 2;
            CExpr x; x.k = CExpr::Par; x.a = l; x.b = cseq(); x.line = line;
            l = std::make_shared<const CExpr>(x);
        }
        return l;
    }
    CE cseq() {
        CE l = cterm();
        // a ';' before the next declaration ends the circuit
        while (at(";") && (peek().kind == TK::Id || peek().text == "(") &&
               !((peek().text == "circuit" || peek().text == "machine") && peek(2).kind == TK::Id)) {
            int line = t().line;
            i_++;
            CExpr x; x.k = CExpr::Seq; x.a = l; x.b = cterm(); x.line = line;
            l = std::make_shared<const CExpr>(x);
        }
        return l;
    }
    CE cterm() {
        CExpr x;
        x.line = t().line;
        if (opt("(")) {
            CE e = cexpr();
            eat(")");
            return e;
        }
        std::string n = ident();
        static const std::map<std::string, CExpr::K> forms = {
            {"map", CExpr::Map}, {"row", CExpr::Row}, {"col", CExpr::Col}, {"loop", CExpr::Loop}};
        if (n == "delay" && at("<")) {
            x.k = CExpr::Delay;
            eat("<"); x.ty = type(); eat(">");
            eat("("); x.n = expr(); eat(")");
        } else if (forms.count(n) && at("(")) {
            x.k = forms.at(n);
            eat("(");
            if (x.k == CExpr::Loop) {
                x.a = cexpr(); eat(","); x.n = expr();
            } else {
                x.n = expr(); eat(","); x.a = cexpr();
            }
            eat(")");
        } else {
            x.k = CExpr::Name;
            x.name = n;
        }
        return std::make_shared<const CExpr>(x);
    }

    T type() {
        T base = base_type();
        if (!at_id("as")) return base;
        i_++;
        auto t2 = std::make_shared<TyAst>(*base);
        t2->line = t().line;
        t2->repr = ident();
        if (opt("(")) {
            t2->rargs.push_back(expr());
            while (opt(",")) t2->rargs.push_back(expr());
            eat(")");
        }
        return t2;
    }

    T base_type() {
        int line = t().line;
        std::string n = ident();
        if (n == "Int" && opt("[")) {
            E lo = expr(); eat(".."); E hi = expr(); eat("]");
            return std::make_shared<TyAst>(TyAst{TyK::Int, "", lo, hi, line, "", {}});
        }
        if (n == "Mod" && opt("[")) {
            E m = expr(); eat("]");
            return std::make_shared<TyAst>(TyAst{TyK::Mod, "", m, nullptr, line, "", {}});
        }
        if (n == "Bits" && opt("[")) {   // M3: Bits[n] is Mod[2^n], with the bit operators
            E w = expr(); eat("]");
            return std::make_shared<TyAst>(TyAst{TyK::Bits, "", w, nullptr, line, "", {}});
        }
        return std::make_shared<TyAst>(TyAst{TyK::Name, n, nullptr, nullptr, line, "", {}});
    }

    E expr() {
        int line = t().line;
        if (opt("if")) {
            E c = expr(); eat("then"); E th = expr(); eat("else");
            return ifx(c, th, expr(), line);
        }
        if (opt("let")) {
            Expr x(EK::Let);
            x.line = line;
            x.name = ident(); eat("="); x.a = expr(); eat("in"); x.b = expr();
            return mk(x);
        }
        return binary(0);
    }

    E binary(int lvl) {
        static const std::vector<std::vector<std::string>> levels = {
            {"or"}, {"xor"}, {"and"}, {}, {"|"}, {"&"}, {"<<", ">>"}, {"+", "-"}, {"*", "/", "%"}};
        if (lvl == int(levels.size())) return unary();
        auto& ops = levels[lvl];
        if (ops.empty()) {   // non-associative comparisons
            E l = binary(lvl + 1);
            for (const char* c : {"==", "!=", "<", "<=", ">", ">="})
                if (at(c)) {
                    std::string op = t().text;
                    int line = t().line;
                    i_++;
                    return bin(op, l, binary(lvl + 1), line);
                }
            return l;
        }
        E l = binary(lvl + 1);
        while (true) {
            bool hit = false;
            for (auto& o : ops)
                if (at(o)) hit = true;
            if (!hit) break;
            std::string op = t().text;
            int line = t().line;
            i_++;
            l = bin(op, l, binary(lvl + 1), line);
        }
        return l;
    }

    E unary() {
        int line = t().line;
        if (opt("-")) return un("-", unary(), line);
        if (opt("not")) return un("not", unary(), line);
        if (opt("~")) return un("~", unary(), line);
        return power();
    }

    E power() {
        E b = primary();
        if (at("^")) {
            int line = t().line;
            i_++;
            return bin("^", b, unary(), line);   // right associative
        }
        return b;
    }

    E primary() {
        Tok tk = t();
        if (tk.kind == TK::Int) {
            i_++;
            errno = 0;
            char* end = nullptr;
            long long v = std::strtoll(tk.text.c_str(), &end, 10);
            if (errno) serr(tk.line, "integer " + tk.text + " is too large");
            return num(v, tk.line);
        }
        if (opt("true")) return boollit(true, tk.line);
        if (opt("false")) return boollit(false, tk.line);
        if (opt("(")) {
            E e = expr(); eat(")");
            return e;
        }
        if (at("wrap") || at("sat") || at("narrow")) {
            i_++;
            Expr x(EK::Conv);
            x.op = tk.text;
            x.line = tk.line;
            eat("<"); x.ty = type(); eat(">");
            eat("("); x.a = expr(); eat(")");
            return mk(x);
        }
        if (tk.kind == TK::Id && tk.text == "case") {
            const std::string& nt = peek().text;
            if (nt != "(" && nt != "." && nt != ")" && nt != "," && nt != "=" && nt != "}") {
                i_++;
                return case_expr(tk.line);
            }
        }
        if (tk.kind == TK::Id) {
            std::string n = ident();
            if (at("(")) {
                Expr x(EK::Call);
                x.name = n;
                x.line = tk.line;
                OMap<E> kw;
                call_args(x.args, kw);
                if (!kw.keys.empty()) err("named arguments are only for inst");
                return mk(x);
            }
            if (opt(".")) return field(n, ident(), tk.line);
            if (opt("[")) {   // a memory read
                Expr x(EK::Index);
                x.name = n;
                x.line = tk.line;
                x.a = expr();
                if (opt("..")) x.b = expr();   // a slice of a Bits value: x[hi..lo]
                eat("]");
                return mk(x);
            }
            return var(n, tk.line);
        }
        err("expected an expression");
    }
};

// ------------------------------------------------------------------- types --

Type tbool() { return Type{}; }
Type tint(i64 lo, i64 hi) {
    if (lo > hi) throw Error("empty integer range Int[" + std::to_string(lo) + ".." + std::to_string(hi) + "]");
    Type t;
    t.kind = Kind::Int; t.lo = lo; t.hi = hi;
    return t;
}
Type tmod(i64 m) {
    if (m < 1) throw Error("Mod[" + std::to_string(m) + "]: modulus must be >= 1");
    Type t;
    t.kind = Kind::Mod; t.lo = 0; t.hi = m - 1;
    return t;
}
Type tenum(const std::string& name, const std::vector<std::string>& ms) {
    Type t;
    t.kind = Kind::Enum; t.lo = 0; t.hi = i64(ms.size()) - 1; t.ename = name; t.tags = ms;
    return t;
}
std::string pretty(const Type& t) {
    switch (t.kind) {
    case Kind::Bool: return "Bool";
    case Kind::Int: return "Int[" + std::to_string(t.lo) + ".." + std::to_string(t.hi) + "]";
    case Kind::Mod: return "Mod[" + std::to_string(t.modulus()) + "]";
    case Kind::Enum: return t.ename;
    }
    return "?";
}
bool is(const Type& t, Kind k) { return t.kind == k; }
bool subtype(const Type& a, const Type& b) {
    if (is(a, Kind::Int) && is(b, Kind::Int)) return b.lo <= a.lo && a.hi <= b.hi;
    return a == b;
}

std::string pretty_list(const std::vector<Type>& ts) {
    std::string s;
    for (std::size_t i = 0; i < ts.size(); ++i) s += (i ? ", " : "") + pretty(ts[i]);
    return s;
}

Type corners(i64 (*f)(i64, i64), const Type& a, const Type& b) {
    i64 v[4] = {f(a.lo, b.lo), f(a.lo, b.hi), f(a.hi, b.lo), f(a.hi, b.hi)};
    return tint(*std::min_element(v, v + 4), *std::max_element(v, v + 4));
}

// Result type of op on operand types (prims.result_type); throws Error when ill-typed.
Type result_type(Op op, const std::vector<Type>& ts, const Type* target) {
    auto need = [](bool c, const std::string& msg) {
        if (!c) throw Error(msg);
    };
    std::string name = op_name(op);
    auto all = [&](Kind k) {
        for (auto& t : ts)
            if (!is(t, k)) return false;
        return true;
    };
    auto ints = [&] { need(all(Kind::Int), "`" + name + "` needs Int operands, got " + pretty_list(ts)); };
    switch (op) {
    case Op::Add: case Op::Sub: case Op::Mul: case Op::Min: case Op::Max: {
        ints();
        const Type &a = ts[0], &b = ts[1];
        if (op == Op::Add) return tint(a.lo + b.lo, a.hi + b.hi);
        if (op == Op::Sub) return tint(a.lo - b.hi, a.hi - b.lo);
        if (op == Op::Mul) return corners([](i64 x, i64 y) { return x * y; }, a, b);
        if (op == Op::Min) return tint(std::min(a.lo, b.lo), std::min(a.hi, b.hi));
        return tint(std::max(a.lo, b.lo), std::max(a.hi, b.hi));
    }
    case Op::Neg: ints(); return tint(-ts[0].hi, -ts[0].lo);
    case Op::Abs: {
        ints();
        const Type& a = ts[0];
        if (a.lo >= 0) return a;
        if (a.hi <= 0) return tint(-a.hi, -a.lo);
        return tint(0, std::max(-a.lo, a.hi));
    }
    case Op::Div: case Op::Mod: {
        ints();
        const Type &a = ts[0], &b = ts[1];
        need(!(b.lo <= 0 && 0 <= b.hi), "division by a value of type " + pretty(b) +
                                            ", which may be 0; narrow or sat the divisor to a range excluding 0");
        if (op == Op::Div) return corners([](i64 x, i64 y) { return fdiv(x, y); }, a, b);
        if (b.lo > 0) {
            if (a.lo >= 0 && a.hi < b.lo) return a;
            return tint(0, b.hi - 1);
        }
        return tint(b.lo + 1, 0);
    }
    case Op::Eq: case Op::Ne: {
        const Type &a = ts[0], &b = ts[1];
        need(a.kind == b.kind, "cannot compare " + pretty(a) + " with " + pretty(b));
        need(is(a, Kind::Int) || a == b, "cannot compare " + pretty(a) + " with " + pretty(b));
        return tbool();
    }
    case Op::Lt: case Op::Le: {
        bool anymod = false;
        for (auto& t : ts) anymod |= is(t, Kind::Mod);
        need(all(Kind::Int), "ordering needs Int operands, got " + pretty_list(ts) +
                                 (anymod ? "; Mod[m] is a ring with no order: use val(x)" : ""));
        return tbool();
    }
    case Op::And: case Op::Or: case Op::Xor:
        if (all(Kind::Bool)) return tbool();
        // M7: bitwise on non-negative Int values (the carriers of Bits[n]); every executor computes
        // these as bitwise operators, and on Bool's 0 and 1 they are the logical ones
        need(all(Kind::Int) && ts[0].lo >= 0 && ts[1].lo >= 0,
             "`" + name + "` needs Bool operands");   // the prototype's words: Bits reach these by &, |, xor
        if (op == Op::And) return tint(0, std::min(ts[0].hi, ts[1].hi));
        {
            i64 hi = std::max(ts[0].hi, ts[1].hi), all1 = 0;
            while (all1 < hi) all1 = all1 * 2 + 1;   // the smallest 2^k - 1 >= both
            return tint(0, all1);
        }
    case Op::Not:
        need(all(Kind::Bool), "`" + name + "` needs Bool operands");
        return tbool();
    case Op::MAdd: case Op::MSub: case Op::MMul: case Op::MNeg: {
        bool same = all(Kind::Mod);
        for (auto& t : ts) same = same && t.hi == ts[0].hi;
        need(same, "`" + name + "` needs Mod operands with one modulus, got " + pretty_list(ts));
        return ts[0];
    }
    case Op::Val:
        need(is(ts[0], Kind::Mod) || is(ts[0], Kind::Enum), "val() takes a Mod or Enum value");
        return tint(ts[0].lo, ts[0].hi);
    case Op::Mux: {
        const Type &c = ts[0], &a = ts[1], &b = ts[2];
        need(is(c, Kind::Bool), "if-condition must be Bool");
        if (is(a, Kind::Int) && is(b, Kind::Int)) return tint(std::min(a.lo, b.lo), std::max(a.hi, b.hi));
        need(a == b, "if-branches have different types " + pretty(a) + " / " + pretty(b));
        return a;
    }
    case Op::Wrap: {
        const Type& a = ts[0];
        need(target && (is(*target, Kind::Int) || is(*target, Kind::Mod)), "wrap<T> needs an Int or Mod target");
        if (is(a, Kind::Mod))
            need(is(*target, Kind::Mod) && a.modulus() % target->modulus() == 0,
                 "wrap<" + pretty(*target) + "> of " + pretty(a) +
                     " is not a function on residues (needs a modulus dividing " + std::to_string(a.modulus()) +
                     "); use val() first");
        else
            need(is(a, Kind::Int), "wrap<> of " + pretty(a));
        return *target;
    }
    case Op::Sat:
        need(is(ts[0], Kind::Int) && target && is(*target, Kind::Int), "sat<> converts Int to Int");
        return *target;
    case Op::Narrow:
        need(is(ts[0], Kind::Int) && target && is(*target, Kind::Int), "narrow<> converts Int to Int");
        need(is(ts[1], Kind::Bool), "narrow guard must be Bool");
        return *target;
    case Op::MRd:   // a memory read: the word type, given by the memory
    case Op::Tbl:   // a table read: the table's type
        return *target;
    case Op::Count: break;
    }
    throw Error("unknown operator " + name);
}

// --------------------------------------------------------------- builder --

class Builder {
public:
    std::vector<sg::Node> nodes;

    int leaf(sg::NodeKind kind, const Type& ty, const std::string& name, i64 value = 0) {
        sg::Node n;
        n.kind = kind; n.type = ty; n.name = name; n.value = value;
        nodes.push_back(n);
        return int(nodes.size()) - 1;
    }

    int cnst(const Type& ty, i64 v) {
        std::string key = "const|" + ty.token() + "|" + std::to_string(v);
        auto it = cse_.find(key);
        if (it != cse_.end()) return it->second;
        sg::Node n;
        n.kind = sg::NodeKind::Const; n.type = ty; n.value = v;
        nodes.push_back(n);
        return cse_[key] = int(nodes.size()) - 1;
    }

    const Type& ty(int i) const { return nodes[i].type; }
    std::optional<i64> cval(int i) const {
        if (nodes[i].kind == sg::NodeKind::Const) return nodes[i].value;
        return std::nullopt;
    }

    int op(Op op, std::vector<int> args, const Type* target = nullptr, int line = 0) {
        std::vector<Type> ts;
        for (int a : args) ts.push_back(ty(a));
        Type t;
        try {
            t = result_type(op, ts, target);
        } catch (const Error& e) {
            serr(line, e.what());
        }
        std::vector<std::optional<i64>> cs;
        bool allc = true;
        for (int a : args) {
            cs.push_back(cval(a));
            allc = allc && cs.back().has_value();
        }
        if (allc && op != Op::MRd && op != Op::Tbl) {   // constant folding (a memory read is not a constant)
            i64 x = *cs[0], y = cs.size() > 1 ? *cs[1] : 0, z = cs.size() > 2 ? *cs[2] : 0;
            i64 v;
            try {
                v = apply(op, t, x, y, z);
            } catch (const NarrowFailure& f) {
                serr(line, "constant narrow: value " + std::to_string(f.value) + " is outside " + pretty(t));
            }
            if (is(t, Kind::Int) && op != Op::Wrap && op != Op::Sat && op != Op::Narrow) t = tint(v, v);
            return cnst(t, v);
        }
        // cheap algebraic simplifications (all exact)
        if (op == Op::Mux && cs[0]) return *cs[0] ? args[1] : args[2];
        if (op == Op::Mux && args[1] == args[2]) return args[1];
        if ((op == Op::And || op == Op::Or) && (cs[0] || cs[1]) && is(t, Kind::Bool)) {
            i64 c = cs[0] ? *cs[0] : *cs[1];
            int other = cs[0] ? args[1] : args[0];
            if (op == Op::And) return c ? other : cnst(tbool(), 0);
            return c ? cnst(tbool(), 1) : other;
        }
        if ((op == Op::And || op == Op::Or || op == Op::Xor) && (cs[0] || cs[1]) && !is(t, Kind::Bool)) {
            i64 c = cs[0] ? *cs[0] : *cs[1];     // bitwise (M7): only 0 is simple
            int other = cs[0] ? args[1] : args[0];
            if (c == 0) return op == Op::And ? cnst(tint(0, 0), 0) : other;
        }
        if ((op == Op::Wrap || op == Op::Sat || op == Op::Narrow) && subtype(ty(args[0]), *target) &&
            !is(*target, Kind::Mod))
            return args[0];   // already in range: identity
        std::string key = std::string(op_name(op)) + "|" + t.token();
        for (int a : args) key += "|" + std::to_string(a);
        auto it = cse_.find(key);
        if (it != cse_.end()) return it->second;
        sg::Node n;
        n.kind = sg::NodeKind::Op; n.op = op; n.type = t; n.args = args;
        nodes.push_back(n);
        return cse_[key] = int(nodes.size()) - 1;
    }

private:
    std::map<std::string, int> cse_;
};

// ----------------------------------------------------------------- scopes --

class Elaborator;

struct Scope;
struct Def {
    enum K { In, Node, Ex, Inst, Mem } k = In;
    std::function<int()> thunk;   // In
    int node = -1;                // Node
    E expr;                       // Ex
    int line = 0;
    Scope* inst = nullptr;        // Inst
};

struct Scope {
    Scope(Elaborator* e, const ProcDecl* d, std::string p, Builder* bb, bool f = false)
        : el(e), decl(d), prefix(std::move(p)), b(bb), fn(f) {}
    Elaborator* el;
    const ProcDecl* decl;
    std::string prefix;
    Builder* b;
    bool fn = false;   // a function body: sees only its parameters, constants and functions
    std::map<std::string, Def> defs;
    std::map<std::string, int> memo;
    std::vector<std::string> visiting;
    std::map<std::string, int> regs;
    struct MemState {
        Type elem;
        int index = 0;            // the memory's index in the process (sg::Proc::mems, or ::tables)
        std::size_t size = 0;
        bool table = false;
        std::vector<i64> words;   // a table's contents
    };
    std::map<std::string, MemState> mems;

    void define(const std::string& n, Def d, int line) {
        if (defs.count(n)) serr(line, n + " defined twice in " + decl->name);
        defs[n] = std::move(d);
    }
    int lookup(const std::string& n, int line);   // -1: not defined here
};

const std::map<std::string, Op> kBinops = {
    {"+", Op::Add}, {"-", Op::Sub}, {"*", Op::Mul}, {"/", Op::Div}, {"%", Op::Mod}, {"==", Op::Eq},
    {"!=", Op::Ne}, {"<", Op::Lt}, {"<=", Op::Le}, {"and", Op::And}, {"or", Op::Or}, {"xor", Op::Xor}};

struct WorkItem {
    enum K { Next, Assert, Assume, Write } k;
    Scope* sc;
    std::string name;
    E e;
    int line;
    const WriteD* write = nullptr;
};

class Elaborator {
public:
    explicit Elaborator(const Program& p) : prog(p) {}

    const Program& prog;
    int depth = 0;
    int guard = -1;   // the path condition (node id); -1 = true
    std::vector<WorkItem> work;
    std::vector<std::unique_ptr<Scope>> scopes;
    using Env = std::map<std::string, int>;
    std::vector<Scope*> mem_scopes;
    std::vector<sg::Mem> mems;       // the memories of the process being elaborated, in order
    std::vector<sg::Mem> tables;     // its tables
    std::vector<sg::Write> writes;   // its writes, in statement order

    // ---- Bits[n] (M3): Mod[2^n] with HDL operators, desugared into exact integer arithmetic,
    // so every executor runs them unchanged.
    static int width(const Type& t) {   // n for Bits[n] (= Mod[2^n]), else -1
        if (!is(t, Kind::Mod)) return -1;
        i64 m = t.modulus();
        if (m < 2 || (m & (m - 1))) return -1;
        int n = 0;
        while ((i64(1) << n) < m) n++;
        return n;
    }
    static i64 p2(int k) { return i64(1) << k; }
    int k_(Builder& b, i64 v) { return b.cnst(tint(v, v), v); }
    int need_bits(int x, Builder& b, const std::string& what, int line) {
        int n = width(b.ty(x));
        if (n < 0) serr(line, what + " needs a Bits[n] operand, got " + pretty(b.ty(x)));
        return n;
    }
    int to_bits(int v, int n, Builder& b, int line) {   // an Int value in 0..2^n-1 as Bits[n]
        Type t = tmod(p2(n));
        return b.op(Op::Wrap, {v}, &t, line);
    }
    int bit_of(int v, int i, Builder& b, int line) {    // bit i of the Int value v, as Int[0..1]
        int q = i == 0 ? v : b.op(Op::Div, {v, k_(b, p2(i))}, nullptr, line);
        return b.op(Op::Mod, {q, k_(b, 2)}, nullptr, line);
    }
    int bitwise(const std::string& op, int x, int y, Builder& b, int line) {
        std::tie(x, y) = unify_mod(x, y, b, line);
        int n = need_bits(x, b, "`" + op + "`", line);
        if (!(b.ty(x) == b.ty(y)))
            serr(line, "`" + op + "` needs Bits operands of one width, got " + pretty(b.ty(x)) + " and " +
                           pretty(b.ty(y)));
        int vx = b.op(Op::Val, {x}, nullptr, line), vy = b.op(Op::Val, {y}, nullptr, line);
        // one bitwise node (M7; formal/Strachey/Bits.lean, and_native and friends): the operands
        // are below 2^n, and so is the result
        Op o = op == "&" ? Op::And : op == "|" ? Op::Or : Op::Xor;
        return to_bits(b.op(o, {vx, vy}, nullptr, line), n, b, line);
    }
    int bnot(int x, Builder& b, int line) {
        int n = need_bits(x, b, "`~`", line);
        int v = b.op(Op::Val, {x}, nullptr, line);
        return to_bits(b.op(Op::Sub, {k_(b, p2(n) - 1), v}, nullptr, line), n, b, line);
    }
    int shift_by(bool left, int x, int n, i64 k, Builder& b, int line) {
        if (k == 0) return x;
        Type t = tmod(p2(n));
        if (k >= n) return b.cnst(t, 0);
        int v = b.op(Op::Val, {x}, nullptr, line);
        if (left) {   // keep the low n-k bits, then scale: the value stays below 2^n
            int lowbits = b.op(Op::Mod, {v, k_(b, p2(n - int(k)))}, nullptr, line);
            return to_bits(b.op(Op::Mul, {lowbits, k_(b, p2(int(k)))}, nullptr, line), n, b, line);
        }
        return to_bits(b.op(Op::Div, {v, k_(b, p2(int(k)))}, nullptr, line), n, b, line);
    }
    int shift(bool left, int x, int s, Builder& b, int line) {
        std::string what = left ? "`<<`" : "`>>`";
        int n = need_bits(x, b, what, line);
        if (width(b.ty(s)) >= 0) s = b.op(Op::Val, {s}, nullptr, line);
        const Type st = b.ty(s);
        if (!is(st, Kind::Int)) serr(line, what + ": the shift amount must be an Int or Bits value");
        if (st.lo < 0) serr(line, what + ": the shift amount " + pretty(st) + " may be negative");
        if (auto c = b.cval(s)) return shift_by(left, x, n, *c, b, line);
        // a variable amount: one shifter per amount the range allows
        i64 hi = std::min<i64>(st.hi, n);
        int e = shift_by(left, x, n, hi, b, line);
        for (i64 k = hi - 1; k >= st.lo; --k) {
            int c = b.op(Op::Eq, {s, k_(b, k)}, nullptr, line);
            e = b.op(Op::Mux, {c, shift_by(left, x, n, k, b, line), e}, nullptr, line);
        }
        return e;
    }
    int cat(int x, int y, Builder& b, int line) {
        int n = need_bits(x, b, "cat", line), m = need_bits(y, b, "cat", line);
        if (n + m > 48) serr(line, "cat: Bits[" + std::to_string(n + m) + "] is wider than 48 bits");
        int vx = b.op(Op::Val, {x}, nullptr, line), vy = b.op(Op::Val, {y}, nullptr, line);
        int hi = b.op(Op::Mul, {vx, k_(b, p2(m))}, nullptr, line);
        return to_bits(b.op(Op::Add, {hi, vy}, nullptr, line), n + m, b, line);
    }
    // x[i]: bit i as a Bool; x[h..l]: the bits h down to l as Bits[h-l+1]
    int select(Scope& sc, const E& e, const Env& env) {
        Builder& b = *sc.b;
        int x = expr(var(e->name, e->line), sc, env);
        int n = need_bits(x, b, "indexing " + e->name, e->line);
        int v = b.op(Op::Val, {x}, nullptr, e->line);
        if (e->b) {
            i64 h = const_value(e->a, e->line), l = const_value(e->b, e->line);
            if (!(0 <= l && l <= h && h < n))
                serr(e->line, e->name + "[" + std::to_string(h) + ".." + std::to_string(l) + "]: not a slice of Bits[" +
                                  std::to_string(n) + "]");
            if (l == 0 && h == n - 1) return x;
            int q = l ? b.op(Op::Div, {v, k_(b, p2(int(l)))}, nullptr, e->line) : v;
            // the low bits by the bitwise `and` (§3.1), a single-cycle operator on the engine
            int r = h == n - 1 ? q : b.op(Op::And, {q, k_(b, p2(int(h - l + 1)) - 1)}, nullptr, e->line);
            return to_bits(r, int(h - l + 1), b, e->line);
        }
        int i = expr(e->a, sc, env);
        if (width(b.ty(i)) >= 0) i = b.op(Op::Val, {i}, nullptr, e->line);
        const Type it = b.ty(i);
        if (!is(it, Kind::Int) || it.lo < 0 || it.hi >= n)
            serr(e->line, e->name + "[...]: the bit index has type " + pretty(it) + ", which may lie outside 0.." +
                              std::to_string(n - 1));
        auto one = [&](i64 k) {
            return b.op(Op::Ne, {b.op(Op::And, {v, k_(b, p2(int(k)))}, nullptr, e->line), k_(b, 0)}, nullptr, e->line);
        };
        int r = one(it.hi);
        for (i64 k = it.hi - 1; k >= it.lo; --k)
            r = b.op(Op::Mux, {b.op(Op::Eq, {i, k_(b, k)}, nullptr, e->line), one(k), r}, nullptr, e->line);
        return r;
    }   // scopes of the current process that declare memories

    // A memory address: an Int within the memory (range inference makes it a static check).
    int address(const E& a, Scope& sc, const Env& env, const std::string& m, std::size_t n, int line) {
        int nid = expr(a, sc, env);
        const Type& t = sc.b->ty(nid);
        if (!is(t, Kind::Int) || t.lo < 0 || t.hi >= i64(n))
            serr(line, m + ": the address has type " + pretty(t) + ", which may lie outside 0.." +
                           std::to_string(n - 1) + "; use narrow<Int[0.." + std::to_string(n - 1) +
                           "]>(...), sat or wrap");
        return nid;
    }

    Scope::MemState& memory(Scope& sc, const std::string& m, int line) {
        if (sc.fn) serr(line, "a function cannot read memory " + m + " (pass the word as an argument)");
        auto it = sc.mems.find(m);
        if (it == sc.mems.end()) serr(line, m + " is not a memory of " + sc.decl->name);
        return it->second;
    }

    // Read: one `mrd` node (spec §6.6), which every executor evaluates directly: the engine
    // from its block RAM. It sees the memory as it was at the start of the tick
    // (read-before-write). formal/Strachey/Mem.lean relates this to the function-update
    // semantics and to M3's mux-tree desugaring.
    int read(Scope& sc, const E& e, const Env& env) {
        Scope::MemState& ms = memory(sc, e->name, e->line);
        Builder& b = *sc.b;
        int a = address(e->a, sc, env, e->name, ms.size, e->line);
        if (ms.table) {   // a table read: one `tbl` node; a constant index reads the word now
            if (auto c = b.cval(a)) return b.cnst(ms.elem, ms.words.at(std::size_t(*c)));
            return b.op(Op::Tbl, {b.cnst(tint(ms.index, ms.index), ms.index), a}, &ms.elem, e->line);
        }
        return b.op(Op::MRd, {b.cnst(tint(ms.index, ms.index), ms.index), a}, &ms.elem, e->line);
    }

    // Write: a record (memory, enable, address, value). Executors apply a tick's writes after
    // its reads, in statement order, so of two writes to one word in a tick the later wins.
    void write(const WorkItem& w) {
        Scope& sc = *w.sc;
        Builder& b = *sc.b;
        const WriteD& wd = *w.write;
        Scope::MemState& ms = memory(sc, wd.name, wd.line);
        if (ms.table) serr(wd.line, wd.name + " is a table: it cannot be written (use mem)");
        int a = address(wd.addr, sc, {}, wd.name, ms.size, wd.line);
        int v = coerce(expr(wd.value, sc, {}), ms.elem, b, wd.line, "write " + sc.prefix + wd.name);
        int en = b.cnst(tbool(), 1);
        if (wd.cond) {
            en = expr(wd.cond, sc, {});
            if (!is(b.ty(en), Kind::Bool)) serr(wd.line, "write " + wd.name + ": the condition is not Bool");
        }
        if (b.cval(en) && *b.cval(en) == 0) return;   // never enabled
        sg::Write rec;
        rec.mem = ms.index; rec.en = en; rec.addr = a; rec.val = v;
        writes.push_back(rec);
    }

    // ---- representations (M3): `T as R`. The value set stays T's; R says how values are
    // encoded, and is checked here against T. rns is realised by the proved decomposition
    // (elaborate); the binary encodings take effect in a native lowering, and `strachey repr`
    // reports them, with the tools' choice for abstract types.
    struct Repr {
        std::string kind;            // "" = abstract
        std::vector<i64> args;       // twos/offset/binary: optional width; rns: moduli
        int line = 0;
        bool declared = false;
    };
    static int bits_for(u64 n) {     // bits to tell n values apart
        int w = 0;
        while (w < 64 && (u64(1) << w) < n) w++;
        return w;
    }
    static int twos_width(const Type& t) {   // narrowest two's complement holding lo..hi
        int w = 1;
        while (w < 64 && !(t.lo >= -(i64(1) << (w - 1)) && t.hi <= (i64(1) << (w - 1)) - 1)) w++;
        return w;
    }
    Repr repr_of(const T& t) {
        if (!t->repr.empty()) {
            Repr r;
            r.kind = t->repr; r.line = t->line; r.declared = true;
            for (auto& a : t->rargs) r.args.push_back(const_value(a, t->line));
            return r;
        }
        if (t->k == TyK::Name)
            if (auto* x = prog.types.get(t->name)) return repr_of(*x);
        return {};
    }
    // Check r against ty; the encoding's width in bits.
    int repr_width(const Type& ty, const Repr& r) {
        const int line = r.line;
        const std::string what = pretty(ty) + " as " + r.kind;
        const u64 card = ty.card();
        auto width_arg = [&](int need) {
            if (r.args.size() > 1) serr(line, what + ": one width at most");
            if (r.args.empty()) return need;
            i64 w = r.args[0];
            if (w < 1 || w > 64) serr(line, what + "(" + std::to_string(w) + "): the width must be 1..64");
            if (w < need)
                serr(line, what + "(" + std::to_string(w) + "): " + pretty(ty) + " needs " + std::to_string(need) +
                               " bits");
            return int(w);
        };
        if (r.kind == "twos") {
            if (!is(ty, Kind::Int) && !is(ty, Kind::Mod)) serr(line, what + ": two's complement is for Int and Mod");
            return width_arg(twos_width(ty));
        }
        if (r.kind == "binary") {
            if (ty.lo < 0) serr(line, what + ": unsigned binary needs values >= 0 (use twos or offset)");
            return width_arg(std::max(1, bits_for(u64(ty.hi) + 1)));
        }
        if (r.kind == "offset") {
            if (is(ty, Kind::Bool)) serr(line, what + ": offset binary is for Int, Mod and enums");
            return width_arg(std::max(1, bits_for(card)));
        }
        if (r.kind == "gray" || r.kind == "onehot") {
            if (!r.args.empty()) serr(line, what + " takes no arguments");
            if (is(ty, Kind::Bool)) serr(line, what + ": " + r.kind + " is for Int, Mod and enums");
            if (r.kind == "gray") return std::max(1, bits_for(card));
            if (card > 64) serr(line, what + ": one-hot needs " + std::to_string(card) + " bits (64 at most)");
            return int(card);
        }
        if (r.kind == "rns") {
            if (!is(ty, Kind::Mod))
                serr(line, what + ": residues are realised for Mod[m] (the proved decomposition); write the value "
                                  "as Mod[m] or use decompose");
            if (r.args.size() < 2) serr(line, what + ": need at least two moduli");
            i64 prod = 1;
            int w = 0;
            for (std::size_t a = 0; a < r.args.size(); ++a) {
                if (r.args[a] < 2) serr(line, what + ": moduli must be >= 2");
                for (std::size_t b = 0; b < a; ++b)
                    if (std::gcd(r.args[a], r.args[b]) != 1)
                        serr(line, what + ": " + std::to_string(r.args[b]) + " and " + std::to_string(r.args[a]) +
                                       " are not coprime");
                if (prod > ty.modulus()) break;
                prod *= r.args[a];
                w += bits_for(u64(r.args[a]));
            }
            if (prod != ty.modulus())
                serr(line, what + ": the product of the moduli must be " + std::to_string(ty.modulus()) +
                               " (the residues are then a ring isomorphism, formal/Strachey/Repr.lean)");
            return w;
        }
        serr(line, "unknown representation " + r.kind + " (twos, binary, offset, gray, onehot, rns(m1, ..., mk))");
    }
    // The tools' choice for an abstract type: the narrowest binary encoding, preferring
    // plain binary or two's complement (ring maps: no correction in arithmetic) on a tie.
    static Repr choose(const Type& ty) {
        Repr r;
        int plain = ty.lo >= 0 ? std::max(1, bits_for(u64(ty.hi) + 1)) : twos_width(ty);
        int off = std::max(1, bits_for(ty.card()));
        r.kind = off < plain ? "offset" : ty.lo >= 0 ? "binary" : "twos";
        r.args.push_back(off < plain ? off : plain);
        return r;
    }

    Type type(const T& t) {
        Type ty = type_only(t);
        if (!t->repr.empty()) repr_width(ty, repr_of(t));
        return ty;
    }

    Type type_only(const T& t) {
        try {
            if (t->k == TyK::Int) return tint(const_value(t->lo, t->line), const_value(t->hi, t->line));
            if (t->k == TyK::Mod) return tmod(const_value(t->lo, t->line));
            if (t->k == TyK::Bits) {
                i64 w = const_value(t->lo, t->line);
                if (w < 1 || w > 48) serr(t->line, "Bits[" + std::to_string(w) + "]: the width must be 1..48");
                return tmod(i64(1) << w);
            }
        } catch (const Error& e) {
            std::string m = e.what();
            if (m.rfind("line ", 0) == 0) throw;
            serr(0, m);
        }
        if (t->name == "Bool") return tbool();
        if (auto* x = prog.types.get(t->name)) return type(*x);
        if (auto* x = prog.enums.get(t->name)) return tenum(t->name, *x);
        serr(t->line, "unknown type " + t->name);
    }

    i64 const_value(const E& e, int line = 0, int nest = 0) {
        if (nest > 1000) serr(line, "a constant is defined in terms of itself");
        switch (e->k) {
        case EK::Num: return e->v;
        case EK::Un:
            if (e->op == "-") return -const_value(e->a, line, nest + 1);
            break;
        case EK::Var:
            if (auto* c = prog.consts.get(e->name)) return const_value(*c, line, nest + 1);
            break;
        case EK::Bin: {
            static const std::set<std::string> ar = {"+", "-", "*", "/", "%", "^"};
            if (!ar.count(e->op)) break;
            i64 a = const_value(e->a, line, nest + 1), b = const_value(e->b, line, nest + 1);
            if ((e->op == "/" || e->op == "%") && b == 0) serr(line, "division by zero in constant");
            if (e->op == "^" && b < 0) serr(line, "negative exponent");
            if (e->op == "+") return a + b;
            if (e->op == "-") return a - b;
            if (e->op == "*") return a * b;
            if (e->op == "/") return fdiv(a, b);
            if (e->op == "%") return fmod(a, b);
            i64 r = 1;
            for (i64 k = 0; k < b; ++k) {
                if (__builtin_mul_overflow(r, a, &r)) serr(line, "constant too large");
            }
            return r;
        }
        case EK::Bool: return e->v;
        case EK::Field:
            if (auto* ms = prog.enums.get(e->name)) {
                for (std::size_t i = 0; i < ms->size(); ++i)
                    if ((*ms)[i] == e->field) return i64(i);
                throw Error(e->name + " has no member " + e->field);   // Python: ValueError
            }
            break;
        default: break;
        }
        serr(e->line ? e->line : line, "expected a compile-time constant");
    }

    int coerce(int nid, const Type& target, Builder& b, int line, const std::string& what) {
        const Type& t = b.ty(nid);
        if (subtype(t, target)) return nid;
        if (is(target, Kind::Mod) && is(t, Kind::Int)) return b.op(Op::Wrap, {nid}, &target, line);
        std::string hint;
        if (is(t, Kind::Int) && is(target, Kind::Int))
            hint = "; the value may lie outside the target. Use wrap<T>(e), sat<T>(e), or narrow<T>(e) to assert "
                   "it is in range (a proof obligation)";
        serr(line, what + ": " + pretty(t) + " does not fit " + pretty(target) + hint);
    }

    std::pair<int, int> unify_mod(int a, int c, Builder& b, int line) {
        Type ta = b.ty(a), tc = b.ty(c);
        if (is(ta, Kind::Mod) && is(tc, Kind::Int)) return {a, b.op(Op::Wrap, {c}, &ta, line)};
        if (is(tc, Kind::Mod) && is(ta, Kind::Int)) return {b.op(Op::Wrap, {a}, &tc, line), c};
        return {a, c};
    }

    int expr(const E& e, Scope& sc, const Env& env) {
        Builder& b = *sc.b;
        switch (e->k) {
        case EK::Num: return b.cnst(tint(e->v, e->v), e->v);
        case EK::Bool: return b.cnst(tbool(), e->v);
        case EK::Var: {
            auto it = env.find(e->name);
            if (it != env.end()) return it->second;
            int nid = sc.lookup(e->name, e->line);
            if (nid >= 0) return nid;
            if (auto* c = prog.consts.get(e->name)) {
                i64 v = const_value(*c, e->line);
                return b.cnst(tint(v, v), v);
            }
            serr(e->line, "unknown name " + e->name + " in " + sc.decl->name);
        }
        case EK::Field: {
            if (auto* ms = prog.enums.get(e->name)) {
                for (std::size_t i = 0; i < ms->size(); ++i)
                    if ((*ms)[i] == e->field) return b.cnst(tenum(e->name, *ms), i64(i));
                serr(e->line, e->name + " has no member " + e->field);
            }
            auto it = sc.defs.find(e->name);
            if (it == sc.defs.end() || it->second.k != Def::Inst)
                serr(e->line, e->name + " is not an instance or enum");
            Scope* child = it->second.inst;
            bool has = false;
            for (auto& p : child->decl->outputs) has |= p.name == e->field;
            if (!has) serr(e->line, child->decl->name + " has no output " + e->field);
            return child->lookup(e->field, e->line);
        }
        case EK::Un: {
            int x = expr(e->a, sc, env);
            if (e->op == "not") return b.op(Op::Not, {x}, nullptr, e->line);
            if (e->op == "~") return bnot(x, b, e->line);
            if (is(b.ty(x), Kind::Mod)) return b.op(Op::MNeg, {x}, nullptr, e->line);
            return b.op(Op::Neg, {x}, nullptr, e->line);
        }
        case EK::Bin: {
            if (e->op == "^") {
                i64 v = const_value(e, e->line);
                return b.cnst(tint(v, v), v);
            }
            int l = expr(e->a, sc, env), r = expr(e->b, sc, env);
            if (e->op == "&" || e->op == "|" || (e->op == "xor" && (is(b.ty(l), Kind::Mod) || is(b.ty(r), Kind::Mod)) && !is(b.ty(l), Kind::Bool) && !is(b.ty(r), Kind::Bool)))
                return bitwise(e->op, l, r, b, e->line);
            if (e->op == "<<" || e->op == ">>") return shift(e->op == "<<", l, r, b, e->line);
            if (e->op == ">" || e->op == ">=")
                return b.op(e->op == ">" ? Op::Lt : Op::Le, {r, l}, nullptr, e->line);
            Op op = kBinops.at(e->op);
            if ((op == Op::And || op == Op::Or || op == Op::Xor) &&
                !(is(b.ty(l), Kind::Bool) && is(b.ty(r), Kind::Bool)))   // bitwise is for Bits (&, |, xor)
                serr(e->line, "`" + e->op + "` needs Bool operands");   // as the prototype says
            if (op == Op::Add || op == Op::Sub || op == Op::Mul || op == Op::Eq || op == Op::Ne) {
                std::tie(l, r) = unify_mod(l, r, b, e->line);
                if (is(b.ty(l), Kind::Mod)) {
                    if (op == Op::Add) op = Op::MAdd;
                    else if (op == Op::Sub) op = Op::MSub;
                    else if (op == Op::Mul) op = Op::MMul;
                }
            }
            return b.op(op, {l, r}, nullptr, e->line);
        }
        case EK::If: {
            int c = expr(e->a, sc, env);
            int saved = guard;
            guard = saved < 0 ? c : b.op(Op::And, {saved, c});
            int t = expr(e->b, sc, env);
            int nc = b.op(Op::Not, {c});
            guard = saved < 0 ? nc : b.op(Op::And, {saved, nc});
            int f = expr(e->c, sc, env);
            guard = saved;
            std::tie(t, f) = unify_mod(t, f, b, e->line);
            return b.op(Op::Mux, {c, t, f}, nullptr, e->line);
        }
        case EK::Let: {
            int v = expr(e->a, sc, env);
            Env env2 = env;
            env2[e->name] = v;
            return expr(e->b, sc, env2);
        }
        case EK::Conv: {
            int x = expr(e->a, sc, env);
            if (e->op == "narrow") {
                int g = guard >= 0 ? guard : b.cnst(tbool(), 1);
                Type tt = type(e->ty);
                return b.op(Op::Narrow, {x, g}, &tt, e->line);
            }
            Type tt = type(e->ty);
            return b.op(e->op == "wrap" ? Op::Wrap : Op::Sat, {x}, &tt, e->line);
        }
        case EK::Call: return call(e, sc, env);
        case EK::Index:
            if (!e->b && !sc.fn && sc.mems.count(e->name)) return read(sc, e, env);
            return select(sc, e, env);
        }
        serr(e->line, "cannot elaborate this expression");
    }

    int call(const E& e, Scope& sc, const Env& env) {
        Builder& b = *sc.b;
        std::vector<int> args;
        for (auto& a : e->args) args.push_back(expr(a, sc, env));
        static const std::map<std::string, std::pair<int, Op>> builtins = {
            {"min", {2, Op::Min}}, {"max", {2, Op::Max}}, {"abs", {1, Op::Abs}}, {"val", {1, Op::Val}}};
        if (e->name == "cat" && !prog.fns.has(e->name)) {
            if (args.size() != 2) serr(e->line, "cat takes 2 arguments");
            return cat(args[0], args[1], b, e->line);
        }
        auto bi = builtins.find(e->name);
        if (bi != builtins.end() && !prog.fns.has(e->name)) {
            if (int(args.size()) != bi->second.first)
                serr(e->line, e->name + " takes " + std::to_string(bi->second.first) + " arguments");
            return b.op(bi->second.second, args, nullptr, e->line);
        }
        auto* fp = prog.fns.get(e->name);
        if (!fp)
            serr(e->line, "unknown function " + e->name +
                              (prog.procs.has(e->name) ? " (processes are used with `inst`)" : ""));
        const FnDecl& f = **fp;
        if (args.size() != f.params.size())
            serr(e->line, f.name + " takes " + std::to_string(f.params.size()) + " arguments");
        if (++depth > 200) serr(e->line, "function inlining too deep (recursion is not allowed)");
        Env fenv;
        for (std::size_t i = 0; i < args.size(); ++i) {
            auto& [pn, pty] = f.params[i];
            fenv[pn] = pty ? coerce(args[i], type(pty), b, e->line, "argument " + pn + " of " + f.name) : args[i];
        }
        Scope fs(this, sc.decl, sc.prefix, sc.b, true);
        int r = expr(f.body, fs, fenv);
        if (f.ret) r = coerce(r, type(f.ret), b, e->line, "result of " + f.name);
        depth--;
        return r;
    }

    Scope* make_scope(const ProcDecl& decl, const std::string& prefix, Builder& b,
                      const std::vector<std::pair<std::string, std::function<int()>>>& inputs) {
        scopes.push_back(std::make_unique<Scope>(this, &decl, prefix, &b));
        Scope& sc = *scopes.back();
        for (auto& [name, th] : inputs) {
            Def d; d.k = Def::In;
            d.thunk = th;
            sc.defs[name] = d;
        }
        for (auto& r : decl.regs) {
            Type ty = type(r.ty);
            i64 iv = const_value(r.init, r.line);
            if (!ty.contains(iv))
                serr(r.line, "reg " + r.name + ": initial value " + std::to_string(iv) + " not in " + pretty(ty));
            int rid = b.leaf(sg::NodeKind::Reg, ty, prefix + r.name, iv);
            sc.regs[r.name] = rid;
            Def d; d.k = Def::Node;
            d.node = rid;
            sc.defs[r.name] = d;
        }
        for (auto& m : decl.mems) {
            Type ty = type(m.ty);
            i64 n = const_value(m.size, m.line);
            const char* kind = m.table ? "table " : "mem ";
            if (n < 1 || n > 4096) serr(m.line, kind + m.name + ": size " + std::to_string(n) + " is not in 1..4096");
            if (m.list && i64(m.init.size()) != n)
                serr(m.line, kind + m.name + ": " + std::to_string(m.init.size()) + " initial values for " +
                                 std::to_string(n) + " words");
            Scope::MemState ms;
            ms.elem = ty;
            ms.size = std::size_t(n);
            ms.table = m.table;
            ms.index = int(m.table ? tables.size() : mems.size());
            sg::Mem rec;
            rec.name = prefix + m.name;
            rec.type = ty;
            // a table may be filled by a one-argument function: word k is f(k), elaborated and folded
            const bool by_fn = m.table && !m.list && m.init[0]->k == EK::Var && prog.fns.has(m.init[0]->name);
            for (i64 k = 0; k < n; ++k) {
                i64 iv;
                if (by_fn) {
                    Expr c(EK::Call);
                    c.name = m.init[0]->name; c.line = m.line; c.args.push_back(num(k, m.line));
                    const int r = expr(mk(c), sc, {});
                    auto cv = sc.b->cval(r);
                    if (!cv) serr(m.line, "table " + m.name + ": " + c.name + "(" + std::to_string(k) + ") is not a constant");
                    iv = *cv;
                } else {
                    iv = const_value(m.list ? m.init[k] : m.init[0], m.line);
                }
                if (!ty.contains(iv))
                    serr(m.line, kind + m.name + ": " + (m.table ? "value " : "initial value ") + std::to_string(iv) +
                                     " not in " + pretty(ty));
                rec.init.push_back(iv);
            }
            if (m.table) {
                ms.words = rec.init;
                tables.push_back(std::move(rec));
            } else {
                mems.push_back(std::move(rec));
            }
            Def d; d.k = Def::Mem;
            sc.define(m.name, d, m.line);
            sc.mems[m.name] = std::move(ms);
            mem_scopes.push_back(&sc);
        }
        for (auto& l : decl.lets) {
            Def d; d.k = Def::Ex;
            d.expr = l.e; d.line = l.line;
            sc.define(l.name, d, l.line);
        }
        for (auto& a : decl.assigns) {
            bool out = false;
            for (auto& p : decl.outputs) out |= p.name == a.name;
            if (!out)
                serr(a.line, "`" + a.name + " = ...` but " + a.name + " is not an output of " + decl.name +
                                 " (use `let` for local names)");
            Def d; d.k = Def::Ex;
            d.expr = a.e; d.line = a.line;
            sc.define(a.name, d, a.line);
        }
        for (auto& in : decl.insts) {
            auto* subp = prog.procs.get(in.proc);
            if (!subp || (*subp)->is_system) serr(in.line, "unknown process " + in.proc);
            const ProcDecl& sub = **subp;
            if (in.args.size() > sub.inputs.size())
                serr(in.line, in.proc + " takes " + std::to_string(sub.inputs.size()) + " inputs");
            OMap<E> bound;
            for (std::size_t i = 0; i < in.args.size(); ++i) bound.set(sub.inputs[i].name, in.args[i]);
            for (auto& k : in.kwargs.keys) {
                bool ok = false;
                for (auto& p : sub.inputs) ok |= p.name == k;
                if (!ok) serr(in.line, in.proc + " has no input " + k);
                bound.set(k, *in.kwargs.get(k));
            }
            std::string missing;
            for (auto& p : sub.inputs)
                if (!bound.has(p.name)) missing += (missing.empty() ? "'" : ", '") + p.name + "'";
            if (!missing.empty()) serr(in.line, "inst " + in.name + ": inputs [" + missing + "] not connected");
            std::vector<std::pair<std::string, std::function<int()>>> thunks;
            for (auto& p : sub.inputs) {
                E ast = *bound.get(p.name);
                Port port = p;
                std::string pn = in.proc;
                Scope* parent = &sc;
                thunks.emplace_back(p.name, [this, parent, ast, port, pn]() {
                    int nid = expr(ast, *parent, {});
                    return coerce(nid, type(port.ty), *parent->b, ast->line, "input " + pn + "." + port.name);
                });
            }
            Scope* child = make_scope(sub, prefix + in.name + ".", b, thunks);
            Def d; d.k = Def::Inst;
            d.inst = child;
            sc.define(in.name, d, in.line);
        }
        for (auto& n : decl.nexts) {
            if (!sc.regs.count(n.name)) serr(n.line, "next " + n.name + ": " + n.name + " is not a register");
            work.push_back({WorkItem::Next, &sc, n.name, n.e, n.line});
        }
        if (!decl.decomps.empty())
            serr(decl.decomps[0].line, "decompose belongs in a system (it splits an instance into processes)");
        for (auto& w : decl.writes) {
            WorkItem it{WorkItem::Write, &sc, w.name, w.value, w.line};
            it.write = &w;
            work.push_back(it);
        }
        for (auto& a : decl.asserts) work.push_back({WorkItem::Assert, &sc, prefix + a.name, a.e, a.line});
        for (auto& a : decl.assumes) work.push_back({WorkItem::Assume, &sc, "", a.first, a.second});
        return &sc;
    }

    sg::Proc proc_graph(const ProcDecl& decl);
    sg::System system(const ProcDecl& decl, std::vector<sg::Proc>& procs);
};

int Scope::lookup(const std::string& n, int line) {
    if (fn) return -1;
    auto m = memo.find(n);
    if (m != memo.end()) return m->second;
    auto it = defs.find(n);
    if (it == defs.end()) return -1;
    const Def& d = it->second;
    if (d.k == Def::Node) return d.node;
    if (d.k == Def::Inst) serr(line, n + " is an instance; use " + n + ".<output>");
    if (d.k == Def::Mem) serr(line, n + " is a memory; read a word with " + n + "[address]");
    for (std::size_t i = 0; i < visiting.size(); ++i)
        if (visiting[i] == n) {
            std::string cyc;
            for (std::size_t j = i; j < visiting.size(); ++j) cyc += prefix + visiting[j] + " -> ";
            serr(line, "combinational cycle (no register on the loop): " + cyc + prefix + n);
        }
    visiting.push_back(n);
    int saved = el->guard;
    el->guard = -1;   // named definitions are unconditional
    int nid;
    if (d.k == Def::In) {
        nid = d.thunk();
    } else {
        nid = el->expr(d.expr, *this, {});
        for (auto& p : decl->outputs)
            if (p.name == n) {
                nid = el->coerce(nid, el->type(p.ty), *b, d.line, "output " + n);
                break;
            }
    }
    el->guard = saved;
    visiting.pop_back();
    memo[n] = nid;
    return nid;
}

// Dead-node elimination and dense renumbering (keeps topological order; keeps all inputs
// and registers so port lists are stable).
sg::Proc compact(const std::string& name, const std::vector<sg::Node>& nodes, const std::map<int, int>& nexts,
                 const std::vector<std::pair<std::string, int>>& outs,
                 const std::vector<std::pair<std::string, int>>& asserts, const std::vector<int>& assumes,
                 const std::vector<sg::Write>& writes = {}) {
    std::vector<char> live(nodes.size(), 0);
    std::vector<int> stack;
    for (auto& w : writes) { stack.push_back(w.en); stack.push_back(w.addr); stack.push_back(w.val); }
    for (auto& o : outs) stack.push_back(o.second);
    for (auto& a : asserts) stack.push_back(a.second);
    for (int a : assumes) stack.push_back(a);
    for (auto& [r, e] : nexts) stack.push_back(e);
    while (!stack.empty()) {
        int i = stack.back();
        stack.pop_back();
        if (live[i]) continue;
        live[i] = 1;
        for (int a : nodes[i].args) stack.push_back(a);
    }
    auto cls = [&](int i) {
        return nodes[i].kind == sg::NodeKind::Input ? 0 : nodes[i].kind == sg::NodeKind::Reg ? 1 : 2;
    };
    std::vector<int> keep;
    for (int i = 0; i < int(nodes.size()); ++i)
        if (live[i] || cls(i) < 2) keep.push_back(i);
    std::stable_sort(keep.begin(), keep.end(), [&](int a, int b) { return cls(a) < cls(b); });
    std::map<int, int> remap;
    for (int k = 0; k < int(keep.size()); ++k) remap[keep[k]] = k;
    sg::Proc p;
    p.name = name;
    for (int old : keep) {
        sg::Node n = nodes[old];
        for (int& a : n.args) a = remap.at(a);
        int id = p.add(n);
        if (n.kind == sg::NodeKind::Input) p.inputs.push_back(id);
        if (n.kind == sg::NodeKind::Reg) p.regs.push_back(id);
    }
    for (auto& [r, e] : nexts)
        if (remap.at(e) != remap.at(r)) p.next[remap.at(r)] = remap.at(e);
    for (auto& [n, e] : outs) p.outs.emplace_back(n, remap.at(e));
    for (auto& [n, e] : asserts) p.asserts.emplace_back(n, remap.at(e));
    for (int e : assumes) p.assumes.push_back(remap.at(e));
    for (auto w : writes) {
        w.en = remap.at(w.en); w.addr = remap.at(w.addr); w.val = remap.at(w.val);
        p.writes.push_back(w);
    }
    return p;
}

sg::Proc Elaborator::proc_graph(const ProcDecl& decl) {
    Builder b;
    std::vector<std::pair<std::string, std::function<int()>>> inputs;
    for (auto& p : decl.inputs) {
        int nid = b.leaf(sg::NodeKind::Input, type(p.ty), p.name);
        inputs.emplace_back(p.name, [nid] { return nid; });
    }
    work.clear();
    mem_scopes.clear();
    mems.clear();
    tables.clear();
    writes.clear();
    Scope* top = make_scope(decl, "", b, inputs);
    std::vector<std::pair<std::string, int>> outs, asserts;
    std::vector<int> assumes;
    std::map<int, int> nexts;
    for (auto& p : decl.outputs) {
        if (!top->defs.count(p.name)) serr(decl.line, "output " + p.name + " of " + decl.name + " is never assigned");
        outs.emplace_back(p.name, top->lookup(p.name, decl.line));
    }
    guard = -1;
    for (std::size_t i = 0; i < work.size(); ++i) {
        WorkItem w = work[i];
        int nid = expr(w.e, *w.sc, {});
        if (w.k == WorkItem::Write) {
            write(w);
            continue;
        }
        if (w.k == WorkItem::Next) {
            int rid = w.sc->regs.at(w.name);
            nexts[rid] = coerce(nid, b.ty(rid), b, w.line, "next " + w.sc->prefix + w.name);
        } else if (w.k == WorkItem::Assert) {
            if (!is(b.ty(nid), Kind::Bool)) serr(w.line, "assert " + w.name + " is not Bool");
            asserts.emplace_back(w.name, nid);
        } else {
            if (!is(b.ty(nid), Kind::Bool)) serr(w.line, "assume is not Bool");
            assumes.push_back(nid);
        }
    }
    sg::Proc p = compact(decl.name, b.nodes, nexts, outs, asserts, assumes, writes);
    p.mems = mems;
    p.tables = tables;
    return p;
}

sg::System Elaborator::system(const ProcDecl& decl, std::vector<sg::Proc>& procs) {
    sg::System s;
    s.name = decl.name;
    for (auto& p : decl.inputs) s.inputs.emplace_back(p.name, type(p.ty));
    std::map<std::string, std::string> inst_names;
    auto have = [&](const std::string& pn) {
        for (auto& p : procs)
            if (p.name == pn) return true;
        return false;
    };
    for (auto& in : decl.insts) {
        auto* subp = prog.procs.get(in.proc);
        if (!subp || (*subp)->is_system) serr(in.line, "unknown process " + in.proc);
        if (!have(in.proc)) procs.push_back(proc_graph(**subp));
        s.insts.emplace_back(in.name, in.proc);
        inst_names[in.name] = in.proc;
    }
    std::set<std::string> sys_in;
    for (auto& p : decl.inputs) sys_in.insert(p.name);
    auto source = [&](const E& a, int line) {
        sg::Source src;
        if (a->k == EK::Var && sys_in.count(a->name)) {
            src.from_input = true;
            src.a = a->name;
            return src;
        }
        if (a->k == EK::Field && inst_names.count(a->name)) {
            src.from_input = false;
            src.a = a->name;
            src.b = a->field;
            return src;
        }
        serr(line, "a system connects ports only: use a system input or inst.output (put logic inside a proc)");
    };
    for (auto& in : decl.insts) {
        const ProcDecl& sub = **prog.procs.get(in.proc);
        OMap<E> bound;
        for (std::size_t i = 0; i < in.args.size() && i < sub.inputs.size(); ++i) bound.set(sub.inputs[i].name, in.args[i]);
        for (auto& k : in.kwargs.keys) bound.set(k, *in.kwargs.get(k));
        for (auto& p : sub.inputs) {
            if (!bound.has(p.name)) serr(in.line, "inst " + in.name + ": input " + p.name + " not connected");
            s.bind(in.name, p.name, source(*bound.get(p.name), in.line));
        }
    }
    for (auto& a : decl.assigns) {
        sg::Source src = source(a.e, a.line);
        if (src.from_input) serr(a.line, "system outputs must come from instances");
        s.outputs.emplace_back(a.name, src.a, src.b);
    }
    if (!decl.lets.empty() || !decl.regs.empty() || !decl.nexts.empty() || !decl.asserts.empty() ||
        !decl.assumes.empty() || !decl.mems.empty() || !decl.writes.empty())
        serr(decl.line, "a system only contains inst statements and output connections");
    return s;
}

// The prototype's system checks (graph.System.validate), with its messages; sg::validate
// then checks the rest of the format's well-formedness rules.
void check_system(const sg::Design& d) {
    const sg::System& s = d.system;
    auto err = [&](const std::string& m) { throw Error("system " + s.name + ": " + m); };
    std::map<std::string, const sg::Proc*> names;
    for (auto& [iname, pname] : s.insts) {
        const sg::Proc* p = nullptr;
        for (auto& q : d.procs)
            if (q.name == pname) p = &q;
        if (!p) err("unknown process " + pname);
        if (names.count(iname)) err("duplicate instance " + iname);
        names[iname] = p;
    }
    for (auto& [iname, pname] : s.insts) {
        const sg::Proc& pg = *names[iname];
        for (int nid : pg.inputs) {
            const std::string& port = pg.nodes[nid].name;
            auto it = s.binds.find({iname, port});
            if (it == s.binds.end()) err(iname + "." + port + " is unconnected");
            const sg::Source& src = it->second;
            Type sty;
            if (src.from_input) {
                bool found = false;
                for (auto& [n, t] : s.inputs)
                    if (n == src.a) { sty = t; found = true; }
                if (!found) err("no system input " + src.a);
            } else {
                if (!names.count(src.a)) err("unknown instance " + src.a);
                const sg::Proc& sp = *names[src.a];
                int node = -1;
                for (auto& [n, e] : sp.outs)
                    if (n == src.b && node < 0) node = e;
                if (node < 0) throw Error("process " + sp.name + " has no output '" + src.b + "'");
                if (sp.nodes[node].kind != sg::NodeKind::Reg)
                    err(iname + "." + port + " reads " + src.a + "." + src.b +
                        ", which is not a registered output. Processes may only communicate through registers "
                        "(spec 3.3); make " + src.b + " a reg in " + sp.name);
                sty = sp.nodes[node].type;
            }
            if (!subtype(sty, pg.nodes[nid].type))
                err(iname + "." + port + " expects " + pretty(pg.nodes[nid].type) + ", given " + pretty(sty));
        }
    }
    for (auto& [oname, si, sp] : s.outputs) {
        if (!names.count(si)) err("unknown instance " + si);
        bool found = false;
        for (auto& o : names[si]->outs) found |= o.first == sp;
        if (!found) throw Error("process " + names[si]->name + " has no output '" + sp + "'");
    }
}

}  // namespace

namespace { std::string resolve_top(const Program& prog, const std::string& top_in); }

// ---- μFP combinators (M3): each circuit becomes an ordinary process that inlines its
// components (combinational composition inside a process), so nothing downstream changes.
// The forms are Mu.lean's: `f ; g` is seq, `f || g` par, map vmap, row row/rowOuts, col col,
// loop mu, delay delay; their laws are proved there, and tests/m3/mufp.sh checks instances.
class CircuitExpander {
public:
    CircuitExpander(Program& p, Elaborator& e) : prog(p), el(e) {}

    void run() {
        for (auto& k : prog.circuits.keys) top(k);
    }

private:
    Program& prog;
    Elaborator& el;
    std::set<std::string> busy;
    std::map<std::string, int> fresh;

    const ProcDecl& top(const std::string& name, int line = 0) {
        if (auto* d = prog.procs.get(name)) return **d;
        auto* c = prog.circuits.get(name);
        if (!c) serr(line, "unknown process " + name);
        if (busy.count(name)) serr((*c)->line, "circuit " + name + " is defined in terms of itself");
        busy.insert(name);
        auto d = build(*(*c)->e, name, name);
        busy.erase(name);
        return *d;
    }

    i64 count(const E& n, int line, const char* form) {
        i64 v = el.const_value(n, line);
        if (v < 1 || v > 4096) serr(line, std::string(form) + ": the count must be 1..4096");
        return v;
    }
    static std::string ix(const std::string& p, i64 k) { return p + "_" + std::to_string(k); }

    std::shared_ptr<ProcDecl> component(const CE& x, const std::string& root) {
        if (x->k == CExpr::Name) {
            const ProcDecl& p = top(x->name, x->line);
            if (p.is_system) serr(x->line, x->name + " is a system: circuits combine processes");
            return *prog.procs.get(x->name);
        }
        return build(*x, root + "__" + std::to_string(++fresh[root]), root);
    }

    // The process for `e`, named `name`.
    std::shared_ptr<ProcDecl> build(const CExpr& e, const std::string& name, const std::string& root) {
        const int line = e.line;
        auto d = std::make_shared<ProcDecl>();
        d->name = name;
        d->line = line;
        auto in = [&](const std::string& inst, const std::string& proc, std::vector<E> args) {
            InstD i;
            i.name = inst; i.proc = proc; i.args = std::move(args); i.line = line;
            d->insts.push_back(std::move(i));
        };
        auto out = [&](const std::string& o, E v) { d->assigns.push_back({o, std::move(v), line}); };
        switch (e.k) {
        case CExpr::Name: {   // circuit c = f: a process with f's ports that is f
            auto A = component(std::make_shared<const CExpr>(e), root);
            d->inputs = A->inputs; d->outputs = A->outputs;
            std::vector<E> args;
            for (auto& x : A->inputs) args.push_back(var(x.name, line));
            in("_c", A->name, args);
            for (auto& o : A->outputs) out(o.name, field("_c", o.name, line));
            break;
        }
        case CExpr::Seq: {
            auto A = component(e.a, root), B = component(e.b, root);
            if (A->outputs.size() != B->inputs.size())
                serr(line, A->name + " ; " + B->name + ": " + A->name + " has " + std::to_string(A->outputs.size()) +
                               " outputs, " + B->name + " has " + std::to_string(B->inputs.size()) + " inputs");
            d->inputs = A->inputs; d->outputs = B->outputs;
            std::vector<E> aa, bb;
            for (auto& x : A->inputs) aa.push_back(var(x.name, line));
            for (auto& o : A->outputs) bb.push_back(field("_l", o.name, line));
            in("_l", A->name, aa);
            in("_r", B->name, bb);
            for (auto& o : B->outputs) out(o.name, field("_r", o.name, line));
            break;
        }
        case CExpr::Par: {
            auto A = component(e.a, root), B = component(e.b, root);
            d->inputs = A->inputs; d->outputs = A->outputs;
            d->inputs.insert(d->inputs.end(), B->inputs.begin(), B->inputs.end());
            d->outputs.insert(d->outputs.end(), B->outputs.begin(), B->outputs.end());
            std::vector<E> aa, bb;
            for (auto& x : A->inputs) aa.push_back(var(x.name, line));
            for (auto& x : B->inputs) bb.push_back(var(x.name, line));
            in("_l", A->name, aa);
            in("_r", B->name, bb);
            for (auto& o : A->outputs) out(o.name, field("_l", o.name, line));
            for (auto& o : B->outputs) out(o.name, field("_r", o.name, line));
            break;
        }
        case CExpr::Map: {
            i64 n = count(e.n, line, "map");
            auto A = component(e.a, root);
            for (auto& x : A->inputs)
                for (i64 k = 0; k < n; ++k) d->inputs.push_back({ix(x.name, k), x.ty});
            for (auto& o : A->outputs)
                for (i64 k = 0; k < n; ++k) d->outputs.push_back({ix(o.name, k), o.ty});
            for (i64 k = 0; k < n; ++k) {
                std::vector<E> args;
                for (auto& x : A->inputs) args.push_back(var(ix(x.name, k), line));
                in(ix("_c", k), A->name, args);
            }
            for (auto& o : A->outputs)
                for (i64 k = 0; k < n; ++k) out(ix(o.name, k), field(ix("_c", k), o.name, line));
            break;
        }
        case CExpr::Row: {
            i64 n = count(e.n, line, "row");
            auto A = component(e.a, root);
            if (A->inputs.empty() || A->outputs.empty())
                serr(line, "row: " + A->name + " needs a carry: its first input and its last output");
            const Port cin = A->inputs.front();
            const Port cout = A->outputs.back();
            d->inputs.push_back(cin);
            for (std::size_t j = 1; j < A->inputs.size(); ++j)
                for (i64 k = 0; k < n; ++k) d->inputs.push_back({ix(A->inputs[j].name, k), A->inputs[j].ty});
            for (std::size_t j = 0; j + 1 < A->outputs.size(); ++j)
                for (i64 k = 0; k < n; ++k) d->outputs.push_back({ix(A->outputs[j].name, k), A->outputs[j].ty});
            d->outputs.push_back(cout);
            for (i64 k = 0; k < n; ++k) {
                std::vector<E> args;
                args.push_back(k == 0 ? var(cin.name, line) : field(ix("_c", k - 1), cout.name, line));
                for (std::size_t j = 1; j < A->inputs.size(); ++j) args.push_back(var(ix(A->inputs[j].name, k), line));
                in(ix("_c", k), A->name, args);
            }
            for (std::size_t j = 0; j + 1 < A->outputs.size(); ++j)
                for (i64 k = 0; k < n; ++k)
                    out(ix(A->outputs[j].name, k), field(ix("_c", k), A->outputs[j].name, line));
            out(cout.name, field(ix("_c", n - 1), cout.name, line));
            break;
        }
        case CExpr::Col: {
            i64 n = count(e.n, line, "col");
            auto A = component(e.a, root);
            if (A->inputs.size() != A->outputs.size())
                serr(line, "col: " + A->name + " has " + std::to_string(A->inputs.size()) + " inputs and " +
                               std::to_string(A->outputs.size()) + " outputs (each cell feeds the next)");
            d->inputs = A->inputs; d->outputs = A->outputs;
            for (i64 k = 0; k < n; ++k) {
                std::vector<E> args;
                for (std::size_t j = 0; j < A->inputs.size(); ++j)
                    args.push_back(k == 0 ? var(A->inputs[j].name, line)
                                          : field(ix("_c", k - 1), A->outputs[j].name, line));
                in(ix("_c", k), A->name, args);
            }
            for (auto& o : A->outputs) out(o.name, field(ix("_c", n - 1), o.name, line));
            break;
        }
        case CExpr::Loop: {
            auto A = component(e.a, root);
            if (A->inputs.empty() || A->outputs.empty())
                serr(line, "loop: " + A->name + " needs a state: its last input and its last output");
            const Port st = A->inputs.back();
            d->inputs.assign(A->inputs.begin(), A->inputs.end() - 1);
            d->outputs.assign(A->outputs.begin(), A->outputs.end() - 1);
            d->regs.push_back({st.name, st.ty, e.n, line});
            std::vector<E> args;
            for (auto& x : A->inputs) args.push_back(var(x.name, line));
            in("_c", A->name, args);
            d->nexts.push_back({st.name, field("_c", A->outputs.back().name, line), line});
            for (std::size_t j = 0; j + 1 < A->outputs.size(); ++j)
                out(A->outputs[j].name, field("_c", A->outputs[j].name, line));
            break;
        }
        case CExpr::Delay:
            d->inputs.push_back({"x", e.ty});
            d->outputs.push_back({"y", e.ty});
            d->regs.push_back({"r", e.ty, e.n, line});
            d->nexts.push_back({"r", var("x", line), line});
            out("y", var("r", line));
            break;
        }
        std::set<std::string> seen;
        for (auto* ps : {&d->inputs, &d->outputs})
            for (auto& p : *ps)
                if (!seen.insert(p.name).second)
                    serr(line, "circuit " + d->name + ": two ports named " + p.name + " (rename a component's ports)");
        if (d->outputs.empty()) serr(line, "circuit " + d->name + " has no outputs");
        prog.procs.set(d->name, d);
        return d;
    }
};

Program parse_program(const std::string& src) {
    Program prog(Parser(src).program());
    if (!prog.circuits.keys.empty()) {
        Elaborator el(prog);
        CircuitExpander(prog, el).run();
    }
    return prog;
}

// The residue representation asked for by a process's registers (its own and those of the
// processes it inlines), if any: `reg acc: T` with T `as rns(m1, ..., mk)`.
std::optional<Elaborator::Repr> rns_of(const Program& prog, Elaborator& el, const ProcDecl& pd, int depth = 0) {
    if (depth > 64) return std::nullopt;
    for (auto& rg : pd.regs) {
        auto r = el.repr_of(rg.ty);
        if (r.kind == "rns") return r;
    }
    for (auto& in : pd.insts)
        if (auto* sub = prog.procs.get(in.proc))
            if (auto r = rns_of(prog, el, **sub, depth + 1)) return r;
    return std::nullopt;
}

std::string modlist(const std::vector<i64>& ms) {
    std::string t;
    for (auto m : ms) t += (t.empty() ? "" : ", ") + std::to_string(m);
    return t;
}

// Realise `as rns(...)` on instance `inst` of process `pd`: the proved decomposition
// (formal/Strachey/Crt.lean, Repr.lean: rns_refine), as `decompose inst by {...}` would.
void apply_rns(sg::Design& d, const Program& prog, Elaborator& el, const ProcDecl& pd, const std::string& inst,
               int line) {
    auto r = rns_of(prog, el, pd);
    if (!r) return;
    try {
        d = decompose(d, inst, r->args).design;
    } catch (const Error& e) {
        serr(r->line, "inst " + inst + " holds registers as rns(" + modlist(r->args) + "), but " + e.what());
    }
    (void)line;
}

sg::Design elaborate(const std::string& src, const std::string& top_in) {
    Program prog = parse_program(src);
    Elaborator el(prog);
    for (auto& k : prog.types.keys) el.type(*prog.types.get(k));   // every declared representation is checked
    std::string top = resolve_top(prog, top_in);
    auto* dp = prog.procs.get(top);
    if (!dp) throw Error("no proc or system named " + top);
    const ProcDecl& decl = **dp;
    sg::Design d;
    if (decl.is_system) {
        d.system = el.system(decl, d.procs);
        check_system(d);
        sg::validate(d);
        // the proved transformations the source asks for (formal/Strachey/Crt.lean, Machine.lean)
        for (auto& dc : decl.decomps) {
            bool found = false;
            for (auto& [iname, pname] : d.system.insts) found |= iname == dc.inst;
            if (!found) serr(dc.line, "decompose: no instance " + dc.inst + " in " + decl.name);
            std::vector<i64> moduli;
            for (auto& m : dc.moduli) moduli.push_back(el.const_value(m, dc.line));
            auto& sub = **prog.procs.get([&] {
                for (auto& in : decl.insts)
                    if (in.name == dc.inst) return in.proc;
                return std::string();
            }());
            if (auto rr = rns_of(prog, el, sub))
                serr(dc.line, "decompose " + dc.inst + ": its registers are already as rns(" + modlist(rr->args) +
                                  "), which decomposes it");
            try {
                d = decompose(d, dc.inst, moduli).design;
            } catch (const Error& e) {
                serr(dc.line, std::string("decompose ") + dc.inst + ": " + e.what());
            }
        }
        for (auto& in : decl.insts) apply_rns(d, prog, el, **prog.procs.get(in.proc), in.name, in.line);
    } else {
        d.procs.push_back(el.proc_graph(decl));
        sg::System& s = d.system;
        s.name = decl.name + "_sys";
        for (auto& p : decl.inputs) s.inputs.emplace_back(p.name, el.type(p.ty));
        s.insts.emplace_back("u", decl.name);
        for (auto& p : decl.inputs) {
            sg::Source src;
            src.from_input = true;
            src.a = p.name;
            s.bind("u", p.name, src);
        }
        for (auto& p : decl.outputs) s.outputs.emplace_back(p.name, "u", p.name);
        if (rns_of(prog, el, decl)) {
            check_system(d);
            sg::validate(d);
            apply_rns(d, prog, el, decl, "u", decl.line);
        }
    }
    check_system(d);
    sg::validate(d);
    return d;
}

namespace {

std::string resolve_top(const Program& prog, const std::string& top_in) {
    if (!top_in.empty()) return top_in;
    std::vector<std::string> systems, roots;
    std::set<std::string> used;
    for (auto& k : prog.procs.keys) {
        auto& p = *prog.procs.get(k);
        if (p->is_system) systems.push_back(k);
        for (auto& in : p->insts) used.insert(in.proc);
    }
    if (!systems.empty()) roots = systems;
    else
        for (auto& k : prog.procs.keys)
            if (!used.count(k)) roots.push_back(k);
    if (roots.size() != 1) throw Error("say which design is the top (--top NAME)");
    return roots[0];
}

struct ReprReport {
    const Program& prog;
    Elaborator& el;
    std::ostringstream out;
    std::map<std::string, u64> state_bits;   // per process, with the processes it inlines
    std::vector<std::string> order;

    std::string row(const char* what, const std::string& name, const T& t, u64 words = 1, int* width = nullptr) {
        Type ty = el.type(t);
        auto r = el.repr_of(t);
        int w = r.kind.empty() ? 0 : el.repr_width(ty, r);
        if (r.kind.empty()) {
            r = Elaborator::choose(ty);
            w = int(r.args[0]);
        }
        std::string enc = r.kind;
        if (r.kind == "rns") enc += "(" + modlist(r.args) + ")";
        if (width) *width = w;
        char buf[256];
        std::string tname = pretty(ty) + (words > 1 ? "[" + std::to_string(words) + "]" : "");
        std::string bits = std::to_string(w) + (words > 1 ? " x " + std::to_string(words) : "");
        std::snprintf(buf, sizeof buf, "  %-4s %-12s %-18s %-16s %-10s %s\n", what, name.c_str(), tname.c_str(),
                      enc.c_str(), bits.c_str(), r.declared ? "declared" : "chosen");
        return buf;
    }

    u64 proc(const ProcDecl& pd, int depth = 0) {
        if (auto it = state_bits.find(pd.name); it != state_bits.end()) return it->second;
        if (depth > 64) serr(pd.line, "processes instantiate each other");
        std::string text = "proc " + pd.name + "\n";
        u64 bits = 0;
        int w = 0;
        for (auto& p : pd.inputs) text += row("in", p.name, p.ty);
        for (auto& p : pd.outputs) text += row("out", p.name, p.ty);
        for (auto& rg : pd.regs) {
            text += row("reg", rg.name, rg.ty, 1, &w);
            bits += u64(w);
        }
        for (auto& m : pd.mems) {
            u64 n = u64(el.const_value(m.size, m.line));
            text += row(m.table ? "tbl" : "mem", m.name, m.ty, n, &w);
            if (!m.table) bits += u64(w) * n;   // a table is shared, read-only data, not state
        }
        for (auto& in : pd.insts) {
            auto* sub = prog.procs.get(in.proc);
            if (!sub || (*sub)->is_system) serr(in.line, "unknown process " + in.proc);
            u64 sb = proc(**sub, depth + 1);
            bits += sb;
            text += "  inst " + in.name + " = " + in.proc + " (" + std::to_string(sb) + " state bits, inlined)\n";
        }
        if (auto rr = rns_of(prog, el, pd))
            text += "  realised as " + std::to_string(rr->args.size()) + " residue processes, mod " +
                    modlist(rr->args) + " (the proved decomposition)\n";
        text += "  state: " + std::to_string(bits) + " bits\n";
        state_bits[pd.name] = bits;
        order.push_back(text);
        return bits;
    }
};

}  // namespace

std::string representations(const std::string& src, const std::string& top_in) {
    Program prog = parse_program(src);
    Elaborator el(prog);
    for (auto& k : prog.types.keys) el.type(*prog.types.get(k));
    std::string top = resolve_top(prog, top_in);
    auto* dp = prog.procs.get(top);
    if (!dp) throw Error("no proc or system named " + top);
    const ProcDecl& decl = **dp;
    ReprReport rep{prog, el, {}, {}, {}};
    u64 total = 0;
    std::string head;
    if (decl.is_system) {
        head = "system " + decl.name + "\n";
        for (auto& p : decl.inputs) head += rep.row("in", p.name, p.ty);
        for (auto& in : decl.insts) {
            auto* sub = prog.procs.get(in.proc);
            if (!sub || (*sub)->is_system) serr(in.line, "unknown process " + in.proc);
            u64 b = rep.proc(**sub);
            total += b;
            head += "  inst " + in.name + " = " + in.proc + " (" + std::to_string(b) + " state bits)\n";
        }
    } else {
        total = rep.proc(decl);
    }
    std::string text = "representations (declared with `as`, or chosen by the tools for abstract types)\n" +
                       std::string("  kind name         type               encoding         bits\n") + head;
    for (auto& t : rep.order) text += t;
    text += "design state: " + std::to_string(total) + " bits\n";
    return text;
}

sg::Design elaborate_file(const std::string& path, const std::string& top) {
    std::ifstream f(path, std::ios::binary);
    if (!f) throw Error("cannot open " + path);
    std::stringstream ss;
    ss << f.rdbuf();
    return elaborate(ss.str(), top);
}

}  // namespace strachey::front
