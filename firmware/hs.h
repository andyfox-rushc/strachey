// Hartmanis–Stearns at the prompt: the machine of a loaded design, its substitution-property
// partitions, and a parallel decomposition that runs on the engine.
//
//   1. Extract: evaluate the design's step on the engine for every reachable state and every
//      input combination (inputs held), reading back the next state and the outputs.
//   2. Minimise: the Myhill–Nerode classes of its input/output behaviour (Moore refinement).
//   3. Lattice: every SP partition is a join of the least SP partitions identifying two states.
//   4. Decompose: two SP partitions whose meet is 0 give M ≅ M/π1 ∥ M/π2, the outputs read back
//      from the pair of blocks (Strachey.Machine.parallel_decomposition, outputs_reconstructed).
//      The result is a new .sti image: two component processes and a stateless output process.
#pragma once
#include "engine.h"

#define HS_MAX 64          // states of the extracted machine
#define HS_MAXX 64         // input combinations

typedef struct {
    u32 nreg, nin, nout, nx;
    u32 nst;               // reachable states
    i64 *regs;             // nst x nreg
    u8 *next;              // nst x nx
    i64 *outv;             // nst x nx x nout
    u32 n;                 // minimal machine: classes, class 0 holds the initial state
    u8 cls[HS_MAX];        // reachable state -> class
    u8 rep[HS_MAX];        // class -> a reachable state
    u8 *d;                 // n x nx: class transitions
    u64 engine_cycles;     // spent extracting
} Mach;

typedef struct { u8 blk[HS_MAX]; u32 nblk; } Part;

const char *hs_extract(const Image *im, const u32 *sbase, Mach *m);
void hs_minimise(Mach *m);
u32  hs_lattice(const Mach *m, Part *out, u32 cap);        // every SP partition except 0 and 1
int  hs_pick(const Part *p, u32 np, u32 n, u32 *a, u32 *b); // a pair meeting in 0, smallest first
Image *hs_build(const Image *orig, const Mach *m, const Part *p1, const Part *p2, int serial, const char *system);
void hs_serial_tau(const Mach *m, const Part *pi, Part *tau);   // pi . tau = 0, numbering within blocks
// Print a Lean file proving the decomposition (Strachey.Machine.parallel_two or serial_two) for the
// reachable machine, every side condition by `decide`.
void hs_cert(const Mach *m, const Part *p1, const Part *p2, int serial, const char *name, const char *orig);
