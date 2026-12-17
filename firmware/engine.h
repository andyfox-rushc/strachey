// Driving the engine from the monitor: load-time placement (a C port of cpp/src/device.cpp
// Device::load) and the interactive controls of engine interface 0.2.
#pragma once
#include "sti.h"

typedef struct {
    u64 magic, ncores;
    u32 type_bits, job_bits, state_bits, out_bits, heap_bits, arg_bits, io_bits, code_bits, root_bits;
} EngineInfo;

typedef struct {
    int failed;
    u64 checksum, cycles, reductions, ticks_done;
    u64 fail_tick, fail_lane, fail_value;
    u32 fail_inst, fail_idx, fail_narrow;
} RunResult;

int  engine_probe(EngineInfo *e);                         // 0 if no engine answers
// Places the image on the engine's cores; returns NULL or the reason it does not fit.
// core_of[u] receives each instance's core, sbase[u] its first state word, mbase[u] the first
// word of its memory area (after all the registers: words nstate .. nstate+nmem-1).
const char *engine_load(const EngineInfo *e, const Image *im, u32 *core_of, u32 *sbase, u32 *mbase, u32 *nstate);
// One engine command: CTRL bits (start/continue/hold). Waits; Ctrl-C asks the engine to stop
// at the next tick boundary.
void engine_go(u32 ctrl, u64 ticks, u64 lanes, u64 seed, RunResult *r, int *interrupted);
