// attention.sv -- one attention head in fixed point: a query against a key/value cache.
//
//   out = softmax(q . k_i) . v_i      over the cached tokens i
//
// A stream of (key, value) pairs fills a cache of L tokens (a ring: the oldest is overwritten).
// A query is answered in three phases, one cached token a cycle:
//   SCORE  s_i = q . k_i, and the largest score m;
//   WEIGH  w_i = 2^(-(m - s_i) / 2^SH), from a 16-entry table (w = 255 for the largest score),
//          summing the weights and the weighted values;
//   DIVIDE out[d] = (sum_i w_i * v_i[d]) / (sum_i w_i), rounded toward zero.
// The cache takes writes only while the block is idle; `busy` says when it is not.
//
// attention_top below is the test harness's top: a power-on reset, then a rare one (a cycle in
// 256), so that random stimulus reaches every phase. Translated into Strachey by
// `strachey verilog ... --top attention_top` (README, M7), every executor, and the AC701, must
// give the original RTL's checksum.
module attention #(
    parameter int D  = 4,    // head dimension
    parameter int L  = 8,    // cached tokens (a power of two)
    parameter int W  = 8,    // element width, signed
    parameter int SH = 12    // softmax temperature: each 2^SH of score below the largest divides a weight by sqrt(2)
) (
    input  logic                clk,
    input  logic                rst,
    input  logic                kv_valid,   // append (k_in, v_in) to the cache
    input  logic [D-1:0][W-1:0] k_in,
    input  logic [D-1:0][W-1:0] v_in,
    input  logic                q_valid,    // a query (taken when idle and the cache is not empty)
    input  logic [D-1:0][W-1:0] q_in,
    output logic                busy,
    output logic                out_valid,  // one cycle, with the result
    output logic [D-1:0][W-1:0] out
);
    localparam int LB = $clog2(L);
    localparam int SW = 2 * W + $clog2(D);          // a score: D products of two W-bit values
    localparam int AW = 8 + W + LB + 1;             // a weighted sum: L products of 8 and W bits

    typedef enum logic [1:0] {IDLE, SCORE, WEIGH, DIVIDE} state_t;
    state_t state;

    // the cache and the scores (memories: one read and one write a cycle)
    logic [D-1:0][W-1:0] kmem [0:L-1];
    logic [D-1:0][W-1:0] vmem [0:L-1];
    logic signed [SW-1:0] smem [0:L-1];

    logic [LB-1:0] wptr;          // next cache slot
    logic [LB:0]   count;         // tokens cached, up to L
    logic [LB-1:0] i;             // the token being processed
    logic [D-1:0][W-1:0] q;
    logic signed [SW-1:0] smax;
    logic [8+LB:0] wsum;          // sum of the weights
    logic [D-1:0][AW-1:0] acc;    // weighted sums of the values

    function automatic logic signed [SW-1:0] dot(input logic [D-1:0][W-1:0] a, input logic [D-1:0][W-1:0] b);
        dot = '0;
        for (int d = 0; d < D; d++) dot = dot + $signed(a[d]) * $signed(b[d]);
    endfunction

    // 255 * 2^(-k/2): a softmax weight, by how far a score lies below the largest
    function automatic logic [7:0] exp2neg(input logic [3:0] k);
        case (k)
            4'd0:  exp2neg = 8'd255;  4'd1:  exp2neg = 8'd180;  4'd2:  exp2neg = 8'd128;  4'd3:  exp2neg = 8'd90;
            4'd4:  exp2neg = 8'd64;   4'd5:  exp2neg = 8'd45;   4'd6:  exp2neg = 8'd32;   4'd7:  exp2neg = 8'd23;
            4'd8:  exp2neg = 8'd16;   4'd9:  exp2neg = 8'd11;   4'd10: exp2neg = 8'd8;    4'd11: exp2neg = 8'd6;
            4'd12: exp2neg = 8'd4;    4'd13: exp2neg = 8'd3;    4'd14: exp2neg = 8'd2;    default: exp2neg = 8'd1;
        endcase
    endfunction

    // this cycle's token
    logic signed [SW-1:0] s_now;
    logic [SW:0]          gap;
    logic [7:0]           w_now;
    always_comb begin
        s_now = dot(q, kmem[i]);
        gap   = SW'(smax) - SW'(smem[i]);              // smax >= every score: never negative
        w_now = (gap >> SH) > 15 ? 8'd0 : exp2neg(4'(gap >> SH));
    end
    wire last = (LB + 1)'(i) == count - 1'b1;

    always_ff @(posedge clk) begin
        out_valid <= 1'b0;
        if (rst) begin
            state <= IDLE; wptr <= '0; count <= '0; i <= '0;
        end else case (state)
            IDLE: begin
                if (kv_valid) begin
                    kmem[wptr] <= k_in;
                    vmem[wptr] <= v_in;
                    wptr <= wptr + 1'b1;
                    if (count != L) count <= count + 1'b1;
                end else if (q_valid && count != 0) begin
                    q <= q_in; i <= '0; state <= SCORE;
                end
            end
            SCORE: begin
                smem[i] <= s_now;
                if (i == 0 || s_now > smax) smax <= s_now;
                if (last) begin i <= '0; wsum <= '0; acc <= '0; state <= WEIGH; end
                else i <= i + 1'b1;
            end
            WEIGH: begin
                wsum <= wsum + w_now;
                for (int d = 0; d < D; d++)
                    acc[d] <= $signed(acc[d]) + $signed({1'b0, w_now}) * $signed(vmem[i][d]);
                if (last) state <= DIVIDE;
                else i <= i + 1'b1;
            end
            DIVIDE: begin
                for (int d = 0; d < D; d++)
                    out[d] <= W'($signed(acc[d]) / $signed({1'b0, wsum}));
                out_valid <= 1'b1;
                state <= IDLE;
            end
        endcase
    end

    assign busy = state != IDLE;
endmodule

// The top for random stimulus: reset for the first 4 cycles, then only when rst_sel is 0.
module attention_top (
    input  logic        clk,
    input  logic [7:0]  rst_sel,
    input  logic        kv_valid,
    input  logic [31:0] k_in,
    input  logic [31:0] v_in,
    input  logic        q_valid,
    input  logic [31:0] q_in,
    output logic        busy,
    output logic        out_valid,
    output logic [31:0] out
);
    logic [2:0] por = '0;
    always_ff @(posedge clk) if (!por[2]) por <= por + 1'b1;
    wire rst = !por[2] || rst_sel == 8'd0;

    attention #(.D(4), .L(8), .W(8)) u (
        .clk, .rst, .kv_valid, .k_in, .v_in, .q_valid, .q_in, .busy, .out_valid, .out);
endmodule
