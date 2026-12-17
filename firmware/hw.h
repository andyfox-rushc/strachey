// The monitor's devices (rtl/soc/strachey_monitor.v) and the engine's register map
// (rtl/engine/engine_map.md).
#pragma once
#include <stdint.h>

typedef uint8_t u8;
typedef uint16_t u16;
typedef uint32_t u32;
typedef uint64_t u64;
typedef int64_t i64;

#define IO(off) (*(volatile u32 *)(0x10000000u + (off)))
#define CON_DATA    IO(0x00)
#define CON_STATUS  IO(0x04)
#define CYCLES_LO   IO(0x08)
#define CYCLES_HI   IO(0x0C)
#define HOST_WRITES IO(0x10)
#define CLK_HZ_REG  IO(0x14)

static inline u64 cycles(void) { u32 lo = CYCLES_LO; return ((u64)CYCLES_HI << 32) | lo; }

// engine words: write low then high (the high write performs it); read low then high
static inline void ew(u32 addr, u64 v) {
    volatile u32 *p = (volatile u32 *)(0x20000000u + addr * 8u);
    p[0] = (u32)v;
    p[1] = (u32)(v >> 32);
}
static inline u64 er(u32 addr) {
    volatile u32 *p = (volatile u32 *)(0x20000000u + addr * 8u);
    u32 lo = p[0];
    return ((u64)p[1] << 32) | lo;
}

#define REGION(r) ((u32)(r) << 22)
enum {
    R_MAGIC = 0, R_NCORES = 1, R_WIDTHS = 2, R_WIDTHS2 = 3,
    R_TICKS = 8, R_LANES = 9, R_SEED = 10, R_NSTATE = 11, R_NIN = 12, R_NOUT = 13, R_NMEM = 14,
    R_CTRL = 16, R_STATUS = 17, R_CHECKSUM = 18, R_FAIL_TICK = 19, R_FAIL_LANE = 20,
    R_FAIL_INFO = 21, R_FAIL_VALUE = 22, R_CYCLES = 23, R_REDUCTIONS = 24, R_TICK = 25, R_LANE = 26,
};
#define A_CODE  REGION(1)
#define A_ROOT  REGION(2)
#define A_TDESC REGION(3)
#define A_TYPE  REGION(4)
#define A_JOB   REGION(5)
#define A_INIT  REGION(6)
#define A_OWN   REGION(7)
#define A_OUTT  REGION(8)
#define A_INPUT REGION(9)
#define A_STATE REGION(10)
#define A_OUTV  REGION(11)
#define ENGINE_MAGIC 0x5354524500000003ull   // "STRE", engine interface 0.3 (memories)
#define CTRL_START 1u
#define CTRL_CONTINUE 2u
#define CTRL_HOLD 4u
#define CTRL_STOP 8u
