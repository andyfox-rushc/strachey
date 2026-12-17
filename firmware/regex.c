// Regular expressions to minimal machines, on the FPGA.
//
//   1. Parse into hash-consed terms with Brzozowski's similarity rules built into the
//      constructors (∅ and ε units, associativity, idempotent and sorted alternation, r** = r*),
//      so each term is canonical up to those laws and there are finitely many derivatives.
//   2. Explore derivatives d_c(r) from the expression: each distinct derivative is a state
//      (Brzozowski 1964), accepting when it is nullable.
//   3. Minimise by partition refinement (Moore): the classes are the Myhill–Nerode classes of the
//      language, so the result is THE minimal machine, named by the residual languages.
#include "regex.h"
#include "lib.h"

enum { R_EMPTY, R_EPS, R_SYM, R_CAT, R_ALT, R_STAR };
typedef struct { u8 kind; char c; u16 a, b; } Term;

#define MAX_TERMS 3000
#define HASH 4096
static Term *terms;            // in the arena
static u16 *hash;              // term index + 1, 0 = free
static u32 nterms;
static const char *err;

static u32 h3(u32 k, u32 a, u32 b) { return ((k * 2654435761u) ^ (a * 40503u) ^ (b * 97u + (a << 7))) & (HASH - 1); }

static u16 mk(u8 kind, char c, u16 a, u16 b) {
    u32 h = h3(kind + ((u32)(u8)c << 3), a, b);
    for (;;) {
        u16 e = hash[h];
        if (!e) break;
        const Term *t = &terms[e - 1];
        if (t->kind == kind && t->c == c && t->a == a && t->b == b) return e - 1;
        h = (h + 1) & (HASH - 1);
    }
    if (nterms >= MAX_TERMS) { if (!err) err = "expression too large"; return 0; }
    terms[nterms] = (Term){kind, c, a, b};
    hash[h] = (u16)(nterms + 1);
    return (u16)nterms++;
}

static u16 EMPTY, EPS;

static u16 sym(char c) { return mk(R_SYM, c, 0, 0); }
static u16 cat(u16 a, u16 b) {
    if (a == EMPTY || b == EMPTY) return EMPTY;
    if (a == EPS) return b;
    if (b == EPS) return a;
    if (terms[a].kind == R_CAT) return cat(terms[a].a, cat(terms[a].b, b));   // right-nested
    return mk(R_CAT, 0, a, b);
}
// alternation: flatten, drop ∅, sort by term index, deduplicate, rebuild right-nested
static u32 flat(u16 r, u16 *out, u32 n, u32 cap) {
    if (terms[r].kind == R_ALT) { n = flat(terms[r].a, out, n, cap); return flat(terms[r].b, out, n, cap); }
    if (r == EMPTY) return n;
    for (u32 i = 0; i < n; ++i) if (out[i] == r) return n;
    if (n < cap) out[n++] = r; else if (!err) err = "expression too large";
    return n;
}
static u16 alt(u16 a, u16 b) {
    u16 v[64];
    u32 n = flat(b, v, flat(a, v, 0, 64), 64);
    if (n == 0) return EMPTY;
    for (u32 i = 1; i < n; ++i) { u16 x = v[i]; u32 j = i; while (j && v[j - 1] > x) { v[j] = v[j - 1]; --j; } v[j] = x; }
    u16 r = v[n - 1];
    for (u32 i = n - 1; i-- > 0;) r = mk(R_ALT, 0, v[i], r);
    return r;
}
static u16 star(u16 a) {
    if (a == EMPTY || a == EPS) return EPS;
    if (terms[a].kind == R_STAR) return a;
    return mk(R_STAR, 0, a, 0);
}

static int nullable(u16 r) {
    const Term *t = &terms[r];
    switch (t->kind) {
    case R_EPS: case R_STAR: return 1;
    case R_CAT: return nullable(t->a) && nullable(t->b);
    case R_ALT: return nullable(t->a) || nullable(t->b);
    default: return 0;
    }
}

static u16 deriv(u16 r, char c) {
    const Term t = terms[r];
    switch (t.kind) {
    case R_SYM: return t.c == c ? EPS : EMPTY;
    case R_CAT: {
        u16 d = cat(deriv(t.a, c), t.b);
        return nullable(t.a) ? alt(d, deriv(t.b, c)) : d;
    }
    case R_ALT: return alt(deriv(t.a, c), deriv(t.b, c));
    case R_STAR: return cat(deriv(t.a, c), r);
    default: return EMPTY;
    }
}

// ------------------------------------------------------------------ parsing
//   alt := cat ('|' cat)*     cat := rep*     rep := atom ('*' | '+' | '?')*
//   atom := '(' alt ')' | SYMBOL | '.' (any symbol) | '[' SYMBOLS ']'

static const char *p;
static const char *alpha;   // the alphabet
static u16 p_alt(void);

static int is_symch(char c) { return (c >= 'a' && c <= 'z') || (c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9'); }
static int in_alpha(char c) { for (const char *q = alpha; *q; ++q) if (*q == c) return 1; return 0; }

static u16 p_atom(void) {
    char c = *p;
    if (c == '(') {
        ++p;
        u16 r = p_alt();
        if (*p != ')') { if (!err) err = "missing )"; return EMPTY; }
        ++p;
        return r;
    }
    if (c == '.') {
        ++p;
        u16 r = EMPTY;
        for (const char *q = alpha; *q; ++q) r = alt(r, sym(*q));
        return r;
    }
    if (c == '[') {
        ++p;
        u16 r = EMPTY;
        while (*p && *p != ']') {
            if (!in_alpha(*p)) { if (!err) err = "symbol in [ ] is not in the alphabet"; return EMPTY; }
            r = alt(r, sym(*p++));
        }
        if (*p != ']') { if (!err) err = "missing ]"; return EMPTY; }
        ++p;
        return r;
    }
    if (is_symch(c)) {
        if (!in_alpha(c)) { if (!err) err = "symbol is not in the alphabet"; return EMPTY; }
        ++p;
        return sym(c);
    }
    if (!err) err = c ? "unexpected character in the expression" : "unexpected end of the expression";
    return EMPTY;
}
static u16 p_rep(void) {
    u16 r = p_atom();
    for (;;) {
        if (*p == '*') { ++p; r = star(r); }
        else if (*p == '+') { ++p; r = cat(r, star(r)); }
        else if (*p == '?') { ++p; r = alt(r, EPS); }
        else return r;
    }
}
static u16 p_cat(void) {
    u16 r = EPS;
    while (*p && *p != '|' && *p != ')' && !err) r = cat(r, p_rep());
    return r;
}
static u16 p_alt(void) {
    u16 r = p_cat();
    while (*p == '|' && !err) { ++p; r = alt(r, p_cat()); }
    return r;
}

// ------------------------------------------------------------------ printing a term

static char *out; static u32 out_n, out_cap;
static void emit_ch(char c) { if (out_n + 1 < out_cap) out[out_n++] = c; }
static void emit_s(const char *s) { while (*s) emit_ch(*s++); }
// precedence: 0 alt, 1 cat, 2 star/atom
static void show(u16 r, int prec) {
    const Term *t = &terms[r];
    switch (t->kind) {
    case R_EMPTY: emit_s("\xe2\x88\x85"); break;          // ∅
    case R_EPS: emit_s("\xce\xb5"); break;                // ε
    case R_SYM: emit_ch(t->c); break;
    case R_CAT:
        if (prec > 1) emit_ch('(');
        show(t->a, 2); show(t->b, 1);
        if (prec > 1) emit_ch(')');
        break;
    case R_ALT: {
        // r|ε is shown as r?
        if (t->a == EPS || t->b == EPS) {
            u16 o = t->a == EPS ? t->b : t->a;
            show(o, 2); emit_ch('?');
            break;
        }
        if (prec > 0) emit_ch('(');
        show(t->a, 0); emit_ch('|'); show(t->b, 0);
        if (prec > 0) emit_ch(')');
        break;
    }
    case R_STAR: show(t->a, 2); emit_ch('*'); break;
    }
}
static char *term_string(u16 r) {
    char buf[96];
    out = buf; out_n = 0; out_cap = sizeof buf;
    show(r, 0);
    if (out_n + 1 >= out_cap) { out_n = out_cap - 4; emit_s("..."); out_n = out_cap - 1; }
    buf[out_n] = 0;
    char *s = arena_alloc(out_n + 1);
    if (s) strcpy(s, buf);
    return s ? s : "?";
}

// ------------------------------------------------------------------ compile

const char *rx_compile(const char *re, const char *alphabet, Dfa *d) {
    err = NULL;
    terms = arena_alloc(MAX_TERMS * sizeof(Term));
    hash = arena_alloc(HASH * sizeof(u16));
    if (!terms || !hash) return "out of memory";
    nterms = 0;
    EMPTY = mk(R_EMPTY, 0, 0, 0);
    EPS = mk(R_EPS, 0, 0, 0);

    // the alphabet: given, or the symbols of the expression in order of appearance
    static char abuf[RX_MAX_SYMS + 1];
    u32 k = 0;
    const char *src = alphabet ? alphabet : re;
    for (const char *q = src; *q; ++q) {
        if (!is_symch(*q)) { if (alphabet && *q != ',') return "the alphabet is single letters or digits"; continue; }
        int seen = 0;
        for (u32 i = 0; i < k; ++i) if (abuf[i] == *q) seen = 1;
        if (seen) continue;
        if (k == RX_MAX_SYMS) return "more than 16 symbols";
        abuf[k++] = *q;
    }
    abuf[k] = 0;
    if (!k) return "empty alphabet";
    alpha = abuf;
    p = re;
    u16 r0 = p_alt();
    if (!err && *p) err = "unexpected ) in the expression";
    if (err) return err;

    // derivatives: breadth first from r0
    u16 st[RX_MAX_STATES];
    u8 del[RX_MAX_STATES][RX_MAX_SYMS];
    u32 n = 0;
    st[n++] = r0;
    for (u32 i = 0; i < n; ++i) {
        for (u32 c = 0; c < k; ++c) {
            u16 dr = deriv(st[i], abuf[c]);
            if (err) return err;
            u32 j = 0;
            while (j < n && st[j] != dr) ++j;
            if (j == n) {
                if (n == RX_MAX_STATES) return "more than 48 derivative states";
                st[n++] = dr;
            }
            del[i][c] = (u8)j;
        }
    }
    d->raw_states = n;

    // Moore refinement: start from {accepting, rejecting}, split by successor classes
    u8 cls[RX_MAX_STATES], nc[RX_MAX_STATES];
    u32 ncls = 0;
    for (u32 i = 0; i < n; ++i) cls[i] = (u8)nullable(st[i]);
    for (;;) {
        u32 m = 0;
        for (u32 i = 0; i < n; ++i) {
            u32 j = 0;
            for (; j < i; ++j) {
                if (cls[j] != cls[i]) continue;
                u32 c = 0;
                while (c < k && cls[del[j][c]] == cls[del[i][c]]) ++c;
                if (c == k) break;
            }
            nc[i] = (j < i) ? nc[j] : (u8)m++;
        }
        int same = (m == ncls);
        for (u32 i = 0; i < n; ++i) cls[i] = nc[i];
        ncls = m;
        if (same) break;
    }
    // number the classes breadth first from the start state, so q0 is the start
    u8 num[RX_MAX_STATES], rep[RX_MAX_STATES];
    for (u32 i = 0; i < ncls; ++i) num[i] = 0xff;
    u32 m = 0;
    num[cls[0]] = (u8)m; rep[m++] = 0;
    for (u32 q = 0; q < m; ++q)
        for (u32 c = 0; c < k; ++c) {
            u8 t = cls[del[rep[q]][c]];
            if (num[t] == 0xff) { num[t] = (u8)m; rep[m++] = del[rep[q]][c]; }
        }
    d->nsyms = k;
    for (u32 c = 0; c < k; ++c) d->syms[c] = abuf[c];
    d->nstates = m;
    for (u32 q = 0; q < m; ++q) {
        for (u32 c = 0; c < k; ++c) d->delta[q][c] = num[cls[del[rep[q]][c]]];
        d->accept[q] = (u8)nullable(st[rep[q]]);
        d->name[q] = term_string(st[rep[q]]);
    }
    return NULL;
}

// ------------------------------------------------------------------ the .sti image

typedef struct { u8 *b; u32 n, cap; int over; } W;
static void w8(W *w, u8 v) { if (w->n < w->cap) w->b[w->n++] = v; else w->over = 1; }
static void w32(W *w, u32 v) { for (int i = 0; i < 4; ++i) w8(w, (u8)(v >> (8 * i))); }
static void w64(W *w, u64 v) { for (int i = 0; i < 8; ++i) w8(w, (u8)(v >> (8 * i))); }
static void wstr(W *w, const char *s) { u32 n = (u32)strlen(s); w32(w, n); while (*s) w8(w, (u8)*s++); }
static u32 sec_begin(W *w, const char *tag) {
    w32(w, (u32)(u8)tag[0] | (u32)(u8)tag[1] << 8 | (u32)(u8)tag[2] << 16 | (u32)(u8)tag[3] << 24);
    w32(w, 0);
    return w->n;
}
static void sec_end(W *w, u32 start) {
    u32 size = w->n - start;
    if (!w->over) for (int i = 0; i < 4; ++i) w->b[start - 4 + i] = (u8)(size >> (8 * i));
    while (w->n % 8) w8(w, 0);
}

#define A_INT(v) ((u64)(v) & ((1ull << 60) - 1))
#define A_ARG(i) ((1ull << 60) | (u64)(i))
#define A_LOC(i) ((2ull << 60) | (u64)(i))
#define A_PRI(op, t) ((4ull << 60) | (u64)(op) | ((u64)(t) << 8))
#define A_CON(n) ((5ull << 60) | (u64)(n))
enum { OPEQ = 7, OPOR = 12, OPMUX = 25 };
enum { TBOOL = 0, TSTATE = 1, TSYM = 2 };

// the step template's nodes, built in a scratch list
typedef struct { u32 n; u64 a[4]; } Nd;
static Nd *nodes; static u32 nn;
static u64 node(u32 n, u64 h, u64 x, u64 y, u64 z) {
    Nd *e = &nodes[nn];
    e->n = n; e->a[0] = h; e->a[1] = x; e->a[2] = y; e->a[3] = z;
    return A_LOC(nn++);
}

u32 rx_emit(const Dfa *d, const char *name, const char *re, u8 *buf, u32 cap) {
    const u32 n = d->nstates, k = d->nsyms;
    nodes = arena_alloc((k + n * k + 3 * n + 8) * sizeof(Nd));
    if (!nodes) return 0;
    nn = 0;
    // x == c for each symbol, then each state's row of the transition table as a mux chain
    u64 isx[RX_MAX_SYMS], row[RX_MAX_STATES];
    for (u32 c = 0; c + 1 < k; ++c) isx[c] = node(3, A_PRI(OPEQ, TBOOL), A_ARG(1), A_INT(c), 0);
    for (u32 q = 0; q < n; ++q) {
        u64 r = A_INT(d->delta[q][k - 1]);
        for (u32 c = k - 1; c-- > 0;)
            if (d->delta[q][c] != d->delta[q][k - 1] || r != A_INT(d->delta[q][k - 1]))
                r = node(4, A_PRI(OPMUX, TSTATE), isx[c], A_INT(d->delta[q][c]), r);
        row[q] = r;
    }
    // next = row[s], a mux chain over the states
    u64 next = row[n - 1];
    for (u32 q = n - 1; q-- > 0;) {
        if (row[q] == next) continue;
        u64 iss = node(3, A_PRI(OPEQ, TBOOL), A_ARG(0), A_INT(q), 0);
        next = node(4, A_PRI(OPMUX, TSTATE), iss, row[q], next);
    }
    // match = the next state is accepting
    u64 match = A_INT(0);
    u32 nacc = 0;
    for (u32 q = 0; q < n; ++q) nacc += d->accept[q];
    if (nacc == n) match = A_INT(1);
    else for (u32 q = 0; q < n; ++q) {
        if (!d->accept[q]) continue;
        u64 e = node(3, A_PRI(OPEQ, TBOOL), next, A_INT(q), 0);
        match = (match == A_INT(0)) ? e : node(3, A_PRI(OPOR, TBOOL), match, e, 0);
    }
    const u32 root = nn;
    node(3, A_CON(2), next, match, 0);

    W w = {buf, 0, cap, 0};
    for (int i = 0; i < 32; ++i) w8(&w, 0);           // header, filled in below
    u32 s;
    // TYPE: Bool, the states, the symbols
    s = sec_begin(&w, "TYPE");
    w32(&w, 3);
    w32(&w, 0); w64(&w, 0); w64(&w, 1); wstr(&w, ""); w32(&w, 0);
    w32(&w, 3); w64(&w, 0); w64(&w, n - 1); wstr(&w, "State"); w32(&w, n);
    for (u32 q = 0; q < n; ++q) wstr(&w, d->name[q]);
    w32(&w, 3); w64(&w, 0); w64(&w, k - 1); wstr(&w, "Sym"); w32(&w, k);
    for (u32 c = 0; c < k; ++c) { char t[2] = {d->syms[c], 0}; wstr(&w, t); }
    sec_end(&w, s);
    // SCMB: the step template
    s = sec_begin(&w, "SCMB");
    w32(&w, 1);
    wstr(&w, "step_dfa"); w32(&w, 2); w32(&w, root); w32(&w, nn);
    for (u32 j = 0; j < nn; ++j) { w32(&w, nodes[j].n); for (u32 i = 0; i < nodes[j].n; ++i) w64(&w, nodes[j].a[i]); }
    sec_end(&w, s);
    // PROC
    s = sec_begin(&w, "PROC");
    w32(&w, 1);
    wstr(&w, "dfa"); w32(&w, 0);
    w32(&w, 1); wstr(&w, "s"); w32(&w, 1); w32(&w, TSTATE); w32(&w, 1); w64(&w, 0);
    w32(&w, 1); wstr(&w, "x"); w32(&w, 1); w32(&w, TSYM);
    w32(&w, 1); wstr(&w, "match"); w32(&w, 1); w32(&w, TBOOL);
    w32(&w, 0); w32(&w, 0);
    sec_end(&w, s);
    // SYST: one instance m reading the system input
    s = sec_begin(&w, "SYST");
    wstr(&w, name);
    w32(&w, 1); wstr(&w, "m"); w32(&w, 0); w32(&w, 1); w32(&w, 0); w32(&w, 0); w32(&w, 0);
    sec_end(&w, s);
    // IOPT
    s = sec_begin(&w, "IOPT");
    w32(&w, 1); wstr(&w, "in"); w32(&w, 1); w32(&w, TSYM);
    w32(&w, 1); wstr(&w, "match"); w32(&w, 0); w32(&w, 0);
    sec_end(&w, s);
    // PROV
    s = sec_begin(&w, "PROV");
    w32(&w, 2);
    {
        char line[120] = "regex: ";
        u32 i = 7;
        for (const char *q = re; *q && i + 1 < sizeof line; ++q) line[i++] = *q;
        line[i] = 0;
        wstr(&w, line);
    }
    wstr(&w, "compiler: strachey-mon regex 0.2 (Brzozowski derivatives, Myhill-Nerode quotient)");
    sec_end(&w, s);
    if (w.over) return 0;
    // header: magic, version 0.1, flags, sections, CRC of the body, length
    u8 *h = buf;
    h[0] = 'S'; h[1] = 'T'; h[2] = 'I'; h[3] = 0;
    h[4] = 0; h[5] = 0; h[6] = 1; h[7] = 0;
    u32 crc = crc32(buf + 32, w.n - 32);
    u32 vals[3] = {0, 6, crc};
    for (int f = 0; f < 3; ++f) for (int i = 0; i < 4; ++i) h[8 + 4 * f + i] = (u8)(vals[f] >> (8 * i));
    for (int i = 0; i < 8; ++i) h[20 + i] = (u8)((u64)w.n >> (8 * i));
    for (int i = 0; i < 4; ++i) h[28 + i] = 0;
    return w.n;
}
