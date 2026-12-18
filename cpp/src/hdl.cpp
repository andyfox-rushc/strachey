// M7: Yosys JSON netlist -> Strachey source over Bits[n]. See hdl.hpp.
#include "strachey/hdl.hpp"

#include <algorithm>
#include <cstdint>
#include <functional>
#include <memory>
#include <set>
#include <sstream>

#include "strachey/core.hpp"

namespace strachey::hdl {
namespace {

// ------------------------------------------------------------------ a small JSON reader
struct J {
    enum K { Null, Bool, Num, Str, Arr, Obj } k = Null;
    bool b = false;
    long long n = 0;
    std::string s;
    std::vector<J> a;
    std::vector<std::pair<std::string, J>> o;
    const J* get(const std::string& key) const {
        for (auto& [k2, v] : o)
            if (k2 == key) return &v;
        return nullptr;
    }
    const J& at(const std::string& key) const {
        if (auto p = get(key)) return *p;
        throw Error("verilog: the netlist has no \"" + key + "\"");
    }
};

class Parser {
public:
    explicit Parser(const std::string& t) : s(t) {}
    J value() {
        ws();
        if (i >= s.size()) throw Error("verilog: truncated JSON");
        char c = s[i];
        J v;
        if (c == '{') {
            v.k = J::Obj; ++i; ws();
            if (s[i] == '}') { ++i; return v; }
            for (;;) {
                ws(); std::string key = str(); ws(); expect(':');
                v.o.emplace_back(key, value()); ws();
                if (s[i] == ',') { ++i; continue; }
                expect('}'); return v;
            }
        }
        if (c == '[') {
            v.k = J::Arr; ++i; ws();
            if (s[i] == ']') { ++i; return v; }
            for (;;) {
                v.a.push_back(value()); ws();
                if (s[i] == ',') { ++i; continue; }
                expect(']'); return v;
            }
        }
        if (c == '"') { v.k = J::Str; v.s = str(); return v; }
        if (s.compare(i, 4, "true") == 0) { i += 4; v.k = J::Bool; v.b = true; return v; }
        if (s.compare(i, 5, "false") == 0) { i += 5; v.k = J::Bool; return v; }
        if (s.compare(i, 4, "null") == 0) { i += 4; return v; }
        std::size_t j = i;
        if (s[j] == '-') ++j;
        while (j < s.size() && (std::isdigit((unsigned char)s[j]) || s[j] == '.' || s[j] == 'e' || s[j] == 'E' || s[j] == '+'))
            ++j;
        if (j == i) throw Error("verilog: bad JSON at offset " + std::to_string(i));
        v.k = J::Num; v.n = std::stoll(s.substr(i, j - i)); i = j;
        return v;
    }

private:
    const std::string& s;
    std::size_t i = 0;
    void ws() { while (i < s.size() && std::isspace((unsigned char)s[i])) ++i; }
    void expect(char c) {
        ws();
        if (i >= s.size() || s[i] != c) throw Error(std::string("verilog: JSON: expected '") + c + "'");
        ++i;
    }
    std::string str() {
        expect('"');
        std::string r;
        while (i < s.size() && s[i] != '"') {
            if (s[i] == '\\') {
                ++i;
                char e = s[i];
                if (e == 'n') r += '\n';
                else if (e == 't') r += '\t';
                else if (e == 'u') { r += '?'; i += 4; }
                else r += e;
                ++i;
            } else r += s[i++];
        }
        ++i;
        return r;
    }
};

// ------------------------------------------------------------------ the netlist
// A bit of a signal: a net id (>= 0), or a constant: -1 = 0, -2 = 1 (x and z are 0).
using Bit = long long;
constexpr Bit K0 = -1, K1 = -2;
using Sig = std::vector<Bit>;   // LSB first

Sig sig_of(const J& v) {
    Sig r;
    for (auto& b : v.a) {
        if (b.k == J::Num) r.push_back(b.n);
        else r.push_back(b.s == "1" ? K1 : K0);
    }
    return r;
}

// A parameter: Yosys writes constants as binary strings (MSB first), sometimes as numbers.
std::string pbits(const J& v) {
    if (v.k == J::Str) return v.s;
    std::string r;
    for (int k = 31; k >= 0; --k) r += ((v.n >> k) & 1) ? '1' : '0';
    return r;
}
long long pint(const J& v) {
    if (v.k == J::Num) return v.n;
    std::string b = v.s;
    bool neg = false;
    long long x = 0;
    if (b.size() == 32 && b[0] == '1') neg = false;   // parameters here are counts: unsigned
    for (char c : b) x = x * 2 + (c == '1');
    (void)neg;
    return x;
}

struct Cell {
    std::string name, type;
    std::map<std::string, const J*> param;
    std::map<std::string, Sig> conn;
    long long p(const std::string& k) const {
        auto it = param.find(k);
        if (it == param.end()) throw Error("verilog: cell " + name + " (" + type + ") has no parameter " + k);
        return pint(*it->second);
    }
    bool has(const std::string& k) const { return param.count(k) > 0; }
    const Sig& c(const std::string& k) const {
        auto it = conn.find(k);
        if (it == conn.end()) throw Error("verilog: cell " + name + " (" + type + ") has no port " + k);
        return it->second;
    }
};

const std::set<std::string> kReserved = {
    "type", "enum", "const", "fn", "proc", "system", "reg", "let", "in", "next", "inst", "assert", "assume",
    "if", "then", "else", "and", "or", "xor", "not", "true", "false", "wrap", "sat", "narrow", "mem", "write",
    "when", "table", "circuit", "decompose", "by", "map", "row", "col", "loop", "delay", "cat", "val", "mod",
    "case", "of", "as", "out", "Bits", "Int", "Mod", "Bool", "b1", "top", "abs", "min", "max", "div"};

class Translator {
public:
    Translator(const J& mod, const std::string& top, const Options& opt) : m(mod), opt_(opt) {
        name_ = opt.name.empty() ? clean(top) : opt.name;
    }

    Translation run();

private:
    const J& m;
    const Options& opt_;
    std::string name_;
    std::set<std::string> used_;
    std::vector<Cell> cells_;
    // the source of each net bit: a Strachey variable and the bit's index in it
    struct Src { std::string var; int idx = 0; };
    std::map<Bit, Src> src_;
    std::map<std::string, int> width_;       // width of every variable
    std::map<std::string, std::string> boolv_;   // a Bits[1] variable's Bool twin (same value)
    std::map<Bit, int> init_;                // initial values of flip-flop bits (from "init")
    std::vector<std::string> decls_, lets_, nexts_, writes_;
    std::map<std::string, int> count_;
    int tmp_ = 0;

    std::string clean(const std::string& raw) {
        std::string r;
        for (char c : raw) r += (std::isalnum((unsigned char)c) || c == '_') ? c : '_';
        while (!r.empty() && r[0] == '_') r.erase(0, 1);
        if (r.empty() || std::isdigit((unsigned char)r[0])) r = "v_" + r;
        if (kReserved.count(r)) r = "v_" + r;
        return r;
    }
    std::string fresh(const std::string& hint) {
        std::string b = clean(hint), r = b;
        for (int k = 2; used_.count(r); ++k) r = b + "_" + std::to_string(k);
        used_.insert(r);
        return r;
    }

    // ---- expressions over a signal (a vector of bits), of type Bits[len]
    static std::string lit(int w, unsigned long long v) {
        return "wrap<Bits[" + std::to_string(w) + "]>(" + std::to_string(v) + ")";
    }
    // A signal as pieces, from the LSB: runs of constants, runs of consecutive bits of one
    // variable, and runs of one bit repeated (a sign extension).
    struct Piece {
        std::string e;
        int w = 0;
        Bit bit = 0;           // the bit, for a single or repeated bit (0 otherwise)
        bool konst = false;
        unsigned long long v = 0;
    };
    std::vector<Piece> pieces(const Sig& s) {
        if (s.empty()) throw Error("verilog: an empty signal");
        if (s.size() > 48) throw Error("verilog: a " + std::to_string(s.size()) + "-bit signal: Bits[n] is at most 48 bits");
        std::vector<Piece> ps;
        std::size_t i = 0;
        while (i < s.size()) {
            if (s[i] < 0) {
                std::size_t j = i;
                unsigned long long v = 0;
                while (j < s.size() && s[j] < 0) { if (s[j] == K1) v |= 1ull << (j - i); ++j; }
                ps.push_back({lit(int(j - i), v), int(j - i), 0, true, v});
                i = j;
                continue;
            }
            std::size_t j = i + 1;
            while (j < s.size() && s[j] == s[i]) ++j;
            if (j - i >= 2) {   // one bit, repeated
                int w = int(j - i);
                ps.push_back({"(if " + cond(s[i]) + " then " + lit(w, (1ull << w) - 1) + " else " + lit(w, 0) + ")", w, s[i]});
                i = j;
                continue;
            }
            auto it = src_.find(s[i]);
            if (it == src_.end()) throw Error("verilog: net " + std::to_string(s[i]) + " has no driver");
            const Src& a = it->second;
            j = i + 1;
            while (j < s.size() && s[j] >= 0 && (j + 1 >= s.size() || s[j + 1] != s[j])) {
                auto jt = src_.find(s[j]);
                if (jt == src_.end() || jt->second.var != a.var || jt->second.idx != a.idx + int(j - i)) break;
                ++j;
            }
            int lo = a.idx, hi = a.idx + int(j - i) - 1;
            std::string e = (lo == 0 && hi == width_.at(a.var) - 1)
                                ? a.var
                                : a.var + "[" + std::to_string(hi) + ".." + std::to_string(lo) + "]";
            ps.push_back({e, hi - lo + 1, j - i == 1 ? s[i] : 0});
            i = j;
        }
        return ps;
    }
    std::string expr(const Sig& s) {
        auto ps = pieces(s);
        std::string e = ps.back().e;
        for (int k = int(ps.size()) - 2; k >= 0; --k) e = "cat(" + e + ", " + ps[k].e + ")";
        return e;
    }
    // a named value, so that it can be sliced: a variable as it is, or a new `let`
    std::string named(const Sig& s, const std::string& hint) {
        std::string e = expr(s);
        if (width_.count(e)) return e;
        return let(hint, e, int(s.size()));
    }
    std::string let(const std::string& hint, const std::string& e, int w) {
        std::string v = fresh(hint);
        lets_.push_back("  let " + v + " = " + e);
        width_[v] = w;
        return v;
    }
    void define(const Sig& y, const std::string& var) {   // y's bits come from var
        for (std::size_t k = 0; k < y.size(); ++k)
            if (y[k] >= 0) src_[y[k]] = {var, int(k)};
    }
    // extend (sign or zero) or truncate a signal to w bits
    static Sig fit(Sig s, bool sign, std::size_t w) {
        if (s.size() > w) s.resize(w);
        Bit msb = s.empty() ? K0 : s.back();
        while (s.size() < w) s.push_back(sign ? msb : K0);
        return s;
    }
    static std::string b1(const std::string& cond) { return "b1(" + cond + ")"; }
    // a single bit as a Bool condition: a constant, a Bool twin, or a bit select
    std::string cond(Bit b) {
        if (b == K0) return "false";
        if (b == K1) return "true";
        auto it = src_.find(b);
        if (it == src_.end()) throw Error("verilog: net " + std::to_string(b) + " has no driver");
        const Src& a = it->second;
        if (width_.at(a.var) == 1) {
            auto bt = boolv_.find(a.var);
            return bt != boolv_.end() ? bt->second : a.var + "[0]";
        }
        return a.var + "[" + std::to_string(a.idx) + "]";
    }
    // s != 0 (all = false) or s == all ones (all = true), as a Bool: piece by piece, so that
    // separate 1-bit signals are tested as conditions rather than packed into a word
    std::string test(const Sig& s, bool all) {
        if (s.size() == 1) return cond(s[0]);
        std::vector<std::string> terms;
        for (auto& p : pieces(s)) {
            unsigned long long ones = (1ull << p.w) - 1;
            if (p.konst) {
                if (all && p.v != ones) return "false";
                if (!all && p.v != 0) return "true";
                continue;
            }
            if (p.bit) terms.push_back(cond(p.bit));
            else terms.push_back("val(" + p.e + ")" + (all ? " == " + std::to_string(ones) : " != 0"));
        }
        if (terms.empty()) return all ? "true" : "false";
        std::string e = terms[0];
        for (std::size_t k = 1; k < terms.size(); ++k) e = "(" + e + (all ? " and " : " or ") + terms[k] + ")";
        return e;
    }
    std::string nonzero(const Sig& s) { return test(s, false); }
    // a 1-bit cell's value as a Bool expression ("" if the cell has no such form)
    std::string cell_bool(const Cell& c, std::string& hint);

    // the cell's Y as an expression, given the cell's operands
    std::string cell_expr(const Cell& c, std::string& hint);

    // dependency order of the combinational cells
    std::vector<const Cell*> order(const std::vector<const Cell*>& comb, const std::map<Bit, const Cell*>& drv);
};

std::string Translator::cell_expr(const Cell& c, std::string& hint) {
    const std::string& t = c.type;
    auto P = [&](const char* k) { return c.p(k); };
    int yw = int(c.c("Y").size());   // Y_WIDTH, or WIDTH for the muxes
    auto A = [&](std::size_t w) { return fit(c.c("A"), c.has("A_SIGNED") && P("A_SIGNED"), w); };
    auto B = [&](std::size_t w) { return fit(c.c("B"), c.has("B_SIGNED") && P("B_SIGNED"), w); };
    bool sgn = c.has("A_SIGNED") && c.has("B_SIGNED") && P("A_SIGNED") && P("B_SIGNED");
    auto zext = [&](const std::string& bit1, int w) {   // a Bits[1] value zero-extended to w
        return w == 1 ? bit1 : "cat(" + lit(w - 1, 0) + ", " + bit1 + ")";
    };
    if (t == "$not") return "~" + expr(A(yw));
    if (t == "$pos") return expr(A(yw));
    if (t == "$neg") return lit(yw, 0) + " - " + expr(A(yw));
    if (t == "$and" || t == "$or" || t == "$xor" || t == "$xnor") {
        std::string op = t == "$and" ? " & " : t == "$or" ? " | " : " xor ";
        std::string e = "(" + expr(A(yw)) + op + expr(B(yw)) + ")";
        return t == "$xnor" ? "~" + e : e;
    }
    if (t == "$add" || t == "$sub" || t == "$mul") {
        std::string op = t == "$add" ? " + " : t == "$sub" ? " - " : " * ";
        return "(" + expr(A(yw)) + op + expr(B(yw)) + ")";
    }
    if (t == "$div" || t == "$mod") {
        // Verilog's / and %: unsigned, or signed (both operands signed) truncating toward zero,
        // the remainder taking the dividend's sign. Strachey's / and % floor, so a signed pair is
        // divided as magnitudes and the sign put back. The divisor's type must exclude 0 (W4):
        // it is wrapped into [1, max] where it is known nonzero. x / 0 and x % 0 are 0, as in
        // Verilator (Verilog leaves them undefined).
        std::size_t w = std::max({c.c("A").size(), c.c("B").size(), std::size_t(yw)});
        std::string a = named(A(w), hint + "_a"), b = named(B(w), hint + "_b");
        std::string ai = "val(" + a + ")", bi = "val(" + b + ")";
        std::string ma = ai, mb = bi, top = std::to_string(w - 1);
        unsigned long long dmax = (1ull << w) - 1;
        if (sgn) {
            const std::string N = std::to_string(1ull << w);
            ai = "(if " + a + "[" + top + "] then " + ai + " - " + N + " else " + ai + ")";
            bi = "(if " + b + "[" + top + "] then " + bi + " - " + N + " else " + bi + ")";
            ma = "abs(" + ai + ")";
            mb = "abs(" + bi + ")";
            dmax = 1ull << (w - 1);
        }
        std::string q = "(" + ma + (t == "$div" ? " / " : " % ") + "wrap<Int[1.." + std::to_string(dmax) + "]>(" +
                        mb + "))";
        if (sgn) {
            std::string neg = t == "$div" ? "(" + a + "[" + top + "] xor " + b + "[" + top + "])" : a + "[" + top + "]";
            q = "(if " + neg + " then 0 - " + q + " else " + q + ")";
        }
        return "wrap<Bits[" + std::to_string(yw) + "]>(if val(" + b + ") == 0 then 0 else " + q + ")";
    }
    if (t == "$eq" || t == "$ne" || t == "$eqx" || t == "$nex" || t == "$lt" || t == "$le" || t == "$gt" ||
        t == "$ge") {
        std::size_t w = std::max(c.c("A").size(), c.c("B").size());
        std::string a = expr(A(w)), b = expr(B(w)), cond;
        if (t == "$eq" || t == "$eqx") cond = a + " == " + b;
        else if (t == "$ne" || t == "$nex") cond = a + " != " + b;
        else {
            if (sgn) {   // signed order: flip the sign bits, then compare as unsigned
                a = "(" + a + " xor " + lit(int(w), 1ull << (w - 1)) + ")";
                b = "(" + b + " xor " + lit(int(w), 1ull << (w - 1)) + ")";
            }
            std::string op = t == "$lt" ? " < " : t == "$le" ? " <= " : t == "$gt" ? " > " : " >= ";
            cond = "val(" + a + ")" + op + "val(" + b + ")";
        }
        return zext(b1(cond), yw);
    }
    if (t == "$logic_not" || t == "$reduce_or" || t == "$reduce_bool" || t == "$reduce_and") {
        const Sig& a = c.c("A");
        std::string e = expr(a), cond;
        if (t == "$logic_not") cond = "val(" + e + ") == 0";
        else if (t == "$reduce_and") cond = "val(" + e + ") == " + std::to_string((1ull << a.size()) - 1);
        else cond = "val(" + e + ") != 0";
        return zext(b1(cond), yw);
    }
    if (t == "$logic_and" || t == "$logic_or") {
        std::string cond = "(val(" + expr(c.c("A")) + ") != 0" + (t == "$logic_and" ? " and " : " or ") + "val(" +
                           expr(c.c("B")) + ") != 0)";
        return zext(b1(cond), yw);
    }
    if (t == "$reduce_xor" || t == "$reduce_xnor") {
        std::string a = named(c.c("A"), hint + "_in");
        int w = width_.at(a);
        std::string cond = a + "[0]";
        for (int k = 1; k < w; ++k) cond = "(" + cond + " xor " + a + "[" + std::to_string(k) + "])";
        if (t == "$reduce_xnor") cond = "not " + cond;
        return zext(b1(cond), yw);
    }
    if (t == "$shl" || t == "$sshl") return "(" + expr(A(yw)) + " << " + expr(c.c("B")) + ")";
    if (t == "$shr" || t == "$sshr" || t == "$shift" || t == "$shiftx") {
        bool as = c.has("A_SIGNED") && P("A_SIGNED"), arith = (t == "$sshr") && as;
        bool bs = (t == "$shift" || t == "$shiftx") && c.has("B_SIGNED") && P("B_SIGNED");
        std::size_t w = std::max<std::size_t>(c.c("A").size(), yw);
        std::string a = named(A(w), hint + "_a");
        std::string amt = named(c.c("B"), hint + "_b");
        std::string r;
        if (arith) {   // the vacated high bits copy the sign
            std::string fill = "~(" + lit(int(w), (w >= 64 ? ~0ull : (1ull << w) - 1)) + " >> " + amt + ")";
            r = "(if " + a + "[" + std::to_string(w - 1) + "] then (" + a + " >> " + amt + ") | " + fill + " else " +
                a + " >> " + amt + ")";
        } else if (bs) {   // a negative amount shifts left
            int bw = width_.at(amt);
            r = "(if " + amt + "[" + std::to_string(bw - 1) + "] then " + a + " << (" + lit(bw, 0) + " - " + amt +
                ") else " + a + " >> " + amt + ")";
        } else {
            r = "(" + a + " >> " + amt + ")";
        }
        if (int(w) == yw) return r;
        std::string full = let(hint + "_w", r, int(w));
        return full + "[" + std::to_string(yw - 1) + "..0]";
    }
    if (t == "$mux") {
        std::string s = cond(c.c("S")[0]);
        return "(if " + s + " then " + expr(fit(c.c("B"), false, yw)) + " else " + expr(fit(c.c("A"), false, yw)) + ")";
    }
    if (t == "$pmux") {
        int w = int(P("WIDTH")), n = int(P("S_WIDTH"));
        const Sig& b = c.c("B");
        std::string e = expr(c.c("A"));
        for (int k = n - 1; k >= 0; --k) {   // the lowest select wins when several are set
            Sig bk(b.begin() + k * w, b.begin() + (k + 1) * w);
            e = "(if " + cond(c.c("S")[k]) + " then " + expr(bk) + " else " + e + ")";
        }
        return e;
    }
    if (t == "$bmux") {
        int w = int(P("WIDTH")), n = int(P("S_WIDTH"));
        std::string s = named(c.c("S"), hint + "_s");
        const Sig& a = c.c("A");
        std::string e = expr(Sig(a.begin(), a.begin() + w));
        for (int k = 1; k < (1 << n); ++k) {
            Sig ak(a.begin() + k * w, a.begin() + (k + 1) * w);
            e = "(if val(" + s + ") == " + std::to_string(k) + " then " + expr(ak) + " else " + e + ")";
        }
        return e;
    }
    throw Error("verilog: cell " + c.name + ": " + t + " is not supported (yet)");
}

std::string Translator::cell_bool(const Cell& c, std::string& hint) {
    const std::string& t = c.type;
    if (c.c("Y").size() != 1) return "";
    auto bit0 = [&](const char* port) {   // the low bit of an operand (bitwise ops at width 1)
        const Sig& s = c.c(port);
        return s.empty() ? std::string("false") : cond(s[0]);
    };
    if (t == "$not") return "not " + bit0("A");
    if (t == "$pos") return bit0("A");
    if (t == "$and") return "(" + bit0("A") + " and " + bit0("B") + ")";
    if (t == "$or") return "(" + bit0("A") + " or " + bit0("B") + ")";
    if (t == "$xor") return "(" + bit0("A") + " xor " + bit0("B") + ")";
    if (t == "$xnor") return "not (" + bit0("A") + " xor " + bit0("B") + ")";
    if (t == "$logic_not") return "not " + (c.c("A").size() == 1 ? cond(c.c("A")[0]) : "(" + nonzero(c.c("A")) + ")");
    if (t == "$reduce_or" || t == "$reduce_bool") return nonzero(c.c("A"));
    if (t == "$logic_and" || t == "$logic_or")
        return "(" + nonzero(c.c("A")) + (t == "$logic_and" ? " and " : " or ") + nonzero(c.c("B")) + ")";
    if (t == "$reduce_xor" || t == "$reduce_xnor") {
        const Sig& a = c.c("A");
        std::string e = cond(a[0]);
        for (std::size_t k = 1; k < a.size(); ++k) e = "(" + e + " xor " + cond(a[k]) + ")";
        return t == "$reduce_xnor" ? "not " + e : e;
    }
    if (t == "$reduce_and") return test(c.c("A"), true);
    if (t == "$mux") return "(if " + cond(c.c("S")[0]) + " then " + cond(c.c("B")[0]) + " else " + cond(c.c("A")[0]) + ")";
    if (t == "$pmux") {
        std::string e = cond(c.c("A")[0]);
        const Sig &b = c.c("B"), &s = c.c("S");
        for (int k = int(s.size()) - 1; k >= 0; --k) e = "(if " + cond(s[k]) + " then " + cond(b[k]) + " else " + e + ")";
        return e;
    }
    if (t == "$eq" || t == "$ne" || t == "$eqx" || t == "$nex" || t == "$lt" || t == "$le" || t == "$gt" || t == "$ge") {
        std::string z = cell_expr(c, hint);   // b1(cond): take the condition back out
        return z.substr(3, z.size() - 4);
    }
    return "";
}

std::vector<const Cell*> Translator::order(const std::vector<const Cell*>& comb,
                                           const std::map<Bit, const Cell*>& drv) {
    std::vector<const Cell*> out;
    std::map<const Cell*, int> state;   // 0 new, 1 on the stack, 2 done
    std::function<void(const Cell*)> visit = [&](const Cell* c) {
        if (state[c] == 2) return;
        if (state[c] == 1) throw Error("verilog: a combinational loop through cell " + c->name);
        state[c] = 1;
        for (auto& [port, s] : c->conn) {
            if (port == "Y" || port == "RD_DATA" || port == "WR_ADDR" || port == "WR_DATA" || port == "WR_EN") continue;
            for (Bit b : s)
                if (b >= 0) {
                    auto it = drv.find(b);
                    if (it != drv.end()) visit(it->second);
                }
        }
        state[c] = 2;
        out.push_back(c);
    };
    for (auto* c : comb) visit(c);
    return out;
}

Translation Translator::run() {
    Translation T;
    // ---- cells
    for (auto& [cname, cj] : m.at("cells").o) {
        Cell c;
        c.name = cname;
        c.type = cj.at("type").s;
        if (auto ps = cj.get("parameters"))
            for (auto& [k, v] : ps->o) c.param[k] = &v;
        for (auto& [k, v] : cj.at("connections").o) c.conn[k] = sig_of(v);
        cells_.push_back(std::move(c));
    }
    // ---- initial values of flip-flops: the "init" attribute of the wires
    for (auto& [nname, nj] : m.at("netnames").o) {
        (void)nname;
        const J* at = nj.get("attributes");
        const J* iv = at ? at->get("init") : nullptr;
        if (!iv) continue;
        Sig bits = sig_of(nj.at("bits"));
        std::string v = pbits(*iv);
        for (std::size_t k = 0; k < bits.size() && k < v.size(); ++k)
            if (bits[k] >= 0) init_[bits[k]] = v[v.size() - 1 - k] == '1';
    }
    // ---- the clock: every flip-flop's and write port's
    Bit clk = -100;
    auto take_clock = [&](Bit b, bool pos, const std::string& who) {
        if (!pos) throw Error("verilog: " + who + " is clocked on a falling edge: only rising edges are supported");
        if (b < 0) throw Error("verilog: " + who + " has a constant clock");
        if (clk == -100) clk = b;
        else if (clk != b) throw Error("verilog: more than one clock (" + who + "): only one clock domain is supported");
    };
    for (auto& c : cells_) {
        if (c.type == "$dff") take_clock(c.c("CLK")[0], c.p("CLK_POLARITY"), c.name);
        else if (c.type == "$mem_v2") {
            int wp = int(c.p("WR_PORTS"));
            std::string en = pbits(*c.param.at("WR_CLK_ENABLE")), pol = pbits(*c.param.at("WR_CLK_POLARITY"));
            for (int k = 0; k < wp; ++k) {
                if (en[en.size() - 1 - k] != '1') throw Error("verilog: memory " + c.name + ": an unclocked write port");
                take_clock(c.c("WR_CLK")[k], pol[pol.size() - 1 - k] == '1', c.name);
            }
        } else if (c.type == "$ff")   // async2sync turns a latch into a flip-flop on the global clock
            throw Error("verilog: " + c.name + " is a latch (or a flip-flop on the global clock): only flip-flops on one clock are supported");
        else if (c.type == "$dlatch" || c.type == "$adlatch" || c.type == "$dlatchsr" || c.type == "$sr")
            throw Error("verilog: " + c.name + " is a latch (" + c.type + "): only flip-flops are supported");
        else if (c.type.rfind("$_", 0) == 0)
            throw Error("verilog: " + c.name + " is a gate-level cell (" + c.type + "): translate before techmap");
        else if (c.type[0] != '$')
            throw Error("verilog: " + c.name + " is an instance of " + c.type + ", which was not flattened");
    }
    // ---- ports
    used_.insert(name_);
    used_.insert("top");
    std::vector<std::string> ins, outs;
    for (auto& [pname, pj] : m.at("ports").o) {
        Sig bits = sig_of(pj.at("bits"));
        std::string dir = pj.at("direction").s;
        if (dir == "input") {
            if (bits.size() == 1 && bits[0] == clk) { T.clock = pname; continue; }
            for (Bit b : bits)
                if (b == clk) throw Error("verilog: the clock is part of the wider input " + pname);
            if (opt_.tie.count(pname)) {   // a constant: its bits become constants
                long long v = opt_.tie.at(pname);
                T.tied[pname] = v;
                std::string var = fresh(pname);
                width_[var] = int(bits.size());
                lets_.push_back("  let " + var + " = " + lit(int(bits.size()), (unsigned long long)v) + "   -- tied");
                define(bits, var);
                continue;
            }
            if (bits.size() > 48) throw Error("verilog: input " + pname + " is wider than 48 bits");
            std::string var = fresh(pname);
            width_[var] = int(bits.size());
            define(bits, var);
            T.inputs.push_back({pname, var, int(bits.size())});
        } else if (dir == "output") {
            if (bits.size() > 48) throw Error("verilog: output " + pname + " is wider than 48 bits");
            T.outputs.push_back({pname, fresh(pname), int(bits.size())});
        } else throw Error("verilog: port " + pname + " is " + dir + ": only inputs and outputs are supported");
    }
    for (auto& [k, v] : opt_.tie) {
        (void)v;
        if (!T.tied.count(k)) throw Error("verilog: --tie " + k + ": no such input");
    }
    // ---- registers: one per flip-flop cell. A flip-flop wider than 48 bits (a packed array, say)
    // becomes several registers of equal width, each with its slice of D: the bits of a
    // flip-flop are independent, so this changes nothing.
    std::vector<std::pair<Sig, std::string>> regs;   // (next-state bits, register)
    for (auto& c : cells_) {
        if (c.type != "$dff") continue;
        const Sig& qall = c.c("Q");
        const Sig& dall = c.c("D");
        std::string hint = c.name;
        for (auto& [nname, nj] : m.at("netnames").o) {   // a user-visible wire name for Q
            const J* hn = nj.get("hide_name");
            if (hn && hn->n) continue;
            if (sig_of(nj.at("bits")) == qall) { hint = nname; break; }
        }
        const std::size_t parts = (qall.size() + 47) / 48, pw = (qall.size() + parts - 1) / parts;
        for (std::size_t lo = 0; lo < qall.size(); lo += pw) {
            const std::size_t hi = std::min(qall.size(), lo + pw);
            Sig q(qall.begin() + lo, qall.begin() + hi), d(dall.begin() + lo, dall.begin() + hi);
            std::string var = fresh(parts == 1 ? hint : hint + "_" + std::to_string(lo / pw));
            unsigned long long iv = 0;
            for (std::size_t k = 0; k < q.size(); ++k)
                if (init_.count(q[k]) && init_[q[k]]) iv |= 1ull << k;
            decls_.push_back("  reg " + var + ": Bits[" + std::to_string(q.size()) + "] = " + std::to_string(iv));
            width_[var] = int(q.size());
            define(q, var);
            regs.push_back({d, var});
            count_["registers"]++;
            count_["register bits"] += int(q.size());
        }
    }
    // ---- memories
    struct MemInfo { const Cell* c; std::string var; };
    std::vector<MemInfo> mems;
    for (auto& c : cells_) {
        if (c.type != "$mem_v2") continue;
        int size = int(c.p("SIZE")), w = int(c.p("WIDTH"));
        if (w > 48) throw Error("verilog: memory " + c.name + " has " + std::to_string(w) + "-bit words (at most 48)");
        std::string var = fresh(c.has("MEMID") ? c.param.at("MEMID")->s : c.name);
        std::string init = c.has("INIT") ? pbits(*c.param.at("INIT")) : "";
        std::vector<unsigned long long> words(size, 0);
        bool any = false;
        for (int k = 0; k < size; ++k)
            for (int b = 0; b < w; ++b) {
                std::size_t pos = std::size_t(k) * w + b;
                if (pos < init.size() && init[init.size() - 1 - pos] == '1') { words[k] |= 1ull << b; any = true; }
            }
        std::string d = "  mem " + var + ": Bits[" + std::to_string(w) + "][" + std::to_string(size) + "] = ";
        if (!any) d += "0";
        else {
            d += "[";
            for (int k = 0; k < size; ++k) d += (k ? ", " : "") + std::to_string(words[k]);
            d += "]";
        }
        decls_.push_back(d);
        mems.push_back({&c, var});
        count_["memories"]++;
        count_["memory bits"] += size * w;
    }
    // ---- combinational cells (and memory read ports), in dependency order
    std::map<Bit, const Cell*> drv;
    std::vector<const Cell*> comb;
    for (auto& c : cells_) {
        if (c.type == "$dff") continue;
        if (c.type == "$mem_v2") {
            std::string en = pbits(*c.param.at("RD_CLK_ENABLE"));
            for (char ch : en)
                if (ch == '1') throw Error("verilog: memory " + c.name + " has a clocked read port (run memory -nordff)");
            for (Bit b : c.c("RD_DATA")) if (b >= 0) drv[b] = &c;
        } else {
            for (Bit b : c.c("Y")) if (b >= 0) drv[b] = &c;
        }
        comb.push_back(&c);
    }
    for (const Cell* c : order(comb, drv)) {
        if (c->type == "$mem_v2") {   // its read ports
            const MemInfo& mi = *std::find_if(mems.begin(), mems.end(), [&](const MemInfo& x) { return x.c == c; });
            int ab = int(c->p("ABITS")), w = int(c->p("WIDTH")), size = int(c->p("SIZE"));
            long long off = c->p("OFFSET");
            int rp = int(c->p("RD_PORTS"));
            const Sig &ra = c->c("RD_ADDR"), &rd = c->c("RD_DATA");
            for (int k = 0; k < rp; ++k) {
                std::string a = expr(Sig(ra.begin() + k * ab, ra.begin() + (k + 1) * ab));
                std::string idx = (off == 0 && size == (1 << ab)) ? "val(" + a + ")"
                                  : "wrap<Int[0.." + std::to_string(size - 1) + "]>(val(" + a + ") - " +
                                        std::to_string(off) + ")";
                std::string v = let(mi.var + "_rd" + std::to_string(k), mi.var + "[" + idx + "]", w);
                define(Sig(rd.begin() + k * w, rd.begin() + (k + 1) * w), v);
            }
            continue;
        }
        std::string hint = c->name;
        const Sig& y = c->c("Y");
        for (auto& [nname, nj] : m.at("netnames").o) {
            const J* hn = nj.get("hide_name");
            if (hn && hn->n) continue;
            if (sig_of(nj.at("bits")) == y) { hint = nname; break; }
        }
        if (hint == c->name) hint = "c_" + c->type.substr(1);
        std::string bexp = cell_bool(*c, hint);
        std::string v;
        if (!bexp.empty()) {   // a 1-bit value: kept as a Bool, with its Bits[1] twin for the rest
            std::string bv = fresh(hint + "_c");
            lets_.push_back("  let " + bv + " = " + bexp);
            v = let(hint, "b1(" + bv + ")", 1);
            boolv_[v] = bv;
        } else {
            v = let(hint, cell_expr(*c, hint), int(y.size()));
        }
        define(y, v);
        count_["cells " + c->type]++;
    }
    // ---- next state, memory writes and outputs (every bit has a source now)
    for (auto& [d, var] : regs) nexts_.push_back("  next " + var + " = " + expr(d));
    for (auto& mi : mems) {
        const Cell* c = mi.c;
        int ab = int(c->p("ABITS")), w = int(c->p("WIDTH")), size = int(c->p("SIZE")), wp = int(c->p("WR_PORTS"));
        long long off = c->p("OFFSET");
        const Sig &wa = c->c("WR_ADDR"), &wd = c->c("WR_DATA"), &we = c->c("WR_EN");
        // A write's m[a] reads the word as it was at the start of the tick, and of two writes to
        // one word the later wins (spec §3.6). So that ports which write parts of one word (byte
        // enables, written as separate statements) all take effect, each port's word folds in
        // every earlier port's write wherever the addresses are equal.
        struct WPort { Sig a; std::string idx, d, mask, c; bool uniform; };
        std::vector<WPort> ps;
        for (int k = 0; k < wp; ++k) {
            Sig en(we.begin() + k * w, we.begin() + (k + 1) * w);
            if (std::all_of(en.begin(), en.end(), [](Bit b) { return b == K0; })) continue;
            WPort P;
            P.a = Sig(wa.begin() + k * ab, wa.begin() + (k + 1) * ab);
            std::string a = expr(P.a);
            P.idx = (off == 0 && size == (1 << ab)) ? "val(" + a + ")"
                    : "wrap<Int[0.." + std::to_string(size - 1) + "]>(val(" + a + ") - " + std::to_string(off) + ")";
            P.d = expr(Sig(wd.begin() + k * w, wd.begin() + (k + 1) * w));
            P.uniform = std::all_of(en.begin(), en.end(), [&](Bit b) { return b == en[0]; });
            if (P.uniform) P.c = cond(en[0]);
            else { P.mask = named(en, mi.var + "_mask"); P.c = nonzero(en); }
            ps.push_back(P);
        }
        auto apply = [&](const WPort& P, const std::string& v) {
            return P.uniform ? "(if " + P.c + " then " + P.d + " else " + v + ")"
                             : "((" + v + " & ~" + P.mask + ") | (" + P.d + " & " + P.mask + "))";
        };
        for (std::size_t k = 0; k < ps.size(); ++k) {
            const WPort& P = ps[k];
            std::string v = mi.var + "[" + P.idx + "]";
            for (std::size_t j = 0; j < k; ++j) {
                if (ps[j].a == P.a) v = apply(ps[j], v);
                else v = "(if " + ps[j].idx + " == " + P.idx + " then " + apply(ps[j], v) + " else " + v + ")";
            }
            std::string d = P.uniform ? P.d : "(" + v + " & ~" + P.mask + ") | (" + P.d + " & " + P.mask + ")";
            writes_.push_back("  write " + mi.var + "[" + P.idx + "] = " + d + " when " + P.c);
        }
    }
    std::vector<std::string> outlines;
    {
        std::size_t k = 0;
        for (auto& [pname, pj] : m.at("ports").o) {
            if (pj.at("direction").s != "output") continue;
            Port& p = T.outputs[k++];
            outlines.push_back("  " + p.name + " = " + expr(sig_of(pj.at("bits"))));
        }
    }
    // ---- the source
    std::ostringstream o;
    o << "-- Translated from the HDL by `strachey verilog` (M7): module " << name_ << ", through Yosys.\n";
    if (!T.clock.empty()) o << "-- The clock `" << T.clock << "` is the tick: each register takes its next value at each rising edge.\n";
    for (auto& [k, v] : T.tied) o << "-- Input `" << k << "` is tied to " << v << ".\n";
    o << "\nfn b1(c: Bool) -> Bits[1] = if c then wrap<Bits[1]>(1) else wrap<Bits[1]>(0)\n\n";
    auto plist = [&](const std::vector<Port>& ps) {
        std::string r;
        for (auto& p : ps) r += (r.empty() ? "" : ", ") + p.name + ": Bits[" + std::to_string(p.width) + "]";
        return r;
    };
    o << "proc " << name_ << "(" << plist(T.inputs) << ")\n    -> (" << plist(T.outputs) << ") {\n";
    for (auto& d : decls_) o << d << "\n";
    for (auto& l : lets_) o << l << "\n";
    for (auto& n : nexts_) o << n << "\n";
    for (auto& w : writes_) o << w << "\n";
    for (auto& l : outlines) o << l << "\n";
    o << "}\n\n";
    T.top = "top";
    o << "system top(" << plist(T.inputs) << ")\n    -> (" << plist(T.outputs) << ") {\n  inst u = " << name_ << "(";
    for (std::size_t k = 0; k < T.inputs.size(); ++k) o << (k ? ", " : "") << T.inputs[k].name;
    o << ")\n";
    for (auto& p : T.outputs) o << "  " << p.name << " = u." << p.name << "\n";
    o << "}\n";
    T.source = o.str();
    std::ostringstream r;
    r << name_ << ": " << T.inputs.size() << " inputs, " << T.outputs.size() << " outputs";
    if (!T.clock.empty()) r << ", clock " << T.clock;
    for (auto& [k, v] : count_) r << "; " << v << " " << k;
    T.report = r.str();
    return T;
}

}  // namespace

Translation translate(const std::string& json, const std::string& top, const Options& opt) {
    Parser p(json);
    J doc = p.value();
    const J& mods = doc.at("modules");
    const J* mod = mods.get(top);
    if (!mod) {   // Yosys may rename a parameterised top
        for (auto& [k, v] : mods.o)
            if (v.get("attributes") && v.at("attributes").get("top")) mod = &v;
        if (!mod) throw Error("verilog: no module " + top + " in the netlist");
    }
    return Translator(*mod, top, opt).run();
}

std::string yosys_script(const std::vector<std::string>& files, const std::string& top,
                         const std::map<std::string, std::string>& params, const std::string& json_out, bool vhdl) {
    std::string s;
    if (vhdl) {
        s += "plugin -i ghdl; ghdl";
        for (auto& f : files) s += " " + f;
        s += " -e " + top + "; ";
    } else {
        for (auto& f : files) s += "read_verilog -sv " + f + "; ";
    }
    if (!params.empty()) {
        s += "chparam";
        for (auto& [k, v] : params) s += " -set " + k + " " + v;
        s += " " + top + "; ";
    }
    s += "hierarchy -check -top " + top + "; proc; flatten; opt_expr; opt_clean; "
         "memory_bmux2rom; opt_clean; memory_collect; opt -nodffe -nosdff; async2sync; dffunmap; opt_clean -purge; "
         "check -assert; write_json " + json_out;
    return s;
}

std::string harness(const Translation& t, const std::string& vtop) {
    std::ostringstream o;
    o << "// Generated by `strachey verilog --harness`: the original RTL in Verilator, driven by the\n"
         "// executors' stimulus and folded into their checksum (spec §4.4).\n"
         "#include <cstdio>\n#include <cstdlib>\n#include <cstring>\n#include <memory>\n"
         "#include \"verilated.h\"\n#include \"V" << vtop << ".h\"\n#include \"strachey/core.hpp\"\n"
         "using namespace strachey;\n"
         "int main(int argc, char** argv) {\n"
         "    u64 ticks = 100, lanes = 1, seed = 1, trace = 0;\n"
         "    for (int i = 1; i + 1 < argc; ++i) {\n"
         "        if (!std::strcmp(argv[i], \"--ticks\")) ticks = std::strtoull(argv[++i], nullptr, 10);\n"
         "        else if (!std::strcmp(argv[i], \"--lanes\")) lanes = std::strtoull(argv[++i], nullptr, 10);\n"
         "        else if (!std::strcmp(argv[i], \"--seed\")) seed = std::strtoull(argv[++i], nullptr, 10);\n"
         "        else if (!std::strcmp(argv[i], \"--trace\")) trace = std::strtoull(argv[++i], nullptr, 10);\n"
         "    }\n"
         "    u64 csum = 0;\n"
         "    for (u64 lane = 0; lane < lanes; ++lane) {\n"
         "        auto ctx = std::make_unique<VerilatedContext>();\n"
         "        auto m = std::make_unique<V" << vtop << ">(ctx.get());\n";
    if (!t.clock.empty()) o << "        m->" << t.clock << " = 0;\n";
    for (auto& [k, v] : t.tied) o << "        m->" << k << " = " << v << "ull;\n";
    // Before tick 0 each input holds the complement of its tick-0 value, so that every input has an
    // edge into its first value: an asynchronous reset asserted at tick 0 then takes effect, as it
    // does in the translation, where async2sync makes it a level.
    for (std::size_t k = 0; k < t.inputs.size(); ++k) {
        const Port& p = t.inputs[k];
        o << "        m->" << p.verilog << " = ~stimulus(seed, 0, " << k << ", lane, Type{Kind::Int, 0, "
          << ((1ll << p.width) - 1) << "}) & " << ((1ull << p.width) - 1) << "ull;\n";
    }
    o << "        m->eval();\n"
         "        for (u64 tick = 0; tick < ticks; ++tick) {\n";
    for (std::size_t k = 0; k < t.inputs.size(); ++k) {
        const Port& p = t.inputs[k];
        o << "            m->" << p.verilog << " = stimulus(seed, tick, " << k << ", lane, Type{Kind::Int, 0, "
          << ((1ll << p.width) - 1) << "});\n";
    }
    o << "            m->eval();\n";
    o << "            if (lane == 0 && tick < trace) {\n"
         "                std::printf(\"tick %llu:\", (unsigned long long)tick);\n";
    for (std::size_t k = 0; k < t.inputs.size(); ++k)
        o << "                std::printf(\"" << (k ? " " : " ") << t.inputs[k].name << "=%llu\", (unsigned long long)m->"
          << t.inputs[k].verilog << ");\n";
    o << "                std::printf(\" |\");\n";
    for (std::size_t k = 0; k < t.outputs.size(); ++k)
        o << "                std::printf(\" " << t.outputs[k].name << "=%llu\", (unsigned long long)(u64(m->"
          << t.outputs[k].verilog << ") & " << ((1ull << t.outputs[k].width) - 1) << "ull));\n";
    o << "                std::printf(\"\\n\");\n"
         "            }\n";
    for (std::size_t k = 0; k < t.outputs.size(); ++k) {
        const Port& p = t.outputs[k];
        o << "            csum += mix_output(tick, " << k << ", lane, i64(u64(m->" << p.verilog << ") & "
          << ((1ull << p.width) - 1) << "ull));\n";
    }
    if (!t.clock.empty())
        o << "            m->" << t.clock << " = 1; m->eval();\n"
          << "            m->" << t.clock << " = 0; m->eval();\n";
    o << "        }\n"
         "        m->final();\n"
         "    }\n"
         "    std::printf(\"checksum %016llx  ticks=%llu lanes=%llu seed=%llu  (Verilator, the original RTL)\\n\",\n"
         "                (unsigned long long)csum, (unsigned long long)ticks, (unsigned long long)lanes,\n"
         "                (unsigned long long)seed);\n"
         "    return 0;\n"
         "}\n";
    return o.str();
}

}  // namespace strachey::hdl
