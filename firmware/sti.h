// The portable image .sti (spec/strachey-core.md §6), decoded and checked on the FPGA.
// A C port of cpp/src/image.cpp (decode, verify): the monitor accepts exactly the images the host
// accepts, and refuses the rest with the same reasons.
#pragma once
#include "hw.h"

enum { K_BOOL = 0, K_INT = 1, K_MOD = 2, K_ENUM = 3 };
enum { T_INT = 0, T_ARG = 1, T_LOC = 2, T_FUN = 3, T_PRI = 4, T_CON = 5, T_PTR = 6 };
enum { OP_ADD, OP_SUB, OP_MUL, OP_DIV, OP_MOD, OP_MIN, OP_MAX, OP_EQ, OP_NE, OP_LT, OP_LE, OP_AND,
       OP_OR, OP_XOR, OP_MADD, OP_MSUB, OP_MMUL, OP_NARROW, OP_NEG, OP_ABS, OP_NOT, OP_VAL, OP_MNEG,
       OP_WRAP, OP_SAT, OP_MUX, OP_MRD, OP_TBL, OP_COUNT };

typedef struct { u32 kind; i64 lo, hi; const char *ename; u32 ntags; const char **tags; } Type;
typedef struct { u32 natoms; const u64 *atoms; } Node;
typedef struct { const char *name; u32 arity, root, nlocals; Node *locals; } Template;
typedef struct {
    const char *name; u32 step;
    u32 nreg; const char **reg_names; u32 *reg_types; i64 *init;
    u32 nin; const char **in_names; u32 *in_types;
    u32 nout; const char **out_names; u32 *out_types;
    u32 nasrt; const char **asrt_names; u32 obligations;
    // memories (image 0.2): the memory area, memory k at offset mem_off[k]; the writes are the
    // last 4·writes atoms of the root tuple (enable, offset, address, value)
    u32 nmem; const char **mem_names; u32 *mem_types, *mem_sizes, *mem_off;
    u32 mem_words; i64 *mem_init; u32 writes;
} Proc;
typedef struct { u32 kind, a, b; } Source;   // kind 0: system input a; 1: register b of instance a
typedef struct { const char *name; u32 proc; u32 nin; Source *inputs; } Inst;
typedef struct { const char *name; u32 inst, out; } Output;
typedef struct { const char *name; u32 type, offset, size; } Table;   // image 0.3: in the pool

typedef struct {
    u32 ntypes; Type *types;
    u32 ntempl; Template *templ;
    u32 nproc; Proc *procs;
    const char *system;
    u32 ninputs; const char **input_names; u32 *input_types;
    u32 ninst; Inst *insts;
    u32 nout; Output *outputs;
    u32 nprov; const char **prov;
    u32 ntab; Table *tabs; u32 ntw; i64 *tab_words;   // the table pool (image 0.3)
} Image;

static inline u32 atom_tag(u64 a) { return (u32)(a >> 60); }
static inline u64 atom_payload(u64 a) { return a & ((1ull << 60) - 1); }
static inline i64 atom_int(u64 a) { return (i64)(a << 4) >> 4; }
static inline u32 pri_op(u64 a) { return (u32)(atom_payload(a) & 0xff); }
static inline u32 pri_type(u64 a) { return (u32)(atom_payload(a) >> 8); }
int op_arity(u32 op);
const char *op_name(u32 op);

// Decode bytes into the arena (everything is copied: the bytes need not stay alive).
// Returns NULL and sets *err on failure.
Image *sti_decode(const u8 *b, u32 n, const char **err);
// The inverse: an image (e.g. built at the prompt) as .sti bytes; 0 if it does not fit in cap.
u32 sti_encode(const Image *im, u8 *buf, u32 cap);
