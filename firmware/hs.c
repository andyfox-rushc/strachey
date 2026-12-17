#include "hs.h"
#include "lib.h"

// ------------------------------------------------------------------ extraction on the engine

static i64 in_lo(const Image *im, u32 k) { return im->types[im->input_types[k]].lo; }
static u64 in_card(const Image *im, u32 k) {
    const Type *t = &im->types[im->input_types[k]];
    return (u64)(t->hi - t->lo) + 1;
}

const char *hs_extract(const Image *im, const u32 *sbase, Mach *m) {
    (void)sbase;
    memset(m, 0, sizeof *m);
    m->nin = im->ninputs;
    m->nout = im->nout;
    for (u32 u = 0; u < im->ninst; ++u) m->nreg += im->procs[im->insts[u].proc].nreg;
    u64 nx = 1;
    for (u32 k = 0; k < m->nin; ++k) {
        nx *= in_card(im, k);
        if (nx > HS_MAXX) return "more than 64 input combinations";
    }
    m->nx = (u32)nx;
    if (m->nreg == 0) return "the design has no registers";
    if ((u64)HS_MAX * m->nx * (m->nout ? m->nout : 1) > 4096) return "too many input combinations times outputs";
    m->regs = arena_alloc(HS_MAX * m->nreg * 8);
    m->next = arena_alloc(HS_MAX * m->nx);
    m->outv = arena_alloc(HS_MAX * m->nx * (m->nout ? m->nout : 1) * 8);
    if (!m->regs || !m->next || !m->outv) return "out of memory";
    // the initial state, in state-vector order
    u32 r = 0;
    for (u32 u = 0; u < im->ninst; ++u) {
        const Proc *p = &im->procs[im->insts[u].proc];
        for (u32 j = 0; j < p->nreg; ++j) m->regs[r++] = p->init[j];
    }
    m->nst = 1;
    const u64 c0 = cycles();
    for (u32 i = 0; i < m->nst; ++i) {
        for (u32 x = 0; x < m->nx; ++x) {
            const i64 *s = &m->regs[i * m->nreg];
            for (u32 j = 0; j < m->nreg; ++j) ew(A_STATE + m->nin + j, (u64)s[j]);
            u64 idx = x;
            for (u32 k = 0; k < m->nin; ++k) {
                u64 c = in_card(im, k);
                ew(A_STATE + k, (u64)(in_lo(im, k) + (i64)(idx % c)));
                idx /= c;
            }
            ew(R_TICK, 0);
            ew(R_LANE, 0);
            RunResult rr;
            engine_go(CTRL_CONTINUE | CTRL_HOLD, 1, 1, 0, &rr, NULL);
            if (rr.failed) return "the design fails (an assert or a narrow obligation) from a reachable state";
            i64 t[64];
            if (m->nreg > 64) return "more than 64 registers";
            for (u32 j = 0; j < m->nreg; ++j) t[j] = (i64)er(A_STATE + m->nin + j);
            u32 q = 0;
            while (q < m->nst && memcmp(&m->regs[q * m->nreg], t, m->nreg * 8)) ++q;
            if (q == m->nst) {
                if (m->nst == HS_MAX) return "more than 64 reachable states";
                memcpy(&m->regs[q * m->nreg], t, m->nreg * 8);
                ++m->nst;
            }
            m->next[i * m->nx + x] = (u8)q;
            for (u32 k = 0; k < m->nout; ++k) m->outv[(i * m->nx + x) * m->nout + k] = (i64)er(A_OUTV + k);
        }
    }
    m->engine_cycles = cycles() - c0;
    return NULL;
}

// ------------------------------------------------------------------ minimisation (Mealy)

void hs_minimise(Mach *m) {
    const u32 N = m->nst, X = m->nx, O = m->nout;
    u8 c[HS_MAX], nc[HS_MAX];
    // first by the output rows
    u32 k = 0;
    for (u32 i = 0; i < N; ++i) {
        u32 j = 0;
        for (; j < i; ++j)
            if (!memcmp(&m->outv[i * X * O], &m->outv[j * X * O], X * O * 8)) break;
        c[i] = (j < i) ? c[j] : (u8)k++;
    }
    for (;;) {             // then by the successors' classes
        u32 n2 = 0;
        for (u32 i = 0; i < N; ++i) {
            u32 j = 0;
            for (; j < i; ++j) {
                if (c[j] != c[i]) continue;
                u32 x = 0;
                while (x < X && c[m->next[j * X + x]] == c[m->next[i * X + x]]) ++x;
                if (x == X) break;
            }
            nc[i] = (j < i) ? nc[j] : (u8)n2++;
        }
        int same = (n2 == k);
        memcpy(c, nc, N);
        k = n2;
        if (same) break;
    }
    // number the classes breadth first from the initial state
    u8 num[HS_MAX];
    memset(num, 0xff, sizeof num);
    u32 n = 0;
    num[c[0]] = (u8)n; m->rep[n++] = 0;
    for (u32 q = 0; q < n; ++q)
        for (u32 x = 0; x < X; ++x) {
            u8 s = m->next[m->rep[q] * X + x];
            if (num[c[s]] == 0xff) { num[c[s]] = (u8)n; m->rep[n++] = s; }
        }
    m->n = n;
    for (u32 i = 0; i < N; ++i) m->cls[i] = num[c[i]];
    m->d = arena_alloc(n * X + 1);
    for (u32 q = 0; m->d && q < n; ++q)
        for (u32 x = 0; x < X; ++x) m->d[q * X + x] = m->cls[m->next[m->rep[q] * X + x]];
}

// ------------------------------------------------------------------ SP partitions

static u8 uf[HS_MAX];
static u8 find(u8 a) { while (uf[a] != a) a = uf[a] = uf[uf[a]]; return a; }
static int unite(u8 a, u8 b) {
    a = find(a); b = find(b);
    if (a == b) return 0;
    if (a < b) uf[b] = a; else uf[a] = b;
    return 1;
}
// Pairs merged but whose successors are not yet merged. Every merge pushes one pair, so a closure
// costs O(states x inputs).
static u8 wl[HS_MAX][2];
static u32 nwl;
static void merge(u8 a, u8 b) { if (unite(a, b)) { wl[nwl][0] = a; wl[nwl][1] = b; ++nwl; } }
// close the relation under the transitions: the least SP partition above it
static void sp_close(const Mach *m) {
    while (nwl) {
        --nwl;
        const u8 a = wl[nwl][0], b = wl[nwl][1];
        for (u32 x = 0; x < m->nx; ++x) merge(m->d[a * m->nx + x], m->d[b * m->nx + x]);
    }
}
static void to_part(const Mach *m, Part *p) {
    u8 num[HS_MAX];
    memset(num, 0xff, sizeof num);
    p->nblk = 0;
    for (u32 s = 0; s < m->n; ++s) {
        u8 r = find((u8)s);
        if (num[r] == 0xff) num[r] = (u8)p->nblk++;
        p->blk[s] = num[r];
    }
}
static int same_part(const Part *a, const Part *b, u32 n) { return a->nblk == b->nblk && !memcmp(a->blk, b->blk, n); }
static u32 add_part(const Mach *m, Part *out, u32 np, u32 cap, const Part *p) {
    if (p->nblk <= 1 || p->nblk >= m->n) return np;          // 1 and 0 are not listed
    for (u32 i = 0; i < np; ++i) if (same_part(&out[i], p, m->n)) return np;
    if (np < cap) out[np++] = *p;
    return np;
}

u32 hs_lattice(const Mach *m, Part *out, u32 cap) {
    u32 np = 0;
    Part p;
    for (u32 s = 0; s < m->n; ++s)                            // the least SP partitions π(s,t)
        for (u32 t = s + 1; t < m->n; ++t) {
            for (u32 i = 0; i < m->n; ++i) uf[i] = (u8)i;
            nwl = 0;
            merge((u8)s, (u8)t);
            sp_close(m);
            to_part(m, &p);
            np = add_part(m, out, np, cap, &p);
        }
    for (u32 i = 0; i < np; ++i)                              // and their joins
        for (u32 j = i + 1; j < np && np < cap; ++j) {
            for (u32 k = 0; k < m->n; ++k) uf[k] = (u8)k;
            nwl = 0;
            u8 fi[HS_MAX], fj[HS_MAX];                       // the first state of each block
            memset(fi, 0xff, sizeof fi); memset(fj, 0xff, sizeof fj);
            for (u32 a = 0; a < m->n; ++a) {
                u8 bi = out[i].blk[a], bj = out[j].blk[a];
                if (fi[bi] == 0xff) fi[bi] = (u8)a; else unite((u8)a, fi[bi]);   // already SP
                if (fj[bj] == 0xff) fj[bj] = (u8)a; else merge((u8)a, fj[bj]);
            }
            sp_close(m);
            to_part(m, &p);
            np = add_part(m, out, np, cap, &p);
        }
    // fewest blocks first
    for (u32 i = 1; i < np; ++i) {
        Part x = out[i];
        u32 j = i;
        while (j && out[j - 1].nblk > x.nblk) { out[j] = out[j - 1]; --j; }
        out[j] = x;
    }
    return np;
}

int hs_pick(const Part *p, u32 np, u32 n, u32 *a, u32 *b) {
    u32 best = ~0u;
    for (u32 i = 0; i < np; ++i)
        for (u32 j = i + 1; j < np; ++j) {
            u32 cost = (p[i].nblk > p[j].nblk ? p[i].nblk : p[j].nblk) * 100 + p[i].nblk + p[j].nblk;
            if (cost >= best) continue;
            int zero = 1;                                     // the meet is 0: blocks pair up uniquely
            for (u32 s = 0; s < n && zero; ++s)
                for (u32 t = s + 1; t < n; ++t)
                    if (p[i].blk[s] == p[i].blk[t] && p[j].blk[s] == p[j].blk[t]) { zero = 0; break; }
            if (zero) { best = cost; *a = i; *b = j; }
        }
    return best != ~0u;
}

// ------------------------------------------------------------------ building the decomposed image

#define A_INT(v) ((u64)(v) & ((1ull << 60) - 1))
#define A_ARG(i) ((1ull << 60) | (u64)(i))
#define A_PRI(op, t) ((4ull << 60) | (u64)(op) | ((u64)(t) << 8))
#define A_CON(n) ((5ull << 60) | (u64)(n))
#define A_LOC(i) ((2ull << 60) | (u64)(i))

typedef struct { Node *nodes; u32 n, cap; int over; } TB;
static u64 nd(TB *b, u32 natoms, u64 h, u64 x, u64 y, u64 z) {
    if (b->n == b->cap) { b->over = 1; return A_INT(0); }
    u64 *a = arena_alloc(4 * 8);
    if (!a) { b->over = 1; return A_INT(0); }
    a[0] = h; a[1] = x; a[2] = y; a[3] = z;
    b->nodes[b->n].natoms = natoms;
    b->nodes[b->n].atoms = a;
    return A_LOC(b->n++);
}

// The index of the input combination (mixed radix, first input fastest), as an atom.
static u64 x_index(TB *b, const Image *orig, u32 arg0, u32 tx) {
    u64 acc = A_INT(0), radix = 1;
    int have = 0;
    for (u32 k = 0; k < orig->ninputs; ++k) {
        u64 term = A_ARG(arg0 + k);
        i64 lo = in_lo(orig, k);
        if (lo) term = nd(b, 3, A_PRI(OP_SUB, tx), term, A_INT(lo), 0);
        if (radix != 1) term = nd(b, 3, A_PRI(OP_MUL, tx), term, A_INT(radix), 0);
        acc = have ? nd(b, 3, A_PRI(OP_ADD, tx), acc, term, 0) : term;
        have = 1;
        radix *= in_card(orig, k);
    }
    return acc;
}

// val[r * ncols + c] selected by (rowsel, colsel); rows with dc[r] never occur. Results of type t.
static u64 table(TB *b, u64 rowsel, u32 nrows, const u8 *dc, u64 colsel, u32 ncols, const i64 *val, u32 t, u32 tbool) {
    u64 iscol[HS_MAXX];
    for (u32 c = 0; c + 1 < ncols; ++c) iscol[c] = A_INT(0);
    u64 *rows = arena_alloc(nrows * 8 + 8);
    if (!rows) { b->over = 1; return A_INT(0); }
    int last = -1;
    for (u32 r = 0; r < nrows; ++r) {
        if (dc && dc[r]) continue;
        const i64 *v = &val[r * ncols];
        u64 a = A_INT(v[ncols - 1]);
        int konst = 1;
        for (u32 c = ncols - 1; c-- > 0;) {
            if (konst && v[c] == v[ncols - 1]) continue;
            if (iscol[c] == A_INT(0)) iscol[c] = nd(b, 3, A_PRI(OP_EQ, tbool), colsel, A_INT(c), 0);
            a = nd(b, 4, A_PRI(OP_MUX, t), iscol[c], A_INT(v[c]), a);
            konst = 0;
        }
        rows[r] = a;
        last = (int)r;
    }
    if (last < 0) return A_INT(0);
    u64 out = rows[last];
    for (int r = last; r-- > 0;) {
        if ((dc && dc[r]) || rows[r] == out) continue;
        u64 isr = nd(b, 3, A_PRI(OP_EQ, tbool), rowsel, A_INT(r), 0);
        out = nd(b, 4, A_PRI(OP_MUX, t), isr, rows[r], out);
    }
    return out;
}

static const char **names(const char *prefix, u32 n) {
    const char **v = arena_alloc(n * sizeof(char *) + 4);
    for (u32 i = 0; v && i < n; ++i) {
        char *s = arena_alloc(12);
        if (!s) return NULL;
        u32 j = 0;
        for (const char *p = prefix; *p; ++p) s[j++] = *p;
        if (i >= 10) s[j++] = (char)('0' + i / 10);
        s[j++] = (char)('0' + i % 10);
        s[j] = 0;
        v[i] = s;
    }
    return v;
}

static int finish(TB *b, Template *tp, const char *name, u32 arity, u32 nroot, const u64 *root) {
    u64 *ra = arena_alloc((nroot + 1) * 8);
    if (!ra || b->n == b->cap) return 0;
    ra[0] = A_CON(nroot);
    for (u32 i = 0; i < nroot; ++i) ra[i + 1] = root[i];
    b->nodes[b->n].natoms = nroot + 1;
    b->nodes[b->n].atoms = ra;
    tp->name = name; tp->arity = arity; tp->root = b->n; tp->nlocals = b->n + 1; tp->locals = b->nodes;
    return !b->over;
}

Image *hs_build(const Image *orig, const Mach *m, const Part *p1, const Part *p2, const char *system) {
    const u32 X = m->nx, NI = orig->ninputs, NO = orig->nout;
    const u32 n1 = p1->nblk, n2 = p2->nblk;
    Image *im = arena_alloc(sizeof(Image));
    if (!im) return NULL;
    // types: the original's (same ids), then Bool, the two block types, the index types
    const u32 T0 = orig->ntypes, TBOOL = T0, TP1 = T0 + 1, TP2 = T0 + 2, TX = T0 + 3, TS = T0 + 4;
    im->ntypes = T0 + 5;
    im->types = arena_alloc(im->ntypes * sizeof(Type));
    if (!im->types) return NULL;
    memcpy(im->types, orig->types, T0 * sizeof(Type));
    im->types[TBOOL] = (Type){K_BOOL, 0, 1, "", 0, NULL};
    im->types[TP1] = (Type){K_ENUM, 0, n1 - 1, "P1", n1, names("a", n1)};
    im->types[TP2] = (Type){K_ENUM, 0, n2 - 1, "P2", n2, names("b", n2)};
    im->types[TX] = (Type){K_INT, 0, X - 1, "", 0, NULL};
    im->types[TS] = (Type){K_INT, 0, n1 * n2 - 1, "", 0, NULL};
    if (!im->types[TP1].tags || !im->types[TP2].tags) return NULL;

    im->ntempl = 3;
    im->templ = arena_alloc(3 * sizeof(Template));
    if (!im->templ) return NULL;
    // components: next block = δ_i(block, x), well defined because π_i is SP
    const Part *ps[2] = {p1, p2};
    for (u32 i = 0; i < 2; ++i) {
        const Part *p = ps[i];
        TB b = {arena_alloc(1024 * sizeof(Node)), 0, 1024, 0};
        i64 *val = arena_alloc(p->nblk * X * 8);
        if (!b.nodes || !val) return NULL;
        for (u32 blk = 0; blk < p->nblk; ++blk) {
            u32 s = 0;
            while (p->blk[s] != blk) ++s;
            for (u32 x = 0; x < X; ++x) val[blk * X + x] = p->blk[m->d[s * X + x]];
        }
        u64 xi = x_index(&b, orig, 1, TX);
        u64 next = table(&b, A_ARG(0), p->nblk, NULL, xi, X, val, i ? TP2 : TP1, TBOOL);
        if (!finish(&b, &im->templ[i], i ? "step_comp2" : "step_comp1", 1 + NI, 1, &next)) return NULL;
    }
    // outputs: the state is the unique one in both blocks (the meet is 0), then λ(state, x)
    {
        TB b = {arena_alloc(2048 * sizeof(Node)), 0, 2048, 0};
        u8 *dc = arena_alloc(n1 * n2);
        u64 *outs = arena_alloc((NO + 1) * 8);
        i64 *val = arena_alloc(n1 * n2 * X * 8 + 8);
        if (!b.nodes || !dc || !outs || !val) return NULL;
        u64 xi = x_index(&b, orig, 2, TX);
        u64 si = (n2 == 1) ? A_ARG(0) : nd(&b, 3, A_PRI(OP_ADD, TS), nd(&b, 3, A_PRI(OP_MUL, TS), A_ARG(0), A_INT(n2), 0), A_ARG(1), 0);
        for (u32 k = 0; k < NO; ++k) {
            const Output *o = &orig->outputs[k];
            u32 t = orig->procs[orig->insts[o->inst].proc].out_types[o->out];
            memset(dc, 1, n1 * n2);
            for (u32 q = 0; q < m->n; ++q) {
                u32 row = p1->blk[q] * n2 + p2->blk[q];
                dc[row] = 0;
                for (u32 x = 0; x < X; ++x) val[row * X + x] = m->outv[(m->rep[q] * X + x) * NO + k];
            }
            outs[k] = table(&b, si, n1 * n2, dc, xi, X, val, t, TBOOL);
        }
        if (!finish(&b, &im->templ[2], "step_out", 2 + NI, NO, outs)) return NULL;
    }
    // processes
    im->nproc = 3;
    im->procs = arena_alloc(3 * sizeof(Proc));
    const char **bname = arena_alloc(3 * sizeof(char *));
    u32 *t1 = arena_alloc(8), *t2 = arena_alloc(8);
    i64 *i1 = arena_alloc(8), *i2 = arena_alloc(8);
    const char **oin = arena_alloc((2 + NI) * sizeof(char *));
    u32 *oint = arena_alloc((2 + NI) * 4 + 4);
    const char **onames = arena_alloc(NO * sizeof(char *) + 4);
    u32 *otypes = arena_alloc(NO * 4 + 4);
    if (!im->procs || !bname || !t1 || !t2 || !i1 || !i2 || !oin || !oint || !onames || !otypes) return NULL;
    bname[0] = "b";
    *t1 = TP1; *t2 = TP2; *i1 = p1->blk[0]; *i2 = p2->blk[0];
    im->procs[0] = (Proc){"comp1", 0, 1, bname, t1, i1, NI, orig->input_names, orig->input_types, 0, NULL, NULL, 0, NULL, 0};
    im->procs[1] = (Proc){"comp2", 1, 1, bname, t2, i2, NI, orig->input_names, orig->input_types, 0, NULL, NULL, 0, NULL, 0};
    oin[0] = "b1"; oin[1] = "b2"; oint[0] = TP1; oint[1] = TP2;
    for (u32 k = 0; k < NI; ++k) { oin[2 + k] = orig->input_names[k]; oint[2 + k] = orig->input_types[k]; }
    for (u32 k = 0; k < NO; ++k) {
        const Output *o = &orig->outputs[k];
        const Proc *op = &orig->procs[orig->insts[o->inst].proc];
        onames[k] = orig->outputs[k].name;
        otypes[k] = op->out_types[o->out];
    }
    im->procs[2] = (Proc){"out", 2, 0, NULL, NULL, NULL, 2 + NI, oin, oint, NO, onames, otypes, 0, NULL, 0};
    // instances: c1 and c2 read the system inputs; o reads both blocks (registered) and the inputs
    im->system = system;
    im->ninputs = NI; im->input_names = orig->input_names; im->input_types = orig->input_types;
    im->ninst = 3;
    im->insts = arena_alloc(3 * sizeof(Inst));
    Source *s1 = arena_alloc((NI + 1) * sizeof(Source)), *s3 = arena_alloc((NI + 2) * sizeof(Source));
    if (!im->insts || !s1 || !s3) return NULL;
    for (u32 k = 0; k < NI; ++k) { s1[k] = (Source){0, k, 0}; s3[2 + k] = (Source){0, k, 0}; }
    s3[0] = (Source){1, 0, 0};
    s3[1] = (Source){1, 1, 0};
    im->insts[0] = (Inst){"c1", 0, NI, s1};
    im->insts[1] = (Inst){"c2", 1, NI, s1};
    im->insts[2] = (Inst){"o", 2, NI + 2, s3};
    im->nout = NO;
    im->outputs = arena_alloc(NO * sizeof(Output) + 4);
    if (!im->outputs) return NULL;
    for (u32 k = 0; k < NO; ++k) im->outputs[k] = (Output){orig->outputs[k].name, 2, k};
    im->nprov = 2;
    im->prov = arena_alloc(2 * sizeof(char *));
    if (!im->prov) return NULL;
    im->prov[0] = "decomposition: Hartmanis-Stearns, two SP partitions meeting in 0 (strachey-mon)";
    im->prov[1] = "lemmas: Strachey.Machine.parallel_decomposition, Strachey.Machine.outputs_reconstructed";
    return im;
}
