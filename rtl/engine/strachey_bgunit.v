// strachey_bgunit -- one of the engine's NBG background units (strachey_engine).
//
// The stimulus of system input k at (tick, lane) is lo_k + H(seed, tick ^ H(k, lane)) mod card_k,
// and output k at (tick, lane) adds H(v_k, tick ^ H(k, lane ^ 5157h)) to the checksum (spec §4.4,
// strachey-0.1/strachey/ref.py). Unit J handles the inputs k = J, J + NBG, J + 2 NBG, ... and the
// outputs k = J - R, J - R + NBG, ... (R = NBG / 2: an input and the output of the same number go
// to different units, so a small design's folding and drawing run side by side). It keeps their
// slice of the tables (local index m: k = J + NBG m for an input, k + R = J + NBG m for an output)
// and its own hash unit and divider, so NBG units draw and fold NBG ports at a time. The checksum
// is a sum, so the order in which the units fold does not change it.
//
// Jobs (start pulse; the unit is busy until it returns to idle):
//   do_lane: lin[m] = H(k, lane) for inputs, lout[m] = H(k, lane ^ 5157h) for outputs
//   do_fold: for each output k, add H(outv[k], ft ^ lout[k]) (sum_v pulses with sum_y)
//   do_pref: for each input k, sb[k] = lo_k + H(seed, pt ^ lin[k]) mod card_k
// do_fold and do_pref may be asked together: the fold runs first.
module strachey_bgunit #(
    parameter J = 0,
    parameter NBG = 1,
    parameter XA = 8,
    parameter DIVB = 4                      // divider: quotient bits per step
) (
    input  wire        clk,
    input  wire        rst,
    input  wire        start,
    input  wire        do_lane, do_fold, do_pref,
    input  wire [63:0] lane, ft, pt, seed, nin, nout,
    // writes of the controller's tables, for the ports of this unit: the host's (lo, card) and
    // the outputs of the last tick
    input  wire        lo_we, cd_we,
    input  wire [XA-1:0] w_k,
    input  wire [63:0] w_d,
    input  wire        ov_we,
    input  wire [XA-1:0] ov_k,
    input  wire [63:0] ov_d,
    // the controller reads the drawn stimulus of port k = J + NBG * sb_m
    input  wire [XA-1:0] sb_ra,             // local index
    output reg  [63:0] sb_q,
    output wire        idle,
    output reg         sum_v,               // a term for the checksum
    output reg  [63:0] sum_y
);
    localparam L = (NBG <= 1) ? 0 : $clog2(NBG);
    localparam N = (1 << XA) >> L;            // ports per unit
    localparam MA = (XA > L) ? XA - L : 1;
    localparam R = NBG / 2;                   // outputs are rotated by R units

    (* ram_style = "distributed" *) reg [63:0] lin_m  [0:N-1];
    (* ram_style = "distributed" *) reg [63:0] lout_m [0:N];   // outputs: one more (k + R)
    (* ram_style = "distributed" *) reg [63:0] sb_m   [0:N-1];
    (* ram_style = "distributed" *) reg [63:0] lo_m   [0:N-1];
    (* ram_style = "distributed" *) reg [63:0] cd_m   [0:N-1];
    (* ram_style = "distributed" *) reg [63:0] ov_m   [0:N];

    wire mine = (NBG <= 1) || ((w_k & (NBG - 1)) == J);
    wire [XA:0] ov_kr = {1'b0, ov_k} + R;
    wire ov_mine = (NBG <= 1) || ((ov_kr & (NBG - 1)) == J);
    wire [MA-1:0] w_m = w_k >> L;
    wire [MA:0] ov_m_a = ov_kr >> L;

    reg  [MA:0]   xa;                         // local table address
    reg  [63:0]   lin_q, lout_q, lo_q, cd_q, ov_q;
    reg           lin_we, lout_we, sb_we;
    reg  [MA:0]   t_wa;
    reg  [63:0]   t_wd;
    always @(posedge clk) begin
        if (lo_we && mine) lo_m[w_m] <= w_d;
        if (cd_we && mine) cd_m[w_m] <= w_d;
        if (ov_we && ov_mine) ov_m[ov_m_a] <= ov_d;
        if (lin_we)  lin_m[t_wa[MA-1:0]] <= t_wd;
        if (lout_we) lout_m[t_wa] <= t_wd;
        if (sb_we)   sb_m[t_wa[MA-1:0]]  <= t_wd;
        lin_q <= lin_m[xa[MA-1:0]]; lout_q <= lout_m[xa]; lo_q <= lo_m[xa[MA-1:0]]; cd_q <= cd_m[xa[MA-1:0]];
        ov_q <= ov_m[xa];
        sb_q <= sb_m[sb_ra[MA-1:0]];
    end

    reg          h_go;  reg [63:0] h_a, h_b;  wire h_done;  wire [63:0] h_y;
    strachey_hash hash (.clk(clk), .rst(rst), .start(h_go), .a(h_a), .b(h_b), .done(h_done), .y(h_y));
    reg          d_go;  reg [63:0] d_n, d_d;  wire d_done;  wire [127:0] d_q;  wire [63:0] d_r;
    strachey_div #(.B(DIVB)) sdiv (.clk(clk), .rst(rst), .start(d_go), .n({64'd0, d_n}), .d(d_d), .done(d_done), .q(d_q), .r(d_r));

    localparam [3:0] S_IDLE = 0, S_L0 = 1, S_L1 = 2, S_L2 = 3, S_F0 = 4, S_F1 = 5, S_F2 = 6, S_F3 = 7,
                     S_P0 = 8, S_P1 = 9, S_P2 = 10, S_P3 = 11, S_P4 = 12;
    reg [3:0]  s;
    // k <= 2^XA + NBG: the port counts nin, nout are at most 2^XA (the loaders check it)
    localparam KW = XA + 2;
    reg [KW-1:0] k;                           // J + NBG * m: input k, output k - R
    wire [KW-1:0] nin_k = nin[KW-1:0], nout_k = nout[KW-1:0];
    reg [MA:0] m;
    reg        pref;
    assign idle = (s == S_IDLE);

    always @(posedge clk) begin
        h_go <= 1'b0; d_go <= 1'b0; sum_v <= 1'b0;
        lin_we <= 1'b0; lout_we <= 1'b0; sb_we <= 1'b0;
        if (rst) s <= S_IDLE;
        else case (s)
        S_IDLE: if (start) begin
            k <= J; m <= {(MA+1){1'b0}}; pref <= do_pref;
            s <= do_lane ? S_L0 : do_fold ? S_F0 : do_pref ? S_P0 : S_IDLE;
        end
        // ---- the lane's tables
        S_L0: if (k >= nin_k && k >= nout_k + R) s <= S_IDLE;
              else begin h_a <= {{(64-KW){1'b0}}, k}; h_b <= lane; h_go <= 1'b1; s <= S_L1; end
        S_L1: if (h_done) begin
            lin_we <= (k < nin_k); t_wa <= m; t_wd <= h_y;
            h_a <= {{(64-KW){1'b0}}, k - R[KW-1:0]}; h_b <= lane ^ 64'h5157; h_go <= 1'b1; s <= S_L2;
        end
        S_L2: if (h_done) begin
            lout_we <= (k >= R && k < nout_k + R); t_wa <= m; t_wd <= h_y;
            k <= k + NBG; m <= m + 1'b1; s <= S_L0;
        end
        // ---- fold the outputs of tick ft (table reads are registered: an address set in one
        // state is read at the end of the next)
        S_F0: if (k >= nout_k + R) begin k <= J; m <= {(MA+1){1'b0}}; s <= pref ? S_P0 : S_IDLE; end
              else if (k < R) begin k <= k + NBG; m <= m + 1'b1; end     // no output k - R < 0
              else begin xa <= m; s <= S_F1; end
        S_F1: s <= S_F2;
        S_F2: begin h_a <= ov_q; h_b <= ft ^ lout_q; h_go <= 1'b1; s <= S_F3; end
        S_F3: if (h_done) begin
            sum_v <= 1'b1; sum_y <= h_y;
            k <= k + NBG; m <= m + 1'b1; s <= S_F0;
        end
        // ---- draw the stimulus of tick pt
        S_P0: if (k >= nin_k) s <= S_IDLE;
              else begin xa <= m; s <= S_P1; end
        S_P1: s <= S_P2;
        S_P2: begin h_a <= seed; h_b <= pt ^ lin_q; h_go <= 1'b1; s <= S_P3; end
        S_P3: if (h_done) begin d_n <= h_y; d_d <= cd_q; d_go <= 1'b1; s <= S_P4; end
        S_P4: if (d_done) begin
            sb_we <= 1'b1; t_wa <= m; t_wd <= lo_q + d_r;
            k <= k + NBG; m <= m + 1'b1; s <= S_P0;
        end
        default: s <= S_IDLE;
        endcase
    end
endmodule
