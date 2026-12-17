// Strachey engine definitions: the .sti numbering (spec/strachey-core.md §3.1, §6.3, §6.5).
// Must agree with cpp/include/strachey/core.hpp (enum class Op) and image.hpp (Tag).

// atom tags, bits 63:60
`define TAG_INT 4'd0
`define TAG_ARG 4'd1
`define TAG_LOC 4'd2
`define TAG_FUN 4'd3
`define TAG_PRI 4'd4
`define TAG_CON 4'd5

// PRI operators, payload bits 7:0
`define P_ADD    5'd0
`define P_SUB    5'd1
`define P_MUL    5'd2
`define P_DIV    5'd3
`define P_MOD    5'd4
`define P_MIN    5'd5
`define P_MAX    5'd6
`define P_EQ     5'd7
`define P_NE     5'd8
`define P_LT     5'd9
`define P_LE     5'd10
`define P_AND    5'd11
`define P_OR     5'd12
`define P_XOR    5'd13
`define P_MADD   5'd14
`define P_MSUB   5'd15
`define P_MMUL   5'd16
`define P_NARROW 5'd17
`define P_NEG    5'd18
`define P_ABS    5'd19
`define P_NOT    5'd20
`define P_VAL    5'd21
`define P_MNEG   5'd22
`define P_WRAP   5'd23
`define P_SAT    5'd24
`define P_MUX    5'd25
`define P_MRD    5'd26   // memory read (image 0.2): word off + a of the instance's memory area
`define P_TBL    5'd27   // table read (image 0.3): word off + a of the table pool, which the
                         // loader places in ROOT after the root tuples (off relocated)

// engine identity, read at control register 0
`define ENGINE_MAGIC 64'h5354524500000003   // "STRE", engine interface 0.3 (memories)
