// strachey_engine -- the Strachey parallel graph-reduction engine (M1).
//
// NCORES reduction cores (strachey_core) and a controller that runs the synchronous
// schedule of spec §4: per tick
//   1. stimulus: each system input k gets lo + sm64(seed ^ sm64(tick ^ sm64(k ^ sm64(lane)))) % card,
//      written into every core's state copy;
//   2. all cores reduce their instances' step templates in parallel (Theorem 4);
//   3. at the barrier, every register's next value is broadcast from its owner core into every
//      state copy, and each system output is folded into the checksum,
//      sm64(v ^ sm64(tick ^ sm64(k ^ sm64(lane ^ 0x5157)))).
// This is bit-exact with strachey-0.1/strachey/ref.py and cpp/src/reduce.cpp.
//
// Interface 0.2 adds interactive control for the prompt: a run can continue from the current
// state (tick numbering and checksum carry on), inputs can be held at host-written values instead
// of drawn, and the state vector (region 10) and the last tick's outputs (region 11) can be read
// and written by name.
//
// Interface 0.3 adds memories (image 0.2): each instance's memory area follows the registers in
// the state vector (words nstate .. nstate+nmem-1). The owner core reads and writes it in its
// own state copy during the tick (strachey_core), so the commit between ticks copies registers
// only; the area is initialised with the registers at the start of each lane, and a host read
// of a memory word comes from the owner core's copy.
//
// The host sees a word-addressed bus (26-bit address, 64-bit data); see engine_map.md.
// The image is placed by the host loader (cpp/src/device.cpp), which is where load-time
// adaptation happens: the same .sti runs on any NCORES.
`include "strachey_engine_defs.vh"
module strachey_engine #(
    parameter NCORES = 2,
    parameter CA = 12, parameter RA = 12, parameter TA = 8, parameter JA = 12,
    parameter SA = 12, parameter OA = 10, parameter HA = 10, parameter AA = 8,
    parameter XA = 8      // system inputs and outputs: 2^XA
) (
    input  wire        clk,
    input  wire        rst,
    input  wire        host_we,
    input  wire [25:0] host_addr,
    input  wire [63:0] host_wdata,
    output reg  [63:0] host_rdata,    // valid two cycles after host_addr
    output wire        busy,
    output reg         failed
);
    localparam CB = (NCORES <= 1) ? 1 : $clog2(NCORES);
    localparam [7:0] CA8 = CA, RA8 = RA, TA8 = TA, JA8 = JA, SA8 = SA, OA8 = OA, HA8 = HA, AA8 = AA, XA8 = XA;

    // ------------------------------------------------------------ registers
    reg [63:0] ticks, lanes, seed, nstate, nin, nout, nmem;
    reg [63:0] checksum, tick, lane, cycles;
    reg [63:0] f_tick, f_lane, f_info, f_value;
    reg        running, done_flag;
    reg        hold;                     // inputs are held at their current values (no stimulus)
    reg        stop_req;                 // stop at the next tick boundary
    assign busy = running;

    // controller memories
    reg [63:0]   init_m [0:(1<<SA)-1];   // initial value of each state word
    reg [CB-1:0] own_m  [0:(1<<SA)-1];   // core that computes each register
    reg [63:0]   outt_m [0:(1<<XA)-1];   // system output k: [15:0] owner core, [47:16] slot
    reg [63:0]   inlo_m [0:(1<<XA)-1];   // system input k: lo
    reg [63:0]   incd_m [0:(1<<XA)-1];   //                 card = hi - lo + 1
    reg [63:0]   shadow_m [0:(1<<SA)-1]; // a readable copy of the state vector (region 10)
    reg [63:0]   outv_m [0:(1<<XA)-1];   // system output values of the last tick (region 11)

    wire [3:0]  region = host_addr[25:22];
    wire [21:0] off    = host_addr[21:0];

    always @(posedge clk)
        if (host_we) case (region)
            4'd6: init_m[off[SA-1:0]] <= host_wdata;
            4'd7: own_m[off[SA-1:0]]  <= host_wdata[CB-1:0];
            4'd8: outt_m[off[XA-1:0]] <= host_wdata;
            4'd9: if (off[0]) incd_m[off[XA:1]] <= host_wdata; else inlo_m[off[XA:1]] <= host_wdata;
            default: ;
        endcase

    reg  [SA-1:0] m_sa;  reg [63:0] init_q; reg [CB-1:0] own_q;
    reg  [XA-1:0] m_xa;  reg [63:0] outt_q, inlo_q, incd_q;
    reg  [CB-1:0] own_h;                 // the owner of the state word the host reads
    always @(posedge clk) begin
        init_q <= init_m[m_sa]; own_q <= own_m[m_sa]; own_h <= own_m[off[SA-1:0]];
        outt_q <= outt_m[m_xa]; inlo_q <= inlo_m[m_xa]; incd_q <= incd_m[m_xa];
    end

    // ------------------------------------------------------------ cores
    // core writes: host image regions 1..5 broadcast, region 5 JOB per core, STATE from controller
    reg           c_we;  reg [2:0] c_wsel; reg [15:0] c_waddr; reg [63:0] c_wdata; reg [NCORES-1:0] c_wmask;
    reg           go;
    reg  [SA-1:0] n_ra;
    reg  [OA-1:0] o_ra;
    wire [NCORES-1:0]    c_done, c_failed, c_fkind;
    wire [64*NCORES-1:0] c_n, c_o, c_fval, c_red, c_x;
    wire [16*NCORES-1:0] c_finst, c_fidx;

    // the image's read-only part: one strachey_codebank per pair of cores
    localparam NB = (NCORES + 1) / 2;
    wire [NCORES-1:0]    k_en;
    wire [CA*NCORES-1:0] k_cra;  wire [RA*NCORES-1:0] k_rra;  wire [TA*NCORES-1:0] k_tra;
    wire [64*NCORES-1:0] k_c0, k_c1, k_c2, k_c3, k_r, k_td, k_tlo, k_thi;
    genvar g;
    generate for (g = 0; g < NB; g = g + 1) begin : bank
        localparam A = 2 * g, B = (2 * g + 1 < NCORES) ? 2 * g + 1 : 2 * g;   // an odd last core: B unused
        wire [63:0] bc0, bc1, bc2, bc3, br, btd, btlo, bthi;
        strachey_codebank #(.CA(CA), .RA(RA), .TA(TA)) u (
            .clk(clk), .we(c_we && c_wsel >= 3'd1 && c_wsel <= 3'd5), .wsel(c_wsel), .waddr(c_waddr), .wdata(c_wdata),
            .a_en(k_en[A]), .a_cra(k_cra[CA*A +: CA]), .a_c0(k_c0[64*A +: 64]), .a_c1(k_c1[64*A +: 64]),
            .a_c2(k_c2[64*A +: 64]), .a_c3(k_c3[64*A +: 64]),
            .a_rra(k_rra[RA*A +: RA]), .a_r(k_r[64*A +: 64]),
            .a_tra(k_tra[TA*A +: TA]), .a_td(k_td[64*A +: 64]), .a_tlo(k_tlo[64*A +: 64]), .a_thi(k_thi[64*A +: 64]),
            .b_en(B != A && k_en[B]), .b_cra(k_cra[CA*B +: CA]), .b_c0(bc0), .b_c1(bc1), .b_c2(bc2), .b_c3(bc3),
            .b_rra(k_rra[RA*B +: RA]), .b_r(br),
            .b_tra(k_tra[TA*B +: TA]), .b_td(btd), .b_tlo(btlo), .b_thi(bthi));
        if (B != A) begin : second
            assign k_c0[64*B +: 64] = bc0; assign k_c1[64*B +: 64] = bc1;
            assign k_c2[64*B +: 64] = bc2; assign k_c3[64*B +: 64] = bc3;
            assign k_r[64*B +: 64] = br;   assign k_td[64*B +: 64] = btd;
            assign k_tlo[64*B +: 64] = btlo; assign k_thi[64*B +: 64] = bthi;
        end
    end endgenerate

    generate for (g = 0; g < NCORES; g = g + 1) begin : core
        strachey_core #(.CA(CA), .RA(RA), .TA(TA), .JA(JA), .SA(SA), .OA(OA), .HA(HA), .AA(AA)) u (
            .clk(clk), .rst(rst),
            .we(c_we & c_wmask[g]), .wsel(c_wsel), .waddr(c_waddr), .wdata(c_wdata),
            .rd_en(k_en[g]),
            .c_ra(k_cra[CA*g +: CA]), .c0_q(k_c0[64*g +: 64]), .c1_q(k_c1[64*g +: 64]),
            .c2_q(k_c2[64*g +: 64]), .c3_q(k_c3[64*g +: 64]),
            .r_ra(k_rra[RA*g +: RA]), .r_q(k_r[64*g +: 64]),
            .t_ra(k_tra[TA*g +: TA]), .td_q(k_td[64*g +: 64]), .tlo_q(k_tlo[64*g +: 64]), .thi_q(k_thi[64*g +: 64]),
            .x_ra(off[SA-1:0]), .x_q(c_x[64*g +: 64]),
            .go(go), .done(c_done[g]),
            .n_raddr(n_ra), .n_rdata(c_n[64*g +: 64]),
            .o_raddr(o_ra), .o_rdata(c_o[64*g +: 64]),
            .failed(c_failed[g]), .fail_inst(c_finst[16*g +: 16]), .fail_kind(c_fkind[g]),
            .fail_idx(c_fidx[16*g +: 16]), .fail_value(c_fval[64*g +: 64]),
            .reductions(c_red[64*g +: 64]));
    end endgenerate

    // ------------------------------------------------------------ hash and divider
    reg          h_go;  reg [63:0] h_a, h_b;  wire h_done;  wire [63:0] h_y;
    strachey_hash hash (.clk(clk), .rst(rst), .start(h_go), .a(h_a), .b(h_b), .done(h_done), .y(h_y));
    reg          d_go;  reg [63:0] d_n, d_d;  wire d_done;  wire [127:0] d_q;  wire [63:0] d_r;
    strachey_div sdiv (.clk(clk), .rst(rst), .start(d_go), .n({64'd0, d_n}), .d(d_d), .done(d_done), .q(d_q), .r(d_r));

    // ------------------------------------------------------------ per-lane tables, stimulus buffer
    // The stimulus of input k at (tick, lane) is lo_k + H(seed, tick ^ H(k, lane)) mod card_k, and
    // output k at (tick, lane) adds H(out_k, tick ^ H(k, lane ^ 5157h)) to the checksum. The inner
    // hashes depend on the lane only: they are computed once per lane (E_LANE) into lin_m, lout_m.
    // The background unit (B_*) then needs one hash per input and per output each tick, and does
    // it while the cores evaluate: it folds the previous tick's outputs (from outv_m) into the
    // checksum and draws the next tick's stimulus into sb_m. Distributed RAM: the block RAM is
    // the cores'.
    (* ram_style = "distributed" *) reg [63:0] lin_m  [0:(1<<XA)-1];
    (* ram_style = "distributed" *) reg [63:0] lout_m [0:(1<<XA)-1];
    (* ram_style = "distributed" *) reg [63:0] sb_m   [0:(1<<XA)-1];
    reg  [XA-1:0] b_xa;                          // the background unit's table address
    reg  [63:0]   lin_q, lout_q, sb_q, b_ov_q, b_inlo_q, b_incd_q;
    reg  [XA-1:0] sb_ra;
    reg           lin_we, lout_we, sb_we;  reg [XA-1:0] l_wa, sb_wa;  reg [63:0] l_wd, sb_wd;
    always @(posedge clk) begin
        if (lin_we)  lin_m[l_wa]  <= l_wd;
        if (lout_we) lout_m[l_wa] <= l_wd;
        if (sb_we)   sb_m[sb_wa]  <= sb_wd;
        lin_q <= lin_m[b_xa]; lout_q <= lout_m[b_xa]; b_ov_q <= outv_m[b_xa];
        b_inlo_q <= inlo_m[b_xa]; b_incd_q <= incd_m[b_xa];
        sb_q <= sb_m[sb_ra];
    end
    localparam [3:0] B_IDLE = 0, B_F0 = 1, B_F1 = 2, B_F2 = 3, B_F3 = 4, B_P0 = 5, B_P1 = 6,
                     B_P2 = 7, B_P3 = 8, B_P4 = 9;
    reg [3:0]  bs;
    reg [63:0] bk;                    // the background unit's index
    reg        b_fold, b_pref;        // its two jobs: fold outputs of b_ft; draw stimulus for b_pt
    reg [63:0] b_ft, b_pt;
    reg        fold_pend;             // outv_m holds outputs of tick fold_t not yet folded
    reg [63:0] fold_t;
    wire       b_idle = (bs == B_IDLE);

    // ------------------------------------------------------------ readable state and outputs
    // Every state write is a broadcast through the cores' write port (c_wsel 7), so the shadow
    // copy simply mirrors those writes.
    reg ov_we; reg [XA-1:0] ov_wa; reg [63:0] ov_d;
    always @(posedge clk) begin
        if (c_we && c_wsel == 3'd7) shadow_m[c_waddr[SA-1:0]] <= c_wdata;
        if (ov_we) outv_m[ov_wa] <= ov_d;
    end

    // ------------------------------------------------------------ controller
    localparam [4:0] E_IDLE = 0, E_INIT = 1, E_LANE = 3, E_LANE1 = 4, E_LANE2 = 5,
                     E_SYNC = 6, E_STIM4 = 7, E_GO = 8, E_RUN = 9, E_COMMIT = 10,
                     E_OUT = 12, E_OUT1 = 13, E_COPY = 15, E_NEXT = 16, E_FAIL = 17,
                     E_FREC = 19, E_FSCAN = 20, E_DRAIN = 22, E_FWAIT = 23;
    reg [4:0]  es;
    reg [63:0] i;          // loop index
    reg [63:0] tmp;
    // the copies between ticks are streamed, one word a cycle: an address issued in cycle c
    // (index i) gives its data in cycle c+2 (c+4 for outputs, two reads in a row)
    reg [3:0]    sq_v;                   // bit k: a word was issued k+1 cycles ago
    reg [63:0]   sq_a1, sq_a2, sq_a3, sq_a4;
    reg [CB-1:0] own_p1, own_p2;
    // The core with the first failure (lowest instance id; the lowest core on a tie) is found
    // by a scan over the cores, one a cycle, once they are all done: their failure outputs are
    // stable then, and a scan keeps an NCORES-way comparison chain out of the clock period.
    // It costs NCORES cycles, and only in a tick that fails.
    reg [CB-1:0] fc_q;     // the best so far
    reg          fc_v;     // ... is a failing core
    reg [CB:0]   fs;       // the core being looked at
    wire [CB-1:0] fs_c = fs[CB-1:0];
    wire all_done = &c_done;
    wire any_fail = |c_failed;

    // host writes into the cores' memories, when the controller does not need the port
    wire host_core_w = host_we && ((region >= 4'd1 && region <= 4'd5) || region == 4'd10);

    always @(posedge clk) begin
        go <= 1'b0; h_go <= 1'b0; d_go <= 1'b0;
        c_we <= 1'b0; ov_we <= 1'b0; lin_we <= 1'b0; lout_we <= 1'b0; sb_we <= 1'b0;
        if (host_core_w && !running) begin
            c_we <= 1'b1;
            c_wsel <= (region == 4'd5) ? 3'd6 : (region == 4'd10) ? 3'd7 : region[2:0];
            c_waddr <= off[15:0];
            c_wdata <= host_wdata;
            c_wmask <= (region == 4'd5) ? ({{(NCORES-1){1'b0}}, 1'b1} << off[21:16]) : {NCORES{1'b1}};
            // TYPE region 4 holds lo/hi interleaved: 2t -> TLO, 2t+1 -> THI
            if (region == 4'd4) begin
                c_wsel <= off[0] ? 3'd5 : 3'd4;
                c_waddr <= {1'b0, off[15:1]};
            end
        end
        if (running) cycles <= cycles + 1'b1;
        if (rst) begin
            es <= E_IDLE; running <= 1'b0; done_flag <= 1'b0; failed <= 1'b0; hold <= 1'b0; stop_req <= 1'b0;
            bs <= B_IDLE; fold_pend <= 1'b0; sq_v <= 4'd0; nmem <= 64'd0;
            tick <= 64'd0; lane <= 64'd0; checksum <= 64'd0;
        end else case (es)
        E_IDLE:
            if (host_we && region == 4'd0 && off[7:0] == 8'd16 && host_wdata[1:0] != 2'd0) begin
                running <= 1'b1; done_flag <= 1'b0; failed <= 1'b0; cycles <= 64'd0;
                hold <= host_wdata[2]; stop_req <= 1'b0; fold_pend <= 1'b0;
                if (host_wdata[0]) begin         // start: initial state, tick 0, lane 0
                    tick <= 64'd0; lane <= 64'd0; checksum <= 64'd0;
                    i <= nin; es <= E_INIT;
                end else begin                   // continue from the current state and tick
                    i <= 64'd0; es <= E_LANE;
                end
            end
        // ---- state := initial values (registers and memory areas; inputs are drawn each tick)
        E_INIT: begin
            if (i < nstate + nmem) begin m_sa <= i[SA-1:0]; i <= i + 1'b1; end
            sq_v <= {sq_v[2:0], i < nstate + nmem}; sq_a1 <= i; sq_a2 <= sq_a1;
            if (sq_v[1]) begin
                c_we <= 1'b1; c_wsel <= 3'd7; c_waddr <= {{(16-SA){1'b0}}, sq_a2[SA-1:0]}; c_wdata <= init_q; c_wmask <= {NCORES{1'b1}};
            end
            if (i >= nstate + nmem && sq_v[1:0] == 2'b00) begin sq_v <= 4'd0; i <= 64'd0; es <= E_LANE; end
        end
        // ---- the lane's tables: lin[k] = H(k, lane), lout[k] = H(k, lane ^ 5157h); the unit is idle
        E_LANE: if (i >= nin && i >= nout) begin
                    // then this tick's stimulus, drawn by the background unit
                    if (!hold) begin b_pref <= 1'b1; b_pt <= tick; b_fold <= 1'b0; bk <= 64'd0; bs <= B_P0; end
                    es <= E_SYNC;
                end else begin h_a <= i; h_b <= lane; h_go <= 1'b1; es <= E_LANE1; end
        E_LANE1: if (h_done) begin
            lin_we <= (i < nin); l_wa <= i[XA-1:0]; l_wd <= h_y;
            h_a <= i; h_b <= lane ^ 64'h5157; h_go <= 1'b1; es <= E_LANE2;
        end
        E_LANE2: if (h_done) begin
            lout_we <= (i < nout); l_wa <= i[XA-1:0]; l_wd <= h_y;
            i <= i + 1'b1; es <= E_LANE;
        end
        // ---- before a tick: the unit has drawn its stimulus; copy it into the state
        E_SYNC: if (b_idle) begin i <= 64'd0; es <= hold ? E_GO : E_COPY; end
        E_COPY: begin
            if (i < nin) begin sb_ra <= i[XA-1:0]; i <= i + 1'b1; end
            sq_v <= {sq_v[2:0], i < nin}; sq_a1 <= i; sq_a2 <= sq_a1;
            if (sq_v[1]) begin
                c_we <= 1'b1; c_wsel <= 3'd7; c_waddr <= {{(16-SA){1'b0}}, sq_a2[SA-1:0]}; c_wdata <= sb_q; c_wmask <= {NCORES{1'b1}};
            end
            if (i >= nin && sq_v[1:0] == 2'b00) begin sq_v <= 4'd0; es <= E_GO; end
        end
        // ---- one parallel tick; meanwhile the unit folds the last tick's outputs and draws the next
        // tick's stimulus (if the next tick is in this lane)
        E_GO:  begin
            go <= 1'b1; es <= E_STIM4;
            b_fold <= fold_pend; b_ft <= fold_t; fold_pend <= 1'b0;
            b_pref <= !hold && (tick + 1'b1 < ticks); b_pt <= tick + 1'b1;
            bk <= 64'd0; bs <= fold_pend ? B_F0 : (!hold && (tick + 1'b1 < ticks)) ? B_P0 : B_IDLE;
        end
        E_STIM4: es <= E_RUN;                 // let the cores drop `done`
        E_RUN: if (all_done) begin
            if (any_fail) es <= E_FWAIT;
            else es <= E_OUT;
            i <= 64'd0;
        end
        E_FWAIT: if (b_idle) begin fs <= {(CB+1){1'b0}}; fc_v <= 1'b0; es <= E_FSCAN; end
        E_FSCAN:
            if (fs == NCORES) es <= E_FREC;
            else begin
                if (c_failed[fs_c] && (!fc_v || c_finst[16*fs_c +: 16] < c_finst[16*fc_q +: 16])) begin
                    fc_q <= fs_c; fc_v <= 1'b1;
                end
                fs <= fs + 1'b1;
            end
        E_FREC: begin
            failed <= 1'b1; f_tick <= tick; f_lane <= lane;
            f_info <= {31'd0, c_fkind[fc_q], c_fidx[16*fc_q +: 16], c_finst[16*fc_q +: 16]};
            f_value <= c_fval[64*fc_q +: 64];
            es <= E_FAIL;
        end
        // ---- copy the outputs into outv_m (the unit folds them during the next tick); the unit
        // must be idle, as it reads outv_m
        E_OUT: if (b_idle) es <= E_OUT1;
        E_OUT1: begin
            if (i < nout) begin m_xa <= i[XA-1:0]; i <= i + 1'b1; end
            sq_v <= {sq_v[2:0], i < nout}; sq_a1 <= i; sq_a2 <= sq_a1; sq_a3 <= sq_a2; sq_a4 <= sq_a3;
            if (sq_v[1]) o_ra <= outt_q[16 +: OA];                  // the output's slot and owner
            own_p1 <= outt_q[CB-1:0]; own_p2 <= own_p1;
            if (sq_v[3]) begin ov_we <= 1'b1; ov_wa <= sq_a4[XA-1:0]; ov_d <= c_o[64*own_p2 +: 64]; end
            if (i >= nout && sq_v == 4'd0) begin
                fold_pend <= 1'b1; fold_t <= tick; i <= nin; es <= E_COMMIT;
            end
        end
        // ---- commit: broadcast each register's next value from its owner
        E_COMMIT: begin
            if (i < nstate) begin m_sa <= i[SA-1:0]; n_ra <= i[SA-1:0]; i <= i + 1'b1; end
            sq_v <= {sq_v[2:0], i < nstate}; sq_a1 <= i; sq_a2 <= sq_a1;
            if (sq_v[1]) begin
                c_we <= 1'b1; c_wsel <= 3'd7; c_waddr <= {{(16-SA){1'b0}}, sq_a2[SA-1:0]}; c_wmask <= {NCORES{1'b1}};
                c_wdata <= c_n[64*own_q +: 64];
            end
            if (i >= nstate && sq_v[1:0] == 2'b00) begin sq_v <= 4'd0; es <= E_NEXT; end
        end
        // ---- next tick; at the end of a lane or the run, fold the last outputs first
        E_NEXT:
            if (tick + 1'b1 >= ticks || stop_req) begin
                b_fold <= 1'b1; b_ft <= fold_t; b_pref <= 1'b0; fold_pend <= 1'b0; bk <= 64'd0; bs <= B_F0;
                es <= E_DRAIN;
            end else begin tick <= tick + 1'b1; es <= E_SYNC; end
        E_DRAIN: if (b_idle) begin
            if (lane + 1'b1 >= lanes || stop_req) begin   // done: TICK counts the ticks of the last lane
                tick <= tick + 1'b1; running <= 1'b0; done_flag <= 1'b1; es <= E_IDLE;
            end else begin tick <= 64'd0; lane <= lane + 1'b1; i <= nin; es <= E_INIT; end
        end
        E_FAIL: begin running <= 1'b0; done_flag <= 1'b1; es <= E_IDLE; end
        default: es <= E_IDLE;
        endcase
        // ---- the background unit: fold the outputs of tick b_ft, then draw the stimulus of tick
        // b_pt (each only if asked). Table reads are registered: an address set in one state is
        // read at the end of the next.
        if (!rst) case (bs)
        B_IDLE: ;
        B_F0: if (bk >= nout) begin bk <= 64'd0; bs <= b_pref ? B_P0 : B_IDLE; end
              else begin b_xa <= bk[XA-1:0]; bs <= B_F1; end
        B_F1: bs <= B_F2;
        B_F2: begin h_a <= b_ov_q; h_b <= b_ft ^ lout_q; h_go <= 1'b1; bs <= B_F3; end
        B_F3: if (h_done) begin checksum <= checksum + h_y; bk <= bk + 1'b1; bs <= B_F0; end
        B_P0: if (bk >= nin) bs <= B_IDLE;
              else begin b_xa <= bk[XA-1:0]; bs <= B_P1; end
        B_P1: bs <= B_P2;
        B_P2: begin h_a <= seed; h_b <= b_pt ^ lin_q; h_go <= 1'b1; bs <= B_P3; end
        B_P3: if (h_done) begin d_n <= h_y; d_d <= b_incd_q; d_go <= 1'b1; bs <= B_P4; end
        B_P4: if (d_done) begin
            sb_we <= 1'b1; sb_wa <= bk[XA-1:0]; sb_wd <= b_inlo_q + d_r;
            bk <= bk + 1'b1; bs <= B_P0;
        end
        default: bs <= B_IDLE;
        endcase
        if (host_we && region == 4'd0 && off[7:0] == 8'd16 && host_wdata[3]) stop_req <= 1'b1;
        // control registers (region 0)
        if (host_we && region == 4'd0 && !running) case (off[7:0])
            8'd8:  ticks  <= host_wdata;
            8'd9:  lanes  <= host_wdata;
            8'd10: seed   <= host_wdata;
            8'd11: nstate <= host_wdata;
            8'd12: nin    <= host_wdata;
            8'd13: nout   <= host_wdata;
            8'd14: nmem   <= host_wdata;
            8'd18: checksum <= host_wdata;
            8'd25: tick   <= host_wdata;
            8'd26: lane   <= host_wdata;
            default: ;
        endcase
    end

    // ------------------------------------------------------------ host reads (2-cycle latency)
    reg [63:0] red_sum;
    integer ri;
    always @(*) begin
        red_sum = 64'd0;
        for (ri = 0; ri < NCORES; ri = ri + 1) red_sum = red_sum + c_red[64*ri +: 64];
    end
    reg [63:0] rd;
    always @(*) begin
        rd = 64'd0;
        if (region == 4'd0) case (off[7:0])
            8'd0:  rd = `ENGINE_MAGIC;
            8'd1:  rd = NCORES;
            8'd2:  rd = {8'd0, XA8, AA8, HA8, OA8, SA8, JA8, TA8};
            8'd3:  rd = {48'd0, RA8, CA8};
            8'd8:  rd = ticks;
            8'd9:  rd = lanes;
            8'd10: rd = seed;
            8'd11: rd = nstate;
            8'd12: rd = nin;
            8'd13: rd = nout;
            8'd14: rd = nmem;
            8'd17: rd = {61'd0, failed, done_flag, running};
            8'd18: rd = checksum;
            8'd19: rd = f_tick;
            8'd20: rd = f_lane;
            8'd21: rd = f_info;
            8'd22: rd = f_value;
            8'd23: rd = cycles;
            8'd24: rd = red_sum;
            8'd25: rd = tick;
            8'd26: rd = lane;
            default: rd = 64'd0;
        endcase
    end
    // a state word: registers and inputs from the shadow copy; a memory word (index nstate or
    // more) from its owner core's copy, which only that core writes during a run
    reg [63:0] rd1, sh_q, ov_q;
    reg [3:0]  region1;
    reg        mem1;
    always @(posedge clk) begin
        rd1 <= rd; region1 <= region; mem1 <= {{(64-SA){1'b0}}, off[SA-1:0]} >= nstate;
        sh_q <= shadow_m[off[SA-1:0]]; ov_q <= outv_m[off[XA-1:0]];
        host_rdata <= region1 == 4'd10 ? (mem1 ? c_x[64*own_h +: 64] : sh_q) : region1 == 4'd11 ? ov_q : rd1;
    end
endmodule
