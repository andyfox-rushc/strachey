#include "strachey/core.hpp"

#include <array>
#include <sstream>

namespace strachey {

namespace {
constexpr std::array<const char*, static_cast<int>(Op::Count)> kNames = {
    "add", "sub", "mul", "div", "mod", "min", "max", "eq", "ne", "lt", "le", "and", "or", "xor",
    "madd", "msub", "mmul", "narrow", "neg", "abs", "not", "val", "mneg", "wrap", "sat", "mux", "mrd", "tbl"};

i64 parse_int(const std::string& s) {
    std::size_t used = 0;
    i64 v = std::stoll(s, &used);
    if (used != s.size()) throw Error("bad integer: " + s);
    return v;
}
}  // namespace

int arity(Op op) {
    if (op <= Op::Narrow) return 2;
    if (op <= Op::Sat) return 1;
    if (op == Op::MRd || op == Op::Tbl) return 2;
    return 3;
}

const char* op_name(Op op) { return kNames.at(static_cast<int>(op)); }

Op op_from_name(const std::string& name) {
    for (int i = 0; i < static_cast<int>(Op::Count); ++i)
        if (name == kNames[i]) return static_cast<Op>(i);
    throw Error("unknown operator: " + name);
}

std::string Type::token() const {
    std::ostringstream o;
    switch (kind) {
    case Kind::Bool: o << "bool"; break;
    case Kind::Int: o << "int[" << lo << "," << hi << "]"; break;
    case Kind::Mod: o << "mod[" << modulus() << "]"; break;
    case Kind::Enum:
        o << "enum[" << ename << ":";
        for (std::size_t i = 0; i < tags.size(); ++i) o << (i ? "," : "") << tags[i];
        o << "]";
        break;
    }
    return o.str();
}

Type Type::parse(const std::string& tok) {
    Type t;
    auto inner = [&](const std::string& prefix) {
        if (tok.rfind(prefix, 0) != 0 || tok.back() != ']') throw Error("bad type: " + tok);
        return tok.substr(prefix.size(), tok.size() - prefix.size() - 1);
    };
    if (tok == "bool") {
        t.kind = Kind::Bool; t.lo = 0; t.hi = 1;
    } else if (tok.rfind("int[", 0) == 0) {
        std::string s = inner("int[");
        auto c = s.find(',');
        if (c == std::string::npos) throw Error("bad type: " + tok);
        t.kind = Kind::Int; t.lo = parse_int(s.substr(0, c)); t.hi = parse_int(s.substr(c + 1));
    } else if (tok.rfind("mod[", 0) == 0) {
        t.kind = Kind::Mod; t.lo = 0; t.hi = parse_int(inner("mod[")) - 1;
    } else if (tok.rfind("enum[", 0) == 0) {
        std::string s = inner("enum[");
        auto c = s.find(':');
        if (c == std::string::npos) throw Error("bad type: " + tok);
        t.kind = Kind::Enum; t.ename = s.substr(0, c);
        std::stringstream ss(s.substr(c + 1));
        for (std::string tag; std::getline(ss, tag, ',');) t.tags.push_back(tag);
        t.lo = 0; t.hi = static_cast<i64>(t.tags.size()) - 1;
    } else {
        throw Error("bad type: " + tok);
    }
    if (t.lo > t.hi) throw Error("empty type: " + tok);
    if (t.lo < kWordMin || t.hi > kWordMax) throw Error("type exceeds the engine word: " + tok);
    return t;
}

}  // namespace strachey
