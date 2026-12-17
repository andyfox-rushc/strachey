// Symbolic entry at the prompt: a regular expression becomes its minimal deterministic machine
// (Brzozowski derivatives, then the Myhill–Nerode quotient by partition refinement), which is then
// emitted as a portable .sti image: one process whose register is the state and whose output says
// whether the input so far is in the language.
#pragma once
#include "hw.h"

#define RX_MAX_STATES 48
#define RX_MAX_SYMS 16

typedef struct {
    u32 nsyms;
    char syms[RX_MAX_SYMS];                       // the alphabet, one character per symbol
    u32 nstates;                                  // minimal DFA; state 0 is the start
    u8 delta[RX_MAX_STATES][RX_MAX_SYMS];
    u8 accept[RX_MAX_STATES];
    char *name[RX_MAX_STATES];                    // each state's residual language, as a regex
    u32 raw_states;                               // derivative classes before minimisation
} Dfa;

// Parse and compile. alphabet may be NULL (then: the characters of the expression).
// Returns NULL or an error message.
const char *rx_compile(const char *re, const char *alphabet, Dfa *d);

// Emit the machine as a .sti image into buf (cap bytes); returns its size, 0 if it does not fit.
u32 rx_emit(const Dfa *d, const char *name, const char *re, u8 *buf, u32 cap);
