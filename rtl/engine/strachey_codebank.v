// strachey_codebank -- the read-only part of an image, shared by two cores (M4).
//
// CODE (template nodes), ROOT (root tuples), TDESC (template descriptors) and the type ranges
// TLO/THI are written only while an image is loaded and are the same for every core. Each is
// a true dual-port block RAM here: port A is the loader's write port and core A's read port
// (they never meet: images are loaded while the engine is idle), port B is core B's read port.
// So one copy serves two cores, where M1 kept one per core.
//
// The read ports behave exactly as the core's own memories did: a registered address, data
// the next cycle, and for CODE and the type tables an enable that freezes the output while the
// core's pipeline stalls.
// keep_hierarchy and keep: Vivado 2025.2, optimising across this module's boundary, dropped the
// loader's address from the ROOT port's mux (the address became core A's read address alone),
// so a loaded image's root tuples landed at the wrong words on the AC701 while every simulation
// of the RTL was right. Found by simulating the synthesised netlist (M7, docs/plan.md).
(* keep_hierarchy = "yes" *)
module strachey_codebank #(
    parameter CA = 12, parameter RA = 12, parameter TA = 8
) (
    input  wire          clk,
    // loader writes (regions 1..5, broadcast)
    input  wire          we,
    input  wire [2:0]    wsel,     // 1 CODE  2 ROOT  3 TDESC  4 TLO  5 THI
    input  wire [15:0]   waddr,    // CODE: node*4 + atom
    input  wire [63:0]   wdata,
    // core A
    input  wire          a_en,
    input  wire [CA-1:0] a_cra,  output reg [63:0] a_c0, a_c1, a_c2, a_c3,
    input  wire [RA-1:0] a_rra,  output reg [63:0] a_r,
    input  wire [TA-1:0] a_tra,  output reg [63:0] a_td, a_tlo, a_thi,
    // core B
    input  wire          b_en,
    input  wire [CA-1:0] b_cra,  output reg [63:0] b_c0, b_c1, b_c2, b_c3,
    input  wire [RA-1:0] b_rra,  output reg [63:0] b_r,
    input  wire [TA-1:0] b_tra,  output reg [63:0] b_td, b_tlo, b_thi
);
    reg [63:0] code0 [0:(1<<CA)-1];
    reg [63:0] code1 [0:(1<<CA)-1];
    reg [63:0] code2 [0:(1<<CA)-1];
    reg [63:0] code3 [0:(1<<CA)-1];
    reg [63:0] root  [0:(1<<RA)-1];
    reg [63:0] tdesc [0:(1<<TA)-1];
    reg [63:0] tlo   [0:(1<<TA)-1];
    reg [63:0] thi   [0:(1<<TA)-1];

    wire w_code = we && wsel == 3'd1;
    wire w_root = we && wsel == 3'd2;
    wire w_t    = we && (wsel == 3'd3 || wsel == 3'd4 || wsel == 3'd5);
    // port A: the loader's address while it writes, else core A's
    (* keep = "true" *) wire [CA-1:0] ca = w_code ? waddr[CA+1:2] : a_cra;
    (* keep = "true" *) wire [RA-1:0] ra = w_root ? waddr[RA-1:0] : a_rra;
    (* keep = "true" *) wire [TA-1:0] ta = w_t    ? waddr[TA-1:0] : a_tra;

    always @(posedge clk) begin
        if (w_code && waddr[1:0] == 2'd0) code0[ca] <= wdata;
        if (w_code && waddr[1:0] == 2'd1) code1[ca] <= wdata;
        if (w_code && waddr[1:0] == 2'd2) code2[ca] <= wdata;
        if (w_code && waddr[1:0] == 2'd3) code3[ca] <= wdata;
        if (a_en) begin a_c0 <= code0[ca]; a_c1 <= code1[ca]; a_c2 <= code2[ca]; a_c3 <= code3[ca]; end
    end
    always @(posedge clk)
        if (b_en) begin b_c0 <= code0[b_cra]; b_c1 <= code1[b_cra]; b_c2 <= code2[b_cra]; b_c3 <= code3[b_cra]; end

    always @(posedge clk) begin
        if (w_root) root[ra] <= wdata;
        a_r <= root[ra];
    end
    always @(posedge clk) b_r <= root[b_rra];

    always @(posedge clk) begin
        if (we && wsel == 3'd3) tdesc[ta] <= wdata;
        if (we && wsel == 3'd4) tlo[ta]   <= wdata;
        if (we && wsel == 3'd5) thi[ta]   <= wdata;
        if (a_en) begin a_td <= tdesc[ta]; a_tlo <= tlo[ta]; a_thi <= thi[ta]; end
    end
    always @(posedge clk)
        if (b_en) begin b_td <= tdesc[b_tra]; b_tlo <= tlo[b_tra]; b_thi <= thi[b_tra]; end
endmodule
