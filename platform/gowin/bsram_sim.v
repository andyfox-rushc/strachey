// Behavioural models of the Gowin 18 Kbit block RAMs that Yosys's synth_gowin emits
// (SDPX9B: semi-dual port, DPX9B: true dual port, SPX9: single port). Yosys ships only timing black boxes for
// them, so the gate-level simulation of the Gowin netlist (platform/gowin, `make netsim`)
// uses these.
//
// They follow the port semantics Yosys assumes when it maps memories (share/yosys/gowin/
// brams.txt and brams_map.v): one 2048 x 9-bit array; the 14-bit address is in bit units of
// the x8 view, so a W-bit word (W = 9, 18, 36) starts at unit (AD >> log2(8*W/9)) * (W/9);
// the low address bits of 18/36-bit ports are byte enables, which Yosys always sets;
// READ_MODE 0 (bypass): DO is registered once; synchronous reset clears DO;
// WRITE_MODE 0: no change on the output during a write, 1: new data, 2: old data.
module SDPX9B (CLKA, CEA, CLKB, CEB, OCE, RESETA, RESETB, ADA, ADB, BLKSELA, BLKSELB, DI, DO);
    parameter READ_MODE = 1'b0;
    parameter BIT_WIDTH_0 = 36;
    parameter BIT_WIDTH_1 = 36;
    parameter BLK_SEL_0 = 3'b000;
    parameter BLK_SEL_1 = 3'b000;
    parameter RESET_MODE = "SYNC";
    // initial contents (all zero in the engine's netlist: its tables are loaded at run time)
    parameter [287:0] INIT_RAM_00 = 288'd0;
    parameter [287:0] INIT_RAM_01 = 288'd0;
    parameter [287:0] INIT_RAM_02 = 288'd0;
    parameter [287:0] INIT_RAM_03 = 288'd0;
    parameter [287:0] INIT_RAM_04 = 288'd0;
    parameter [287:0] INIT_RAM_05 = 288'd0;
    parameter [287:0] INIT_RAM_06 = 288'd0;
    parameter [287:0] INIT_RAM_07 = 288'd0;
    parameter [287:0] INIT_RAM_08 = 288'd0;
    parameter [287:0] INIT_RAM_09 = 288'd0;
    parameter [287:0] INIT_RAM_0A = 288'd0;
    parameter [287:0] INIT_RAM_0B = 288'd0;
    parameter [287:0] INIT_RAM_0C = 288'd0;
    parameter [287:0] INIT_RAM_0D = 288'd0;
    parameter [287:0] INIT_RAM_0E = 288'd0;
    parameter [287:0] INIT_RAM_0F = 288'd0;
    parameter [287:0] INIT_RAM_10 = 288'd0;
    parameter [287:0] INIT_RAM_11 = 288'd0;
    parameter [287:0] INIT_RAM_12 = 288'd0;
    parameter [287:0] INIT_RAM_13 = 288'd0;
    parameter [287:0] INIT_RAM_14 = 288'd0;
    parameter [287:0] INIT_RAM_15 = 288'd0;
    parameter [287:0] INIT_RAM_16 = 288'd0;
    parameter [287:0] INIT_RAM_17 = 288'd0;
    parameter [287:0] INIT_RAM_18 = 288'd0;
    parameter [287:0] INIT_RAM_19 = 288'd0;
    parameter [287:0] INIT_RAM_1A = 288'd0;
    parameter [287:0] INIT_RAM_1B = 288'd0;
    parameter [287:0] INIT_RAM_1C = 288'd0;
    parameter [287:0] INIT_RAM_1D = 288'd0;
    parameter [287:0] INIT_RAM_1E = 288'd0;
    parameter [287:0] INIT_RAM_1F = 288'd0;
    parameter [287:0] INIT_RAM_20 = 288'd0;
    parameter [287:0] INIT_RAM_21 = 288'd0;
    parameter [287:0] INIT_RAM_22 = 288'd0;
    parameter [287:0] INIT_RAM_23 = 288'd0;
    parameter [287:0] INIT_RAM_24 = 288'd0;
    parameter [287:0] INIT_RAM_25 = 288'd0;
    parameter [287:0] INIT_RAM_26 = 288'd0;
    parameter [287:0] INIT_RAM_27 = 288'd0;
    parameter [287:0] INIT_RAM_28 = 288'd0;
    parameter [287:0] INIT_RAM_29 = 288'd0;
    parameter [287:0] INIT_RAM_2A = 288'd0;
    parameter [287:0] INIT_RAM_2B = 288'd0;
    parameter [287:0] INIT_RAM_2C = 288'd0;
    parameter [287:0] INIT_RAM_2D = 288'd0;
    parameter [287:0] INIT_RAM_2E = 288'd0;
    parameter [287:0] INIT_RAM_2F = 288'd0;
    parameter [287:0] INIT_RAM_30 = 288'd0;
    parameter [287:0] INIT_RAM_31 = 288'd0;
    parameter [287:0] INIT_RAM_32 = 288'd0;
    parameter [287:0] INIT_RAM_33 = 288'd0;
    parameter [287:0] INIT_RAM_34 = 288'd0;
    parameter [287:0] INIT_RAM_35 = 288'd0;
    parameter [287:0] INIT_RAM_36 = 288'd0;
    parameter [287:0] INIT_RAM_37 = 288'd0;
    parameter [287:0] INIT_RAM_38 = 288'd0;
    parameter [287:0] INIT_RAM_39 = 288'd0;
    parameter [287:0] INIT_RAM_3A = 288'd0;
    parameter [287:0] INIT_RAM_3B = 288'd0;
    parameter [287:0] INIT_RAM_3C = 288'd0;
    parameter [287:0] INIT_RAM_3D = 288'd0;
    parameter [287:0] INIT_RAM_3E = 288'd0;
    parameter [287:0] INIT_RAM_3F = 288'd0;
    input CLKA, CEA, CLKB, CEB, OCE, RESETA, RESETB;
    input [13:0] ADA, ADB;
    input [2:0] BLKSELA, BLKSELB;
    input [35:0] DI;
    output reg [35:0] DO;

    reg [8:0] mem [0:2047];
    localparam LW = BIT_WIDTH_0 == 36 ? 5 : BIT_WIDTH_0 == 18 ? 4 : 3;
    localparam LR = BIT_WIDTH_1 == 36 ? 5 : BIT_WIDTH_1 == 18 ? 4 : 3;
    localparam UW = BIT_WIDTH_0 / 9, UR = BIT_WIDTH_1 / 9;
    wire [10:0] wa = (ADA >> LW) * UW;
    wire [10:0] ra = (ADB >> LR) * UR;
    integer i;
    always @(posedge CLKA)
        if (CEA)
            for (i = 0; i < UW; i = i + 1) mem[wa + i] <= DI[9*i +: 9];
    always @(posedge CLKB)
        if (RESETB) DO <= 36'd0;
        else if (CEB)
            for (i = 0; i < 4; i = i + 1) DO[9*i +: 9] <= (i < UR) ? mem[ra + i] : 9'd0;
endmodule

module DPX9B (CLKA, CEA, WREA, OCEA, RESETA, ADA, DIA, DOA, BLKSELA,
              CLKB, CEB, WREB, OCEB, RESETB, ADB, DIB, DOB, BLKSELB);
    parameter READ_MODE0 = 1'b0;
    parameter READ_MODE1 = 1'b0;
    parameter WRITE_MODE0 = 2'b00;
    parameter WRITE_MODE1 = 2'b00;
    parameter BIT_WIDTH_0 = 18;
    parameter BIT_WIDTH_1 = 18;
    parameter BLK_SEL_0 = 3'b000;
    parameter BLK_SEL_1 = 3'b000;
    parameter RESET_MODE = "SYNC";
    parameter [287:0] INIT_RAM_00 = 288'd0;
    parameter [287:0] INIT_RAM_01 = 288'd0;
    parameter [287:0] INIT_RAM_02 = 288'd0;
    parameter [287:0] INIT_RAM_03 = 288'd0;
    parameter [287:0] INIT_RAM_04 = 288'd0;
    parameter [287:0] INIT_RAM_05 = 288'd0;
    parameter [287:0] INIT_RAM_06 = 288'd0;
    parameter [287:0] INIT_RAM_07 = 288'd0;
    parameter [287:0] INIT_RAM_08 = 288'd0;
    parameter [287:0] INIT_RAM_09 = 288'd0;
    parameter [287:0] INIT_RAM_0A = 288'd0;
    parameter [287:0] INIT_RAM_0B = 288'd0;
    parameter [287:0] INIT_RAM_0C = 288'd0;
    parameter [287:0] INIT_RAM_0D = 288'd0;
    parameter [287:0] INIT_RAM_0E = 288'd0;
    parameter [287:0] INIT_RAM_0F = 288'd0;
    parameter [287:0] INIT_RAM_10 = 288'd0;
    parameter [287:0] INIT_RAM_11 = 288'd0;
    parameter [287:0] INIT_RAM_12 = 288'd0;
    parameter [287:0] INIT_RAM_13 = 288'd0;
    parameter [287:0] INIT_RAM_14 = 288'd0;
    parameter [287:0] INIT_RAM_15 = 288'd0;
    parameter [287:0] INIT_RAM_16 = 288'd0;
    parameter [287:0] INIT_RAM_17 = 288'd0;
    parameter [287:0] INIT_RAM_18 = 288'd0;
    parameter [287:0] INIT_RAM_19 = 288'd0;
    parameter [287:0] INIT_RAM_1A = 288'd0;
    parameter [287:0] INIT_RAM_1B = 288'd0;
    parameter [287:0] INIT_RAM_1C = 288'd0;
    parameter [287:0] INIT_RAM_1D = 288'd0;
    parameter [287:0] INIT_RAM_1E = 288'd0;
    parameter [287:0] INIT_RAM_1F = 288'd0;
    parameter [287:0] INIT_RAM_20 = 288'd0;
    parameter [287:0] INIT_RAM_21 = 288'd0;
    parameter [287:0] INIT_RAM_22 = 288'd0;
    parameter [287:0] INIT_RAM_23 = 288'd0;
    parameter [287:0] INIT_RAM_24 = 288'd0;
    parameter [287:0] INIT_RAM_25 = 288'd0;
    parameter [287:0] INIT_RAM_26 = 288'd0;
    parameter [287:0] INIT_RAM_27 = 288'd0;
    parameter [287:0] INIT_RAM_28 = 288'd0;
    parameter [287:0] INIT_RAM_29 = 288'd0;
    parameter [287:0] INIT_RAM_2A = 288'd0;
    parameter [287:0] INIT_RAM_2B = 288'd0;
    parameter [287:0] INIT_RAM_2C = 288'd0;
    parameter [287:0] INIT_RAM_2D = 288'd0;
    parameter [287:0] INIT_RAM_2E = 288'd0;
    parameter [287:0] INIT_RAM_2F = 288'd0;
    parameter [287:0] INIT_RAM_30 = 288'd0;
    parameter [287:0] INIT_RAM_31 = 288'd0;
    parameter [287:0] INIT_RAM_32 = 288'd0;
    parameter [287:0] INIT_RAM_33 = 288'd0;
    parameter [287:0] INIT_RAM_34 = 288'd0;
    parameter [287:0] INIT_RAM_35 = 288'd0;
    parameter [287:0] INIT_RAM_36 = 288'd0;
    parameter [287:0] INIT_RAM_37 = 288'd0;
    parameter [287:0] INIT_RAM_38 = 288'd0;
    parameter [287:0] INIT_RAM_39 = 288'd0;
    parameter [287:0] INIT_RAM_3A = 288'd0;
    parameter [287:0] INIT_RAM_3B = 288'd0;
    parameter [287:0] INIT_RAM_3C = 288'd0;
    parameter [287:0] INIT_RAM_3D = 288'd0;
    parameter [287:0] INIT_RAM_3E = 288'd0;
    parameter [287:0] INIT_RAM_3F = 288'd0;
    input CLKA, CEA, WREA, OCEA, RESETA, CLKB, CEB, WREB, OCEB, RESETB;
    input [13:0] ADA, ADB;
    input [2:0] BLKSELA, BLKSELB;
    input [17:0] DIA, DIB;
    output reg [17:0] DOA, DOB;

    reg [8:0] mem [0:2047];
    localparam LA = BIT_WIDTH_0 == 18 ? 4 : 3, LB = BIT_WIDTH_1 == 18 ? 4 : 3;
    localparam UA = BIT_WIDTH_0 / 9, UB = BIT_WIDTH_1 / 9;
    wire [10:0] aa = (ADA >> LA) * UA;
    wire [10:0] ab = (ADB >> LB) * UB;
    integer i;
    always @(posedge CLKA) begin
        if (RESETA) DOA <= 18'd0;
        else if (CEA) begin
            for (i = 0; i < 2; i = i + 1)
                if (!WREA || WRITE_MODE0 == 2'b10) DOA[9*i +: 9] <= (i < UA) ? mem[aa + i] : 9'd0;
                else if (WRITE_MODE0 == 2'b01) DOA[9*i +: 9] <= (i < UA) ? DIA[9*i +: 9] : 9'd0;
            if (WREA) for (i = 0; i < UA; i = i + 1) mem[aa + i] <= DIA[9*i +: 9];
        end
    end
    always @(posedge CLKB) begin
        if (RESETB) DOB <= 18'd0;
        else if (CEB) begin
            for (i = 0; i < 2; i = i + 1)
                if (!WREB || WRITE_MODE1 == 2'b10) DOB[9*i +: 9] <= (i < UB) ? mem[ab + i] : 9'd0;
                else if (WRITE_MODE1 == 2'b01) DOB[9*i +: 9] <= (i < UB) ? DIB[9*i +: 9] : 9'd0;
            if (WREB) for (i = 0; i < UB; i = i + 1) mem[ab + i] <= DIB[9*i +: 9];
        end
    end
endmodule

// SPX9: one read/write port (Yosys's cells_sim.v has only a black box for it, so this file comes
// first on the command line: Verilator keeps the first of two definitions). It serves the engine's shared code bank when a bank has one core.
module SPX9 (DO, DI, BLKSEL, AD, WRE, CLK, CE, OCE, RESET);
    parameter READ_MODE = 1'b0;
    parameter WRITE_MODE = 2'b00;
    parameter BIT_WIDTH = 36;
    parameter BLK_SEL = 3'b000;
    parameter RESET_MODE = "SYNC";
    parameter [287:0] INIT_RAM_00 = 288'd0;
    parameter [287:0] INIT_RAM_01 = 288'd0;
    parameter [287:0] INIT_RAM_02 = 288'd0;
    parameter [287:0] INIT_RAM_03 = 288'd0;
    parameter [287:0] INIT_RAM_04 = 288'd0;
    parameter [287:0] INIT_RAM_05 = 288'd0;
    parameter [287:0] INIT_RAM_06 = 288'd0;
    parameter [287:0] INIT_RAM_07 = 288'd0;
    parameter [287:0] INIT_RAM_08 = 288'd0;
    parameter [287:0] INIT_RAM_09 = 288'd0;
    parameter [287:0] INIT_RAM_0A = 288'd0;
    parameter [287:0] INIT_RAM_0B = 288'd0;
    parameter [287:0] INIT_RAM_0C = 288'd0;
    parameter [287:0] INIT_RAM_0D = 288'd0;
    parameter [287:0] INIT_RAM_0E = 288'd0;
    parameter [287:0] INIT_RAM_0F = 288'd0;
    parameter [287:0] INIT_RAM_10 = 288'd0;
    parameter [287:0] INIT_RAM_11 = 288'd0;
    parameter [287:0] INIT_RAM_12 = 288'd0;
    parameter [287:0] INIT_RAM_13 = 288'd0;
    parameter [287:0] INIT_RAM_14 = 288'd0;
    parameter [287:0] INIT_RAM_15 = 288'd0;
    parameter [287:0] INIT_RAM_16 = 288'd0;
    parameter [287:0] INIT_RAM_17 = 288'd0;
    parameter [287:0] INIT_RAM_18 = 288'd0;
    parameter [287:0] INIT_RAM_19 = 288'd0;
    parameter [287:0] INIT_RAM_1A = 288'd0;
    parameter [287:0] INIT_RAM_1B = 288'd0;
    parameter [287:0] INIT_RAM_1C = 288'd0;
    parameter [287:0] INIT_RAM_1D = 288'd0;
    parameter [287:0] INIT_RAM_1E = 288'd0;
    parameter [287:0] INIT_RAM_1F = 288'd0;
    parameter [287:0] INIT_RAM_20 = 288'd0;
    parameter [287:0] INIT_RAM_21 = 288'd0;
    parameter [287:0] INIT_RAM_22 = 288'd0;
    parameter [287:0] INIT_RAM_23 = 288'd0;
    parameter [287:0] INIT_RAM_24 = 288'd0;
    parameter [287:0] INIT_RAM_25 = 288'd0;
    parameter [287:0] INIT_RAM_26 = 288'd0;
    parameter [287:0] INIT_RAM_27 = 288'd0;
    parameter [287:0] INIT_RAM_28 = 288'd0;
    parameter [287:0] INIT_RAM_29 = 288'd0;
    parameter [287:0] INIT_RAM_2A = 288'd0;
    parameter [287:0] INIT_RAM_2B = 288'd0;
    parameter [287:0] INIT_RAM_2C = 288'd0;
    parameter [287:0] INIT_RAM_2D = 288'd0;
    parameter [287:0] INIT_RAM_2E = 288'd0;
    parameter [287:0] INIT_RAM_2F = 288'd0;
    parameter [287:0] INIT_RAM_30 = 288'd0;
    parameter [287:0] INIT_RAM_31 = 288'd0;
    parameter [287:0] INIT_RAM_32 = 288'd0;
    parameter [287:0] INIT_RAM_33 = 288'd0;
    parameter [287:0] INIT_RAM_34 = 288'd0;
    parameter [287:0] INIT_RAM_35 = 288'd0;
    parameter [287:0] INIT_RAM_36 = 288'd0;
    parameter [287:0] INIT_RAM_37 = 288'd0;
    parameter [287:0] INIT_RAM_38 = 288'd0;
    parameter [287:0] INIT_RAM_39 = 288'd0;
    parameter [287:0] INIT_RAM_3A = 288'd0;
    parameter [287:0] INIT_RAM_3B = 288'd0;
    parameter [287:0] INIT_RAM_3C = 288'd0;
    parameter [287:0] INIT_RAM_3D = 288'd0;
    parameter [287:0] INIT_RAM_3E = 288'd0;
    parameter [287:0] INIT_RAM_3F = 288'd0;
    output reg [35:0] DO;
    input [35:0] DI;
    input [2:0] BLKSEL;
    input [13:0] AD;
    input WRE, CLK, CE, OCE, RESET;

    reg [8:0] mem [0:2047];
    localparam L = BIT_WIDTH == 36 ? 5 : BIT_WIDTH == 18 ? 4 : 3;
    localparam U = BIT_WIDTH / 9;
    wire [10:0] a = (AD >> L) * U;
    integer i;
    always @(posedge CLK) begin
        if (RESET) DO <= 36'd0;
        else if (CE) begin
            for (i = 0; i < 4; i = i + 1)
                if (!WRE || WRITE_MODE == 2'b10) DO[9*i +: 9] <= (i < U) ? mem[a + i] : 9'd0;
                else if (WRITE_MODE == 2'b01) DO[9*i +: 9] <= (i < U) ? DI[9*i +: 9] : 9'd0;
            if (WRE) for (i = 0; i < U; i = i + 1) mem[a + i] <= DI[9*i +: 9];
        end
    end
endmodule
