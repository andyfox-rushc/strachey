/*
 * stracheyrun -- x86 host runtime for Strachey graphs (.sg files).
 *
 * Execution model (docs/strachey-spec.md section 8):
 *
 *   load   parse the graph and *re-verify* it independently of the front end:
 *          operands precede users (causality), every node's declared range
 *          contains the range its operator produces from its operand ranges
 *          (type soundness), every range fits in int64 with headroom, and
 *          processes talk only through registers.  A graph that passes needs
 *          no overflow checks at run time: range typing proves 64-bit
 *          arithmetic exact.
 *
 *   lower  each process becomes a "tape": its non-leaf nodes in id order
 *          (already a topological order).  Every node owns a slot holding
 *          L int64 values, one per *lane*.  Lanes are independent copies of
 *          the design (different stimulus seeds), so each tape instruction is
 *          a tight loop over L values that the compiler vectorises.
 *
 *   run    instances are spread over worker threads.  Registers are double
 *          banked: in tick t every instance reads bank[t&1] (its own regs and
 *          the registered outputs of other instances) and writes bank[~t&1].
 *          Nothing an instance reads in tick t is written in tick t, so the
 *          only synchronisation is one barrier per tick (bulk-synchronous).
 *          The result is identical for any thread count and any assignment
 *          of instances to threads; tests/test_strachey.py checks this.
 *
 * Stimulus and the output checksum match strachey/ref.py bit for bit, so a run
 * can be cross-checked against the reference interpreter.
 *
 * Build: cc -O3 -march=native -pthread -o stracheyrun stracheyrun.c
 */
#define _GNU_SOURCE
#include <ctype.h>
#include <pthread.h>
#include <sched.h>
#include <stdatomic.h>
#include <stdint.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

typedef __int128 i128;

/* ------------------------------------------------------------------ types */
enum { T_BOOL, T_INT, T_MOD, T_ENUM };
typedef struct {
    int kind;
    int64_t lo, hi;    /* value domain; for Mod m: 0..m-1; enum: 0..k-1 */
    char *ename;       /* enum name and members, for printing */
    char **members;
} Ty;

#define LIMIT ((int64_t)1 << 62)

/* --------------------------------------------------------------- opcodes */
enum {
    OP_INPUT, OP_REG, OP_CONST,
    OP_NEG, OP_ABS, OP_NOT, OP_VAL, OP_MNEG, OP_WRAP, OP_SAT,
    OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_MIN, OP_MAX, OP_EQ, OP_NE,
    OP_LT, OP_LE, OP_AND, OP_OR, OP_XOR, OP_MADD, OP_MSUB, OP_MMUL, OP_NARROW,
    OP_MUX, OP_COUNT
};
static const char *OPNAME[OP_COUNT] = {
    "input", "reg", "const", "neg", "abs", "not", "val", "mneg", "wrap", "sat",
    "add", "sub", "mul", "div", "mod", "min", "max", "eq", "ne", "lt", "le",
    "and", "or", "xor", "madd", "msub", "mmul", "narrow", "mux"};
static int arity(int op) {
    if (op <= OP_CONST) return 0;
    if (op <= OP_SAT) return 1;
    if (op <= OP_NARROW) return 2;
    return 3;
}

typedef struct {
    int op;
    Ty ty;
    int a[3];
    int64_t value;     /* const value / reg init */
    char *name;
} Node;

typedef struct {
    char *name;
    int n, cap;
    Node *nodes;
    int nin, nreg, nout, nassert;
    int *in_node, *reg_node, *reg_next;
    char **in_name, **reg_name, **out_name, **assert_name;
    int *out_node, *assert_node;
    int ntape, *tape;
} Proc;

/* ----------------------------------------------------------------- errors */
static int g_line;
static void die(const char *fmt, const char *a, const char *b) {
    fprintf(stderr, "stracheyrun: ");
    if (g_line) fprintf(stderr, "line %d: ", g_line);
    fprintf(stderr, fmt, a ? a : "", b ? b : "");
    fprintf(stderr, "\n");
    exit(2);
}
static void *xcalloc(size_t n, size_t s) {
    void *p = calloc(n ? n : 1, s);
    if (!p) die("out of memory%s%s", 0, 0);
    return p;
}
static void *xrealloc(void *p, size_t s) {
    p = realloc(p, s);
    if (!p) die("out of memory%s%s", 0, 0);
    return p;
}

/* ---------------------------------------------------------------- parsing */
static int64_t parse_i64(const char *s) {
    char *end;
    long long v = strtoll(s, &end, 10);
    if (*end) die("bad integer '%s'%s", s, 0);
    return v;
}

static Ty parse_ty(const char *s) {
    Ty t = {0};
    if (!strcmp(s, "bool")) { t.kind = T_BOOL; t.lo = 0; t.hi = 1; return t; }
    if (!strncmp(s, "int[", 4)) {
        long long lo, hi;
        if (sscanf(s, "int[%lld,%lld]", &lo, &hi) != 2) die("bad type %s%s", s, 0);
        t.kind = T_INT; t.lo = lo; t.hi = hi;
    } else if (!strncmp(s, "mod[", 4)) {
        long long m;
        if (sscanf(s, "mod[%lld]", &m) != 1 || m < 1) die("bad type %s%s", s, 0);
        t.kind = T_MOD; t.lo = 0; t.hi = m - 1;
    } else if (!strncmp(s, "enum[", 5)) {
        char *d = strdup(s + 5);
        d[strlen(d) - 1] = 0;
        char *colon = strchr(d, ':');
        if (!colon) die("bad type %s%s", s, 0);
        *colon = 0;
        t.kind = T_ENUM; t.ename = d;
        int k = 1;
        for (char *p = colon + 1; *p; p++) k += *p == ',';
        t.members = xcalloc(k, sizeof(char *));
        int i = 0;
        for (char *tok = strtok(colon + 1, ","); tok; tok = strtok(0, ",")) t.members[i++] = tok;
        t.lo = 0; t.hi = k - 1;
    } else die("bad type %s%s", s, 0);
    if (t.lo > t.hi) die("empty type %s%s", s, 0);
    if (t.lo < -LIMIT || t.hi > LIMIT)
        die("range of %s exceeds the 62-bit host word; this runtime would need "
            "multi-word arithmetic%s", s, 0);
    return t;
}

static int ty_eq(const Ty *a, const Ty *b) {
    return a->kind == b->kind && a->lo == b->lo && a->hi == b->hi;
}
static int ty_sub(const Ty *a, const Ty *b) {   /* a <: b */
    if (a->kind == T_INT && b->kind == T_INT) return b->lo <= a->lo && a->hi <= b->hi;
    return ty_eq(a, b);
}

static int64_t fdiv(int64_t a, int64_t b) {
    int64_t q = a / b;
    if ((a % b != 0) && ((a < 0) != (b < 0))) q--;
    return q;
}
static int64_t fmodl64(int64_t a, int64_t b) {
    int64_t r = a % b;
    if (r != 0 && ((r < 0) != (b < 0))) r += b;
    return r;
}

/* Independent re-check of the typing rules (mirrors strachey/prims.py). */
static void verify_node(Proc *p, int i) {
    Node *n = &p->nodes[i];
    Ty *t[3] = {0};
    for (int k = 0; k < arity(n->op); k++) t[k] = &p->nodes[n->a[k]].ty;
    i128 lo = 0, hi = 0;
    int kind = T_INT;
    const char *bad = 0;
#define NEED(c, msg) do { if (!(c)) { bad = msg; goto fail; } } while (0)
#define INTS(k) for (int q = 0; q < (k); q++) NEED(t[q]->kind == T_INT, "operands must be Int")
    switch (n->op) {
    case OP_ADD: INTS(2); lo = (i128)t[0]->lo + t[1]->lo; hi = (i128)t[0]->hi + t[1]->hi; break;
    case OP_SUB: INTS(2); lo = (i128)t[0]->lo - t[1]->hi; hi = (i128)t[0]->hi - t[1]->lo; break;
    case OP_MUL: case OP_DIV: {
        INTS(2);
        if (n->op == OP_DIV) NEED(t[1]->lo > 0 || t[1]->hi < 0, "divisor range contains 0");
        int64_t xs[2] = {t[0]->lo, t[0]->hi}, ys[2] = {t[1]->lo, t[1]->hi};
        for (int u = 0; u < 4; u++) {
            i128 v = n->op == OP_MUL ? (i128)xs[u & 1] * ys[u >> 1] : fdiv(xs[u & 1], ys[u >> 1]);
            if (!u || v < lo) lo = v;
            if (!u || v > hi) hi = v;
        }
        break;
    }
    case OP_MOD:
        INTS(2);
        NEED(t[1]->lo > 0 || t[1]->hi < 0, "divisor range contains 0");
        if (t[1]->lo > 0) {
            if (t[0]->lo >= 0 && t[0]->hi < t[1]->lo) { lo = t[0]->lo; hi = t[0]->hi; }
            else { lo = 0; hi = t[1]->hi - 1; }
        } else { lo = t[1]->lo + 1; hi = 0; }
        break;
    case OP_MIN: INTS(2);
        lo = t[0]->lo < t[1]->lo ? t[0]->lo : t[1]->lo; hi = t[0]->hi < t[1]->hi ? t[0]->hi : t[1]->hi; break;
    case OP_MAX: INTS(2);
        lo = t[0]->lo > t[1]->lo ? t[0]->lo : t[1]->lo; hi = t[0]->hi > t[1]->hi ? t[0]->hi : t[1]->hi; break;
    case OP_NEG: INTS(1); lo = -(i128)t[0]->hi; hi = -(i128)t[0]->lo; break;
    case OP_ABS: INTS(1);
        if (t[0]->lo >= 0) { lo = t[0]->lo; hi = t[0]->hi; }
        else if (t[0]->hi <= 0) { lo = -(i128)t[0]->hi; hi = -(i128)t[0]->lo; }
        else { lo = 0; hi = -(i128)t[0]->lo > t[0]->hi ? -(i128)t[0]->lo : t[0]->hi; }
        break;
    case OP_EQ: case OP_NE:
        NEED(t[0]->kind == t[1]->kind && (t[0]->kind == T_INT || ty_eq(t[0], t[1])), "incomparable types");
        kind = T_BOOL; break;
    case OP_LT: case OP_LE: INTS(2); kind = T_BOOL; break;
    case OP_AND: case OP_OR: case OP_XOR:
        NEED(t[0]->kind == T_BOOL && t[1]->kind == T_BOOL, "operands must be Bool");
        kind = T_BOOL; break;
    case OP_NOT: NEED(t[0]->kind == T_BOOL, "operand must be Bool"); kind = T_BOOL; break;
    case OP_MADD: case OP_MSUB: case OP_MMUL:
        NEED(t[0]->kind == T_MOD && ty_eq(t[0], t[1]), "operands must share a Mod type");
        kind = T_MOD; lo = t[0]->lo; hi = t[0]->hi; break;
    case OP_MNEG: NEED(t[0]->kind == T_MOD, "operand must be Mod"); kind = T_MOD; lo = 0; hi = t[0]->hi; break;
    case OP_VAL: NEED(t[0]->kind == T_MOD || t[0]->kind == T_ENUM, "val of non-Mod");
        lo = t[0]->lo; hi = t[0]->hi; break;
    case OP_MUX:
        NEED(t[0]->kind == T_BOOL, "mux condition must be Bool");
        if (t[1]->kind == T_INT && t[2]->kind == T_INT) {
            lo = t[1]->lo < t[2]->lo ? t[1]->lo : t[2]->lo;
            hi = t[1]->hi > t[2]->hi ? t[1]->hi : t[2]->hi;
        } else {
            NEED(ty_eq(t[1], t[2]), "mux branches differ");
            if (!ty_sub(t[1], &n->ty)) { bad = "mux type"; goto fail; }
            return;
        }
        break;
    case OP_WRAP:
        NEED(n->ty.kind == T_INT || n->ty.kind == T_MOD, "wrap target");
        if (t[0]->kind == T_MOD)
            NEED(n->ty.kind == T_MOD && (t[0]->hi + 1) % (n->ty.hi + 1) == 0, "wrap of Mod needs a dividing modulus");
        else NEED(t[0]->kind == T_INT, "wrap operand");
        return;
    case OP_SAT: NEED(t[0]->kind == T_INT && n->ty.kind == T_INT, "sat is Int->Int"); return;
    case OP_NARROW:
        NEED(t[0]->kind == T_INT && n->ty.kind == T_INT && t[1]->kind == T_BOOL, "narrow is Int,Bool->Int");
        return;
    default: bad = "unexpected operator"; goto fail;
    }
    if (kind == T_BOOL) { NEED(n->ty.kind == T_BOOL, "result must be Bool"); return; }
    NEED(n->ty.kind == kind, "result kind mismatch");
    NEED(n->ty.lo <= lo && hi <= n->ty.hi, "declared range is narrower than the operator's range");
    return;
fail:;
    char buf[160];
    snprintf(buf, sizeof buf, "%s %%%d (%s)", p->name, i, OPNAME[n->op]);
    die("%s: %s", buf, bad);
#undef NEED
#undef INTS
}

/* --------------------------------------------------------------- the system */
typedef struct {
    Proc *p;
    char *name;
    int idx;
    int64_t *v;           /* node-major values: v[node*L + lane] */
    int64_t *bank[2];     /* register banks: bank[b][reg*L + lane] */
    int *src_kind, *src_a, *src_b;   /* per input: 0 = system input a; 1 = inst a, reg b */
    int nsysout, *sysout_k, *sysout_node;
    uint64_t csum;
    long ops_per_tick;
} Inst;

typedef struct {
    int nproc; Proc **procs;
    int nin; char **in_name; Ty *in_ty;
    int ninst; Inst *inst;
    int nout; char **out_name; int *out_inst; char **out_port;
    /* run parameters */
    int L, threads, check_types;
    int64_t ticks, trace;
    uint64_t seed;
    uint64_t *stim_inner;  /* [nin][L] */
    int64_t *tracebuf;     /* [trace][nout] */
    /* failure reporting */
    _Atomic int64_t fail_tick;
    pthread_mutex_t fail_mu;
    char fail_msg[256];
} Sys;

static Proc *find_proc(Sys *S, const char *name) {
    for (int i = 0; i < S->nproc; i++)
        if (!strcmp(S->procs[i]->name, name)) return S->procs[i];
    die("unknown process %s%s", name, 0);
    return 0;
}
static int find_inst(Sys *S, const char *name) {
    for (int i = 0; i < S->ninst; i++)
        if (!strcmp(S->inst[i].name, name)) return i;
    die("unknown instance %s%s", name, 0);
    return -1;
}
static int proc_out(Proc *p, const char *port) {
    for (int i = 0; i < p->nout; i++)
        if (!strcmp(p->out_name[i], port)) return p->out_node[i];
    die("process has no output %s%s", port, 0);
    return -1;
}

#define PUSH(arr, cnt, val) do { arr = xrealloc(arr, sizeof(*arr) * ((cnt) + 1)); arr[cnt] = (val); } while (0)

static int ref(const char *tok, Proc *p) {
    if (tok[0] != '%') die("expected %%id, got '%s'%s", tok, 0);
    int i = (int)parse_i64(tok + 1);
    if (i < 0 || i >= p->n) die("bad node reference %s%s", tok, 0);
    return i;
}

static void load(Sys *S, const char *path) {
    FILE *f = fopen(path, "r");
    if (!f) die("cannot open %s%s", path, 0);
    char line[1 << 16];
    Proc *p = 0;
    int in_sys = 0, header = 0, nbind = 0;
    char *tok[64];
    g_line = 0;
    while (fgets(line, sizeof line, f)) {
        g_line++;
        char *hash = strchr(line, '#');
        if (hash) *hash = 0;
        int nt = 0;
        for (char *s = strtok(line, " \t\r\n"); s && nt < 64; s = strtok(0, " \t\r\n")) tok[nt++] = strdup(s);
        if (!nt) continue;
        if (!header) {
            if (nt != 2 || strcmp(tok[0], "strachey") || strcmp(tok[1], "1")) die("not a strachey 1 graph%s%s", 0, 0);
            header = 1;
            continue;
        }
        if (!strcmp(tok[0], "proc")) {
            p = xcalloc(1, sizeof(Proc));
            p->name = tok[1];
            PUSH(S->procs, S->nproc, p); S->nproc++;
        } else if (!strcmp(tok[0], "system")) {
            in_sys = 1;
        } else if (!strcmp(tok[0], "end")) {
            p = 0; in_sys = 0;
        } else if (p) {
            if (tok[0][0] == '%') {
                if (nt < 4 || strcmp(tok[1], "=")) die("bad node line%s%s", 0, 0);
                if ((int)parse_i64(tok[0] + 1) != p->n) die("node ids must be dense and ordered%s%s", 0, 0);
                Node n = {0};
                n.op = -1;
                for (int o = 0; o < OP_COUNT; o++) if (!strcmp(tok[2], OPNAME[o])) n.op = o;
                if (n.op < 0) die("unknown operator %s%s", tok[2], 0);
                n.ty = parse_ty(tok[3]);
                if (n.op == OP_INPUT || n.op == OP_REG) {
                    if (p->n != p->nin + p->nreg) die("inputs and registers must come first%s%s", 0, 0);
                    n.name = tok[4];
                    if (n.op == OP_REG) n.value = parse_i64(tok[5]);
                } else if (n.op == OP_CONST) {
                    n.value = parse_i64(tok[4]);
                } else {
                    if (nt != 4 + arity(n.op)) die("wrong operand count for %s%s", OPNAME[n.op], 0);
                    for (int k = 0; k < arity(n.op); k++) {
                        n.a[k] = (int)parse_i64(tok[4 + k] + 1);
                        if (tok[4 + k][0] != '%' || n.a[k] < 0 || n.a[k] >= p->n)
                            die("operand %s is not an earlier node (combinational cycle?)%s", tok[4 + k], 0);
                    }
                }
                if ((n.op == OP_CONST || n.op == OP_REG) && (n.value < n.ty.lo || n.value > n.ty.hi))
                    die("constant out of its type%s%s", 0, 0);
                if (p->n == p->cap) { p->cap = p->cap ? 2 * p->cap : 64; p->nodes = xrealloc(p->nodes, p->cap * sizeof(Node)); }
                p->nodes[p->n++] = n;
                if (n.op == OP_INPUT) { PUSH(p->in_node, p->nin, p->n - 1); PUSH(p->in_name, p->nin, n.name); p->nin++; }
                if (n.op == OP_REG) {
                    PUSH(p->reg_node, p->nreg, p->n - 1); PUSH(p->reg_name, p->nreg, n.name);
                    PUSH(p->reg_next, p->nreg, p->n - 1);   /* default: hold */
                    p->nreg++;
                }
                if (n.op > OP_CONST) { verify_node(p, p->n - 1); PUSH(p->tape, p->ntape, p->n - 1); p->ntape++; }
            } else if (!strcmp(tok[0], "next")) {
                int r = ref(tok[1], p), e = ref(tok[2], p), k;
                for (k = 0; k < p->nreg && p->reg_node[k] != r; k++);
                if (k == p->nreg) die("next of a non-register%s%s", 0, 0);
                if (!ty_sub(&p->nodes[e].ty, &p->nodes[r].ty)) die("next value does not fit register %s%s", p->reg_name[k], 0);
                p->reg_next[k] = e;
            } else if (!strcmp(tok[0], "out")) {
                PUSH(p->out_name, p->nout, tok[1]); PUSH(p->out_node, p->nout, ref(tok[2], p)); p->nout++;
            } else if (!strcmp(tok[0], "assert")) {
                int e = ref(tok[2], p);
                if (p->nodes[e].ty.kind != T_BOOL) die("assert is not Bool%s%s", 0, 0);
                PUSH(p->assert_name, p->nassert, tok[1]); PUSH(p->assert_node, p->nassert, e); p->nassert++;
            } else if (!strcmp(tok[0], "assume")) {
                /* assumptions constrain verification only; simulation ignores them */
            } else die("bad process line '%s'%s", tok[0], 0);
        } else if (in_sys) {
            if (!strcmp(tok[0], "input")) {
                PUSH(S->in_name, S->nin, tok[1]); PUSH(S->in_ty, S->nin, parse_ty(tok[2])); S->nin++;
            } else if (!strcmp(tok[0], "inst")) {
                Inst I = {0};
                I.name = tok[1]; I.p = find_proc(S, tok[2]); I.idx = S->ninst;
                I.src_kind = xcalloc(I.p->nin, sizeof(int));
                I.src_a = xcalloc(I.p->nin, sizeof(int));
                I.src_b = xcalloc(I.p->nin, sizeof(int));
                for (int j = 0; j < I.p->nin; j++) I.src_kind[j] = -1;
                PUSH(S->inst, S->ninst, I); S->ninst++;
            } else if (!strcmp(tok[0], "bind")) {
                Inst *I = &S->inst[find_inst(S, tok[1])];
                int j;
                for (j = 0; j < I->p->nin && strcmp(I->p->in_name[j], tok[2]); j++);
                if (j == I->p->nin) die("no input %s%s", tok[2], 0);
                Ty *want = &I->p->nodes[I->p->in_node[j]].ty, *got;
                if (!strcmp(tok[3], "in")) {
                    int k;
                    for (k = 0; k < S->nin && strcmp(S->in_name[k], tok[4]); k++);
                    if (k == S->nin) die("no system input %s%s", tok[4], 0);
                    I->src_kind[j] = 0; I->src_a[j] = k; got = &S->in_ty[k];
                } else {
                    int si = find_inst(S, tok[4]);
                    Proc *sp = S->inst[si].p;
                    int node = proc_out(sp, tok[5]), r;
                    for (r = 0; r < sp->nreg && sp->reg_node[r] != node; r++);
                    if (r == sp->nreg)
                        die("%s reads a non-registered output (%s): processes may only "
                            "communicate through registers", tok[1], tok[5]);
                    I->src_kind[j] = 1; I->src_a[j] = si; I->src_b[j] = r; got = &sp->nodes[node].ty;
                }
                if (!ty_sub(got, want)) die("binding type mismatch at %s.%s", tok[1], tok[2]);
                nbind++;
            } else if (!strcmp(tok[0], "out")) {
                PUSH(S->out_name, S->nout, tok[1]); PUSH(S->out_inst, S->nout, find_inst(S, tok[2]));
                PUSH(S->out_port, S->nout, tok[3]); S->nout++;
            } else die("bad system line '%s'%s", tok[0], 0);
        } else die("line outside proc/system%s%s", 0, 0);
    }
    fclose(f);
    g_line = 0;
    if (!S->ninst) die("no system / instances%s%s", 0, 0);
    for (int i = 0; i < S->ninst; i++)
        for (int j = 0; j < S->inst[i].p->nin; j++)
            if (S->inst[i].src_kind[j] < 0) die("%s.%s is unconnected", S->inst[i].name, S->inst[i].p->in_name[j]);
    for (int k = 0; k < S->nout; k++) {
        Inst *I = &S->inst[S->out_inst[k]];
        PUSH(I->sysout_k, I->nsysout, k);
        PUSH(I->sysout_node, I->nsysout, proc_out(I->p, S->out_port[k]));
        I->nsysout++;
    }
}

/* ------------------------------------------------------- stimulus & hashing */
static inline uint64_t sm64(uint64_t x) {
    x += 0x9E3779B97F4A7C15ULL;
    uint64_t z = x;
    z = (z ^ (z >> 30)) * 0xBF58476D1CE4E5B9ULL;
    z = (z ^ (z >> 27)) * 0x94D049BB133111EBULL;
    return z ^ (z >> 31);
}

static void fail(Sys *S, int64_t t, const char *msg) {
    pthread_mutex_lock(&S->fail_mu);
    if (t < atomic_load(&S->fail_tick)) {
        atomic_store(&S->fail_tick, t);
        snprintf(S->fail_msg, sizeof S->fail_msg, "%s", msg);
    }
    pthread_mutex_unlock(&S->fail_mu);
}

/* -------------------------------------------------------------- execution */
static void step(Sys *S, Inst *I, int64_t t) {
    Proc *p = I->p;
    const int L = S->L;
    int64_t *restrict V = I->v;
    int rb = t & 1, wb = rb ^ 1;

    for (int j = 0; j < p->nin; j++) {
        int64_t *d = V + (size_t)p->in_node[j] * L;
        if (I->src_kind[j] == 0) {
            int k = I->src_a[j];
            Ty *ty = &S->in_ty[k];
            uint64_t span = (uint64_t)(ty->hi - ty->lo) + 1;
            uint64_t *inner = S->stim_inner + (size_t)k * L;
            for (int l = 0; l < L; l++)
                d[l] = ty->lo + (int64_t)(sm64(S->seed ^ sm64((uint64_t)t ^ inner[l])) % span);
        } else {
            Inst *src = &S->inst[I->src_a[j]];
            memcpy(d, src->bank[rb] + (size_t)I->src_b[j] * L, L * sizeof(int64_t));
        }
    }
    for (int r = 0; r < p->nreg; r++)
        memcpy(V + (size_t)p->reg_node[r] * L, I->bank[rb] + (size_t)r * L, L * sizeof(int64_t));

    for (int k = 0; k < p->ntape; k++) {
        int i = p->tape[k];
        const Node *n = &p->nodes[i];
        int64_t *restrict d = V + (size_t)i * L;
        const int64_t *x = V + (size_t)n->a[0] * L, *y = V + (size_t)n->a[1] * L, *z = V + (size_t)n->a[2] * L;
        const int64_t lo = n->ty.lo, hi = n->ty.hi, m = hi + 1;
        int l;
        switch (n->op) {
        case OP_ADD:  for (l = 0; l < L; l++) d[l] = x[l] + y[l]; break;
        case OP_SUB:  for (l = 0; l < L; l++) d[l] = x[l] - y[l]; break;
        case OP_MUL:  for (l = 0; l < L; l++) d[l] = x[l] * y[l]; break;
        case OP_NEG:  for (l = 0; l < L; l++) d[l] = -x[l]; break;
        case OP_ABS:  for (l = 0; l < L; l++) d[l] = x[l] < 0 ? -x[l] : x[l]; break;
        case OP_DIV:  for (l = 0; l < L; l++) d[l] = fdiv(x[l], y[l]); break;
        case OP_MOD:  for (l = 0; l < L; l++) d[l] = fmodl64(x[l], y[l]); break;
        case OP_MIN:  for (l = 0; l < L; l++) d[l] = x[l] < y[l] ? x[l] : y[l]; break;
        case OP_MAX:  for (l = 0; l < L; l++) d[l] = x[l] > y[l] ? x[l] : y[l]; break;
        case OP_EQ:   for (l = 0; l < L; l++) d[l] = x[l] == y[l]; break;
        case OP_NE:   for (l = 0; l < L; l++) d[l] = x[l] != y[l]; break;
        case OP_LT:   for (l = 0; l < L; l++) d[l] = x[l] < y[l]; break;
        case OP_LE:   for (l = 0; l < L; l++) d[l] = x[l] <= y[l]; break;
        case OP_AND:  for (l = 0; l < L; l++) d[l] = x[l] & y[l]; break;
        case OP_OR:   for (l = 0; l < L; l++) d[l] = x[l] | y[l]; break;
        case OP_XOR:  for (l = 0; l < L; l++) d[l] = x[l] ^ y[l]; break;
        case OP_NOT:  for (l = 0; l < L; l++) d[l] = 1 - x[l]; break;
        case OP_VAL:  memcpy(d, x, L * sizeof(int64_t)); break;
        case OP_MUX:  for (l = 0; l < L; l++) d[l] = x[l] ? y[l] : z[l]; break;
        case OP_MADD: for (l = 0; l < L; l++) { int64_t s = x[l] + y[l]; d[l] = s >= m ? s - m : s; } break;
        case OP_MSUB: for (l = 0; l < L; l++) { int64_t s = x[l] - y[l]; d[l] = s < 0 ? s + m : s; } break;
        case OP_MNEG: for (l = 0; l < L; l++) d[l] = x[l] ? m - x[l] : 0; break;
        case OP_MMUL:
            if (m <= ((int64_t)1 << 31)) for (l = 0; l < L; l++) d[l] = (x[l] * y[l]) % m;
            else for (l = 0; l < L; l++) d[l] = (int64_t)(((i128)x[l] * y[l]) % m);
            break;
        case OP_WRAP:
            if (n->ty.kind == T_MOD) for (l = 0; l < L; l++) d[l] = fmodl64(x[l], m);
            else for (l = 0; l < L; l++) d[l] = lo + fmodl64(x[l] - lo, hi - lo + 1);
            break;
        case OP_SAT:  for (l = 0; l < L; l++) d[l] = x[l] < lo ? lo : x[l] > hi ? hi : x[l]; break;
        case OP_NARROW:
            for (l = 0; l < L; l++) {
                int64_t v = x[l];
                if (v < lo || v > hi) {
                    if (y[l]) {
                        char msg[200];
                        snprintf(msg, sizeof msg, "narrow obligation %s %%%d: value %lld outside [%lld,%lld] "
                                 "at tick %lld, lane %d", I->name, i, (long long)v, (long long)lo,
                                 (long long)hi, (long long)t, l);
                        fail(S, t, msg);
                    }
                    v = v < lo ? lo : hi;
                }
                d[l] = v;
            }
            break;
        }
        if (S->check_types)
            for (l = 0; l < L; l++)
                if (d[l] < lo || d[l] > hi) {
                    char msg[200];
                    snprintf(msg, sizeof msg, "INTERNAL: %s %%%d = %lld outside its type", I->name, i, (long long)d[l]);
                    fail(S, t, msg);
                }
    }
    for (int a = 0; a < p->nassert; a++) {
        const int64_t *c = V + (size_t)p->assert_node[a] * L;
        for (int l = 0; l < L; l++)
            if (!c[l]) {
                char msg[200];
                snprintf(msg, sizeof msg, "assert %s.%s failed at tick %lld, lane %d", I->name,
                         p->assert_name[a], (long long)t, l);
                fail(S, t, msg);
                break;
            }
    }
    for (int r = 0; r < p->nreg; r++)
        memcpy(I->bank[wb] + (size_t)r * L, V + (size_t)p->reg_next[r] * L, L * sizeof(int64_t));
    for (int o = 0; o < I->nsysout; o++) {
        int k = I->sysout_k[o];
        const int64_t *v = V + (size_t)I->sysout_node[o] * L;
        for (int l = 0; l < L; l++)
            I->csum += sm64((uint64_t)v[l] ^ sm64((uint64_t)t ^ sm64((uint64_t)k ^ sm64((uint64_t)l ^ 0x5157))));
        if (t < S->trace) S->tracebuf[t * S->nout + k] = v[0];
    }
}

/* sense-reversing spin barrier: one per tick */
typedef struct { _Atomic int count; _Atomic int sense; int n; } Barrier;
static void barrier_wait(Barrier *b, int *local) {
    int s = !*local;
    *local = s;
    if (atomic_fetch_add(&b->count, 1) == b->n - 1) {
        atomic_store(&b->count, 0);
        atomic_store(&b->sense, s);
    } else {
        int spins = 0;
        while (atomic_load(&b->sense) != s) {
            if (++spins > 2000) sched_yield();
#if defined(__x86_64__) || defined(__i386__)
            else __builtin_ia32_pause();
#endif
        }
    }
}

typedef struct { Sys *S; Barrier *bar; int nmine; int *mine; int64_t done; } Worker;

static void *worker(void *arg) {
    Worker *w = arg;
    Sys *S = w->S;
    int sense = 0;
    int64_t t;
    for (t = 0; t < S->ticks; t++) {
        for (int k = 0; k < w->nmine; k++) step(S, &S->inst[w->mine[k]], t);
        if (w->bar->n > 1) barrier_wait(w->bar, &sense);
        if (atomic_load(&S->fail_tick) <= t) { t++; break; }
    }
    w->done = t;
    return 0;
}

static void print_val(Ty *ty, int64_t v) {
    if (ty->kind == T_BOOL) printf("%s", v ? "true" : "false");
    else if (ty->kind == T_ENUM) printf("%s.%s", ty->ename, ty->members[v]);
    else printf("%lld", (long long)v);
}

static void usage(void) {
    fprintf(stderr,
            "usage: stracheyrun design.sg [--ticks N] [--lanes L] [--seed S] [-j THREADS]\n"
            "                         [--trace K] [--check-types]\n");
    exit(2);
}

int main(int argc, char **argv) {
    Sys *S = xcalloc(1, sizeof(Sys));
    const char *path = 0;
    S->ticks = 1000; S->L = 1; S->seed = 1; S->threads = 1;
    for (int i = 1; i < argc; i++) {
        const char *a = argv[i];
        if (!strcmp(a, "--ticks") && i + 1 < argc) S->ticks = parse_i64(argv[++i]);
        else if (!strcmp(a, "--lanes") && i + 1 < argc) S->L = (int)parse_i64(argv[++i]);
        else if (!strcmp(a, "--seed") && i + 1 < argc) S->seed = (uint64_t)parse_i64(argv[++i]);
        else if (!strcmp(a, "-j") && i + 1 < argc) S->threads = (int)parse_i64(argv[++i]);
        else if (!strcmp(a, "--trace") && i + 1 < argc) S->trace = parse_i64(argv[++i]);
        else if (!strcmp(a, "--check-types")) S->check_types = 1;
        else if (a[0] == '-') usage();
        else path = a;
    }
    if (!path || S->L < 1 || S->threads < 1 || S->ticks < 0) usage();
    load(S, path);
    if (S->trace > S->ticks) S->trace = S->ticks;
    const int L = S->L;

    /* allocate per-instance state; constants are written once */
    long total_ops = 0;
    for (int i = 0; i < S->ninst; i++) {
        Inst *I = &S->inst[i];
        Proc *p = I->p;
        I->v = aligned_alloc(64, ((size_t)p->n * L * sizeof(int64_t) + 63) / 64 * 64);
        memset(I->v, 0, (size_t)p->n * L * sizeof(int64_t));
        for (int b = 0; b < 2; b++) I->bank[b] = xcalloc((size_t)p->nreg * L, sizeof(int64_t));
        for (int k = 0; k < p->n; k++)
            if (p->nodes[k].op == OP_CONST)
                for (int l = 0; l < L; l++) I->v[(size_t)k * L + l] = p->nodes[k].value;
        for (int r = 0; r < p->nreg; r++)
            for (int l = 0; l < L; l++) I->bank[0][(size_t)r * L + l] = p->nodes[p->reg_node[r]].value;
        I->ops_per_tick = p->ntape;
        total_ops += p->ntape;
    }
    S->stim_inner = xcalloc((size_t)S->nin * L, sizeof(uint64_t));
    for (int k = 0; k < S->nin; k++)
        for (int l = 0; l < L; l++) S->stim_inner[(size_t)k * L + l] = sm64((uint64_t)k ^ sm64((uint64_t)l));
    S->tracebuf = xcalloc((size_t)(S->trace ? S->trace : 1) * (S->nout ? S->nout : 1), sizeof(int64_t));
    atomic_store(&S->fail_tick, INT64_MAX);
    pthread_mutex_init(&S->fail_mu, 0);

    /* static partition: greedy, largest instance to least-loaded thread */
    int T = S->threads > S->ninst ? S->ninst : S->threads;
    Worker *W = xcalloc(T, sizeof(Worker));
    long *load_ = xcalloc(T, sizeof(long));
    int *order = xcalloc(S->ninst, sizeof(int));
    for (int i = 0; i < S->ninst; i++) order[i] = i;
    for (int i = 0; i < S->ninst; i++)
        for (int j = i + 1; j < S->ninst; j++)
            if (S->inst[order[j]].ops_per_tick > S->inst[order[i]].ops_per_tick) { int x = order[i]; order[i] = order[j]; order[j] = x; }
    for (int i = 0; i < S->ninst; i++) {
        int best = 0;
        for (int w = 1; w < T; w++) if (load_[w] < load_[best]) best = w;
        PUSH(W[best].mine, W[best].nmine, order[i]); W[best].nmine++;
        load_[best] += S->inst[order[i]].ops_per_tick + 4;
    }
    Barrier bar = {0, 0, T};
    for (int w = 0; w < T; w++) { W[w].S = S; W[w].bar = &bar; }

    struct timespec t0, t1;
    clock_gettime(CLOCK_MONOTONIC, &t0);
    pthread_t *th = xcalloc(T, sizeof(pthread_t));
    for (int w = 1; w < T; w++) pthread_create(&th[w], 0, worker, &W[w]);
    worker(&W[0]);
    for (int w = 1; w < T; w++) pthread_join(th[w], 0);
    clock_gettime(CLOCK_MONOTONIC, &t1);
    double secs = (t1.tv_sec - t0.tv_sec) + 1e-9 * (t1.tv_nsec - t0.tv_nsec);

    for (int64_t t = 0; t < S->trace && t < W[0].done; t++) {
        printf("t=%-5lld", (long long)t);
        for (int k = 0; k < S->nout; k++) {
            Inst *I = &S->inst[S->out_inst[k]];
            printf(" %s=", S->out_name[k]);
            print_val(&I->p->nodes[proc_out(I->p, S->out_port[k])].ty, S->tracebuf[t * S->nout + k]);
        }
        printf("\n");
    }
    if (atomic_load(&S->fail_tick) != INT64_MAX) {
        printf("FAIL: %s\n", S->fail_msg);
        return 1;
    }
    uint64_t csum = 0;
    for (int i = 0; i < S->ninst; i++) csum += S->inst[i].csum;
    double cyc = (double)S->ticks * L;
    printf("checksum %016llx  ticks=%lld lanes=%d seed=%llu  threads=%d instances=%d ops/tick=%ld\n",
           (unsigned long long)csum, (long long)S->ticks, L, (unsigned long long)S->seed, T, S->ninst, total_ops);
    printf("time %.3fs  %.3g design-cycles/s  %.3g node-evals/s\n", secs, cyc / secs, cyc * total_ops / secs);
    return 0;
}
