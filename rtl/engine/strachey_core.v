// strachey_core -- one reduction core of the Strachey engine (M4: in-order, pipelined).
//
// Each tick the core runs its job list: for every instance placed on it, it applies the
// process's step template to the instance's arguments (registers, then inputs), writing
// next-state values to N and outputs to O, and checks asserts and narrow obligations.
//
// Evaluation is IN ORDER, not demand-driven. A template's locals are topologically ordered
// (a LOC operand always names an earlier local, F2) and every operator is strict, so every
// local a tick needs is evaluated and none needs to be revisited. The meaning of a template is
// defined this way in the Lean semantics (formal/Strachey/Sti.lean, `evalTemplate`: every
// local in order, then the root tuple). The core therefore streams the template's nodes
// through a six-stage pipeline and finishes about one node per cycle:
//
//   0 F   issue the code read for node i
//   1     code memory read (on the advancing edge)
//   2 D   decode: issue the operand reads (heap, arguments) and the result type's range
//   3     operand memories read
//   4 E1  select each operand (heap, argument or immediate; or the last result, see below),
//         derive the type's constants, and register them
//   5 E2  operate, write the heap
//
// Most operators finish in E2 in one cycle. mul, mmul, div and mod go to the sequential unit
// (strachey_alu) and stall the pipeline until it is done; a wrap takes one more cycle, in which
// its range test is registered, and only a wrap from outside the type goes to the unit. So
// whether the pipeline advances depends on registers and the opcode only, never on a value:
// that signal enables every memory of the core. All memory output registers advance only with
// the pipeline, so a stall freezes every stage.
//
// Forwarding: node k's operand reads happen on the edge that moves it into E1, the edge on
// which node k-2 writes its result, which the read does not see. So E1 takes node k-2's result
// from the "last result" register, and E2 takes node k-1's from the same register a cycle
// later (k-1 finishes on the edge that moves k into E2). In E2 that is a two-input choice
// before the operator, the one loop that must close in a cycle. Older results are in the heap.
//
// A narrow failure is found in E2, before the asserts, which are checked on the root tuple
// afterwards, in the order of the Lean semantics. Only the first failure of a tick is kept,
// and jobs run in increasing instance order.
//
// Memories (image 0.2, spec §6.6). An instance's memory area lives in this core's copy of the
// state vector, from the job's mbase; only the core the instance is placed on reads or writes
// it (no registered link reads a memory word), so the other cores' copies need not follow.
// An mrd is a slow node: E2 issues the read of state word mbase + off + a and finishes two
// cycles later with the word. The writes are the last 4·nwr atoms of the root tuple (enable,
// offset, address, value); the root stage applies them in order, after every read of the job,
// so the later of two writes to one word wins and the reads saw the old contents.
`include "strachey_engine_defs.vh"
module strachey_core #(
    parameter CA = 12,     // code nodes:            2^CA
    parameter RA = 12,     // root atoms:            2^RA
    parameter TA = 8,      // templates and types:   2^TA
    parameter JA = 12,     // job words:             2^JA
    parameter SA = 12,     // state words:           2^SA (system inputs + registers)
    parameter OA = 10,     // output slots:          2^OA
    parameter HA = 10,     // locals per template:   2^HA
    parameter AA = 8,      // arguments per process: 2^AA
    parameter DIVB = 4     // divider: quotient bits per step (4, or 1-2 on a small FPGA)
) (
    input  wire          clk,
    input  wire          rst,
    // writes from the host (the job list) and the controller (state)
    input  wire          we,
    input  wire [2:0]    wsel,     // 6 JOB  7 STATE (1..5 go to the shared strachey_codebank)
    input  wire [15:0]   waddr,
    input  wire [63:0]   wdata,
    // read ports of the image's read-only part, in a strachey_codebank shared with another core:
    // registered address, data the next cycle; rd_en freezes CODE and the type tables
    output wire          rd_en,
    output reg  [CA-1:0] c_ra,  input wire [63:0] c0_q, c1_q, c2_q, c3_q,
    output reg  [RA-1:0] r_ra,  input wire [63:0] r_q,
    output reg  [TA-1:0] t_ra,  input wire [63:0] td_q, tlo_q, thi_q,
    // a host read of the state copy (memory words), while the core is idle: data next cycle
    input  wire [SA-1:0] x_ra,
    output wire [63:0]   x_q,
    // control
    input  wire          go,       // start one tick
    output reg           done,     // level: the tick's jobs are finished
    // results, read by the controller between ticks
    input  wire [SA-1:0] n_raddr,
    output reg  [63:0]   n_rdata,
    input  wire [OA-1:0] o_raddr,
    output reg  [63:0]   o_rdata,
    // first failure of this tick (jobs run in increasing instance order)
    output reg           failed,
    output reg  [15:0]   fail_inst,
    output reg           fail_kind, // 0: assert  1: narrow obligation
    output reg  [15:0]   fail_idx,
    output reg  [63:0]   fail_value,
    output reg  [63:0]   reductions
);
    // ------------------------------------------------------------ memories
    // (CODE, ROOT, TDESC [19:0] code base [31:20] locals [51:32] root base [63:52] root size,
    //  TLO and THI are in the shared strachey_codebank)
    (* ram_style = "block" *) reg [63:0] job   [0:(1<<JA)-1];
    (* ram_style = "block" *) reg [63:0] st    [0:(1<<SA)-1];   // current state (inputs and registers), a copy per core
    (* ram_style = "block" *) reg [63:0] nmem  [0:(1<<SA)-1];   // next state written by this core's jobs
    (* ram_style = "block" *) reg [63:0] omem  [0:(1<<OA)-1];   // outputs written by this core's jobs
    (* ram_style = "block" *) reg [63:0] hp1 [0:(1<<HA)-1];     // the locals' values, a copy per operand
    (* ram_style = "block" *) reg [63:0] hp2 [0:(1<<HA)-1];
    (* ram_style = "block" *) reg [63:0] hp3 [0:(1<<HA)-1];
    reg [63:0] ar1 [0:(1<<AA)-1];     // argument vector, a copy per operand
    reg [63:0] ar2 [0:(1<<AA)-1];
    reg [63:0] ar3 [0:(1<<AA)-1];

    // the state copy has one write port: the controller's broadcasts between ticks, or this
    // core's memory writes during a tick (never both: the controller writes only while the
    // cores are idle)
    reg           mw_we;  reg [SA-1:0] mw_a;  reg [63:0] mw_d;
    // one write port, so that the copy is a block RAM (two write statements would be two ports,
    // and with the read port too many for one; Vivado then builds it from LUTs)
    wire          st_we = mw_we | (we && wsel == 3'd7);
    wire [SA-1:0] st_wa = mw_we ? mw_a : waddr[SA-1:0];
    wire [63:0]   st_wd = mw_we ? mw_d : wdata;
    always @(posedge clk) begin
        if (we && wsel == 3'd6) job[waddr[JA-1:0]] <= wdata;
        if (st_we) st[st_wa] <= st_wd;
    end

    // the job state (declared here: the state copy's read port below depends on it)
    localparam [3:0] C_IDLE = 0, C_NJ0 = 1, C_NJ1 = 2, C_NJ = 3, C_J0 = 4, C_J1 = 5, C_J2 = 6,
                     C_J3 = 7, C_J4 = 8, C_ARG = 9, C_EV = 10, C_ROOT = 11, C_FIN = 12;
    reg [3:0]     cs;

    // synchronous read ports; rd_en freezes them while the pipeline stalls
    reg  [JA-1:0] j_ra;  reg [63:0] j_q;
    reg  [SA-1:0] s_ra;  reg [63:0] s_q;
    reg  [HA-1:0] h_ra1, h_ra2, h_ra3;  reg [63:0] h_q1, h_q2, h_q3;
    reg  [AA-1:0] a_ra1, a_ra2, a_ra3;  reg [63:0] a_q1, a_q2, a_q3;
    wire          h_we;  wire [HA-1:0] h_wa;  wire [63:0] h_wd;    // from E, this cycle
    reg           a_we;  reg [AA-1:0] a_wa;  reg [63:0] a_wd;
    reg           n_we;  reg [SA-1:0] n_wa;
    reg           o_we;  reg [OA-1:0] o_wa;
    reg  [63:0]   res_wd;

    always @(posedge clk) begin
        if (rd_en) begin
            h_q1 <= hp1[h_ra1]; h_q2 <= hp2[h_ra2]; h_q3 <= hp3[h_ra3];
            a_q1 <= ar1[a_ra1]; a_q2 <= ar2[a_ra2]; a_q3 <= ar3[a_ra3];
        end
        j_q <= job[j_ra];
        s_q <= st[(cs == C_IDLE) ? x_ra : s_ra];
        n_rdata <= nmem[n_raddr];
        o_rdata <= omem[o_raddr];
        if (h_we) begin hp1[h_wa] <= h_wd; hp2[h_wa] <= h_wd; hp3[h_wa] <= h_wd; end
        if (a_we) begin ar1[a_wa] <= a_wd; ar2[a_wa] <= a_wd; ar3[a_wa] <= a_wd; end
        if (n_we) nmem[n_wa] <= res_wd;
        if (o_we) omem[o_wa] <= res_wd;
    end

    // ------------------------------------------------------------ helpers
    function [63:0] sext60(input [63:0] a);
        sext60 = {{4{a[59]}}, a[59:0]};
    endfunction

    // ------------------------------------------------------------ job state
    reg [JA-1:0]  jp, njobs, jdone;
    reg [15:0]    nreg, nin, nout, nasrt, inst;
    reg [SA-1:0]  sbase;
    reg [SA-1:0]  mbase;              // the instance's memory area in the state copy
    reg [11:0]    wbeg;               // root atom where the writes begin (nroot - 4·nwr)
    reg [1:0]     wpos;               // atom within a write: enable, offset, address, value
    reg           w_en;  reg [SA-1:0] w_ad;
    reg [OA-1:0]  obase;
    reg [CA-1:0]  cbase;
    reg [RA-1:0]  rbase;
    reg [11:0]    nroot;
    reg [HA:0]    nloc;
    reg [AA:0]    arity;

    task record_fail(input kind, input [15:0] idx, input [63:0] value);
        if (!failed) begin
            failed <= 1'b1; fail_inst <= inst; fail_kind <= kind; fail_idx <= idx; fail_value <= value;
        end
    endtask

    // ---- argument gathering: ar[i] = st[job[jp+3+i]], one a cycle after a 4-cycle latency
    reg [AA:0]    ag_iss, ag_got;
    reg [1:0]     ag_jv;              // job-word reads in flight
    reg [1:0]     ag_sv;              // state reads in flight

    // ---- the evaluation pipeline
    reg [HA:0]    fi;                 // next node to fetch
    reg           p1_v, p2_v, p3_v, p4_v;
    reg [HA-1:0]  p1_i, p2_i, p3_i, p4_i;
    reg [63:0]    p3_h, p3_o1, p3_o2, p3_o3;
    reg [63:0]    p4_h, p4_o1, p4_o2, p4_o3;
    reg           p5_v;  reg [HA-1:0] p5_i;  reg [63:0] p5_h;   // E2
    reg [63:0]    p5_x, p5_y, p5_z, p5_lo, p5_hi, p5_m, p5_span;
    reg           p5_k1, p5_k2, p5_k3;                          // operand is node k-1's result
    reg [HA:0]    ndone;              // nodes through E2
    reg           e_wait;             // the node in E2 is in its second cycle (wrap) or the unit
    reg           wq_fast;            // ... a wrap already in range: its value is wq_v
    reg  [63:0]   wq_v;
    reg           fw_v;  reg [HA-1:0] fw_i;  reg [63:0] fw_d;   // the last result (sticky)
    reg           nf_p;  reg [HA-1:0] nf_i;  reg [63:0] nf_x;   // a narrow failure, recorded
                                                                // the next cycle (timing)
    reg  [SA-1:0] p5_mx;              // E2: mbase + an mrd's offset (registered in E1)
    reg           mr_m;               // the node in E2 is an mrd waiting for its word
    reg           mr_c;               // ... the read has been issued a cycle ago
    reg           mr_t;               // ... it is a table read (tbl), from ROOT

    // ---- the root tuple: one atom a cycle after a 5-cycle latency
    reg [11:0]    rk_iss;
    reg           rq1_v, rq2_v, rq3_v, rq4_v;
    reg [11:0]    rq1_k, rq2_k, rq3_k, rq4_k;
    reg [63:0]    rq3_a, rq4_a;
    // index widths adapted to the memories
    wire [CA-1:0] fi_c   = fi;
    wire [JA-1:0] ag_j   = ag_iss;
    wire [AA-1:0] ag_a   = ag_got;

    // ------------------------------------------------------------ E1: operands
    wire [3:0]  t1 = p4_o1[63:60], t2 = p4_o2[63:60], t3 = p4_o3[63:60];
    function [63:0] opnd(input [3:0] t, input [63:0] o, input [63:0] aq, input [63:0] hq);
        if (t == `TAG_INT) opnd = sext60(o);
        else if (t == `TAG_ARG) opnd = aq;
        else if (fw_v && o[HA-1:0] == fw_i) opnd = fw_d;      // node k-2
        else opnd = hq;
    endfunction
    // the operand is the result of the node now in E2 (k-1), which finishes as this one enters
    wire        e2_pri = p5_v && (p5_h[63:60] == `TAG_PRI);
    wire        k1 = (t1 == `TAG_LOC) && e2_pri && p4_o1[HA-1:0] == p5_i;
    wire        k2 = (t2 == `TAG_LOC) && e2_pri && p4_o2[HA-1:0] == p5_i;
    wire        k3 = (t3 == `TAG_LOC) && e2_pri && p4_o3[HA-1:0] == p5_i;

    // ------------------------------------------------------------ E2: operate
    wire        e_pri = e2_pri;
    wire [4:0]  opc = p5_h[4:0];
    wire [63:0] x = p5_k1 ? fw_d : p5_x;
    wire [63:0] y = p5_k2 ? fw_d : p5_y;
    wire [63:0] z = p5_k3 ? fw_d : p5_z;
    wire [63:0] lo = p5_lo, hi = p5_hi, m = p5_m, span = p5_span;
    wire signed [63:0] sx = x, sy = y, slo = lo, shi = hi;
    wire [63:0] d_wr  = x - lo;
    wire signed [63:0] sd_wr = d_wr;
    wire [63:0] s_add = x + y;
    wire [63:0] s_sub = x - y;
    // madd x + y - m and msub x - y + m, each as one carry chain: three operands are reduced
    // to two by a carry-save step (operands in 0..m-1, so a sign test picks the result)
    function [63:0] add3(input [63:0] a, input [63:0] b, input [63:0] c, input cin);
        add3 = (a ^ b ^ c) + {(a & b | a & c | b & c), 1'b0} + {63'd0, cin}; // [63:0] of the sum
    endfunction
    wire [63:0] a_m   = add3(x, y, ~m, 1'b1);
    wire [63:0] s_m   = add3(x, ~y, m, 1'b1);
    wire        out_of = (sx < slo) || (sx > shi);
    // the operators that finish in one cycle (bit-exact with strachey_alu and core.hpp)
    reg  [63:0] v1;
    always @* begin
        case (opc)
        `P_ADD:    v1 = s_add;
        `P_SUB:    v1 = s_sub;
        `P_MIN:    v1 = (sx < sy) ? x : y;
        `P_MAX:    v1 = (sx > sy) ? x : y;
        `P_EQ:     v1 = {63'd0, x == y};
        `P_NE:     v1 = {63'd0, x != y};
        `P_LT:     v1 = {63'd0, sx < sy};
        `P_LE:     v1 = {63'd0, sx <= sy};
        `P_AND:    v1 = x & y;
        `P_OR:     v1 = x | y;
        `P_XOR:    v1 = x ^ y;
        `P_MADD:   v1 = a_m[63] ? s_add : a_m;
        `P_MSUB:   v1 = s_sub[63] ? s_m : s_sub;
        `P_NEG:    v1 = -x;
        `P_ABS:    v1 = x[63] ? -x : x;
        `P_NOT:    v1 = 64'd1 - x;
        `P_VAL:    v1 = x;
        `P_MNEG:   v1 = (x == 64'd0) ? 64'd0 : m - x;
        `P_SAT, `P_NARROW: v1 = (sx < slo) ? lo : (sx > shi) ? hi : x;
        `P_MUX:    v1 = (x != 64'd0) ? y : z;
        default:   v1 = 64'd0;
        endcase
    end
    // operators that take more than one cycle: known from the opcode alone
    wire        slow = (opc == `P_MUL) || (opc == `P_MMUL) || (opc == `P_DIV) || (opc == `P_MOD) ||
                       (opc == `P_WRAP) || (opc == `P_MRD) || (opc == `P_TBL);
    wire        mr_done = e_wait && mr_m && mr_c;                 // the word is in s_q (r_q)
    wire        w_in = !sd_wr[63] && d_wr < span;                   // a wrap already in range
    wire        n_fail1 = (opc == `P_NARROW) && out_of && (y != 64'd0);

    // the sequential unit
    reg         alu_go;
    reg  [4:0]  alu_op;
    reg  [63:0] ax, ay, az, alo, ahi;
    wire        alu_done, alu_nfail;
    wire [63:0] alu_v;
    strachey_alu #(.DIVB(DIVB)) alu (.clk(clk), .rst(rst), .start(alu_go), .op(alu_op), .x(ax), .y(ay), .z(az),
                      .lo(alo), .hi(ahi), .done(alu_done), .v(alu_v), .nfail(alu_nfail));

    // E2 finishes its node this cycle: a fast operator, a non-PRI node, a wrap in range (second
    // cycle), or the unit's result. Registers and the opcode only.
    wire        e_fin = p5_v && (!e_pri || (e_wait ? (wq_fast || alu_done || mr_done) : !slow));
    wire [63:0] e_val = e_wait ? (wq_fast ? wq_v : mr_m ? (mr_t ? r_q : s_q) : alu_v) : v1;
    assign x_q = s_q;
    wire        ev    = (cs == C_EV);
    wire        adv   = !p5_v || e_fin;            // the pipeline moves
    assign rd_en = !ev || adv;
    assign h_we  = ev && e_fin && e_pri;
    assign h_wa  = p5_i;
    assign h_wd  = e_val;

    always @(posedge clk) begin
        a_we <= 1'b0; n_we <= 1'b0; o_we <= 1'b0; alu_go <= 1'b0; nf_p <= 1'b0; mw_we <= 1'b0;
        if (rst) begin
            cs <= C_IDLE; done <= 1'b1; failed <= 1'b0; reductions <= 64'd0;
            p1_v <= 1'b0; p2_v <= 1'b0; p3_v <= 1'b0; p4_v <= 1'b0; p5_v <= 1'b0; e_wait <= 1'b0; fw_v <= 1'b0;
            mr_m <= 1'b0;
        end else case (cs)
        C_IDLE: if (go) begin
            done <= 1'b0; failed <= 1'b0;
            j_ra <= {JA{1'b0}}; cs <= C_NJ0;
        end
        C_NJ0: cs <= C_NJ1;                      // job[0] is being read
        C_NJ1: cs <= C_NJ;
        C_NJ: begin
            njobs <= j_q[JA-1:0]; jdone <= {JA{1'b0}}; jp <= {{(JA-1){1'b0}}, 1'b1};
            cs <= (j_q[JA-1:0] == {JA{1'b0}}) ? C_FIN : C_J0;
        end
        // ---- job header: [tid | nreg | nin | nout] [sbase | obase | nasrt] [inst] args...
        C_J0: begin j_ra <= jp; cs <= C_J1; end
        C_J1: begin j_ra <= jp + 1'b1; cs <= C_J2; end
        C_J2: begin                              // word 0
            nreg <= j_q[31:16]; nin <= j_q[47:32]; nout <= j_q[63:48];
            t_ra <= j_q[TA-1:0];
            j_ra <= jp + 2'd2; cs <= C_J3;
        end
        C_J3: begin                              // word 1
            sbase <= j_q[SA-1:0]; obase <= j_q[24+OA-1:24]; nasrt <= j_q[63:48];
            arity <= nreg[AA:0] + nin[AA:0];
            cs <= C_J4;
        end
        C_J4: begin                              // word 2 [inst | mbase | nwr] and the template descriptor
            inst <= j_q[15:0]; mbase <= j_q[16 +: SA];
            wbeg <= td_q[63:52] - {j_q[40 +: 10], 2'b00}; wpos <= 2'd0;
            cbase <= td_q[CA-1:0]; nloc <= td_q[20+HA:20]; rbase <= td_q[32+RA-1:32]; nroot <= td_q[63:52];
            ag_iss <= {(AA+1){1'b0}}; ag_got <= {(AA+1){1'b0}}; ag_jv <= 2'b00; ag_sv <= 2'b00;
            cs <= C_ARG;
        end
        // ---- gather the arguments
        C_ARG: begin
            if (ag_iss != arity) begin j_ra <= jp + 2'd3 + ag_j; ag_iss <= ag_iss + 1'b1; end
            ag_jv <= {ag_jv[0], ag_iss != arity};
            if (ag_jv[1]) s_ra <= j_q[SA-1:0];
            ag_sv <= {ag_sv[0], ag_jv[1]};
            if (ag_sv[1]) begin a_we <= 1'b1; a_wa <= ag_a; a_wd <= s_q; ag_got <= ag_got + 1'b1; end
            if (ag_got == arity) begin
                fi <= {(HA+1){1'b0}}; ndone <= {(HA+1){1'b0}};
                p1_v <= 1'b0; p2_v <= 1'b0; p3_v <= 1'b0; p4_v <= 1'b0; p5_v <= 1'b0; e_wait <= 1'b0; fw_v <= 1'b0;
                mr_m <= 1'b0;
                cs <= C_EV;
            end
        end
        // ---- evaluate the locals in order
        C_EV: begin
            // E2: a slow node's first cycle (a wrap in range finishes in its second; anything else
            // starts the unit); a finished node is recorded and becomes the last result
            if (p5_v && e_pri && !e_wait && slow) begin
                e_wait <= 1'b1;
                wq_fast <= (opc == `P_WRAP) && w_in; wq_v <= x;
                if (opc == `P_MRD) begin                 // read word mbase + off + a
                    s_ra <= p5_mx + y[SA-1:0]; mr_m <= 1'b1; mr_c <= 1'b0; mr_t <= 1'b0;
                end else if (opc == `P_TBL) begin        // read ROOT word off + a (off relocated)
                    r_ra <= x[RA-1:0] + y[RA-1:0]; mr_m <= 1'b1; mr_c <= 1'b0; mr_t <= 1'b1;
                end else if (!((opc == `P_WRAP) && w_in)) begin
                    alu_go <= 1'b1; alu_op <= opc; ax <= x; ay <= y; az <= z; alo <= lo; ahi <= hi;
                end
            end
            if (e_wait && mr_m) mr_c <= 1'b1;
            if (e_fin) begin
                e_wait <= 1'b0; mr_m <= 1'b0;
                ndone <= ndone + 1'b1;
                if (e_pri) begin
                    fw_v <= 1'b1; fw_i <= p5_i; fw_d <= e_val;
                    reductions <= reductions + 1'b1;
                    if (e_wait ? (!wq_fast && !mr_m && alu_nfail) : n_fail1) begin
                        nf_p <= 1'b1; nf_i <= p5_i; nf_x <= e_wait ? ax : x;
                    end
                end
            end
            if (adv) begin
                // F
                p1_v <= (fi != nloc);
                p1_i <= fi[HA-1:0];
                if (fi != nloc) begin c_ra <= cbase + fi_c; fi <= fi + 1'b1; end
                // 1 -> 2
                p2_v <= p1_v; p2_i <= p1_i;
                // D
                p3_v <= p2_v; p3_i <= p2_i;
                p3_h <= c0_q; p3_o1 <= c1_q; p3_o2 <= c2_q; p3_o3 <= c3_q;
                h_ra1 <= c1_q[HA-1:0]; h_ra2 <= c2_q[HA-1:0]; h_ra3 <= c3_q[HA-1:0];
                a_ra1 <= c1_q[AA-1:0]; a_ra2 <= c2_q[AA-1:0]; a_ra3 <= c3_q[AA-1:0];
                t_ra  <= c0_q[8+TA-1:8];
                // 3 -> E1
                p4_v <= p3_v; p4_i <= p3_i;
                p4_h <= p3_h; p4_o1 <= p3_o1; p4_o2 <= p3_o2; p4_o3 <= p3_o3;
                // E1 -> E2
                p5_v <= p4_v; p5_i <= p4_i; p5_h <= p4_h;
                p5_x <= opnd(t1, p4_o1, a_q1, h_q1);
                p5_y <= opnd(t2, p4_o2, a_q2, h_q2);
                p5_z <= opnd(t3, p4_o3, a_q3, h_q3);
                p5_k1 <= k1; p5_k2 <= k2; p5_k3 <= k3;
                p5_lo <= tlo_q; p5_hi <= thi_q; p5_m <= thi_q + 64'd1; p5_span <= thi_q - tlo_q + 64'd1;
                p5_mx <= mbase + p4_o1[SA-1:0];      // an mrd's offset is an INT atom
            end
            if (ndone + (e_fin ? 1'b1 : 1'b0) == nloc) begin
                rk_iss <= 12'd0; rq1_v <= 1'b0; rq2_v <= 1'b0; rq3_v <= 1'b0; rq4_v <= 1'b0;
                p1_v <= 1'b0; p2_v <= 1'b0; p3_v <= 1'b0; p4_v <= 1'b0; p5_v <= 1'b0;
                cs <= C_ROOT;
            end
        end
        // ---- the root tuple: next state, outputs, asserts (obligations were checked in E2)
        C_ROOT: begin
            if (rk_iss != nroot) begin r_ra <= rbase + rk_iss[RA-1:0]; rk_iss <= rk_iss + 1'b1; end
            rq1_v <= (rk_iss != nroot); rq1_k <= rk_iss;
            rq2_v <= rq1_v; rq2_k <= rq1_k;
            if (rq2_v) begin a_ra1 <= r_q[AA-1:0]; h_ra1 <= r_q[HA-1:0]; end   // r_q: atom rq2_k
            rq3_v <= rq2_v; rq3_k <= rq2_k; rq3_a <= r_q;                     // operand read
            rq4_v <= rq3_v; rq4_k <= rq3_k; rq4_a <= rq3_a;
            if (rq4_v) begin : store                                           // operand valid
                reg [63:0] val;
                val = (rq4_a[63:60] == `TAG_INT) ? sext60(rq4_a) : (rq4_a[63:60] == `TAG_ARG) ? a_q1 : h_q1;
                res_wd <= val;
                if (rq4_k < nreg) begin n_we <= 1'b1; n_wa <= sbase + rq4_k[SA-1:0]; end
                else if (rq4_k < nreg + nout) begin o_we <= 1'b1; o_wa <= obase + (rq4_k[OA-1:0] - nreg[OA-1:0]); end
                else if (rq4_k < nreg + nout + nasrt) begin
                    if (val == 64'd0) record_fail(1'b0, rq4_k - nreg - nout, 64'd0);
                end
                if (rq4_k >= wbeg) begin                 // a write: enable, offset, address, value
                    case (wpos)
                    2'd0: w_en <= (val != 64'd0);
                    2'd1: w_ad <= mbase + val[SA-1:0];
                    2'd2: w_ad <= w_ad + val[SA-1:0];
                    2'd3: if (w_en) begin mw_we <= 1'b1; mw_a <= w_ad; mw_d <= val; end
                    endcase
                    wpos <= wpos + 1'b1;
                end
            end
            if (rk_iss == nroot && !rq1_v && !rq2_v && !rq3_v && !rq4_v) begin
                jdone <= jdone + 1'b1; jp <= jp + 2'd3 + nreg[JA-1:0] + nin[JA-1:0];
                cs <= (jdone + 1'b1 == njobs) ? C_FIN : C_J0;
            end
        end
        C_FIN: begin done <= 1'b1; cs <= C_IDLE; end
        default: cs <= C_IDLE;
        endcase
        // a narrow failure found in E2 the cycle before (in order: the root tuple's asserts are
        // checked at least five cycles after the last node)
        if (!rst && nf_p) record_fail(1'b1, {{(16-HA){1'b0}}, nf_i}, nf_x);
    end
endmodule
