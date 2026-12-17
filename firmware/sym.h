// Symbolic values at the prompt (M2): the loaded design's step, evaluated by the monitor with
// some values left as names. The result is a term over those names: constants are folded,
// simple identities applied, and equal subterms shared (hash-consing). Terms print as
// expressions in the language, constants in their types (enum tags, true/false).
#pragma once
#include "sti.h"

// Evaluate `ticks` ticks from the given state. Inputs are symbolic (named, with @t when
// ticks > 1); registers are symbolic too when sym_state, else they start at state[].
// Prints each tick's outputs and failing-assert conditions, then the next state.
// Returns 0 when it ran out of room for terms.
int sym_run(const Image *im, const u32 *sbase, const i64 *state, u32 ticks, int sym_state);
// One tick, silently; then `samples` random inputs (and registers, with sym_state): the terms'
// values against the engine's step. Prints a summary; returns disagreements + 1 (0: no room).
int sym_run_check(const Image *im, const u32 *sbase, const i64 *state, u32 ticks, int sym_state, u32 samples);
