#include "engine.h"
#include "lib.h"

int engine_probe(EngineInfo *e) {
    e->magic = er(R_MAGIC);
    if (e->magic != ENGINE_MAGIC) return 0;
    e->ncores = er(R_NCORES);
    u64 w = er(R_WIDTHS), w2 = er(R_WIDTHS2);
    e->type_bits = w & 0xff; e->job_bits = (w >> 8) & 0xff; e->state_bits = (w >> 16) & 0xff;
    e->out_bits = (w >> 24) & 0xff; e->heap_bits = (w >> 32) & 0xff; e->arg_bits = (w >> 40) & 0xff;
    e->io_bits = (w >> 48) & 0xff;
    e->code_bits = w2 & 0xff; e->root_bits = (w2 >> 8) & 0xff;
    return 1;
}

static const char *fit_what;
static int fits(u64 n, u32 bits, const char *what) {
    if (n > (1ull << bits)) { fit_what = what; return 0; }
    return 1;
}
#define FIT(n, bits, what) do { if (!fits((n), (bits), (what))) return fit_what; } while (0)

static u32 tsize(const Image *im, u32 u) { return im->templ[im->procs[im->insts[u].proc].step].nlocals; }

const char *engine_load(const EngineInfo *E, const Image *im, u32 *core_of, u32 *sbase, u32 *mbase, u32 *nstate_out) {
    const u32 N = im->ninst, P = (u32)E->ncores;
    if (P == 0 || P > 64) return "engine reports no cores";

    // ---- placement: largest templates first (stable), onto the least-loaded core
    u32 *order = arena_alloc(N * 4 + 4);
    u32 load[64];
    if (!order) return "out of memory";
    for (u32 u = 0; u < N; ++u) order[u] = u;
    for (u32 i = 1; i < N; ++i) {                      // stable insertion sort, descending size
        u32 x = order[i], j = i;
        while (j > 0 && tsize(im, order[j - 1]) < tsize(im, x)) { order[j] = order[j - 1]; --j; }
        order[j] = x;
    }
    for (u32 c = 0; c < P; ++c) load[c] = 0;
    for (u32 i = 0; i < N; ++i) {
        u32 u = order[i], c = 0;
        for (u32 k = 1; k < P; ++k) if (load[k] < load[c]) c = k;
        core_of[u] = c;
        load[c] += tsize(im, u);
    }

    // ---- types
    FIT(im->ntypes, E->type_bits, "types");
    for (u32 t = 0; t < im->ntypes; ++t) {
        ew(A_TYPE + 2 * t, (u64)im->types[t].lo);
        ew(A_TYPE + 2 * t + 1, (u64)im->types[t].hi);
    }
    // ---- templates: spine nodes into CODE, the root tuple into ROOT
    FIT(im->ntempl, E->type_bits, "templates");
    // the table pool (image 0.3) goes into ROOT after every root tuple; a tbl node's offset is
    // relocated to it as the code is written
    u64 tbase = 0;
    for (u32 t = 0; t < im->ntempl; ++t) tbase += im->templ[t].locals[im->templ[t].root].natoms - 1;
    FIT(tbase + im->ntw, E->root_bits, "root atoms and table words");
    for (u32 k = 0; k < im->ntw; ++k) ew(A_ROOT + (u32)(tbase + k), (u64)im->tab_words[k]);
    u64 cbase = 0, rbase = 0;
    for (u32 t = 0; t < im->ntempl; ++t) {
        const Template *tp = &im->templ[t];
        const Node *root = &tp->locals[tp->root];
        FIT(tp->nlocals, E->heap_bits, "template locals");
        FIT(root->natoms - 1, 12, "root tuple");
        FIT(cbase + tp->nlocals, E->code_bits, "code nodes");
        FIT(rbase + root->natoms - 1, E->root_bits, "root atoms");
        for (u32 j = 0; j < tp->nlocals; ++j) {
            if (j == tp->root) { ew(A_CODE + (u32)(4 * (cbase + j)), 0); continue; }   // zero head: passed over
            const Node *nd = &tp->locals[j];
            const int tbl = atom_tag(nd->atoms[0]) == T_PRI && pri_op(nd->atoms[0]) == OP_TBL;
            for (u32 w = 0; w < 4; ++w) {
                u64 a = w < nd->natoms ? nd->atoms[w] : 0;
                if (tbl && w == 1) a = (u64)((i64)tbase + atom_int(a)) & ((1ull << 60) - 1);   // INT atom
                ew(A_CODE + (u32)(4 * (cbase + j) + w), a);
            }
        }
        for (u32 k = 1; k < root->natoms; ++k) ew(A_ROOT + (u32)(rbase + k - 1), root->atoms[k]);
        ew(A_TDESC + t, cbase | ((u64)tp->nlocals << 20) | (rbase << 32) | ((u64)(root->natoms - 1) << 52));
        cbase += tp->nlocals;
        rbase += root->natoms - 1;
    }
    // ---- state vector: system inputs first, then each instance's registers
    const u32 nin = im->ninputs;
    FIT(nin, E->io_bits, "system inputs");
    FIT(im->nout, E->io_bits, "system outputs");
    u32 *obase = arena_alloc(N * 4 + 4);
    if (!obase) return "out of memory";
    u32 s = nin, o = 0;
    for (u32 u = 0; u < N; ++u) {
        const Proc *p = &im->procs[im->insts[u].proc];
        sbase[u] = s;
        obase[u] = o;
        for (u32 r = 0; r < p->nreg; ++r) {
            ew(A_INIT + s + r, (u64)p->init[r]);
            ew(A_OWN + s + r, core_of[u]);
        }
        s += p->nreg;
        o += p->nout;
    }
    // memory areas, after all the registers: the owner core keeps them in its own state copy
    const u32 nstate = s;
    for (u32 u = 0; u < N; ++u) {
        const Proc *p = &im->procs[im->insts[u].proc];
        mbase[u] = s;
        for (u32 w = 0; w < p->mem_words; ++w) {
            ew(A_INIT + s + w, (u64)p->mem_init[w]);
            ew(A_OWN + s + w, core_of[u]);
        }
        s += p->mem_words;
    }
    FIT(s, E->state_bits, "state words (registers and memories)");
    FIT(o, E->out_bits, "output slots");
    for (u32 k = 0; k < nin; ++k) {
        const Type *ty = &im->types[im->input_types[k]];
        ew(A_INPUT + 2 * k, (u64)ty->lo);
        ew(A_INPUT + 2 * k + 1, (u64)(ty->hi - ty->lo) + 1);
    }
    for (u32 k = 0; k < im->nout; ++k) {
        const Output *out = &im->outputs[k];
        ew(A_OUTT + k, (u64)core_of[out->inst] | ((u64)(obase[out->inst] + out->out) << 16));
    }
    // ---- job lists, one per core, instances in increasing order (first failure = lowest instance)
    for (u32 c = 0; c < P; ++c) {
        u32 w = 1, count = 0;
        u32 limit = E->job_bits < 16 ? E->job_bits : 16;
        for (u32 u = 0; u < N; ++u) {
            if (core_of[u] != c) continue;
            const Inst *ir = &im->insts[u];
            const Proc *p = &im->procs[ir->proc];
            const u64 R = p->nreg, I = ir->nin, O = p->nout, A = p->nasrt;
            FIT(R + I, E->arg_bits, "process arguments");
            FIT(w + 3 + R + I, limit, "job words");
            ew(A_JOB + (c << 16) + w++, (u64)p->step | (R << 16) | (I << 32) | (O << 48));
            ew(A_JOB + (c << 16) + w++, (u64)sbase[u] | ((u64)obase[u] << 24) | (A << 48));
            FIT(p->writes, 10, "memory writes");
            ew(A_JOB + (c << 16) + w++, (u64)u | ((u64)mbase[u] << 16) | ((u64)p->writes << 40));
            for (u32 r = 0; r < R; ++r) ew(A_JOB + (c << 16) + w++, sbase[u] + r);
            for (u32 k = 0; k < I; ++k) {
                const Source *src = &ir->inputs[k];
                ew(A_JOB + (c << 16) + w++, src->kind == 0 ? src->a : sbase[src->a] + src->b);
            }
            ++count;
        }
        ew(A_JOB + (c << 16), count);
    }
    ew(R_NSTATE, nstate);
    ew(R_NMEM, s - nstate);
    ew(R_NIN, nin);
    ew(R_NOUT, im->nout);
    *nstate_out = nstate;
    return NULL;
}

void engine_go(u32 ctrl, u64 ticks, u64 lanes, u64 seed, RunResult *r, int *interrupted) {
    memset(r, 0, sizeof *r);
    ew(R_TICKS, ticks);
    ew(R_LANES, lanes);
    ew(R_SEED, seed);
    const u64 red0 = er(R_REDUCTIONS);
    ew(R_CTRL, ctrl);
    u64 st;
    int stopped = 0;
    while (((st = er(R_STATUS)) & 2) == 0) {
        int c = getch_raw_nb();
        if (c == 3 && !stopped) { ew(R_CTRL, CTRL_STOP); stopped = 1; }
        else if (c >= 0 && c != 3) unget_ch(c);
    }
    if (interrupted) *interrupted = stopped;
    r->cycles = er(R_CYCLES);
    r->reductions = er(R_REDUCTIONS) - red0;
    r->ticks_done = er(R_TICK);
    if (st & 4) {
        r->failed = 1;
        r->fail_tick = er(R_FAIL_TICK);
        r->fail_lane = er(R_FAIL_LANE);
        u64 info = er(R_FAIL_INFO);
        r->fail_value = er(R_FAIL_VALUE);
        r->fail_inst = info & 0xffff;
        r->fail_idx = (info >> 16) & 0xffff;
        r->fail_narrow = (info >> 32) & 1;
    } else {
        r->checksum = er(R_CHECKSUM);
    }
}
