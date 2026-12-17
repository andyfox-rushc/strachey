#include "sym.h"
#include "lib.h"
#include "engine.h"

// ------------------------------------------------------------------ terms

enum { T_CONST = 0xF0, T_VAR = 0xF1 };     // other ops are OP_* (sti.h)

typedef struct { u8 op; u8 pad; u16 type; u16 a, b, c; i64 v; } Term;   // v: constant, or var id

static Term *tm;
static u32 ntm, captm;
static u16 *hc;                 // hash-consing table: term index + 1
#define HC 4096
static int full;
static const Image *IM;

// variable names: inputs (k, tick) and registers (inst, reg)
static u32 nvar, capvar;
typedef struct { u32 kind, a, b, t; } Var;   // kind 0 input a at tick t; 1 register b of inst a
static Var *vars;
static u32 multi;               // more than one tick: show @t

static u32 hash(u8 op, u32 type, u32 a, u32 b, u32 c, i64 v) {
    u64 k = (u64)op * 0x9E3779B97F4A7C15ull ^ (u64)type * 0xC2B2AE3D27D4EB4Full ^ ((u64)a << 40 | (u64)b << 20 | c) * 0x165667B19E3779F9ull ^ (u64)v * 0x27D4EB2F165667C5ull;
    return (u32)(k ^ (k >> 31) ^ (k >> 47)) & (HC - 1);
}

static u32 mk(u8 op, u32 type, u32 a, u32 b, u32 c, i64 v) {
    if (op == T_CONST) a = b = c = 0;
    u32 h = hash(op, type, a, b, c, v);
    for (u32 n = 0; n < HC && hc[h]; ++n, h = (h + 1) & (HC - 1)) {
        const Term *t = &tm[hc[h] - 1];
        if (t->op == op && t->type == type && t->a == a && t->b == b && t->c == c && t->v == v) return hc[h] - 1u;
    }
    if (ntm == captm || ntm >= 65535) { full = 1; return 0; }
    tm[ntm] = (Term){op, 0, (u16)type, (u16)a, (u16)b, (u16)c, v};
    hc[h] = (u16)(ntm + 1);
    return ntm++;
}
static u32 konst(u32 type, i64 v) { return mk(T_CONST, type, 0, 0, 0, v); }
static int is_c(u32 x) { return tm[x].op == T_CONST; }
static i64 cv(u32 x) { return tm[x].v; }

static i64 fdiv(i64 a, i64 b) { i64 q = a / b; if ((a % b != 0) && ((a < 0) != (b < 0))) q--; return q; }
static i64 fmod_(i64 a, i64 b) { i64 r = a % b; if (r != 0 && ((r < 0) != (b < 0))) r += b; return r; }

// the value of an operator on constants (core.hpp); *fails when a guarded narrow fails
static i64 apply(u32 op, const Type *t, i64 x, i64 y, i64 z, int *fails) {
    const i64 lo = t->lo, hi = t->hi, m = hi + 1;
    switch (op) {
    case OP_ADD: return x + y;
    case OP_SUB: return x - y;
    case OP_MUL: return x * y;
    case OP_DIV: return y ? fdiv(x, y) : 0;
    case OP_MOD: return y ? fmod_(x, y) : 0;
    case OP_MIN: return x < y ? x : y;
    case OP_MAX: return x > y ? x : y;
    case OP_EQ: return x == y;
    case OP_NE: return x != y;
    case OP_LT: return x < y;
    case OP_LE: return x <= y;
    case OP_AND: return x & y;
    case OP_OR: return x | y;
    case OP_XOR: return x ^ y;
    case OP_MADD: { i64 s = x + y; return s >= m ? s - m : s; }
    case OP_MSUB: { i64 s = x - y; return s < 0 ? s + m : s; }
    case OP_MMUL: return fmod_(x * y, m);
    case OP_NARROW:
        if (x < lo || x > hi) { if (y) *fails = 1; return x < lo ? lo : hi; }
        return x;
    case OP_NEG: return -x;
    case OP_ABS: return x < 0 ? -x : x;
    case OP_NOT: return 1 - x;
    case OP_VAL: return x;
    case OP_MNEG: return x ? m - x : 0;
    case OP_WRAP: return t->kind == K_MOD ? fmod_(x, m) : lo + fmod_(x - lo, hi - lo + 1);
    case OP_SAT: return x < lo ? lo : x > hi ? hi : x;
    case OP_MUX: return x ? y : z;
    }
    return 0;
}

static u32 sym_arity(u32 op) {
    switch (op) {
    case OP_NEG: case OP_ABS: case OP_NOT: case OP_VAL: case OP_MNEG: case OP_WRAP: case OP_SAT: return 1;
    case OP_MUX: return 3;
    }
    return 2;
}
static u32 BOOLT;               // a Bool type id (for folded comparisons), if the image has one
static u32 op3(u32 op, u32 type, u32 x, u32 y, u32 z, u32 arity);

// Rewrite t knowing that `x == k` (eq) or `x != k` (!eq): sound inside the branches of
// `if x == k then ... else ...`. A budget bounds the work; out of budget, t is returned as is.
static u32 budget;
static u32 assume(u32 t, u32 x, i64 k, int eq) {
    if (full || budget == 0) return t;
    --budget;
    const Term *n = &tm[t];
    if (n->op == T_CONST || n->op == T_VAR) return (eq && t == x) ? konst(n->type, k) : t;
    if (t == x && eq) return konst(n->type, k);
    if ((n->op == OP_EQ || n->op == OP_NE) && n->a == x && is_c(n->b)) {
        int same = cv(n->b) == k;
        if (eq) return konst(n->type, n->op == OP_EQ ? same : !same);
        if (same) return konst(n->type, n->op == OP_NE);
        return t;
    }
    u32 ar = sym_arity(n->op);
    u32 a = assume(n->a, x, k, eq);
    u32 b = ar > 1 ? assume(n->b, x, k, eq) : 0;
    u32 c = ar > 2 ? assume(n->c, x, k, eq) : 0;
    n = &tm[t];
    if (a == n->a && b == n->b && c == n->c) return t;
    return op3(n->op, n->type, a, b, c, ar);
}

// Build op(x, y, z) of result type `type`, simplifying.
static u32 op3(u32 op, u32 type, u32 x, u32 y, u32 z, u32 arity) {
    if (full) return 0;
    const Type *t = &IM->types[type];
    int allc = is_c(x) && (arity < 2 || is_c(y)) && (arity < 3 || is_c(z));
    if (allc) {
        int fails = 0;
        i64 v = apply(op, t, cv(x), arity > 1 ? cv(y) : 0, arity > 2 ? cv(z) : 0, &fails);
        if (!fails) return konst(type, v);
    }
    switch (op) {
    case OP_VAL: return x;
    case OP_MUX:
        if (is_c(x)) return cv(x) ? y : z;
        if (y == z) return y;
        // inside the branches the condition is known
        if ((tm[x].op == OP_EQ || tm[x].op == OP_NE) && is_c(tm[x].b)) {
            int eq = tm[x].op == OP_EQ;
            u32 v = tm[x].a;
            i64 k = cv(tm[x].b);
            budget = 400;
            u32 y2 = assume(y, v, k, eq);
            budget = 400;
            u32 z2 = assume(z, v, k, !eq);
            if (y2 != y || z2 != z) return op3(OP_MUX, type, x, y2, z2, 3);
        }
        if (is_c(y) && is_c(z) && cv(y) == 0 && cv(z) == 1 && t->kind == K_BOOL)
            return op3(OP_NOT, type, x, 0, 0, 1);
        if (t->kind == K_BOOL && IM->types[tm[x].type].kind == K_BOOL) {
            if (is_c(y)) return cv(y) ? op3(OP_OR, type, x, z, 0, 2) : op3(OP_AND, type, op3(OP_NOT, type, x, 0, 0, 1), z, 0, 2);
            if (is_c(z) && cv(z) == 0) return op3(OP_AND, type, x, y, 0, 2);
            if (is_c(z) && cv(z) == 1) return op3(OP_OR, type, op3(OP_NOT, type, x, 0, 0, 1), y, 0, 2);
        }
        if (is_c(y) && is_c(z) && cv(y) == 1 && cv(z) == 0 && t->kind == K_BOOL) return x;
        if (tm[x].op == OP_NOT) return op3(OP_MUX, type, tm[x].a, z, y, 3);
        break;
    case OP_NOT:
        if (tm[x].op == OP_NOT) return tm[x].a;
        if (tm[x].op == OP_EQ) return op3(OP_NE, tm[x].type, tm[x].a, tm[x].b, 0, 2);
        if (tm[x].op == OP_NE) return op3(OP_EQ, tm[x].type, tm[x].a, tm[x].b, 0, 2);
        break;
    case OP_AND:
        if (t->kind == K_BOOL) {
            if (is_c(x)) return cv(x) ? y : x;
            if (is_c(y)) return cv(y) ? x : y;
            if (x == y) return x;
            // v == k1 and v == k2, k1 != k2
            if (tm[x].op == OP_EQ && tm[y].op == OP_EQ && tm[x].a == tm[y].a && is_c(tm[x].b) && is_c(tm[y].b) &&
                cv(tm[x].b) != cv(tm[y].b))
                return konst(type, 0);
            // v == k and e: e knowing v == k (and v != k and e: e knowing v != k)
            for (int side = 0; side < 2; ++side) {
                u32 c = side ? y : x, e = side ? x : y;
                if ((tm[c].op == OP_EQ || tm[c].op == OP_NE) && is_c(tm[c].b)) {
                    budget = 400;
                    u32 e2 = assume(e, tm[c].a, cv(tm[c].b), tm[c].op == OP_EQ);
                    if (e2 != e) return side ? op3(OP_AND, type, e2, c, 0, 2) : op3(OP_AND, type, c, e2, 0, 2);
                }
            }
        }
        break;
    case OP_OR:
        if (t->kind == K_BOOL) {
            if (is_c(x)) return cv(x) ? x : y;
            if (is_c(y)) return cv(y) ? y : x;
            if (x == y) return x;
        }
        break;
    case OP_XOR:
        if (is_c(x) && cv(x) == 0) return y;
        if (is_c(y) && cv(y) == 0) return x;
        break;
    case OP_ADD: case OP_MADD:
        if (is_c(x) && cv(x) == 0) return y;
        if (is_c(y) && cv(y) == 0) return x;
        break;
    case OP_SUB: case OP_MSUB:
        if (is_c(y) && cv(y) == 0) return x;
        break;
    case OP_MUL: case OP_MMUL:
        if (is_c(x) && cv(x) == 1) return y;
        if (is_c(y) && cv(y) == 1) return x;
        if ((is_c(x) && cv(x) == 0) || (is_c(y) && cv(y) == 0)) return konst(type, 0);
        break;
    case OP_EQ: case OP_NE:
        if (x == y) return konst(type, op == OP_EQ);
        if (is_c(x) && !is_c(y)) { u32 s = x; x = y; y = s; }          // the constant on the right
        // b == true is b, b == false is not b
        if (is_c(y) && IM->types[tm[x].type].kind == K_BOOL && t->kind == K_BOOL) {
            int want = (cv(y) != 0) == (op == OP_EQ);
            return want ? x : op3(OP_NOT, type, x, 0, 0, 1);
        }
        // (if c then a else b) == k  →  if c then a == k else b == k, when a branch is constant
        if (is_c(y) && tm[x].op == OP_MUX && (is_c(tm[x].b) || is_c(tm[x].c))) {
            u32 c = tm[x].a, a2 = tm[x].b, b2 = tm[x].c;
            u32 ea = op3(op, type, a2, y, 0, 2), eb = op3(op, type, b2, y, 0, 2);
            return op3(OP_MUX, type, c, ea, eb, 3);
        }
        // (if c then k1 else k2) == k  →  c, not c, or a constant
        if (is_c(y) && tm[x].op == OP_MUX && is_c(tm[x].b) && is_c(tm[x].c)) {
            int e1 = cv(tm[x].b) == cv(y), e2 = cv(tm[x].c) == cv(y);
            if (op == OP_NE) { e1 = !e1; e2 = !e2; }
            if (e1 == e2) return konst(type, e1);
            u32 c = tm[x].a;
            if (IM->types[tm[c].type].kind == K_BOOL) return e1 ? c : op3(OP_NOT, type, c, 0, 0, 1);
        }
        break;
    case OP_NARROW:
        if (is_c(x) && cv(x) >= t->lo && cv(x) <= t->hi) return konst(type, cv(x));
        if (is_c(y) && cv(y) == 0 && is_c(x)) return konst(type, apply(op, t, cv(x), 0, 0, &(int){0}));
        break;
    }
    return mk((u8)op, type, x, arity > 1 ? y : 0, arity > 2 ? z : 0, 0);
}

// ------------------------------------------------------------------ printing

static u32 left;                // characters left for the current term
static void out_s(const char *s) {
    while (*s) {
        if (left == 0) return;
        if (left == 1) { puts_("..."); left = 0; return; }
        putch(*s++);
        --left;
    }
}
static void out_i(i64 v) {
    char b[24];
    int n = 0, neg = v < 0;
    u64 u = neg ? (u64)(-v) : (u64)v;
    do { b[n++] = (char)('0' + u % 10); u /= 10; } while (u);
    char s[26];
    int j = 0;
    if (neg) s[j++] = '-';
    while (n) s[j++] = b[--n];
    s[j] = 0;
    out_s(s);
}
static void out_const(u32 type, i64 v) {
    const Type *t = &IM->types[type];
    if (t->kind == K_BOOL) out_s(v ? "true" : "false");
    else if (t->kind == K_ENUM && v >= 0 && (u64)v < t->ntags) out_s(t->tags[v]);
    else out_i(v);
}
static void out_var(u32 id) {
    const Var *w = &vars[id];
    if (w->kind == 0) out_s(IM->input_names[w->a]);
    else {
        if (IM->ninst > 1) { out_s(IM->insts[w->a].name); out_s("."); }
        out_s(IM->procs[IM->insts[w->a].proc].reg_names[w->b]);
    }
    if (multi && w->kind == 0) { out_s("@"); out_i(w->t); }
}

static int prec(u32 op) {
    switch (op) {
    case OP_MUX: return 0;
    case OP_OR: return 1;
    case OP_XOR: return 2;
    case OP_AND: return 3;
    case OP_EQ: case OP_NE: case OP_LT: case OP_LE: return 4;
    case OP_ADD: case OP_SUB: case OP_MADD: case OP_MSUB: return 5;
    case OP_MUL: case OP_DIV: case OP_MOD: case OP_MMUL: return 6;
    case OP_NOT: case OP_NEG: case OP_MNEG: return 7;
    default: return 8;
    }
}
static const char *infix(u32 op) {
    switch (op) {
    case OP_OR: return " or ";
    case OP_XOR: return " xor ";
    case OP_AND: return " and ";
    case OP_EQ: return " == ";
    case OP_NE: return " != ";
    case OP_LT: return " < ";
    case OP_LE: return " <= ";
    case OP_ADD: case OP_MADD: return " + ";
    case OP_SUB: case OP_MSUB: return " - ";
    case OP_MUL: case OP_MMUL: return " * ";
    case OP_DIV: return " / ";
    case OP_MOD: return " % ";
    }
    return 0;
}
static const char *fname(u32 op) {
    switch (op) {
    case OP_MIN: return "min";
    case OP_MAX: return "max";
    case OP_ABS: return "abs";
    case OP_WRAP: return "wrap";
    case OP_SAT: return "sat";
    case OP_NARROW: return "narrow";
    }
    return "?";
}

static void show(u32 x, int ctx) {
    const Term *t = &tm[x];
    if (t->op == T_CONST) { out_const(t->type, t->v); return; }
    if (t->op == T_VAR) { out_var((u32)t->v); return; }
    int p = prec(t->op);
    int paren = p < ctx;
    if (paren) out_s("(");
    if (t->op == OP_MUX) {
        out_s("if "); show(t->a, 1); out_s(" then "); show(t->b, 1); out_s(" else "); show(t->c, 0);
    } else if (infix(t->op)) {
        show(t->a, p); out_s(infix(t->op)); show(t->b, p + 1);
    } else if (t->op == OP_NOT) {
        out_s("not "); show(t->a, 7);
    } else if (t->op == OP_NEG || t->op == OP_MNEG) {
        out_s("-"); show(t->a, 7);
    } else if (t->op == OP_NARROW || t->op == OP_WRAP || t->op == OP_SAT) {
        out_s(fname(t->op)); out_s("<"); out_s(IM->types[t->type].kind == K_ENUM ? IM->types[t->type].ename : "");
        if (IM->types[t->type].kind != K_ENUM) {
            const Type *ty = &IM->types[t->type];
            if (ty->kind == K_MOD) { out_s("Mod["); out_i(ty->hi + 1); out_s("]"); }
            else { out_s("Int["); out_i(ty->lo); out_s(".."); out_i(ty->hi); out_s("]"); }
        }
        out_s(">("); show(t->a, 0); out_s(")");
    } else {
        out_s(fname(t->op)); out_s("("); show(t->a, 0);
        if (t->op == OP_MIN || t->op == OP_MAX) { out_s(", "); show(t->b, 0); }
        out_s(")");
    }
    if (paren) out_s(")");
}
static void show_term(u32 x) { left = 600; show(x, 0); }

// ------------------------------------------------------------------ evaluation

static u32 atom_term(const Template *tp, const u32 *args, const u32 *loc, u64 a, u32 type) {
    (void)tp;
    switch (a >> 60) {
    case 0: return konst(type, (i64)(a << 4) >> 4);
    case 1: return args[a & 0xffffffffu];
    case 2: return loc[a & 0xffffffffu];
    }
    full = 1;
    return 0;
}

// The root tuple of template tp applied to args (term ids), into res[]. rtypes: the type of
// each root element (registers, outputs, asserts), for the constants among them.
static int is_cmp(u32 op) { return op == OP_EQ || op == OP_NE || op == OP_LT || op == OP_LE; }
static void eval_template(const Template *tp, const u32 *args, u32 *res, u32 *loc, const u32 *rtypes) {
    for (u32 j = 0; j < tp->nlocals && !full; ++j) {
        const Node *n = &tp->locals[j];
        u64 h = n->atoms[0];
        if ((h >> 60) == 5) {               // CON: the root
            for (u32 i = 1; i < n->natoms; ++i) res[i - 1] = atom_term(tp, args, loc, n->atoms[i], rtypes[i - 1]);
            loc[j] = 0;
            continue;
        }
        u32 op = (u32)(h & 0xff), type = (u32)((h >> 8) & 0xffffffffu);
        u32 ar = n->natoms - 1, o[3] = {0, 0, 0};
        // terms first, then constants typed by their context
        for (u32 k = 0; k < ar; ++k)
            if ((n->atoms[k + 1] >> 60) != 0) o[k] = atom_term(tp, args, loc, n->atoms[k + 1], type);
        for (u32 k = 0; k < ar; ++k) {
            if ((n->atoms[k + 1] >> 60) != 0) continue;
            u32 ct = type;
            if (is_cmp(op) && ar == 2 && (n->atoms[2 - k] >> 60) != 0) ct = tm[o[1 - k]].type;
            else if (is_cmp(op)) ct = BOOLT;
            else if (op == OP_MUX && k == 0) ct = BOOLT;
            else if (op == OP_NARROW && k == 1) ct = BOOLT;
            o[k] = atom_term(tp, args, loc, n->atoms[k + 1], ct);
        }
        loc[j] = op3(op, type, o[0], o[1], o[2], ar);
    }
}

static u32 new_var(u32 kind, u32 a, u32 b, u32 t, u32 type) {
    if (nvar == capvar) { full = 1; return 0; }
    vars[nvar] = (Var){kind, a, b, t};
    return mk(T_VAR, type, 0, 0, 0, nvar++);
}

// The value of every term under an assignment of the variables (terms are made after their
// operands, so one pass in order suffices).
static void term_eval(const i64 *env, i64 *val) {
    for (u32 i = 0; i < ntm; ++i) {
        const Term *t = &tm[i];
        if (t->op == T_CONST) val[i] = t->v;
        else if (t->op == T_VAR) val[i] = env[t->v];
        else {
            int f = 0;
            u32 ar = sym_arity(t->op);
            val[i] = apply(t->op, &IM->types[t->type], val[t->a], ar > 1 ? val[t->b] : 0, ar > 2 ? val[t->c] : 0, &f);
        }
    }
}

static u64 rng = 0x9E3779B97F4A7C15ull;
static i64 pick(const Type *t) {
    rng ^= rng << 13; rng ^= rng >> 7; rng ^= rng << 17;
    return t->lo + (i64)(rng % ((u64)(t->hi - t->lo) + 1));
}

int sym_run_check(const Image *im, const u32 *sbase, const i64 *state, u32 ticks, int sym_state, u32 samples);
int sym_run(const Image *im, const u32 *sbase, const i64 *state, u32 ticks, int sym_state) {
    return sym_run_check(im, sbase, state, ticks, sym_state, 0);
}

// With samples > 0 (one tick): print nothing, but evaluate the terms on random inputs (and
// registers) and compare with the engine's step. Returns the number of disagreements + 1, or 0.
int sym_run_check(const Image *im, const u32 *sbase, const i64 *state, u32 ticks, int sym_state, u32 samples) {
    IM = im;
    full = 0;
    multi = ticks > 1;
    BOOLT = 0;
    for (u32 i = 0; i < im->ntypes; ++i) if (im->types[i].kind == K_BOOL) { BOOLT = i; break; }
    size_t mark = arena_used();
    size_t room = arena_size() - mark;
    u32 maxlocals = 1, maxres = 1, nreg = 0;
    for (u32 i = 0; i < im->ntempl; ++i) {
        if (im->templ[i].nlocals > maxlocals) maxlocals = im->templ[i].nlocals;
        u32 r = im->templ[i].locals[im->templ[i].root].natoms;
        if (r > maxres) maxres = r;
    }
    for (u32 u = 0; u < im->ninst; ++u) nreg += im->procs[im->insts[u].proc].nreg;
    hc = arena_alloc(HC * sizeof(u16));
    capvar = nreg + im->ninputs * ticks + 1;
    vars = arena_alloc(capvar * sizeof(Var));
    u32 *loc = arena_alloc(maxlocals * 4);
    u32 *res = arena_alloc(maxres * 4), *rt = arena_alloc(maxres * 4);
    u32 *args = arena_alloc(64 * 4);
    u32 *cur = arena_alloc((nreg + 1) * 4), *nxt = arena_alloc((nreg + 1) * 4);
    u32 *in = arena_alloc((im->ninputs + 1) * 4);
    u32 *outs = arena_alloc((im->nout + 1) * 4);
    if (!hc || !vars || !loc || !res || !rt || !args || !cur || !nxt || !in || !outs) { arena_release(mark); return 0; }
    room = arena_size() - arena_used();
    // leave room for the values of every term (sym check) and the variables and state
    room = room > 4096 ? room - 4096 : 0;
    captm = (u32)(room / (sizeof(Term) + 8));
    if (captm > 60000) captm = 60000;
    tm = arena_alloc(captm * sizeof(Term));
    if (!tm) { arena_release(mark); return 0; }
    ntm = 0;
    nvar = 0;
    // registers at tick 0
    for (u32 u = 0, r = 0; u < im->ninst; ++u) {
        const Proc *p = &im->procs[im->insts[u].proc];
        for (u32 j = 0; j < p->nreg; ++j, ++r)
            cur[r] = sym_state ? new_var(1, u, j, 0, p->reg_types[j]) : konst(p->reg_types[j], state[sbase[u] + j]);
    }
    for (u32 t = 0; t < ticks && !full; ++t) {
        for (u32 k = 0; k < im->ninputs; ++k) in[k] = new_var(0, k, 0, t, im->input_types[k]);
        if (multi && !samples) printf_("tick %d:\n", t);
        for (u32 u = 0, r0 = 0; u < im->ninst && !full; ++u) {
            const Inst *ins = &im->insts[u];
            const Proc *p = &im->procs[ins->proc];
            const Template *tp = &im->templ[p->step];
            u32 na = 0;
            for (u32 j = 0; j < p->nreg; ++j) args[na++] = cur[r0 + j];
            for (u32 k = 0; k < ins->nin; ++k) {
                const Source *s = &ins->inputs[k];
                if (s->kind == 0) args[na++] = in[s->a];
                else {
                    u32 r = 0;
                    for (u32 v = 0; v < s->a; ++v) r += im->procs[im->insts[v].proc].nreg;
                    args[na++] = cur[r + s->b];
                }
            }
            u32 nr = 0;
            for (u32 j = 0; j < p->nreg; ++j) rt[nr++] = p->reg_types[j];
            for (u32 k = 0; k < p->nout; ++k) rt[nr++] = p->out_types[k];
            while (nr < maxres) rt[nr++] = BOOLT;
            eval_template(tp, args, res, loc, rt);
            if (full) break;
            for (u32 j = 0; j < p->nreg; ++j) nxt[r0 + j] = res[j];
            for (u32 k = 0; k < im->nout; ++k)
                if (im->outputs[k].inst == u) outs[k] = res[p->nreg + im->outputs[k].out];
            for (u32 a = 0; a < p->nasrt; ++a) {
                u32 c = res[p->nreg + p->nout + a];
                if ((is_c(c) && cv(c)) || samples) continue;
                printf_("  assert %s.%s holds iff ", ins->name, p->asrt_names[a]);
                show_term(c);
                puts_("\n");
            }
            r0 += p->nreg;
        }
        if (full) break;
        for (u32 k = 0; k < im->nout && !samples; ++k) {
            printf_("  %-8s = ", im->outputs[k].name);
            show_term(outs[k]);
            puts_("\n");
        }
        memcpy(cur, nxt, nreg * 4);
    }
    if (!full && samples) {
        // compare the terms with the engine, on random values
        u32 nst = 0;
        for (u32 u = 0; u < im->ninst; ++u) {
            u32 e = sbase[u] + im->procs[im->insts[u].proc].nreg;
            if (e > nst) nst = e;
        }
        i64 *env = arena_alloc((nvar + 1) * 8), *val = arena_alloc((ntm + 1) * 8), *saved = arena_alloc((nst + 1) * 8);
        if (!env || !val || !saved) { arena_release(mark); return 0; }
        for (u32 i = 0; i < nst; ++i) saved[i] = (i64)er(A_STATE + i);
        u32 bad = 0, done = 0;
        for (u32 n = 0; n < samples; ++n) {
            for (u32 v = 0; v < nvar; ++v) {
                const Var *w = &vars[v];
                const Type *ty = w->kind == 0 ? &im->types[im->input_types[w->a]]
                                              : &im->types[im->procs[im->insts[w->a].proc].reg_types[w->b]];
                env[v] = pick(ty);
                ew(A_STATE + (w->kind == 0 ? w->a : sbase[w->a] + w->b), (u64)env[v]);
            }
            for (u32 u = 0; u < im->ninst && !sym_state; ++u)
                for (u32 j = 0; j < im->procs[im->insts[u].proc].nreg; ++j)
                    ew(A_STATE + sbase[u] + j, (u64)state[sbase[u] + j]);
            ew(R_TICK, 0);
            ew(R_LANE, 0);
            RunResult rr;
            engine_go(CTRL_CONTINUE | CTRL_HOLD, 1, 1, 0, &rr, NULL);
            if (rr.failed) continue;        // an obligation failed: the engine stops, nothing to compare
            ++done;
            term_eval(env, val);
            int diff = 0;
            for (u32 k = 0; k < im->nout; ++k) if ((i64)er(A_OUTV + k) != val[outs[k]]) diff = 1;
            for (u32 u = 0, r = 0; u < im->ninst; ++u)
                for (u32 j = 0; j < im->procs[im->insts[u].proc].nreg; ++j, ++r)
                    if ((i64)er(A_STATE + sbase[u] + j) != val[cur[r]]) diff = 1;
            bad += diff;
        }
        for (u32 i = 0; i < nst; ++i) ew(A_STATE + i, (u64)saved[i]);
        printf_("sym check: %d random %s, %d stepped on the engine: %d disagree%s\n", samples,
                sym_state ? "states and inputs" : "inputs", done, bad, bad == 1 ? "s" : "");
        arena_release(mark);
        return (int)bad + 1;
    }
    if (!full) {
        puts_(ticks > 1 ? "then:\n" : "next:\n");
        for (u32 u = 0, r = 0; u < im->ninst; ++u) {
            const Proc *p = &im->procs[im->insts[u].proc];
            for (u32 j = 0; j < p->nreg; ++j, ++r) {
                if (im->ninst > 1) printf_("  %s.%-6s = ", im->insts[u].name, p->reg_names[j]);
                else printf_("  %-8s = ", p->reg_names[j]);
                show_term(cur[r]);
                puts_("\n");
            }
        }
        printf_("(%d terms)\n", ntm);
    }
    int ok = !full;
    arena_release(mark);
    return ok;
}
