// strachey_overlay -- the Strachey FPGA overlay: NPE processing elements, a
// statically scheduled crossbar, and a tick controller with on-chip stimulus
// and result checksumming.  Synthesised once; designs are loaded as data.
//
// A run of N ticks repeats three phases per tick:
//   PRE      for each input-table entry, generate this tick's value with the
//            deterministic splitmix64 stimulus shared with strachey/ref.py and
//            stracheyrun, and write it into the consuming PE's slot;
//   COMPUTE  all PEs run their scheduled programs from pc 0 until each has
//            reached END, drained its pipeline, and the network is empty;
//   POST     read every system output, fold it into the 64-bit checksum,
//            record the trace, check assertion / narrow failures, then flip
//            the register-bank parity (this commits every Strachey register).
//
// Host bus: 64-bit registers, 26-bit word address, writes take effect in one
// cycle, reads return host_rdata two cycles after host_addr is presented
// (hold the address).  Writes other than to control registers are only
// accepted while idle.
//   [25:22] region  [21:16] pe  [15:0] low
//   region 0  control/status (low = register number, see below)
//   region 1  input table:  low = entry*8 + field (0 pe 1 addr 2 lo 3 span 4 inner 5 pow2)
//   region 2  output table: low = entry*8 + field (0 pe 1 addr 2 bank-flag 3 inner)
//   region 3  trace memory (read)
//   region 4  register file of PE pe, slot low
//   region 5  instruction memory of PE pe: low = instr*4 + part (parts 0,1,2; part 2 commits)
`include "strachey_defs.vh"

module strachey_overlay #(
    parameter NPE    = 8,
    parameter W      = 64,
    parameter AW     = 10,
    parameter IW     = 10,
    parameter PW     = 8,
    parameter NIN    = 64,
    parameter NOUT   = 64,
    parameter NTRACE = 4096
) (
    input  wire        clk,
    input  wire        rst,
    input  wire        host_we,
    input  wire [25:0] host_addr,
    input  wire [63:0] host_wdata,
    output reg  [63:0] host_rdata,
    output wire        busy,
    output wire        failed_o
);
    localparam TW = $clog2(NTRACE);

    wire [3:0]  region  = host_addr[25:22];
    wire [5:0]  h_pe    = host_addr[21:16];
    wire [15:0] h_low   = host_addr[15:0];
    wire [12:0] h_entry = host_addr[15:3];
    wire [2:0]  h_field = host_addr[2:0];

    localparam S_IDLE = 0, S_PRE = 1, S_PHASH = 2, S_PDIV = 3, S_PWR = 4, S_CSTART = 5,
               S_CRUN = 6, S_POSTA = 7, S_POSTB = 8, S_PHASH2 = 9, S_NEXT = 10;
    reg [3:0]  state;
    reg [63:0] nticks, seed, tick, run_left, csum;
    reg [15:0] nin_n, nout_n;
    reg [63:0] trace_n;
    reg        parity, failed, done_flag;
    reg [31:0] fail_info;
    reg [63:0] fail_tick;
    reg [63:0] cyc_compute, cyc_total, cyc_tick, cyc_maxtick;
    assign busy = (state != S_IDLE);
    assign failed_o = failed;

    reg [PW-1:0] in_pe   [0:NIN-1];
    reg [AW-1:0] in_addr [0:NIN-1];
    reg [63:0]   in_lo   [0:NIN-1];
    reg [63:0]   in_span [0:NIN-1];
    reg [63:0]   in_inner[0:NIN-1];
    reg          in_pow2 [0:NIN-1];
    reg [PW-1:0] out_pe  [0:NOUT-1];
    reg [AW-1:0] out_addr[0:NOUT-1];
    reg          out_flag[0:NOUT-1];
    reg [63:0]   out_inner[0:NOUT-1];
    (* ram_style = "block" *) reg [63:0] trace [0:NTRACE-1];
    reg [TW:0]   trace_ptr;

    // ----------------------------------------------------------- PE array
    wire [NPE-1:0]    pe_done, pe_fail, no_valid;
    wire [NPE*16-1:0] pe_fail_id;
    wire [NPE*PW-1:0] no_pe;
    wire [NPE*AW-1:0] no_addr;
    wire [NPE*W-1:0]  no_data, io_rdata;
    reg  [NPE-1:0]    nw_en;
    reg  [NPE*AW-1:0] nw_addr;
    reg  [NPE*W-1:0]  nw_data;
    reg  [AW-1:0]     io_raddr;
    reg               pe_start, pe_clear;
    reg               iow_en;
    reg  [PW-1:0]     iow_pe;
    reg  [AW-1:0]     iow_addr;
    reg  [W-1:0]      iow_data;
    wire              idle = (state == S_IDLE);

    genvar g;
    generate
        for (g = 0; g < NPE; g = g + 1) begin : pe
            strachey_pe #(.W(W), .AW(AW), .IW(IW), .PW(PW)) u (
                .clk(clk), .rst(rst), .start(pe_start), .parity(parity), .clear(pe_clear),
                .done(pe_done[g]), .fail(pe_fail[g]), .fail_id(pe_fail_id[g*16 +: 16]),
                .imem_we(host_we && idle && region == 4'h5 && h_pe == g),
                .imem_addr(h_low[IW+1:2]), .imem_part(h_low[1:0]), .imem_wdata(host_wdata),
                .nw_en(nw_en[g]), .nw_addr(nw_addr[g*AW +: AW]), .nw_data(nw_data[g*W +: W]),
                .io_raddr(io_raddr), .io_rdata(io_rdata[g*W +: W]),
                .no_valid(no_valid[g]), .no_pe(no_pe[g*PW +: PW]),
                .no_addr(no_addr[g*AW +: AW]), .no_data(no_data[g*W +: W]));
        end
    endgenerate

    // Crossbar + write-port mux.  The compiler guarantees at most one
    // network write per destination per cycle, so an OR-reduction suffices.
    integer s, d;
    always @* begin
        for (d = 0; d < NPE; d = d + 1) begin
            nw_en[d] = 1'b0;
            nw_addr[d*AW +: AW] = {AW{1'b0}};
            nw_data[d*W +: W] = {W{1'b0}};
            if (host_we && idle && region == 4'h4 && h_pe == d) begin
                nw_en[d] = 1'b1;
                nw_addr[d*AW +: AW] = h_low[AW-1:0];
                nw_data[d*W +: W] = host_wdata[W-1:0];
            end else if (iow_en && iow_pe == d) begin
                nw_en[d] = 1'b1;
                nw_addr[d*AW +: AW] = iow_addr;
                nw_data[d*W +: W] = iow_data;
            end else begin
                for (s = 0; s < NPE; s = s + 1)
                    if (no_valid[s] && no_pe[s*PW +: PW] == d) begin
                        nw_en[d] = 1'b1;
                        nw_addr[d*AW +: AW] = nw_addr[d*AW +: AW] | no_addr[s*AW +: AW];
                        nw_data[d*W +: W] = nw_data[d*W +: W] | no_data[s*W +: W];
                    end
            end
        end
    end

    // ----------------------------------------------------- I/O datapath
    reg  [15:0] e;
    reg  [63:0] dsh, hv, outv;
    reg  [64:0] drem;
    reg  [6:0]  dcnt;
    reg         h_start;
    reg  [63:0] h_a, h_b;
    wire        h_done;
    wire [63:0] h_y;
    strachey_hash hash (.clk(clk), .rst(rst), .start(h_start), .a(h_a), .b(h_b), .done(h_done), .y(h_y));
    wire [64:0] drem2 = {drem[63:0], dsh[63]};
    wire signed [W-1:0] out_w = io_rdata[out_pe[e]*W +: W];

    always @* begin
        if (state == S_POSTA || state == S_POSTB)
            io_raddr = out_addr[e] ^ {{(AW-1){1'b0}}, out_flag[e] & parity};
        else
            io_raddr = h_low[AW-1:0];
    end

    integer k;
    always @(posedge clk) begin
        pe_start <= 1'b0;
        pe_clear <= 1'b0;
        iow_en   <= 1'b0;
        h_start  <= 1'b0;
        if (rst) begin
            state <= S_IDLE;
            tick <= 0; parity <= 0; csum <= 0; failed <= 0; done_flag <= 0;
            nticks <= 0; seed <= 1; nin_n <= 0; nout_n <= 0; trace_n <= 0;
            cyc_compute <= 0; cyc_total <= 0; cyc_maxtick <= 0; fail_info <= 0; fail_tick <= 0;
            trace_ptr <= 0; e <= 0;
        end else begin
            if (!idle) cyc_total <= cyc_total + 1;
            if (host_we && idle) begin
                case (region)
                    4'h0: case (h_low[7:0])
                        8'd0: begin
                            if (host_wdata[1]) begin   // reset run state
                                tick <= 0; parity <= 0; failed <= 0; done_flag <= 0;
                                trace_ptr <= 0; pe_clear <= 1'b1;
                            end
                            if (host_wdata[2]) begin   // clear checksum and counters
                                csum <= 0; cyc_compute <= 0; cyc_total <= 0; cyc_maxtick <= 0;
                            end
                            if (host_wdata[0] && nticks != 0) begin
                                run_left <= nticks; e <= 0; done_flag <= 0; state <= S_PRE;
                            end
                        end
                        8'd2:  nticks  <= host_wdata;
                        8'd3:  seed    <= host_wdata;
                        8'd8:  nin_n   <= host_wdata[15:0];
                        8'd9:  nout_n  <= host_wdata[15:0];
                        8'd10: trace_n <= host_wdata;
                        default: ;
                    endcase
                    4'h1: case (h_field)
                        3'd0: in_pe[h_entry]    <= host_wdata[PW-1:0];
                        3'd1: in_addr[h_entry]  <= host_wdata[AW-1:0];
                        3'd2: in_lo[h_entry]    <= host_wdata;
                        3'd3: in_span[h_entry]  <= host_wdata;
                        3'd4: in_inner[h_entry] <= host_wdata;
                        3'd5: in_pow2[h_entry]  <= host_wdata[0];
                        default: ;
                    endcase
                    4'h2: case (h_field)
                        3'd0: out_pe[h_entry]    <= host_wdata[PW-1:0];
                        3'd1: out_addr[h_entry]  <= host_wdata[AW-1:0];
                        3'd2: out_flag[h_entry]  <= host_wdata[0];
                        3'd3: out_inner[h_entry] <= host_wdata;
                        default: ;
                    endcase
                    default: ;
                endcase
            end
            case (state)
                S_PRE:
                    if (e == nin_n) state <= S_CSTART;
                    else begin
                        h_start <= 1'b1; h_a <= seed; h_b <= tick ^ in_inner[e];
                        state <= S_PHASH;
                    end
                S_PHASH:
                    if (h_done) begin
                        if (in_pow2[e]) begin
                            drem <= {1'b0, h_y & (in_span[e] - 1)};
                            state <= S_PWR;
                        end else begin
                            drem <= 0; dsh <= h_y; dcnt <= 7'd64; state <= S_PDIV;
                        end
                    end
                S_PDIV: begin          // unsigned h mod span, one bit per cycle
                    drem <= (drem2 >= {1'b0, in_span[e]}) ? drem2 - {1'b0, in_span[e]} : drem2;
                    dsh  <= dsh << 1;
                    dcnt <= dcnt - 1'b1;
                    if (dcnt == 7'd1) state <= S_PWR;
                end
                S_PWR: begin
                    iow_en <= 1'b1; iow_pe <= in_pe[e]; iow_addr <= in_addr[e];
                    iow_data <= in_lo[e] + drem[63:0];
                    e <= e + 1'b1;
                    state <= S_PRE;
                end
                S_CSTART: begin
                    pe_start <= 1'b1; cyc_tick <= 0; state <= S_CRUN;
                end
                S_CRUN: begin
                    cyc_tick <= cyc_tick + 1;
                    cyc_compute <= cyc_compute + 1;
                    if (cyc_tick > 1 && &pe_done && ~|no_valid) begin
                        if (cyc_tick > cyc_maxtick) cyc_maxtick <= cyc_tick;
                        if (|pe_fail) begin
                            failed <= 1'b1;
                            fail_tick <= tick;
                            for (k = NPE - 1; k >= 0; k = k - 1)
                                if (pe_fail[k]) fail_info <= (k << 16) | pe_fail_id[k*16 +: 16];
                            state <= S_IDLE;
                        end else begin
                            e <= 0; state <= S_POSTA;
                        end
                    end
                end
                S_POSTA:                // present the read address (1-cycle RF read)
                    if (e == nout_n) state <= S_NEXT;
                    else state <= S_POSTB;
                S_POSTB: begin
                    outv <= out_w;      // sign-extended to 64 bits
                    h_start <= 1'b1; h_a <= out_w; h_b <= tick ^ out_inner[e];
                    state <= S_PHASH2;
                end
                S_PHASH2:
                    if (h_done) begin
                        csum <= csum + h_y;
                        if (tick < trace_n && trace_ptr < NTRACE) begin
                            trace[trace_ptr[TW-1:0]] <= outv;
                            trace_ptr <= trace_ptr + 1'b1;
                        end
                        e <= e + 1'b1;
                        state <= S_POSTA;
                    end
                S_NEXT: begin
                    tick <= tick + 1;
                    parity <= ~parity;
                    run_left <= run_left - 1;
                    e <= 0;
                    if (run_left == 1) begin done_flag <= 1'b1; state <= S_IDLE; end
                    else state <= S_PRE;
                end
                default: ;
            endcase
        end
    end

    // --------------------------------------- host reads (2-cycle latency)
    reg [3:0]  rq_region;
    reg [5:0]  rq_pe;
    reg [63:0] rq_ctl, rq_trace;
    always @(posedge clk) begin
        rq_region <= region;
        rq_pe     <= h_pe;
        rq_trace  <= trace[h_low[TW-1:0]];
        case (h_low[7:0])
            8'd1:  rq_ctl <= {60'd0, failed, done_flag, 1'b0, busy};
            8'd2:  rq_ctl <= nticks;
            8'd3:  rq_ctl <= seed;
            8'd4:  rq_ctl <= tick;
            8'd5:  rq_ctl <= csum;
            8'd6:  rq_ctl <= {32'd0, fail_info};
            8'd7:  rq_ctl <= fail_tick;
            8'd11: rq_ctl <= cyc_compute;
            8'd12: rq_ctl <= cyc_total;
            8'd13: rq_ctl <= cyc_maxtick;
            8'd14: rq_ctl <= {16'd0, NPE[15:0], W[15:0], AW[7:0], IW[7:0]};
            8'd15: rq_ctl <= 64'h5354_5241_0001_0000;   // "STRA" magic, version 1.0
            default: rq_ctl <= 64'd0;
        endcase
    end
    wire signed [W-1:0] rd_pe_w = io_rdata[rq_pe*W +: W];
    wire signed [63:0]  rd_pe   = rd_pe_w;
    always @(posedge clk)
        case (rq_region)
            4'h0:    host_rdata <= rq_ctl;
            4'h3:    host_rdata <= rq_trace;
            4'h4:    host_rdata <= rd_pe;
            default: host_rdata <= 64'd0;
        endcase
endmodule
