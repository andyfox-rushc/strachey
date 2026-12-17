#include "sti.h"
#include "lib.h"

static const char *const op_names[OP_COUNT] = {
    "add", "sub", "mul", "div", "mod", "min", "max", "eq", "ne", "lt", "le", "and", "or", "xor",
    "madd", "msub", "mmul", "narrow", "neg", "abs", "not", "val", "mneg", "wrap", "sat", "mux", "mrd", "tbl"};
int op_arity(u32 op) { return op <= OP_NARROW ? 2 : op <= OP_SAT ? 1 : (op == OP_MRD || op == OP_TBL) ? 2 : 3; }
const char *op_name(u32 op) { return op < OP_COUNT ? op_names[op] : "?"; }

// ------------------------------------------------------------------ reader
// Every read is bounds-checked; the first failure sets `err` and later reads return zeros.

typedef struct { const u8 *b; u32 p, end; const char *err; } Rd;

static int need(Rd *r, u32 n) {
    if (r->err) return 0;
    if (n > r->end - r->p) { r->err = "truncated section"; return 0; }
    return 1;
}
static u32 rd32(Rd *r) {
    if (!need(r, 4)) return 0;
    u32 v = 0;
    for (int i = 0; i < 4; ++i) v |= (u32)r->b[r->p++] << (8 * i);
    return v;
}
static u64 rd64(Rd *r) {
    if (!need(r, 8)) return 0;
    u64 v = 0;
    for (int i = 0; i < 8; ++i) v |= (u64)r->b[r->p++] << (8 * i);
    return v;
}
static u32 count(Rd *r) {
    u32 n = rd32(r);
    if (!r->err && n > r->end - r->p) { r->err = "bad count"; return 0; }
    return n;
}
static void *alloc(Rd *r, u32 n) {
    if (r->err) return NULL;
    void *p = arena_alloc(n ? n : 1);
    if (!p) r->err = "image too large for the monitor's memory";
    return p;
}
static const char *str(Rd *r) {
    u32 n = count(r);
    if (!need(r, n)) return "";
    char *s = alloc(r, n + 1);
    if (!s) return "";
    memcpy(s, r->b + r->p, n);
    s[n] = 0;
    r->p += n;
    return s;
}
static const char **strs(Rd *r, u32 *n) {
    *n = count(r);
    const char **v = alloc(r, *n * sizeof(char *));
    for (u32 i = 0; v && i < *n; ++i) v[i] = str(r);
    return v;
}
static u32 *u32s(Rd *r, u32 *n) {
    *n = count(r);
    u32 *v = alloc(r, *n * 4);
    for (u32 i = 0; v && i < *n; ++i) v[i] = rd32(r);
    return v;
}

#define TAG4(a, b, c, d) ((u32)(a) | (u32)(b) << 8 | (u32)(c) << 16 | (u32)(d) << 24)

// ------------------------------------------------------------------ verify (image.cpp verify)

// an operand's value range (verify: memory addresses and written values)
static int range_of(const Image *im, const Proc *p, const Template *tp, u64 a, i64 *lo, i64 *hi) {
    u32 t;
    switch (atom_tag(a)) {
    case T_INT: *lo = *hi = atom_int(a); return 1;
    case T_ARG: {
        u64 i = atom_payload(a);
        if (i < p->nreg) t = p->reg_types[i];
        else if (i < p->nreg + p->nin) t = p->in_types[i - p->nreg];
        else return 0;
        break;
    }
    case T_LOC: {
        u64 j = atom_payload(a);
        if (j >= tp->nlocals || atom_tag(tp->locals[j].atoms[0]) != T_PRI) return 0;
        t = pri_type(tp->locals[j].atoms[0]);
        break;
    }
    default: return 0;
    }
    if (t >= im->ntypes) return 0;
    *lo = im->types[t].lo; *hi = im->types[t].hi;
    return 1;
}

// the memory an mrd or a write names (its offset), if the address stays inside it; else -1
static int memory_at(const Image *im, const Proc *p, const Template *tp, u64 off, u64 addr) {
    i64 lo, hi;
    if (atom_tag(off) != T_INT || !range_of(im, p, tp, addr, &lo, &hi)) return -1;
    for (u32 k = 0; k < p->nmem; ++k)
        if (atom_int(off) == (i64)p->mem_off[k]) return lo >= 0 && lo <= hi && hi < (i64)p->mem_sizes[k] ? (int)k : -1;
    return -1;
}

static const char *verify(const Image *im) {
    const i64 wmin = -(1ll << 59), wmax = (1ll << 59) - 1;
    for (u32 t = 0; t < im->ntypes; ++t) {
        const Type *ty = &im->types[t];
        if (!(ty->lo >= wmin && ty->hi <= wmax && ty->lo <= ty->hi)) return "type outside the engine word";
    }
    for (u32 t = 0; t < im->ntempl; ++t) {
        const Template *tp = &im->templ[t];
        if (tp->root >= tp->nlocals) return "template: bad root";
        for (u32 j = 0; j < tp->nlocals; ++j) {
            const Node *n = &tp->locals[j];
            if (!n->natoms) return "template: empty node";
            u64 h = n->atoms[0];
            if (atom_tag(h) == T_PRI) {
                if (pri_type(h) >= im->ntypes) return "template: bad type id";
                if (pri_op(h) >= OP_COUNT) return "template: bad op";
                if ((int)n->natoms - 1 != op_arity(pri_op(h))) return "template: wrong arity";
            } else if (atom_tag(h) == T_CON) {
                if (atom_payload(h) != n->natoms - 1) return "template: wrong constructor arity";
            } else {
                return "template: FUN heads are reserved";
            }
            for (u32 k = 1; k < n->natoms; ++k) {
                u64 a = n->atoms[k];
                switch (atom_tag(a)) {
                case T_INT: break;
                case T_ARG: if (atom_payload(a) >= tp->arity) return "template: argument out of range"; break;
                case T_LOC: if (atom_payload(a) >= j) return "template: operand is not an earlier local (F2)"; break;
                default: return "template: bad operand atom";
                }
            }
        }
        if (atom_tag(tp->locals[tp->root].atoms[0]) != T_CON) return "template: root is not a tuple";
    }
    for (u32 i = 0; i < im->nproc; ++i) {
        const Proc *p = &im->procs[i];
        if (p->step >= im->ntempl) return "proc: bad template";
        const Template *tp = &im->templ[p->step];
        if (tp->arity != p->nreg + p->nin) return "proc: arity mismatch";
        if (atom_payload(tp->locals[tp->root].atoms[0]) != p->nreg + p->nout + p->nasrt + p->obligations + 4 * p->writes)
            return "proc: root tuple size mismatch";
        // memories: every read and write stays inside the memory it names (the engine does not
        // check addresses: this keeps an instance inside its own memory area)
        for (u32 k = 0; k < p->nmem; ++k) {
            if (p->mem_types[k] >= im->ntypes || p->mem_sizes[k] == 0) return "proc: bad memory";
            const Type *ty = &im->types[p->mem_types[k]];
            for (u32 w = 0; w < p->mem_sizes[k]; ++w) {
                i64 v = p->mem_init[p->mem_off[k] + w];
                if (v < ty->lo || v > ty->hi) return "proc: memory initial value outside its type";
            }
        }
        for (u32 j = 0; j < tp->nlocals; ++j) {   // a table read: at a table's start, inside it
            const Node *n = &tp->locals[j];
            if (atom_tag(n->atoms[0]) != T_PRI || pri_op(n->atoms[0]) != OP_TBL) continue;
            i64 lo, hi;
            const Table *t = 0;
            if (atom_tag(n->atoms[1]) != T_INT) return "proc: the table is not a constant";
            for (u32 k = 0; k < im->ntab; ++k) if (atom_int(n->atoms[1]) == (i64)im->tabs[k].offset) t = &im->tabs[k];
            if (!t) return "proc: no table at the tbl offset";
            if (!range_of(im, p, tp, n->atoms[2], &lo, &hi) || lo < 0 || lo > hi || hi >= (i64)t->size)
                return "proc: a table read may lie outside its table";
            if (pri_type(n->atoms[0]) != t->type) return "proc: tbl type differs from the table's";
        }
        for (u32 j = 0; j < tp->nlocals; ++j) {
            const Node *n = &tp->locals[j];
            if (atom_tag(n->atoms[0]) != T_PRI || pri_op(n->atoms[0]) != OP_MRD) continue;
            int k = memory_at(im, p, tp, n->atoms[1], n->atoms[2]);
            if (k < 0) return "proc: a memory read may lie outside its memory";
            if (pri_type(n->atoms[0]) != p->mem_types[k]) return "proc: mrd type differs from the memory's";
        }
        const Node *rt = &tp->locals[tp->root];
        for (u32 w = 0; w < p->writes; ++w) {
            const u64 *a = &rt->atoms[rt->natoms - 4 * (p->writes - w)];
            int k = memory_at(im, p, tp, a[1], a[2]);
            if (k < 0) return "proc: a memory write may lie outside its memory";
            i64 lo, hi;
            if (!range_of(im, p, tp, a[0], &lo, &hi) || lo < 0 || hi > 1) return "proc: a write's enable is not Bool";
            const Type *ty = &im->types[p->mem_types[k]];
            if (!range_of(im, p, tp, a[3], &lo, &hi) || lo > hi || lo < ty->lo || hi > ty->hi)
                return "proc: a written value may not fit its memory";
        }
        for (u32 r = 0; r < p->nreg; ++r) {
            if (p->reg_types[r] >= im->ntypes) return "proc: bad register type";
            const Type *ty = &im->types[p->reg_types[r]];
            if (p->init[r] < ty->lo || p->init[r] > ty->hi) return "proc: bad initial value";
        }
        for (u32 k = 0; k < p->nin; ++k) if (p->in_types[k] >= im->ntypes) return "proc: bad input type";
        for (u32 k = 0; k < p->nout; ++k) if (p->out_types[k] >= im->ntypes) return "proc: bad output type";
    }
    for (u32 k = 0; k < im->ninputs; ++k) if (im->input_types[k] >= im->ntypes) return "bad system input type";
    for (u32 u = 0; u < im->ninst; ++u) {
        const Inst *ir = &im->insts[u];
        if (ir->proc >= im->nproc) return "instance: bad proc";
        const Proc *p = &im->procs[ir->proc];
        if (ir->nin != p->nin) return "instance: input count";
        for (u32 k = 0; k < ir->nin; ++k) {
            const Source *s = &ir->inputs[k];
            if (s->kind == 0) { if (s->a >= im->ninputs) return "instance: bad system input"; }
            else if (!(s->kind == 1 && s->a < im->ninst && s->b < im->procs[im->insts[s->a].proc].nreg))
                return "instance: bad registered link (F3)";
        }
    }
    for (u32 k = 0; k < im->nout; ++k) {
        const Output *o = &im->outputs[k];
        if (!(o->inst < im->ninst && o->out < im->procs[im->insts[o->inst].proc].nout)) return "bad output";
    }
    return NULL;
}

// ------------------------------------------------------------------ decode

Image *sti_decode(const u8 *b, u32 n, const char **err) {
    *err = NULL;
    if (n < 32 || memcmp(b, "STI\0", 4) != 0) { *err = "not a .sti image"; return NULL; }
    Rd h = {b, 4, 32, NULL};
    u32 ver = rd32(&h);
    if ((ver & 0xffff) != 0) { *err = "unsupported .sti major version"; return NULL; }
    rd32(&h);
    u32 nsec = rd32(&h), crc = rd32(&h);
    u64 len = rd64(&h);
    if (len != n) { *err = "length mismatch"; return NULL; }
    if (crc32(b + 32, n - 32) != crc) { *err = "CRC mismatch (corrupt image)"; return NULL; }

    Image *im = arena_alloc(sizeof(Image));
    if (!im) { *err = "out of memory"; return NULL; }
    im->system = "";
    u32 p = 32;
    for (u32 s = 0; s < nsec; ++s) {
        Rd sh = {b, p, n, NULL};
        u32 tag = rd32(&sh), sz = rd32(&sh);
        if (sh.err || sz > n - sh.p) { *err = "section overruns file"; return NULL; }
        Rd r = {b, sh.p, sh.p + sz, NULL};
        if (tag == TAG4('T', 'Y', 'P', 'E')) {
            im->ntypes = count(&r);
            im->types = alloc(&r, im->ntypes * sizeof(Type));
            for (u32 i = 0; im->types && i < im->ntypes; ++i) {
                Type *t = &im->types[i];
                t->kind = rd32(&r); t->lo = (i64)rd64(&r); t->hi = (i64)rd64(&r);
                t->ename = str(&r); t->tags = strs(&r, &t->ntags);
            }
        } else if (tag == TAG4('S', 'C', 'M', 'B')) {
            im->ntempl = count(&r);
            im->templ = alloc(&r, im->ntempl * sizeof(Template));
            for (u32 i = 0; im->templ && i < im->ntempl; ++i) {
                Template *tp = &im->templ[i];
                tp->name = str(&r); tp->arity = rd32(&r); tp->root = rd32(&r);
                tp->nlocals = count(&r);
                tp->locals = alloc(&r, tp->nlocals * sizeof(Node));
                for (u32 j = 0; tp->locals && j < tp->nlocals; ++j) {
                    Node *nd = &tp->locals[j];
                    nd->natoms = count(&r);
                    u64 *a = alloc(&r, nd->natoms * 8);
                    for (u32 k = 0; a && k < nd->natoms; ++k) a[k] = rd64(&r);
                    nd->atoms = a;
                }
            }
        } else if (tag == TAG4('P', 'R', 'O', 'C')) {
            im->nproc = count(&r);
            im->procs = alloc(&r, im->nproc * sizeof(Proc));
            for (u32 i = 0; im->procs && i < im->nproc; ++i) {
                Proc *pr = &im->procs[i];
                u32 nt, ni;
                pr->name = str(&r); pr->step = rd32(&r);
                pr->reg_names = strs(&r, &pr->nreg); pr->reg_types = u32s(&r, &nt);
                ni = count(&r);
                pr->init = alloc(&r, ni * 8);
                for (u32 k = 0; pr->init && k < ni; ++k) pr->init[k] = (i64)rd64(&r);
                if (!r.err && (nt != pr->nreg || ni != pr->nreg)) r.err = "proc: register table sizes differ";
                pr->in_names = strs(&r, &pr->nin); pr->in_types = u32s(&r, &nt);
                if (!r.err && nt != pr->nin) r.err = "proc: input table sizes differ";
                pr->out_names = strs(&r, &pr->nout); pr->out_types = u32s(&r, &nt);
                if (!r.err && nt != pr->nout) r.err = "proc: output table sizes differ";
                pr->asrt_names = strs(&r, &pr->nasrt); pr->obligations = rd32(&r);
            }
        } else if (tag == TAG4('S', 'Y', 'S', 'T')) {
            im->system = str(&r);
            im->ninst = count(&r);
            im->insts = alloc(&r, im->ninst * sizeof(Inst));
            for (u32 i = 0; im->insts && i < im->ninst; ++i) {
                Inst *ir = &im->insts[i];
                ir->name = str(&r); ir->proc = rd32(&r);
                ir->nin = count(&r);
                ir->inputs = alloc(&r, ir->nin * sizeof(Source));
                for (u32 k = 0; ir->inputs && k < ir->nin; ++k) {
                    ir->inputs[k].kind = rd32(&r); ir->inputs[k].a = rd32(&r); ir->inputs[k].b = rd32(&r);
                }
            }
        } else if (tag == TAG4('I', 'O', 'P', 'T')) {
            u32 nt;
            im->input_names = strs(&r, &im->ninputs); im->input_types = u32s(&r, &nt);
            if (!r.err && nt != im->ninputs) r.err = "input table sizes differ";
            im->nout = count(&r);
            im->outputs = alloc(&r, im->nout * sizeof(Output));
            for (u32 i = 0; im->outputs && i < im->nout; ++i) {
                im->outputs[i].name = str(&r); im->outputs[i].inst = rd32(&r); im->outputs[i].out = rd32(&r);
            }
        } else if (tag == TAG4('P', 'R', 'O', 'V')) {
            im->prov = strs(&r, &im->nprov);
        } else if (tag == TAG4('T', 'A', 'B', 'S')) {   // image 0.3: the table pool
            im->ntab = count(&r);
            im->tabs = alloc(&r, im->ntab * sizeof(Table) + 4);
            for (u32 i = 0; im->tabs && i < im->ntab; ++i) {
                im->tabs[i].name = str(&r); im->tabs[i].type = rd32(&r);
                im->tabs[i].offset = rd32(&r); im->tabs[i].size = rd32(&r);
            }
            im->ntw = count(&r);
            im->tab_words = alloc(&r, im->ntw * 8 + 8);
            for (u32 k = 0; im->tab_words && k < im->ntw; ++k) im->tab_words[k] = (i64)rd64(&r);
            for (u32 i = 0; !r.err && i < im->ntab; ++i) {
                const Table *t = &im->tabs[i];
                if (t->type >= im->ntypes || t->size == 0 || (u64)t->offset + t->size > im->ntw) { r.err = "bad table"; break; }
                for (u32 k = 0; k < t->size; ++k) {
                    i64 v = im->tab_words[t->offset + k];
                    if (v < im->types[t->type].lo || v > im->types[t->type].hi) { r.err = "table value outside its type"; break; }
                }
            }
        } else if (tag == TAG4('M', 'E', 'M', 'S')) {   // image 0.2: memories, after PROC
            if (count(&r) != im->nproc && !r.err) r.err = "MEMS does not match PROC";
            for (u32 i = 0; !r.err && i < im->nproc; ++i) {
                Proc *pr = &im->procs[i];
                u32 nt, ns;
                pr->mem_names = strs(&r, &pr->nmem); pr->mem_types = u32s(&r, &nt); pr->mem_sizes = u32s(&r, &ns);
                if (!r.err && (nt != pr->nmem || ns != pr->nmem)) r.err = "proc: memory table sizes differ";
                pr->mem_words = count(&r);
                pr->mem_init = alloc(&r, pr->mem_words * 8);
                for (u32 k = 0; pr->mem_init && k < pr->mem_words; ++k) pr->mem_init[k] = (i64)rd64(&r);
                pr->writes = rd32(&r);
                pr->mem_off = alloc(&r, pr->nmem * 4);
                u32 o = 0;
                for (u32 k = 0; pr->mem_off && k < pr->nmem; ++k) { pr->mem_off[k] = o; o += pr->mem_sizes[k]; }
                if (!r.err && o != pr->mem_words) r.err = "proc: memory initial values";
            }
        }   // unknown sections are skipped (forward compatibility)
        if (r.err) { *err = r.err; return NULL; }
        p = sh.p + sz;
        while (p % 8) ++p;
    }
    if ((*err = verify(im)) != NULL) return NULL;
    return im;
}

// ------------------------------------------------------------------ encode (image.cpp encode)

typedef struct { u8 *b; u32 n, cap; int over; } Wr;
static void e8(Wr *w, u8 v) { if (w->n < w->cap) w->b[w->n++] = v; else w->over = 1; }
static void e32(Wr *w, u32 v) { for (int i = 0; i < 4; ++i) e8(w, (u8)(v >> (8 * i))); }
static void e64(Wr *w, u64 v) { for (int i = 0; i < 8; ++i) e8(w, (u8)(v >> (8 * i))); }
static void estr(Wr *w, const char *s) { e32(w, (u32)strlen(s)); while (*s) e8(w, (u8)*s++); }
static void estrs(Wr *w, const char *const *v, u32 n) { e32(w, n); for (u32 i = 0; i < n; ++i) estr(w, v[i]); }
static void eu32s(Wr *w, const u32 *v, u32 n) { e32(w, n); for (u32 i = 0; i < n; ++i) e32(w, v[i]); }
static u32 sbegin(Wr *w, u32 tag) { e32(w, tag); e32(w, 0); return w->n; }
static void send_(Wr *w, u32 start) {
    u32 size = w->n - start;
    if (!w->over) for (int i = 0; i < 4; ++i) w->b[start - 4 + i] = (u8)(size >> (8 * i));
    while (w->n % 8) e8(w, 0);
}

u32 sti_encode(const Image *im, u8 *buf, u32 cap) {
    Wr w = {buf, 0, cap, 0};
    for (int i = 0; i < 32; ++i) e8(&w, 0);
    u32 s = sbegin(&w, TAG4('T', 'Y', 'P', 'E'));
    e32(&w, im->ntypes);
    for (u32 i = 0; i < im->ntypes; ++i) {
        const Type *t = &im->types[i];
        e32(&w, t->kind); e64(&w, (u64)t->lo); e64(&w, (u64)t->hi); estr(&w, t->ename); estrs(&w, t->tags, t->ntags);
    }
    send_(&w, s);
    s = sbegin(&w, TAG4('S', 'C', 'M', 'B'));
    e32(&w, im->ntempl);
    for (u32 i = 0; i < im->ntempl; ++i) {
        const Template *tp = &im->templ[i];
        estr(&w, tp->name); e32(&w, tp->arity); e32(&w, tp->root); e32(&w, tp->nlocals);
        for (u32 j = 0; j < tp->nlocals; ++j) {
            e32(&w, tp->locals[j].natoms);
            for (u32 k = 0; k < tp->locals[j].natoms; ++k) e64(&w, tp->locals[j].atoms[k]);
        }
    }
    send_(&w, s);
    s = sbegin(&w, TAG4('P', 'R', 'O', 'C'));
    e32(&w, im->nproc);
    for (u32 i = 0; i < im->nproc; ++i) {
        const Proc *p = &im->procs[i];
        estr(&w, p->name); e32(&w, p->step);
        estrs(&w, p->reg_names, p->nreg); eu32s(&w, p->reg_types, p->nreg);
        e32(&w, p->nreg); for (u32 r = 0; r < p->nreg; ++r) e64(&w, (u64)p->init[r]);
        estrs(&w, p->in_names, p->nin); eu32s(&w, p->in_types, p->nin);
        estrs(&w, p->out_names, p->nout); eu32s(&w, p->out_types, p->nout);
        estrs(&w, p->asrt_names, p->nasrt); e32(&w, p->obligations);
    }
    send_(&w, s);
    s = sbegin(&w, TAG4('S', 'Y', 'S', 'T'));
    estr(&w, im->system);
    e32(&w, im->ninst);
    for (u32 i = 0; i < im->ninst; ++i) {
        const Inst *ir = &im->insts[i];
        estr(&w, ir->name); e32(&w, ir->proc); e32(&w, ir->nin);
        for (u32 k = 0; k < ir->nin; ++k) { e32(&w, ir->inputs[k].kind); e32(&w, ir->inputs[k].a); e32(&w, ir->inputs[k].b); }
    }
    send_(&w, s);
    s = sbegin(&w, TAG4('I', 'O', 'P', 'T'));
    estrs(&w, im->input_names, im->ninputs); eu32s(&w, im->input_types, im->ninputs);
    e32(&w, im->nout);
    for (u32 i = 0; i < im->nout; ++i) { estr(&w, im->outputs[i].name); e32(&w, im->outputs[i].inst); e32(&w, im->outputs[i].out); }
    send_(&w, s);
    int mems = 0;
    for (u32 i = 0; i < im->nproc; ++i) mems |= im->procs[i].nmem || im->procs[i].writes;
    if (mems) {
        s = sbegin(&w, TAG4('M', 'E', 'M', 'S'));
        e32(&w, im->nproc);
        for (u32 i = 0; i < im->nproc; ++i) {
            const Proc *p = &im->procs[i];
            estrs(&w, p->mem_names, p->nmem); eu32s(&w, p->mem_types, p->nmem); eu32s(&w, p->mem_sizes, p->nmem);
            e32(&w, p->mem_words); for (u32 k = 0; k < p->mem_words; ++k) e64(&w, (u64)p->mem_init[k]);
            e32(&w, p->writes);
        }
        send_(&w, s);
    }
    if (im->ntab) {
        s = sbegin(&w, TAG4('T', 'A', 'B', 'S'));
        e32(&w, im->ntab);
        for (u32 i = 0; i < im->ntab; ++i) {
            const Table *t = &im->tabs[i];
            estr(&w, t->name); e32(&w, t->type); e32(&w, t->offset); e32(&w, t->size);
        }
        e32(&w, im->ntw); for (u32 k = 0; k < im->ntw; ++k) e64(&w, (u64)im->tab_words[k]);
        send_(&w, s);
    }
    s = sbegin(&w, TAG4('P', 'R', 'O', 'V'));
    estrs(&w, im->prov, im->nprov);
    send_(&w, s);
    if (w.over) return 0;
    const u32 nsec = 6u + (mems ? 1u : 0u) + (im->ntab ? 1u : 0u);
    const u32 hdr[3] = {0, nsec, crc32(buf + 32, w.n - 32)};
    buf[0] = 'S'; buf[1] = 'T'; buf[2] = 'I'; buf[3] = 0;
    buf[4] = 0; buf[5] = 0; buf[6] = im->ntab ? 3 : mems ? 2 : 1; buf[7] = 0;   // 0.1; 0.2 memories; 0.3 tables
    for (int f = 0; f < 3; ++f) for (int i = 0; i < 4; ++i) buf[8 + 4 * f + i] = (u8)(hdr[f] >> (8 * i));
    for (int i = 0; i < 8; ++i) buf[20 + i] = (u8)((u64)w.n >> (8 * i));
    for (int i = 0; i < 4; ++i) buf[28 + i] = 0;
    return w.n;
}
