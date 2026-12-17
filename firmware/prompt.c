// strachey-mon: the FPGA-resident prompt.
//
// Runs on the monitor processor next to the engine. It decodes and checks .sti images itself,
// places them on the engine's cores (load-time adaptation), and drives the engine: golden runs
// with on-chip stimulus, single ticks with inputs set by hand, and reading and writing the state
// by name. Values are shown in their types: Bool as true/false, enums by constructor name.
#include "engine.h"
#include "lib.h"
#include "regex.h"
#include "hs.h"
#include "sym.h"

#define VERSION "strachey-mon 0.2"

// ------------------------------------------------------------------ images

typedef struct { const char *name; const u8 *data; u32 len; const char *about; } Demo;
extern const Demo demos[];
extern const u32 ndemos;

#define MAX_SLOTS 24
#define STORE_BYTES (40 * 1024)
typedef struct { char name[24]; const u8 *data; u32 len; const char *about; int builtin; char note[48]; } Slot;
static Slot slots[MAX_SLOTS];
static u32 nslots;
static u8 store[STORE_BYTES] __attribute__((aligned(8)));
static u32 store_top;

static Slot *find_slot(const char *name) {
    for (u32 i = 0; i < nslots; ++i) if (!strcmp(slots[i].name, name)) return &slots[i];
    return NULL;
}

// ------------------------------------------------------------------ the loaded design

static EngineInfo E;
static int have_engine;
static u32 clk_hz;
static const Image *im;
static char cur[24];
static u32 *core_of, *sbase, *mbase, nstate;
static i64 *held;              // held value of each system input
static u32 host_writes_at_load;
static int have_outputs;       // a tick has run since load or reset
static int stim;               // step draws inputs from the stimulus (seeded) instead of holding them
static u64 stim_seed = 1;

enum { V_IN, V_REG, V_OUT };
typedef struct { u32 kind, index, type; char label[40]; } Var;   // index: state word or output number
#define MAX_WATCH 16
static Var watch[MAX_WATCH];
static u32 nwatch;

// ------------------------------------------------------------------ values in their types

static void put_type(u32 t) {
    const Type *ty = &im->types[t];
    switch (ty->kind) {
    case K_BOOL: puts_("Bool"); break;
    case K_INT: printf_("Int[%D..%D]", ty->lo, ty->hi); break;
    case K_MOD: printf_("Mod[%D]", ty->hi + 1); break;
    default: puts_(ty->ename[0] ? ty->ename : "enum"); break;
    }
}

static void put_value(u32 t, i64 v) {
    const Type *ty = &im->types[t];
    if (ty->kind == K_BOOL && (v == 0 || v == 1)) puts_(v ? "true" : "false");
    else if (ty->kind == K_ENUM && v >= 0 && (u64)v < ty->ntags) puts_(ty->tags[v]);
    else printf_("%D", v);
}

static int parse_value(u32 t, const char *s, i64 *v) {
    const Type *ty = &im->types[t];
    if (ty->kind == K_BOOL) {
        if (!strcmp(s, "true")) { *v = 1; return 1; }
        if (!strcmp(s, "false")) { *v = 0; return 1; }
    }
    if (ty->kind == K_ENUM) {
        const char *dot = s;
        for (const char *q = s; *q; ++q) if (*q == '.') dot = q + 1;   // Light.Green or Green
        for (u32 k = 0; k < ty->ntags; ++k) if (!strcmp(dot, ty->tags[k])) { *v = k; return 1; }
    }
    if (!parse_i64(s, v)) { printf_("'%s' is not a value of type ", s); put_type(t); puts_("\n"); return 0; }
    if (*v < ty->lo || *v > ty->hi) { printf_("%s is outside ", s); put_type(t); puts_("\n"); return 0; }
    return 1;
}

// state word, output value
static i64 state_word(u32 idx) { return (i64)er(A_STATE + idx); }
static i64 out_value(u32 k) { return (i64)er(A_OUTV + k); }

static u32 out_type(u32 k) {
    const Output *o = &im->outputs[k];
    return im->procs[im->insts[o->inst].proc].out_types[o->out];
}

// Names: a system input or output, inst.reg, or a register name that is unique in the design.
static int resolve(const char *name, Var *v) {
    for (u32 k = 0; k < im->ninputs; ++k)
        if (!strcmp(name, im->input_names[k])) { v->kind = V_IN; v->index = k; v->type = im->input_types[k]; goto ok; }
    for (u32 k = 0; k < im->nout; ++k)
        if (!strcmp(name, im->outputs[k].name)) { v->kind = V_OUT; v->index = k; v->type = out_type(k); goto ok; }
    {
        int found = 0;
        for (u32 u = 0; u < im->ninst; ++u) {
            const Inst *ir = &im->insts[u];
            const Proc *p = &im->procs[ir->proc];
            u32 n = (u32)strlen(ir->name);
            int qualified = !strncmp(name, ir->name, n) && name[n] == '.';
            const char *rn = qualified ? name + n + 1 : name;
            for (u32 r = 0; r < p->nreg; ++r) {
                if (strcmp(rn, p->reg_names[r])) continue;
                if (!qualified && found) { printf_("'%s' is ambiguous: name it as instance.%s\n", name, name); return 0; }
                v->kind = V_REG; v->index = sbase[u] + r; v->type = p->reg_types[r];
                found = 1;
                if (qualified) goto ok;
            }
        }
        if (found) goto ok;
    }
    printf_("no input, output or register called '%s' (try: show)\n", name);
    return 0;
ok:
    if (strlen(name) >= sizeof v->label) return 0;
    strcpy(v->label, name);
    return 1;
}

static i64 var_value(const Var *v) { return v->kind == V_OUT ? out_value(v->index) : state_word(v->index); }

// ------------------------------------------------------------------ loading

static const char *reg_label(u32 u, u32 r, char *buf, u32 n) {
    const Inst *ir = &im->insts[u];
    const char *a = ir->name, *b = im->procs[ir->proc].reg_names[r];
    u32 i = 0;
    while (*a && i + 2 < n) buf[i++] = *a++;
    buf[i++] = '.';
    while (*b && i + 1 < n) buf[i++] = *b++;
    buf[i] = 0;
    return buf;
}

static void write_held_inputs(void) {
    for (u32 k = 0; k < im->ninputs; ++k) ew(A_STATE + k, (u64)held[k]);
}

static void reset_state(void) {
    for (u32 u = 0; u < im->ninst; ++u) {
        const Proc *p = &im->procs[im->insts[u].proc];
        for (u32 r = 0; r < p->nreg; ++r) ew(A_STATE + sbase[u] + r, (u64)p->init[r]);
        for (u32 w = 0; w < p->mem_words; ++w) ew(A_STATE + mbase[u] + w, (u64)p->mem_init[w]);
    }
    write_held_inputs();
    ew(R_TICK, 0);
    ew(R_LANE, 0);
    ew(R_CHECKSUM, 0);
    have_outputs = 0;
}

static int load_slot(const Slot *s, int quiet) {
    if (!have_engine) { puts_("no engine\n"); return 0; }
    arena_reset();
    im = NULL; cur[0] = 0; nwatch = 0;
    const char *err;
    const Image *m = sti_decode(s->data, s->len, &err);
    if (!m) { printf_("%s: refused: %s\n", s->name, err); return 0; }
    core_of = arena_alloc(m->ninst * 4 + 4);
    sbase = arena_alloc(m->ninst * 4 + 4);
    mbase = arena_alloc(m->ninst * 4 + 4);
    held = arena_alloc(m->ninputs * 8 + 8);
    if (!core_of || !sbase || !mbase || !held) { printf_("%s: refused: too large for the monitor's memory\n", s->name); return 0; }
    u64 t0 = cycles();
    err = engine_load(&E, m, core_of, sbase, mbase, &nstate);
    u64 t1 = cycles();
    if (err) { printf_("%s: does not fit this engine: %s\n", s->name, err); return 0; }
    im = m;
    strcpy(cur, s->name);
    for (u32 k = 0; k < im->ninputs; ++k) held[k] = im->types[im->input_types[k]].lo;
    reset_state();
    host_writes_at_load = HOST_WRITES;
    if (!quiet) {
        u32 nreg = nstate - im->ninputs;
        u32 nmw = 0;
        for (u32 u = 0; u < im->ninst; ++u) nmw += im->procs[im->insts[u].proc].mem_words;
        printf_("%s: system %s, %d process%s, %d input%s, %d output%s, %d register%s", cur, im->system,
                im->ninst, im->ninst == 1 ? "" : "es", im->ninputs, im->ninputs == 1 ? "" : "s",
                im->nout, im->nout == 1 ? "" : "s", nreg, nreg == 1 ? "" : "s");
        if (nmw) printf_(", %d memory word%s", nmw, nmw == 1 ? "" : "s");
        puts_("\n");
        printf_("  checked and placed on %U core%s in %U us:", E.ncores, E.ncores == 1 ? "" : "s",
                (t1 - t0) * 1000000 / clk_hz);
        for (u32 c = 0; c < E.ncores; ++c) {
            printf_(" [");
            int first = 1;
            for (u32 u = 0; u < im->ninst; ++u)
                if (core_of[u] == c) { printf_(first ? "%s" : " %s", im->insts[u].name); first = 0; }
            printf_("]");
        }
        puts_("\n");
    }
    return 1;
}

// The host link may have loaded something else into the engine since the prompt did.
static int ensure_loaded(void) {
    if (!im) { puts_("nothing loaded (try: ls, load NAME)\n"); return 0; }
    if (HOST_WRITES != host_writes_at_load) {
        Slot *s = find_slot(cur);
        printf_("(the host link has used the engine: reloading %s, state reset)\n", cur);
        if (!s || !load_slot(s, 1)) return 0;
    }
    return 1;
}

// ------------------------------------------------------------------ reports

static void put_failure(const RunResult *r) {
    const Inst *ir = &im->insts[r->fail_inst < im->ninst ? r->fail_inst : 0];
    const Proc *p = &im->procs[ir->proc];
    if (r->fail_narrow) printf_("narrow obligation failed in %s: value %D", ir->name, (i64)r->fail_value);
    else printf_("assert %s.%s failed", ir->name, r->fail_idx < p->nasrt ? p->asrt_names[r->fail_idx] : "?");
    printf_(" at tick %U", r->fail_tick);
}

static void put_ms(u64 cyc) {      // cycles as milliseconds, two decimals
    u64 c = cyc * 100000 / clk_hz;
    printf_("%U.%02U ms", c / 100, c % 100);
}

static void tick_line(u64 t) {
    printf_("tick %U:", t);
    for (u32 k = 0; k < im->ninputs; ++k) { printf_(" %s=", im->input_names[k]); put_value(im->input_types[k], state_word(k)); }
    puts_(im->ninputs ? "  ->" : " ->");
    for (u32 k = 0; k < im->nout; ++k) { printf_(" %s=", im->outputs[k].name); put_value(out_type(k), out_value(k)); }
    if (nwatch) {
        puts_("  |");
        for (u32 i = 0; i < nwatch; ++i) { printf_(" %s=", watch[i].label); put_value(watch[i].type, var_value(&watch[i])); }
    }
    puts_("\n");
}

// ------------------------------------------------------------------ commands

#define MAX_ARGS 8
typedef struct { int n; char *v[MAX_ARGS]; } Args;

static int need_args(const Args *a, int lo, int hi, const char *usage) {
    if (a->n - 1 < lo || a->n - 1 > hi) { printf_("usage: %s\n", usage); return 0; }
    return 1;
}

static int num_arg(const char *s, u64 *v, const char *what) {
    i64 x;
    if (!parse_i64(s, &x) || x < 0) { printf_("%s: '%s' is not a count\n", what, s); return 0; }
    *v = (u64)x;
    return 1;
}

static void cmd_help(void) {
    puts_("  ls                      images on the FPGA (built in, and sent with `strachey put`)\n"
          "  load NAME               check an image, place it on the cores, reset its state\n"
          "  show                    the loaded system: processes, inputs, outputs, registers\n"
          "  code [PROC]             a process's step function as FCore graph nodes\n"
          "  step [N]                run N ticks (default 1) with the inputs as set, and show them\n"
          "  set INPUT VALUE         hold a system input at VALUE (true, Green, 42, ...)\n"
          "  stim on [SEED] | off    step with the golden stimulus instead of held inputs\n"
          "  peek [NAME...]          registers, inputs and outputs (all of them, or by name)\n"
          "  poke NAME VALUE         write a register or an input\n"
          "  watch NAME... | off     show these after every tick\n"
          "  reset                   initial state, tick 0\n"
          "  run [TICKS [LANES [SEED]]]  golden run: on-chip stimulus, checksum, speed\n"
          "  info                    the engine and the monitor\n"
          "  regex NAME EXPR [over SYMBOLS]  symbolic entry: the minimal machine of EXPR, loaded\n"
          "  exit, quit              leave `strachey term` (so does Ctrl-D); the FPGA keeps running\n"
          "  sym [N] [state]         N ticks with symbolic inputs (and registers): results as terms\n"
          "  sym check [state]       those terms against the engine's step, on random values\n"
          "  machine                 the loaded design's machine, evaluated on the engine, minimised\n"
          "  lattice                 its substitution-property partitions (Hartmanis-Stearns)\n"
          "  decompose NAME [parallel|serial]  its decomposition as image NAME, checked on the engine\n"
          "  cert                    the last decomposition's Lean certificate (lake env lean FILE)\n"
          "  rm NAME                 delete an image sent with `strachey put` or made at the prompt\n"
          "  Ctrl-C stops a run at the next tick; arrows recall earlier lines.\n");
}

static void cmd_info(void) {
    puts_(VERSION "  (PicoRV32 monitor next to the engine)\n");
    if (!have_engine) { puts_("no engine answers\n"); return; }
    printf_("engine: interface %U.%U, %U core%s at %U MHz\n", (E.magic >> 16) & 0xffff, E.magic & 0xffff,
            E.ncores, E.ncores == 1 ? "" : "s", (u64)(clk_hz / 1000000));
    printf_("  per core: code %d nodes, root %d atoms, %d templates/types, heap %d, jobs %d words\n",
            1 << E.code_bits, 1 << E.root_bits, 1 << E.type_bits, 1 << E.heap_bits, 1 << E.job_bits);
    printf_("  state %d words, outputs %d slots, %d system inputs/outputs\n", 1 << E.state_bits,
            1 << E.out_bits, 1 << E.io_bits);
    printf_("monitor: image store %d of %d bytes, arena %d of %d bytes\n", store_top, STORE_BYTES,
            (int)arena_used(), (int)arena_size());
}

static void cmd_ls(void) {
    for (u32 i = 0; i < nslots; ++i) {
        const Slot *s = &slots[i];
        printf_("  %-10s %6d bytes  %s%s\n", s->name, s->len, s->builtin || s->about ? "" : "(sent) ", s->about ? s->about : "");
    }
}

static void cmd_show(void) {
    if (!ensure_loaded()) return;
    printf_("system %s (image %s)\n", im->system, cur);
    for (u32 k = 0; k < im->ninputs; ++k) {
        printf_("  input  %-12s ", im->input_names[k]); put_type(im->input_types[k]);
        puts_("  = "); put_value(im->input_types[k], held[k]); puts_(stim ? " (stimulus on)\n" : "\n");
    }
    for (u32 k = 0; k < im->nout; ++k) {
        const Output *o = &im->outputs[k];
        printf_("  output %-12s ", o->name); put_type(out_type(k));
        printf_("  from %s.%s\n", im->insts[o->inst].name, im->procs[im->insts[o->inst].proc].out_names[o->out]);
    }
    for (u32 u = 0; u < im->ninst; ++u) {
        const Inst *ir = &im->insts[u];
        const Proc *p = &im->procs[ir->proc];
        printf_("  process %s = %s(", ir->name, p->name);
        for (u32 k = 0; k < ir->nin; ++k) {
            const Source *s = &ir->inputs[k];
            if (k) puts_(", ");
            if (s->kind == 0) puts_(im->input_names[s->a]);
            else printf_("%s.%s", im->insts[s->a].name, im->procs[im->insts[s->a].proc].reg_names[s->b]);
        }
        printf_(")  on core %d, %d nodes\n", core_of[u], im->templ[p->step].nlocals);
        for (u32 r = 0; r < p->nreg; ++r) {
            printf_("    reg %-10s ", p->reg_names[r]); put_type(p->reg_types[r]);
            puts_(" = "); put_value(p->reg_types[r], p->init[r]); puts_("\n");
        }
        for (u32 k = 0; k < p->nasrt; ++k) printf_("    assert %s\n", p->asrt_names[k]);
    }
}

static void put_atom(u64 a) {
    switch (atom_tag(a)) {
    case T_INT: printf_("%D", atom_int(a)); break;
    case T_ARG: printf_("$%U", atom_payload(a)); break;
    case T_LOC: printf_("@%U", atom_payload(a)); break;
    case T_PRI: printf_("%s", op_name(pri_op(a))); break;
    case T_CON: printf_("tuple/%U", atom_payload(a)); break;
    default: printf_("?%X", a);
    }
}

static void cmd_code(const Args *a) {
    if (!ensure_loaded() || !need_args(a, 0, 1, "code [PROC]")) return;
    for (u32 i = 0; i < im->nproc; ++i) {
        const Proc *p = &im->procs[i];
        if (a->n == 2 && strcmp(a->v[1], p->name)) continue;
        const Template *tp = &im->templ[p->step];
        printf_("proc %s: step template %s, %d nodes, arguments", p->name, tp->name, tp->nlocals);
        for (u32 r = 0; r < p->nreg; ++r) printf_(" $%d=%s", r, p->reg_names[r]);
        for (u32 k = 0; k < p->nin; ++k) printf_(" $%d=%s", p->nreg + k, p->in_names[k]);
        puts_("\n");
        for (u32 j = 0; j < tp->nlocals; ++j) {
            const Node *nd = &tp->locals[j];
            printf_("  @%-3d = ", j);
            put_atom(nd->atoms[0]);
            if (atom_tag(nd->atoms[0]) == T_PRI) { puts_(":"); put_type(pri_type(nd->atoms[0])); }
            for (u32 k = 1; k < nd->natoms; ++k) { puts_(" "); put_atom(nd->atoms[k]); }
            if (j == tp->root) puts_("   (next state, outputs, asserts, obligations)");
            puts_("\n");
        }
        if (a->n == 2) return;
    }
    if (a->n == 2) printf_("no process called '%s'\n", a->v[1]);
}

static void cmd_step(const Args *a) {
    if (!ensure_loaded() || !need_args(a, 0, 1, "step [N]")) return;
    u64 n = 1;
    if (a->n == 2 && !num_arg(a->v[1], &n, "step")) return;
    if (!stim) write_held_inputs();
    const u32 ctrl = CTRL_CONTINUE | (stim ? 0 : CTRL_HOLD);
    const u64 lane = er(R_LANE);
    const int each = n <= 32;           // show every tick of a short step, else only the last
    RunResult r;
    int stopped = 0;
    u64 cyc = 0;
    for (u64 done = 0; done < n && !stopped;) {
        u64 t = er(R_TICK);
        u64 k = each ? 1 : n - done;
        engine_go(ctrl, t + k, lane + 1, stim_seed, &r, &stopped);
        cyc += r.cycles;
        if (r.ticks_done > t) have_outputs = 1;
        if (r.failed) { put_failure(&r); puts_("; the state is as before that tick\n"); return; }
        done += r.ticks_done - t;
        if (each || done >= n || stopped) tick_line(r.ticks_done - 1);
    }
    if (stopped) puts_("stopped\n");
    if (!each) { printf_("%U ticks in %U cycles (", n, cyc); put_ms(cyc); puts_(")\n"); }
}

static void cmd_run(const Args *a) {
    if (!ensure_loaded() || !need_args(a, 0, 3, "run [TICKS [LANES [SEED]]]")) return;
    u64 ticks = 1000, lanes = 1, seed = 1;
    if (a->n > 1 && !num_arg(a->v[1], &ticks, "ticks")) return;
    if (a->n > 2 && !num_arg(a->v[2], &lanes, "lanes")) return;
    if (a->n > 3 && !num_arg(a->v[3], &seed, "seed")) return;
    if (ticks == 0 || lanes == 0) { puts_("nothing to run\n"); return; }
    RunResult r;
    int stopped;
    engine_go(CTRL_START, ticks, lanes, seed, &r, &stopped);
    have_outputs = r.ticks_done > 0;
    if (stopped) { printf_("stopped at tick %U of lane %U\n", r.ticks_done, er(R_LANE)); return; }
    if (r.failed) { put_failure(&r); printf_(" lane %U\n", r.fail_lane); return; }
    printf_("checksum %016X  ticks=%U lanes=%U seed=%U  cores=%U  reductions=%U  cycles=%U\n", r.checksum,
            ticks, lanes, seed, E.ncores, r.reductions, r.cycles);
    puts_("  "); put_ms(r.cycles);
    printf_(" at %U MHz: %U ticks/s\n", (u64)(clk_hz / 1000000), ticks * lanes * (u64)clk_hz / (r.cycles ? r.cycles : 1));
}

static void cmd_set(const Args *a) {
    if (!ensure_loaded() || !need_args(a, 2, 2, "set INPUT VALUE")) return;
    Var v;
    if (!resolve(a->v[1], &v)) return;
    if (v.kind != V_IN) { printf_("%s is not a system input (use poke for registers)\n", a->v[1]); return; }
    i64 x;
    if (!parse_value(v.type, a->v[2], &x)) return;
    held[v.index] = x;
    ew(A_STATE + v.index, (u64)x);
}

static void cmd_poke(const Args *a) {
    if (!ensure_loaded() || !need_args(a, 2, 2, "poke NAME VALUE")) return;
    Var v;
    if (!resolve(a->v[1], &v)) return;
    if (v.kind == V_OUT) { printf_("%s is an output: it is computed, not stored\n", a->v[1]); return; }
    i64 x;
    if (!parse_value(v.type, a->v[2], &x)) return;
    if (v.kind == V_IN) held[v.index] = x;
    ew(A_STATE + v.index, (u64)x);
}

static void cmd_peek(const Args *a) {
    if (!ensure_loaded()) return;
    if (a->n > 1) {
        for (int i = 1; i < a->n; ++i) {
            Var v;
            if (!resolve(a->v[i], &v)) return;
            printf_("  %s = ", v.label); put_value(v.type, var_value(&v)); puts_("\n");
        }
        return;
    }
    printf_("  tick %U\n", er(R_TICK));
    for (u32 k = 0; k < im->ninputs; ++k) { printf_("  %s = ", im->input_names[k]); put_value(im->input_types[k], state_word(k)); puts_("\n"); }
    for (u32 u = 0; u < im->ninst; ++u) {
        const Proc *p = &im->procs[im->insts[u].proc];
        for (u32 r = 0; r < p->nreg; ++r) {
            char buf[48];
            printf_("  %s = ", reg_label(u, r, buf, sizeof buf)); put_value(p->reg_types[r], state_word(sbase[u] + r)); puts_("\n");
        }
    }
    for (u32 k = 0; k < im->nout; ++k) {
        printf_("  %s = ", im->outputs[k].name);
        if (have_outputs) { put_value(out_type(k), out_value(k)); puts_("  (last tick)\n"); }
        else puts_("-  (no tick yet)\n");
    }
}

static void cmd_watch(const Args *a) {
    if (!ensure_loaded()) return;
    if (a->n == 2 && !strcmp(a->v[1], "off")) { nwatch = 0; return; }
    if (a->n == 1) {
        if (!nwatch) puts_("watching nothing\n");
        for (u32 i = 0; i < nwatch; ++i) printf_("  %s\n", watch[i].label);
        return;
    }
    for (int i = 1; i < a->n; ++i) {
        if (nwatch == MAX_WATCH) { puts_("too many watches\n"); return; }
        if (!resolve(a->v[i], &watch[nwatch])) return;
        ++nwatch;
    }
}

static void cmd_stim(const Args *a) {
    if (!need_args(a, 1, 2, "stim on [SEED] | off")) return;
    if (!strcmp(a->v[1], "off")) { stim = 0; return; }
    if (strcmp(a->v[1], "on")) { puts_("usage: stim on [SEED] | off\n"); return; }
    if (a->n == 3 && !num_arg(a->v[2], &stim_seed, "seed")) return;
    stim = 1;
}

// The image of `got` bytes just written at store + store_top (there must be room there) becomes
// slot `name`, replacing an earlier sent or built image of that name.
static Slot *store_add(const char *name, u32 got, const char *about) {
    u8 *dst = store + store_top;
    Slot *old = find_slot(name);
    if (old) {                            // replace: close the gap, then append
        u32 off = (u32)(old->data - store), len = old->len;
        memmove(store + off, store + off + len, store_top + got - off - len);
        for (u32 i = 0; i < nslots; ++i)
            if (!slots[i].builtin && slots[i].data > old->data) slots[i].data -= len;
        store_top -= len;
        dst -= len;
    } else {
        old = &slots[nslots++];
        strcpy(old->name, name);
        old->builtin = 0;
    }
    old->about = about;
    old->data = dst;
    old->len = got;
    store_top += got;
    return old;
}

// put NAME SIZE CRC: the image follows as base64 lines (sent by `strachey put` or `strachey term`).
// Flow control: every line end is acknowledged with '.', so the sender can keep a bounded number of
// lines in flight whatever the line speed and the processor's speed.
static void cmd_put(const Args *a) {
    if (!need_args(a, 3, 3, "put NAME SIZE CRC32HEX")) return;
    u64 size;
    i64 crc;
    if (!num_arg(a->v[2], &size, "size")) return;
    {
        char hex[16] = "0x";
        if (strlen(a->v[3]) > 8) { puts_("bad CRC\n"); return; }
        strcpy(hex + 2, a->v[3]);
        if (!parse_i64(hex, &crc)) { puts_("bad CRC\n"); return; }
    }
    if (strlen(a->v[1]) >= sizeof slots[0].name) { puts_("name too long\n"); return; }
    Slot *old = find_slot(a->v[1]);
    if (old && old->builtin) { printf_("%s is built in\n", a->v[1]); return; }
    u32 room = STORE_BYTES - store_top;   // received past the end, then moved into place
    if (size > room || (!old && nslots == MAX_SLOTS)) { printf_("no room: %d bytes free (rm something)\n", room); return; }
    puts_("send base64\n");
    flush_out();
    u8 *dst = store + store_top;         // receive past the end, move into place afterwards
    u32 got = 0, acc = 0;
    int bits = 0;
    while (got < size) {
        int c = getch();
        if (c == 3) { puts_("put cancelled\n"); return; }
        if (c == '\r') { putch('.'); continue; }
        if (c == '=' || c == '\n' || c == ' ') continue;
        int d = b64_value(c);
        if (d < 0) { puts_("put: not base64, cancelled\n"); return; }
        acc = (acc << 6) | (u32)d;
        bits += 6;
        if (bits >= 8) { bits -= 8; dst[got++] = (u8)(acc >> bits); }
    }
    for (int c; (c = getch()) != '\r';) if (c == 3) { puts_("put cancelled\n"); return; }   // the last line's end
    putch('.');
    puts_("\n");
    if (crc32(dst, got) != (u32)crc) { puts_("put: CRC mismatch, discarded\n"); return; }
    if (got < 32 || memcmp(dst, "STI\0", 4)) { puts_("put: not a .sti image, discarded\n"); return; }
    old = store_add(a->v[1], got, NULL);
    printf_("stored %s (%d bytes)\n", old->name, got);
    if (im && !strcmp(cur, old->name)) { im = NULL; cur[0] = 0; puts_("(it was loaded: load it again)\n"); }
}

// regex NAME RE [over SYMBOLS]: symbolic entry. The expression becomes its minimal machine on the
// FPGA, shown as a state table, emitted as a .sti image NAME and loaded.
static Dfa dfa;
static void cmd_regex(const Args *a) {
    if (!(a->n == 3 || (a->n == 5 && !strcmp(a->v[3], "over")))) {
        puts_("usage: regex NAME EXPR [over SYMBOLS]   e.g. regex door (ab|ba)*c over abc\n");
        return;
    }
    const char *name = a->v[1], *re = a->v[2];
    Slot *old = find_slot(name);
    if (old && old->builtin) { printf_("%s is built in\n", name); return; }
    if (!old && nslots == MAX_SLOTS) { puts_("no room: rm something\n"); return; }
    if (strlen(name) >= sizeof slots[0].name) { puts_("name too long\n"); return; }
    im = NULL; cur[0] = 0; nwatch = 0;       // the arena is about to be reused
    arena_reset();
    u64 t0 = cycles();
    const char *err = rx_compile(re, a->n == 5 ? a->v[4] : NULL, &dfa);
    if (err) { printf_("regex: %s\n", err); return; }
    u32 len = rx_emit(&dfa, name, re, store + store_top, STORE_BYTES - store_top);
    u64 t1 = cycles();
    if (!len) { puts_("regex: the machine does not fit the image store\n"); return; }
    printf_("regex %s = %s over {", name, re);
    for (u32 c = 0; c < dfa.nsyms; ++c) printf_(c ? ",%c" : "%c", dfa.syms[c]);
    printf_("}: %d derivatives, %d Myhill-Nerode classes (the minimal machine), built in %U us\n",
            dfa.raw_states, dfa.nstates, (t1 - t0) * 1000000 / clk_hz);
    puts_("       ");
    for (u32 c = 0; c < dfa.nsyms; ++c) printf_("  %c  ", dfa.syms[c]);
    puts_("  residual language\n");
    for (u32 q = 0; q < dfa.nstates; ++q) {
        printf_("  %c q%-2d", dfa.accept[q] ? '*' : ' ', q);
        for (u32 c = 0; c < dfa.nsyms; ++c) printf_(" q%-3d", dfa.delta[q][c]);
        printf_("  %s\n", dfa.name[q]);
    }
    puts_("  (* accepting; q0 starts; the state is named by the language it still accepts)\n");
    Slot *s = store_add(name, len, NULL);
    {   // the slot's description
        u32 i = 0;
        for (const char *q = "regex "; *q; ++q) s->note[i++] = *q;
        for (const char *q = re; *q && i + 1 < sizeof s->note; ++q) s->note[i++] = *q;
        s->note[i] = 0;
        s->about = s->note;
    }
    load_slot(s, 0);
}

// ------------------------------------------------------------------ Hartmanis–Stearns

static Mach mach;
static Part parts[64];

static void put_reg_values(const i64 *v) {
    u32 r = 0;
    for (u32 u = 0; u < im->ninst; ++u) {
        const Proc *p = &im->procs[im->insts[u].proc];
        for (u32 j = 0; j < p->nreg; ++j, ++r) {
            char buf[48];
            printf_(r ? " %s=" : "%s=", im->ninst == 1 ? p->reg_names[j] : reg_label(u, j, buf, sizeof buf));
            put_value(p->reg_types[j], v[r]);
        }
    }
}

static void put_part(const Part *p) {
    for (u32 b = 0; b < p->nblk; ++b) {
        puts_("{");
        int first = 1;
        for (u32 q = 0; q < mach.n; ++q)
            if (p->blk[q] == b) { printf_(first ? "q%d" : " q%d", q); first = 0; }
        puts_("}");
    }
}

// Extract the loaded design's machine on the engine and minimise it. The state is reset after.
static int get_machine(int show) {
    if (!ensure_loaded()) return 0;
    // the previous extraction for this design is not needed any more: reuse its memory
    static size_t mark;
    static u32 epoch = ~0u;
    if (arena_epoch() == epoch) arena_release(mark);
    else { epoch = arena_epoch(); mark = arena_used(); }
    const char *err = hs_extract(im, sbase, &mach);
    reset_state();
    if (err) { printf_("machine: %s\n", err); return 0; }
    hs_minimise(&mach);
    if (!mach.d) { puts_("machine: out of memory\n"); return 0; }
    printf_("machine of %s: %d reachable states x %d input combinations, evaluated on the engine in ",
            cur, mach.nst, mach.nx);
    put_ms(mach.engine_cycles);
    printf_("\n  minimal: %d states (the Myhill-Nerode classes of its input/output behaviour)\n", mach.n);
    if (!show) return 1;
    if (mach.nx > 1 && mach.nx <= 16) {
        puts_("  inputs:");
        for (u32 x = 0; x < mach.nx; ++x) {
            printf_(" x%d=", x);
            u64 idx = x;
            for (u32 k = 0; k < im->ninputs; ++k) {
                const Type *t = &im->types[im->input_types[k]];
                u64 c = (u64)(t->hi - t->lo) + 1;
                if (k) puts_(",");
                put_value(im->input_types[k], t->lo + (i64)(idx % c));
                idx /= c;
            }
        }
        puts_("\n");
    }
    for (u32 q = 0; q < mach.n && q < 32; ++q) {
        printf_("  q%-2d ", q);
        put_reg_values(&mach.regs[mach.rep[q] * mach.nreg]);
        puts_("  ->");
        for (u32 x = 0; x < mach.nx && x < 16; ++x) printf_(" q%d", mach.d[q * mach.nx + x]);
        puts_("  out");
        for (u32 x = 0; x < mach.nx && x < 16; ++x) {
            puts_(x ? " /" : "");
            for (u32 k = 0; k < mach.nout; ++k) {
                puts_(" ");
                put_value(out_type(k), mach.outv[(mach.rep[q] * mach.nx + x) * mach.nout + k]);
            }
        }
        puts_("\n");
    }
    if (mach.n > 32) printf_("  ... %d more\n", mach.n - 32);
    return 1;
}

static u32 get_lattice(int show, u32 *pa, u32 *pb, int *have_pair) {
    u32 np = hs_lattice(&mach, parts, 64);
    *have_pair = hs_pick(parts, np, mach.n, pa, pb);
    if (!show) return np;
    printf_("SP partitions (Hartmanis-Stearns), besides 0 and 1: %d%s\n", np, np == 64 ? " (the first 64)" : "");
    for (u32 i = 0; i < np && i < 24; ++i) {
        printf_("  p%-2d %2d blocks  ", i, parts[i].nblk);
        put_part(&parts[i]);
        puts_("\n");
    }
    if (np > 24) printf_("  ... %d more\n", np - 24);
    if (*have_pair) printf_("  p%d . p%d = 0: a parallel decomposition into machines of %d and %d states\n",
                            *pa, *pb, parts[*pa].nblk, parts[*pb].nblk);
    else puts_("  no two of them meet in 0: no parallel decomposition\n");
    return np;
}

static void cmd_machine(const Args *a) { (void)a; get_machine(1); }
static void cmd_lattice(const Args *a) {
    (void)a;
    u32 pa, pb; int ok;
    if (get_machine(0)) get_lattice(1, &pa, &pb, &ok);
}

// decompose NAME: the parallel decomposition of the loaded design as image NAME, checked on the
// engine: the golden run of both gives the same checksum.
// sym [N] [state]: N ticks of the loaded design with symbolic inputs, from the current state
// (or from symbolic registers): the outputs and the next state as terms.
static void cmd_sym(const Args *a) {
    if (!need_args(a, 0, 3, "sym [TICKS] [state]  |  sym check [state]")) return;
    if (!ensure_loaded()) return;
    for (u32 i = 0; i < im->nproc; ++i)
        if (im->procs[i].nmem) { puts_("sym: designs with memories are not supported yet\n"); return; }
    u64 ticks = 1;
    int symstate = 0, check = 0;
    for (int i = 1; i < a->n; ++i) {
        if (!strcmp(a->v[i], "state")) symstate = 1;
        else if (!strcmp(a->v[i], "check")) check = 1;
        else if (!num_arg(a->v[i], &ticks, "ticks")) return;
    }
    if (check) {
        i64 *st = arena_alloc(nstate * 8 + 8);
        if (!st) { puts_("sym: out of memory\n"); return; }
        for (u32 i = 0; i < nstate; ++i) st[i] = state_word(i);
        if (!sym_run_check(im, sbase, st, 1, symstate, 200)) puts_("sym check: the terms grew too large\n");
        return;
    }
    if (ticks < 1 || ticks > 16) { puts_("sym: 1 to 16 ticks\n"); return; }
    i64 *st = arena_alloc(nstate * 8 + 8);
    if (!st) { puts_("sym: out of memory\n"); return; }
    for (u32 i = 0; i < nstate; ++i) st[i] = state_word(i);
    if (!sym_run(im, sbase, st, (u32)ticks, symstate)) puts_("\nsym: the terms grew too large (try fewer ticks)\n");
}

static char cert_text[12 * 1024];       // the last decomposition's Lean certificate
static int cert_len;

static void cmd_decompose(const Args *a) {
    if (!need_args(a, 1, 2, "decompose NAME [parallel|serial]")) return;
    int serial = -1;                    // -1: parallel if there is one, else serial
    if (a->n == 3) {
        if (!strcmp(a->v[2], "serial")) serial = 1;
        else if (!strcmp(a->v[2], "parallel")) serial = 0;
        else { puts_("usage: decompose NAME [parallel|serial]\n"); return; }
    }
    const char *name = a->v[1];
    if (strlen(name) >= sizeof slots[0].name) { puts_("name too long\n"); return; }
    Slot *old = find_slot(name);
    if (old && old->builtin) { printf_("%s is built in\n", name); return; }
    if (!old && nslots == MAX_SLOTS) { puts_("no room: rm something\n"); return; }
    if (!get_machine(0)) return;
    if (old && !strcmp(cur, name)) { puts_("that would replace the loaded design: choose another name\n"); return; }
    u32 pa, pb; int ok;
    u32 np = get_lattice(0, &pa, &pb, &ok);
    static Part p1, p2;
    if (serial == 0 && !ok) { puts_("no two SP partitions meet in 0: no parallel decomposition (try: lattice)\n"); return; }
    if (serial == -1) serial = !ok;
    if (serial) {
        if (np == 0) { puts_("no SP partition besides 0 and 1: no serial decomposition either\n"); return; }
        // the front: the SP partition whose tail is smallest, then with the fewest blocks
        u32 best = 0, bcost = ~0u;
        for (u32 i = 0; i < np; ++i) {
            hs_serial_tau(&mach, &parts[i], &p2);
            u32 cost = (p2.nblk > parts[i].nblk ? p2.nblk : parts[i].nblk) * 100 + p2.nblk + parts[i].nblk;
            if (cost < bcost) { bcost = cost; best = i; }
        }
        p1 = parts[best];
        hs_serial_tau(&mach, &p1, &p2);
        printf_("  p  = "); put_part(&p1); printf_("  (%d blocks, SP: the front)\n", p1.nblk);
        printf_("  t  = "); put_part(&p2); printf_("  (%d blocks: the place within p's block)\n", p2.nblk);
        printf_("  p . t = 0, so %s = %s/p -> tail, the tail reading the front's block\n", cur, cur);
        puts_("  (Strachey.Machine.serial_decomposition, Strachey.Machine.serial_of_partitions)\n");
    } else {
        p1 = parts[pa];
        p2 = parts[pb];
        printf_("  p1 = "); put_part(&p1); printf_("  (%d blocks)\n", p1.nblk);
        printf_("  p2 = "); put_part(&p2); printf_("  (%d blocks)\n", p2.nblk);
        printf_("  p1 . p2 = 0, so %s = %s/p1 || %s/p2 with the outputs read from the pair of blocks\n", cur, cur, cur);
        puts_("  (Strachey.Machine.parallel_decomposition, Strachey.Machine.outputs_reconstructed)\n");
    }
    char sys[40];
    {
        u32 i = 0;
        for (const char *q = im->system; *q && i < 30; ++q) sys[i++] = *q;
        for (const char *q = "_hs"; *q; ++q) sys[i++] = *q;
        sys[i] = 0;
    }
    capture_begin(cert_text, sizeof cert_text);       // the certificate, while the tables exist
    hs_cert(&mach, &p1, &p2, serial, name, cur);
    cert_len = capture_end();
    Image *d = hs_build(im, &mach, &p1, &p2, serial, sys);
    if (!d) { cert_len = 0; puts_("decompose: out of memory (the decomposition's tables are too large)\n"); return; }
    u32 len = sti_encode(d, store + store_top, STORE_BYTES - store_top);
    if (!len) { cert_len = 0; puts_("decompose: no room in the image store\n"); return; }
    // the original's golden run, while it is still loaded
    char orig[24];
    strcpy(orig, cur);
    RunResult r1, r2;
    engine_go(CTRL_START, 1000, 2, 1, &r1, NULL);
    reset_state();
    Slot *s = store_add(name, len, NULL);
    {
        u32 i = 0;
        for (const char *q = "decomposition of "; *q; ++q) s->note[i++] = *q;
        for (const char *q = orig; *q && i + 1 < sizeof s->note; ++q) s->note[i++] = *q;
        s->note[i] = 0;
        s->about = s->note;
    }
    if (!load_slot(s, 0)) return;
    engine_go(CTRL_START, 1000, 2, 1, &r2, NULL);
    reset_state();
    printf_("golden run, 1000 ticks x 2 lanes, seed 1:\n");
    printf_("  %-10s checksum %016X\n", orig, r1.checksum);
    printf_("  %-10s checksum %016X\n", name, r2.checksum);
    if (r1.failed || r2.failed) puts_("  a run failed\n");
    else puts_(r1.checksum == r2.checksum ? "  identical\n" : "  DIFFERENT: the decomposition is wrong\n");
    if (cert_len > 0) printf_("a Lean certificate of it (%d bytes): cert\n", cert_len);
    else puts_("(the Lean certificate is too large for the monitor's buffer)\n");
}

// cert: the Lean certificate of the last decomposition: check it with `lake env lean FILE`
static void cmd_cert(const Args *a) {
    (void)a;
    if (cert_len <= 0) { puts_("no certificate: decompose something first\n"); return; }
    puts_(cert_text);
}

static void cmd_rm(const Args *a) {
    if (!need_args(a, 1, 1, "rm NAME")) return;
    Slot *s = find_slot(a->v[1]);
    if (!s) { printf_("no image called '%s'\n", a->v[1]); return; }
    if (s->builtin) { printf_("%s is built in\n", a->v[1]); return; }
    u32 off = (u32)(s->data - store), len = s->len;
    memmove(store + off, store + off + len, store_top - off - len);
    store_top -= len;
    for (u32 i = 0; i < nslots; ++i)
        if (!slots[i].builtin && slots[i].data > s->data) slots[i].data -= len;
    if (im && !strcmp(cur, s->name)) { im = NULL; cur[0] = 0; }
    *s = slots[--nslots];
}

// ------------------------------------------------------------------ the line editor

#define LINE 160
#define HIST 8
static char hist[HIST][LINE];
static u32 nhist;

static void redraw(const char *prompt, const char *buf, u32 *shown, u32 len) {
    putch('\r');
    puts_(prompt);
    for (u32 i = 0; i < len; ++i) putch(buf[i]);
    for (u32 i = len; i < *shown; ++i) putch(' ');
    for (u32 i = len; i < *shown; ++i) putch('\b');
    *shown = len;
}

static u32 read_line(const char *prompt, char *buf) {
    u32 len = 0, shown = 0, h = nhist;
    int esc = 0;
    puts_(prompt);
    for (;;) {
        int c = getch();
        if (esc == 1) { esc = (c == '[') ? 2 : 0; continue; }
        if (esc == 2) {
            esc = 0;
            if ((c == 'A' && h > 0 && nhist - h < HIST) || (c == 'B' && h < nhist)) {
                h += (c == 'A') ? -1u : 1u;
                if (h == nhist) len = 0;
                else { strcpy(buf, hist[h % HIST]); len = (u32)strlen(buf); }
                redraw(prompt, buf, &shown, len);
            }
            continue;
        }
        if (c == 27) { esc = 1; continue; }
        if (c == '\r' || c == '\n') {
            puts_("\n");
            if (c == '\r') {                      // swallow the \n of a \r\n pair
                int d = getch_raw_nb();
                if (d >= 0 && d != '\n') unget_ch(d);
            }
            buf[len] = 0;
            return len;
        }
        if (c == 3) { puts_("^C\n"); len = 0; buf[0] = 0; return 0; }
        if (c == 21) { len = 0; redraw(prompt, buf, &shown, 0); continue; }      // Ctrl-U
        if (c == 8 || c == 127) {
            if (len) { --len; puts_("\b \b"); shown = len; }
            continue;
        }
        if (c >= 32 && c < 127 && len + 1 < LINE) { buf[len++] = (char)c; putch(c); shown = len; }
    }
}

static int split(char *s, Args *a) {
    a->n = 0;
    while (*s) {
        while (*s == ' ' || *s == '\t') *s++ = 0;
        if (!*s || *s == '#') break;
        if (a->n == MAX_ARGS) { puts_("too many words\n"); return 0; }
        a->v[a->n++] = s;
        while (*s && *s != ' ' && *s != '\t') ++s;
    }
    if (*s == '#') *s = 0;
    return 1;
}

// ------------------------------------------------------------------ main

int main(void) {
    clk_hz = CLK_HZ_REG;
    for (u32 i = 0; i < ndemos && nslots < MAX_SLOTS; ++i) {
        Slot *s = &slots[nslots++];
        strcpy(s->name, demos[i].name);
        s->data = demos[i].data; s->len = demos[i].len; s->about = demos[i].about; s->builtin = 1;
    }
    have_engine = engine_probe(&E);
    puts_("\n" VERSION ": the Strachey prompt, running on the FPGA\n");
    if (have_engine) printf_("engine: %U reduction core%s at %U MHz.  Type help.\n", E.ncores,
                             E.ncores == 1 ? "" : "s", (u64)(clk_hz / 1000000));
    else printf_("no engine answers (magic %X)\n", E.magic);

    char line[LINE], work[LINE];
    for (;;) {
        u32 n = read_line("strachey> ", line);
        if (!n) continue;
        if (nhist == 0 || strcmp(hist[(nhist - 1) % HIST], line)) strcpy(hist[nhist++ % HIST], line);
        strcpy(work, line);
        Args a;
        if (!split(work, &a) || a.n == 0) continue;
        const char *c = a.v[0];
        if (!strcmp(c, "help") || !strcmp(c, "?")) cmd_help();
        else if (!strcmp(c, "info")) cmd_info();
        else if (!strcmp(c, "ls")) cmd_ls();
        else if (!strcmp(c, "load")) {
            if (need_args(&a, 1, 1, "load NAME")) {
                Slot *s = find_slot(a.v[1]);
                if (!s) printf_("no image called '%s' (try: ls)\n", a.v[1]);
                else load_slot(s, 0);
            }
        }
        else if (!strcmp(c, "show")) cmd_show();
        else if (!strcmp(c, "code")) cmd_code(&a);
        else if (!strcmp(c, "step")) cmd_step(&a);
        else if (!strcmp(c, "run")) cmd_run(&a);
        else if (!strcmp(c, "set")) cmd_set(&a);
        else if (!strcmp(c, "poke")) cmd_poke(&a);
        else if (!strcmp(c, "peek")) cmd_peek(&a);
        else if (!strcmp(c, "watch")) cmd_watch(&a);
        else if (!strcmp(c, "stim")) cmd_stim(&a);
        else if (!strcmp(c, "reset")) { if (ensure_loaded()) { reset_state(); puts_("tick 0, initial state\n"); } }
        else if (!strcmp(c, "put")) cmd_put(&a);
        else if (!strcmp(c, "rm")) cmd_rm(&a);
        else if (!strcmp(c, "regex")) cmd_regex(&a);
        else if (!strcmp(c, "exit") || !strcmp(c, "quit"))
            puts_("bye. The FPGA keeps running, with its images and the loaded design: `strachey term PORT` reconnects.\n");
        else if (!strcmp(c, "machine")) cmd_machine(&a);
        else if (!strcmp(c, "lattice")) cmd_lattice(&a);
        else if (!strcmp(c, "decompose")) cmd_decompose(&a);
        else if (!strcmp(c, "cert")) cmd_cert(&a);
        else if (!strcmp(c, "sym")) cmd_sym(&a);
        else printf_("unknown command '%s' (try: help)\n", c);
    }
}
