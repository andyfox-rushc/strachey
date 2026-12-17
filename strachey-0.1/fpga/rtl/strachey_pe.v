// strachey_pe -- one processing element of the Strachey overlay (FPGA version).
//
// A statically scheduled, in-order micro-processor built for block RAM:
//
//   F  IMEM (BRAM, synchronous read) -> instruction register `ir`
//   R  issue: register-file read addresses go to three RF copies (one per
//      operand; each a simple dual-port BRAM: 1 write port + 1 read port)
//   X  execute: operands arrive (plus a one-entry write bypass, so a
//      dependent instruction can issue in the very slot its operand is
//      written); single-cycle ALU, 3-stage pipelined multiplier, iterative
//      floor divider; results go to the single RF write port and/or the
//      network output register.
//
// There is no hazard detection, stalling or arbitration.  strachey/overlay.py
// schedules every instruction to an exact slot under this contract:
//   issued in slot s: occupies occ slots (1; NOP aux; DIV/MOD aux+2),
//   result written in slot s+lat (1; MUL 3; DIV/MOD aux+2), readable by an
//   instruction issued in that same slot; a piggybacked copy lands in the
//   destination PE in slot s+lat+1, a SEND in slot s+2.  At most one RF write
//   per PE per slot (local results and network writes share the port) and
//   one outgoing transfer per PE per slot.
//   ("written in slot w" = at the clock edge that ends cycle w.)
//
// Register banking: an operand with its flag set addresses a slot pair; reads
// use addr ^ parity (current value), writes addr ^ ~parity (next value).
//
// Instruction fields, LSB first:
//   op[6] dst[AW] df a[AW] af b[AW] bf c[AW] cf aux[16] imm[W] ren rdf rpe[8] raddr[AW]
`include "strachey_defs.vh"

module strachey_pe #(
    parameter W  = 64,
    parameter AW = 10,
    parameter IW = 10,
    parameter PW = 8
) (
    input  wire          clk,
    input  wire          rst,
    input  wire          start,
    input  wire          parity,
    input  wire          clear,
    output wire          done,
    output reg           fail,
    output reg  [15:0]   fail_id,
    input  wire          imem_we,
    input  wire [IW-1:0] imem_addr,
    input  wire [1:0]    imem_part,
    input  wire [63:0]   imem_wdata,
    input  wire          nw_en,       // network / I/O / host write (shares the RF write port)
    input  wire [AW-1:0] nw_addr,
    input  wire [W-1:0]  nw_data,
    input  wire [AW-1:0] io_raddr,    // read port for I/O and host (when idle); 1-cycle latency
    output wire [W-1:0]  io_rdata,
    output reg           no_valid,
    output reg  [PW-1:0] no_pe,
    output reg  [AW-1:0] no_addr,
    output reg  [W-1:0]  no_data
);
    localparam IWD   = 36 + 5 * AW + W;
    localparam P_DST = 6;
    localparam P_A   = 7 + AW;
    localparam P_B   = 8 + 2 * AW;
    localparam P_C   = 9 + 3 * AW;
    localparam P_AUX = 10 + 4 * AW;
    localparam P_IMM = 26 + 4 * AW;
    localparam P_REN = 26 + 4 * AW + W;

    // ------------------------------------------------------------ IMEM (F)
    (* ram_style = "block" *) reg [IWD-1:0] imem [0:(1<<IW)-1];
    reg [127:0] istage;
    integer ii;
    initial for (ii = 0; ii < (1 << IW); ii = ii + 1) imem[ii] = `OP_END;   // empty program
    wire [191:0] iword = {imem_wdata, istage};
    always @(posedge clk)
        if (imem_we) begin
            if (imem_part == 2'd0) istage[63:0] <= imem_wdata;
            else if (imem_part == 2'd1) istage[127:64] <= imem_wdata;
            else imem[imem_addr] <= iword[IWD-1:0];
        end

    reg          running;
    reg [IW-1:0] pc;
    reg [IWD-1:0] ir;
    reg [15:0]   rstep;

    wire [5:0]    op    = ir[5:0];
    wire [AW-1:0] f_dst = ir[P_DST +: AW];
    wire          f_df  = ir[P_DST + AW];
    wire [AW-1:0] f_a   = ir[P_A +: AW];
    wire          f_af  = ir[P_A + AW];
    wire [AW-1:0] f_b   = ir[P_B +: AW];
    wire          f_bf  = ir[P_B + AW];
    wire [AW-1:0] f_c   = ir[P_C +: AW];
    wire          f_cf  = ir[P_C + AW];
    wire [15:0]   aux   = ir[P_AUX +: 16];
    wire [W-1:0]  imm   = ir[P_IMM +: W];
    wire          f_ren = ir[P_REN];
    wire          f_rdf = ir[P_REN + 1];
    wire [7:0]    f_rpe = ir[P_REN + 2 +: 8];
    wire [AW-1:0] f_ra  = ir[P_REN + 10 +: AW];

    wire is_divop = (op == `OP_DIV) || (op == `OP_MOD);
    wire [16:0] occ   = (op == `OP_NOP) ? {1'b0, aux} : is_divop ? {1'b0, aux} + 17'd2 : 17'd1;
    wire active       = running && (op != `OP_END);
    wire issue_last   = ({1'b0, rstep} == occ - 17'd1);
    wire advance      = active && issue_last;
    wire launch       = active && (rstep == 16'd0) && (op != `OP_NOP);
    wire [IW-1:0] faddr = start ? {IW{1'b0}} : (advance ? pc + 1'b1 : pc);

    always @(posedge clk) begin
        ir <= imem[faddr];
        pc <= faddr;
    end

    // ------------------------------------------------------- register file
    wire [AW-1:0] ra = f_a ^ {{(AW-1){1'b0}}, f_af & parity};
    wire [AW-1:0] rb = f_b ^ {{(AW-1){1'b0}}, f_bf & parity};
    wire [AW-1:0] rc = running ? (f_c ^ {{(AW-1){1'b0}}, f_cf & parity}) : io_raddr;

    reg          we;
    reg [AW-1:0] wa;
    reg [W-1:0]  wdat;
    (* ram_style = "block" *) reg [W-1:0] rfa [0:(1<<AW)-1];
    (* ram_style = "block" *) reg [W-1:0] rfb [0:(1<<AW)-1];
    (* ram_style = "block" *) reg [W-1:0] rfc [0:(1<<AW)-1];
    reg [W-1:0] qa, qb, qc;
    always @(posedge clk) begin
        if (we) rfa[wa] <= wdat;
        qa <= rfa[ra];
    end
    always @(posedge clk) begin
        if (we) rfb[wa] <= wdat;
        qb <= rfb[rb];
    end
    always @(posedge clk) begin
        if (we) rfc[wa] <= wdat;
        qc <= rfc[rc];
    end
    assign io_rdata = qc;

    // one-entry bypass: the write performed at the edge where the operands
    // were read
    reg          fw_v;
    reg [AW-1:0] fw_a;
    reg [W-1:0]  fw_d;
    always @(posedge clk) begin
        fw_v <= we;
        fw_a <= wa;
        fw_d <= wdat;
    end

    // ----------------------------------------------------------- X stage
    reg          x_v;
    reg [5:0]    x_op;
    reg [AW-1:0] x_ra, x_rb, x_rc, x_wd, x_rwa;
    reg [15:0]   x_aux;
    reg [W-1:0]  x_imm;
    reg          x_ren;
    reg [PW-1:0] x_rpe;
    always @(posedge clk) begin
        x_v <= launch && !rst;
        if (launch) begin
            x_op  <= op;
            x_ra  <= ra;
            x_rb  <= rb;
            x_rc  <= rc;
            x_wd  <= f_dst ^ {{(AW-1){1'b0}}, f_df & ~parity};
            x_rwa <= f_ra  ^ {{(AW-1){1'b0}}, f_rdf & ~parity};
            x_aux <= aux;
            x_imm <= imm;
            x_ren <= f_ren;
            x_rpe <= f_rpe[PW-1:0];
        end
    end

    wire signed [W-1:0] va = (fw_v && fw_a == x_ra) ? fw_d : qa;
    wire signed [W-1:0] vb = (fw_v && fw_a == x_rb) ? fw_d : qb;
    wire signed [W-1:0] vc = (fw_v && fw_a == x_rc) ? fw_d : qc;
    wire signed [W-1:0] si = x_imm;

    reg signed [W-1:0] alu, msum;
    reg                wr1;     // single-cycle result to write
    always @* begin
        msum = 0;
        wr1  = 1'b1;
        case (x_op)
            `OP_MOV:    alu = va;
            `OP_ADD:    alu = va + vb;
            `OP_SUB:    alu = va - vb;
            `OP_NEG:    alu = -va;
            `OP_ABS:    alu = va < 0 ? -va : va;
            `OP_MIN:    alu = va < vb ? va : vb;
            `OP_MAX:    alu = va > vb ? va : vb;
            `OP_EQ:     alu = {{(W-1){1'b0}}, va == vb};
            `OP_NE:     alu = {{(W-1){1'b0}}, va != vb};
            `OP_LT:     alu = {{(W-1){1'b0}}, va <  vb};
            `OP_LE:     alu = {{(W-1){1'b0}}, va <= vb};
            `OP_AND:    alu = va & vb;
            `OP_OR:     alu = va | vb;
            `OP_XOR:    alu = va ^ vb;
            `OP_NOT:    alu = va ^ 1;
            `OP_MUX:    alu = va[0] ? vb : vc;
            `OP_MADD: begin msum = va + vb; alu = msum >= si ? msum - si : msum; end
            `OP_MSUB: begin msum = va - vb; alu = msum < 0 ? msum + si : msum; end
            `OP_MNEG:   alu = va == 0 ? 0 : si - va;
            `OP_ANDI:   alu = va & si;
            `OP_SRAI:   alu = va >>> x_imm[6:0];
            `OP_SAT:    alu = va < vb ? vb : (va > si ? si : va);
            `OP_NARROW: alu = va < vc ? vc : (va > si ? si : va);
            default: begin alu = 0; wr1 = 1'b0; end   // SEND, ASSERT, MUL, DIV, MOD
        endcase
    end
    wire narrow_bad = (va < vc) || (va > si);

    // ------------------------------------------- pipelined multiplier (lat 3)
    reg          m1_v, m2_v, m1_ren, m2_ren;
    reg [AW-1:0] m1_wd, m2_wd, m1_rwa, m2_rwa;
    reg [PW-1:0] m1_rpe, m2_rpe;
    reg [W-1:0]  m1_p, m2_p;
    always @(posedge clk) begin
        m1_v <= x_v && x_op == `OP_MUL;
        m1_p <= va * vb;
        m1_wd <= x_wd; m1_rwa <= x_rwa; m1_rpe <= x_rpe; m1_ren <= x_ren;
        m2_v <= m1_v;
        m2_p <= m1_p;
        m2_wd <= m1_wd; m2_rwa <= m1_rwa; m2_rpe <= m1_rpe; m2_ren <= m1_ren;
    end

    // ------------------------------------------- iterative floor divider
    reg          d_busy, d_isdiv, d_xneg, d_ren;
    reg [15:0]   d_left;
    reg signed [W-1:0] d_d;
    reg [W-1:0]  d_ud, d_dsh, d_q;
    reg [W:0]    d_rem;
    reg [AW-1:0] d_wd, d_rwa;
    reg [PW-1:0] d_rpe;
    wire [W-1:0] ux = va[W-1] ? -va : va;
    wire [W-1:0] ud = vb[W-1] ? -vb : vb;
    wire [W:0]   rem2 = {d_rem[W-1:0], d_dsh[W-1]};
    wire signed [W-1:0] q_tr = (d_xneg ^ d_d[W-1]) ? -$signed(d_q) : $signed(d_q);
    wire signed [W-1:0] r_tr = d_xneg ? -$signed(d_rem[W-1:0]) : $signed(d_rem[W-1:0]);
    wire         adj  = (r_tr != 0) && (r_tr[W-1] != d_d[W-1]);
    wire signed [W-1:0] d_res = d_isdiv ? (adj ? q_tr - 1 : q_tr) : (adj ? r_tr + d_d : r_tr);
    wire         d_fin = d_busy && d_left == 16'd0;

    always @(posedge clk) begin
        if (rst) d_busy <= 1'b0;
        else if (x_v && (x_op == `OP_DIV || x_op == `OP_MOD)) begin
            d_busy <= 1'b1;
            d_isdiv <= x_op == `OP_DIV;
            d_left <= x_aux;
            d_xneg <= va[W-1];
            d_d    <= vb;
            d_ud   <= ud;
            d_rem  <= {1'b0, ux >> x_aux};
            d_dsh  <= ux << (W - x_aux);
            d_q    <= {W{1'b0}};
            d_wd <= x_wd; d_rwa <= x_rwa; d_rpe <= x_rpe; d_ren <= x_ren;
        end else if (d_busy) begin
            if (d_left != 16'd0) begin
                if (rem2 >= {1'b0, d_ud}) begin
                    d_rem <= rem2 - {1'b0, d_ud};
                    d_q   <= {d_q[W-2:0], 1'b1};
                end else begin
                    d_rem <= rem2;
                    d_q   <= {d_q[W-2:0], 1'b0};
                end
                d_dsh  <= d_dsh << 1;
                d_left <= d_left - 1'b1;
            end else
                d_busy <= 1'b0;
        end
    end

    // ------------------------------------- write port and network output
    // The schedule guarantees at most one source per cycle for each.
    always @* begin
        we = 1'b0; wa = {AW{1'b0}}; wdat = {W{1'b0}};
        if (nw_en)                  begin we = 1'b1; wa = nw_addr; wdat = nw_data; end
        else if (x_v && wr1)        begin we = 1'b1; wa = x_wd;    wdat = alu;     end
        else if (m2_v)              begin we = 1'b1; wa = m2_wd;   wdat = m2_p;    end
        else if (d_fin)             begin we = 1'b1; wa = d_wd;    wdat = d_res;   end
    end

    always @(posedge clk) begin
        no_valid <= 1'b0;
        if (x_v && x_op == `OP_SEND) begin
            no_valid <= 1'b1; no_pe <= x_aux[PW-1:0]; no_addr <= x_wd; no_data <= va;
        end else if (x_v && wr1 && x_ren) begin
            no_valid <= 1'b1; no_pe <= x_rpe; no_addr <= x_rwa; no_data <= alu;
        end else if (m2_v && m2_ren) begin
            no_valid <= 1'b1; no_pe <= m2_rpe; no_addr <= m2_rwa; no_data <= m2_p;
        end else if (d_fin && d_ren) begin
            no_valid <= 1'b1; no_pe <= d_rpe; no_addr <= d_rwa; no_data <= d_res;
        end
        if (rst) no_valid <= 1'b0;
    end

    // ---------------------------------------------------------- sequencer
    always @(posedge clk) begin
        if (rst) begin
            running <= 1'b0;
            rstep   <= 16'd0;
            fail    <= 1'b0;
            fail_id <= 16'd0;
        end else begin
            if (clear) fail <= 1'b0;
            if (start) begin
                running <= 1'b1;
                rstep   <= 16'd0;
            end else if (running) begin
                if (op == `OP_END) running <= 1'b0;
                else if (issue_last) rstep <= 16'd0;
                else rstep <= rstep + 1'b1;
            end
            if (x_v && !fail) begin
                if (x_op == `OP_ASSERT && va == 0) begin
                    fail <= 1'b1; fail_id <= x_aux;
                end
                if (x_op == `OP_NARROW && narrow_bad && vb[0]) begin
                    fail <= 1'b1; fail_id <= x_aux;
                end
            end
        end
    end

    assign done = !running && !start && !x_v && !m1_v && !m2_v && !d_busy;
endmodule
