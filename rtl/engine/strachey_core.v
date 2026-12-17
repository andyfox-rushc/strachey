// strachey_core -- one graph-reduction core of the Strachey engine.
//
// Each tick the core runs its job list: for every instance placed on it, it instantiates
// the process's step template with the instance's arguments (registers, then inputs) and
// reduces the template's root tuple to normal form, writing next-state values to N and
// outputs to O. Asserts and narrow obligations are checked on the way.
//
// Reduction is demand-driven, with an explicit stack and update in place, exactly as in
// cpp/src/reduce.cpp. A template's spine (its application nodes) is immutable and shared:
// it is read straight from CODE, never copied. The heap holds only the *head* of each local
// node: once a node is reduced its head becomes {epoch, value}. A node counts as reduced only
// if its epoch is the current job's, so instantiating a template costs nothing: the epoch
// just advances. (Every job of a template demands the same nodes - all operands are strict -
// so a stale entry could only match after 2^EW - 1 jobs without being rewritten; the loader
// keeps the jobs per core per tick below that.)
//
// The heap is kept in four copies (one write port, four read ports) so that a node's three
// operands and a root atom are fetched in one cycle; the argument vector likewise.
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
    parameter EW = 24      // epoch width
) (
    input  wire          clk,
    input  wire          rst,
    // writes from the host (images) and the controller (state)
    input  wire          we,
    input  wire [2:0]    wsel,     // 1 CODE  2 ROOT  3 TDESC  4 TLO  5 THI  6 JOB  7 STATE
    input  wire [15:0]   waddr,    // CODE: node*4 + atom
    input  wire [63:0]   wdata,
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
    reg [63:0] code0 [0:(1<<CA)-1];   // head atom of each template node
    reg [63:0] code1 [0:(1<<CA)-1];   // operands 1..3
    reg [63:0] code2 [0:(1<<CA)-1];
    reg [63:0] code3 [0:(1<<CA)-1];
    reg [63:0] root  [0:(1<<RA)-1];
    reg [63:0] tdesc [0:(1<<TA)-1];   // [19:0] code base  [31:20] locals  [51:32] root base  [63:52] root size
    reg [63:0] tlo   [0:(1<<TA)-1];
    reg [63:0] thi   [0:(1<<TA)-1];
    reg [63:0] job   [0:(1<<JA)-1];
    reg [63:0] st    [0:(1<<SA)-1];   // current state (inputs and registers), a copy per core
    reg [63:0] nmem  [0:(1<<SA)-1];   // next state written by this core's jobs
    reg [63:0] omem  [0:(1<<OA)-1];   // outputs written by this core's jobs
    reg [EW+63:0] hd0 [0:(1<<HA)-1];  // heap heads {epoch, value}, four copies
    reg [EW+63:0] hd1 [0:(1<<HA)-1];
    reg [EW+63:0] hd2 [0:(1<<HA)-1];
    reg [EW+63:0] hd3 [0:(1<<HA)-1];
    reg [63:0] ar0 [0:(1<<AA)-1];     // argument vector, four copies
    reg [63:0] ar1 [0:(1<<AA)-1];
    reg [63:0] ar2 [0:(1<<AA)-1];
    reg [63:0] ar3 [0:(1<<AA)-1];
    reg [HA-1:0] stk [0:(1<<HA)-1];   // reduction stack below the top

    always @(posedge clk)
        if (we) case (wsel)
            3'd1: case (waddr[1:0])
                2'd0: code0[waddr[CA+1:2]] <= wdata;
                2'd1: code1[waddr[CA+1:2]] <= wdata;
                2'd2: code2[waddr[CA+1:2]] <= wdata;
                default: code3[waddr[CA+1:2]] <= wdata;
            endcase
            3'd2: root[waddr[RA-1:0]] <= wdata;
            3'd3: tdesc[waddr[TA-1:0]] <= wdata;
            3'd4: tlo[waddr[TA-1:0]] <= wdata;
            3'd5: thi[waddr[TA-1:0]] <= wdata;
            3'd6: job[waddr[JA-1:0]] <= wdata;
            3'd7: st[waddr[SA-1:0]] <= wdata;
            default: ;
        endcase

    // synchronous read ports
    reg  [CA-1:0] c_ra;  reg [63:0] c0_q, c1_q, c2_q, c3_q;
    reg  [RA-1:0] r_ra;  reg [63:0] r_q;
    reg  [TA-1:0] t_ra;  reg [63:0] td_q, tlo_q, thi_q;
    reg  [JA-1:0] j_ra;  reg [63:0] j_q;
    reg  [SA-1:0] s_ra;  reg [63:0] s_q;
    reg  [HA-1:0] h_ra0, h_ra1, h_ra2, h_ra3;  reg [EW+63:0] h_q0, h_q1, h_q2, h_q3;
    reg  [AA-1:0] a_ra0, a_ra1, a_ra2, a_ra3;  reg [63:0] a_q0, a_q1, a_q2, a_q3;
    reg  [HA-1:0] k_ra;  reg [HA-1:0] k_q;
    reg           h_we;  reg [HA-1:0] h_wa;  reg [EW+63:0] h_wd;
    reg           a_we;  reg [AA-1:0] a_wa;  reg [63:0] a_wd;
    reg           k_we;  reg [HA-1:0] k_wa;  reg [HA-1:0] k_wd;
    reg           n_we;  reg [SA-1:0] n_wa;
    reg           o_we;  reg [OA-1:0] o_wa;
    reg  [63:0]   res_wd;

    always @(posedge clk) begin
        c0_q <= code0[c_ra]; c1_q <= code1[c_ra]; c2_q <= code2[c_ra]; c3_q <= code3[c_ra];
        r_q <= root[r_ra];
        td_q <= tdesc[t_ra]; tlo_q <= tlo[t_ra]; thi_q <= thi[t_ra];
        j_q <= job[j_ra];
        s_q <= st[s_ra];
        h_q0 <= hd0[h_ra0]; h_q1 <= hd1[h_ra1]; h_q2 <= hd2[h_ra2]; h_q3 <= hd3[h_ra3];
        a_q0 <= ar0[a_ra0]; a_q1 <= ar1[a_ra1]; a_q2 <= ar2[a_ra2]; a_q3 <= ar3[a_ra3];
        k_q <= stk[k_ra];
        n_rdata <= nmem[n_raddr];
        o_rdata <= omem[o_raddr];
        if (h_we) begin hd0[h_wa] <= h_wd; hd1[h_wa] <= h_wd; hd2[h_wa] <= h_wd; hd3[h_wa] <= h_wd; end
        if (a_we) begin ar0[a_wa] <= a_wd; ar1[a_wa] <= a_wd; ar2[a_wa] <= a_wd; ar3[a_wa] <= a_wd; end
        if (k_we) stk[k_wa] <= k_wd;
        if (n_we) nmem[n_wa] <= res_wd;
        if (o_we) omem[o_wa] <= res_wd;
    end

    // ------------------------------------------------------------ ALU
    reg         alu_go;
    reg  [4:0]  alu_op;
    reg  [63:0] ax, ay, az;
    wire        alu_done, alu_nfail;
    wire [63:0] alu_v;
    strachey_alu alu (.clk(clk), .rst(rst), .start(alu_go), .op(alu_op), .x(ax), .y(ay), .z(az),
                      .lo(tlo_q), .hi(thi_q), .done(alu_done), .v(alu_v), .nfail(alu_nfail));

    // ------------------------------------------------------------ helpers
    function [63:0] sext60(input [63:0] a);
        sext60 = {{4{a[59]}}, a[59:0]};
    endfunction
    function [63:0] mkint(input [63:0] v);
        mkint = {`TAG_INT, v[59:0]};
    endfunction

    // ------------------------------------------------------------ job state
    localparam [4:0] C_IDLE = 0, C_NJ = 1, C_J0 = 2, C_J1 = 3, C_J2 = 4, C_J3 = 5, C_J4 = 6,
                     C_A0 = 7, C_A1 = 8, C_A2 = 9, C_ROOT = 10, C_ROOT1 = 11, C_ROOT2 = 12,
                     C_STORE = 13, C_R0 = 14, C_R1 = 15, C_R2 = 16, C_R3 = 17, C_POP = 18,
                     C_FIN = 19, C_WAIT = 20;
    reg [4:0]     cs, ret;
    reg [JA-1:0]  jp, jnext;
    reg [JA-1:0]  njobs, jdone;
    reg [TA-1:0]  tid;
    reg [15:0]    nreg, nin, nout, nasrt, inst;
    reg [SA-1:0]  sbase;
    reg [OA-1:0]  obase;
    reg [CA-1:0]  cbase;
    reg [RA-1:0]  rbase;
    reg [11:0]    nroot, k;
    reg [AA-1:0]  ai, arity;
    reg [EW-1:0]  epoch;
    reg [HA-1:0]  top;
    reg [HA:0]    sp;              // number of stack entries (top is entry sp-1)
    reg [63:0]    val;
    reg [63:0]    h0, o1, o2, o3;  // node being reduced: head and operand atoms
    reg           failed_job;      // a failure was already recorded for this job

    wire [3:0] t1 = o1[63:60], t2 = o2[63:60], t3 = o3[63:60];
    wire [4:0] opc = h0[4:0];
    wire [1:0] nargs = (opc <= `P_NARROW) ? 2'd2 : (opc <= `P_SAT) ? 2'd1 : 2'd3;
    // operand i evaluated, and its value
    wire       e1 = (t1 != `TAG_LOC) || (h_q1[EW+63:64] == epoch);
    wire       e2 = (t2 != `TAG_LOC) || (h_q2[EW+63:64] == epoch);
    wire       e3 = (t3 != `TAG_LOC) || (h_q3[EW+63:64] == epoch);
    wire [63:0] v1 = (t1 == `TAG_INT) ? sext60(o1) : (t1 == `TAG_ARG) ? a_q1 : h_q1[63:0];
    wire [63:0] v2 = (t2 == `TAG_INT) ? sext60(o2) : (t2 == `TAG_ARG) ? a_q2 : h_q2[63:0];
    wire [63:0] v3 = (t3 == `TAG_INT) ? sext60(o3) : (t3 == `TAG_ARG) ? a_q3 : h_q3[63:0];

    task record_fail(input kind, input [15:0] idx, input [63:0] value);
        if (!failed && !failed_job) begin
            failed <= 1'b1; fail_inst <= inst; fail_kind <= kind; fail_idx <= idx; fail_value <= value;
        end
    endtask

    always @(posedge clk) begin
        h_we <= 1'b0; a_we <= 1'b0; k_we <= 1'b0; n_we <= 1'b0; o_we <= 1'b0; alu_go <= 1'b0;
        if (rst) begin
            cs <= C_IDLE; done <= 1'b1; failed <= 1'b0; epoch <= {EW{1'b0}}; reductions <= 64'd0;
        end else case (cs)
        C_IDLE: if (go) begin
            done <= 1'b0; failed <= 1'b0;
            j_ra <= {JA{1'b0}}; ret <= C_NJ; cs <= C_WAIT;
        end
        C_WAIT: cs <= ret;                       // one cycle for a synchronous read
        C_NJ: begin
            njobs <= j_q[JA-1:0]; jdone <= {JA{1'b0}}; jp <= {{(JA-1){1'b0}}, 1'b1};
            cs <= (j_q[JA-1:0] == {JA{1'b0}}) ? C_FIN : C_J0;
        end
        // ---- job header: [tid | nreg | nin | nout] [sbase | obase | nasrt] [inst] args...
        C_J0: begin j_ra <= jp; ret <= C_J1; cs <= C_WAIT; end
        C_J1: begin
            tid <= j_q[TA-1:0]; nreg <= j_q[31:16]; nin <= j_q[47:32]; nout <= j_q[63:48];
            t_ra <= j_q[TA-1:0];
            j_ra <= jp + 1'b1; ret <= C_J2; cs <= C_WAIT;
        end
        C_J2: begin
            sbase <= j_q[SA-1:0]; obase <= j_q[24+OA-1:24]; nasrt <= j_q[63:48];
            cbase <= td_q[CA-1:0]; rbase <= td_q[32+RA-1:32]; nroot <= td_q[63:52];
            j_ra <= jp + 2'd2; ret <= C_J3; cs <= C_WAIT;
        end
        C_J3: begin
            inst <= j_q[15:0];
            arity <= nreg[AA-1:0] + nin[AA-1:0];
            ai <= {AA{1'b0}};
            jnext <= jp + 2'd3 + nreg[JA-1:0] + nin[JA-1:0];
            epoch <= epoch + 1'b1;                     // instantiate: every node becomes unreduced
            failed_job <= 1'b0;
            cs <= C_A0;
        end
        // ---- gather arguments: ar[i] = st[job[jp+3+i]]
        C_A0: if (ai == arity) begin k <= 12'd0; cs <= C_ROOT; end
              else begin j_ra <= jp + 2'd3 + ai; ret <= C_A1; cs <= C_WAIT; end
        C_A1: begin s_ra <= j_q[SA-1:0]; ret <= C_A2; cs <= C_WAIT; end
        C_A2: begin a_we <= 1'b1; a_wa <= ai; a_wd <= s_q; ai <= ai + 1'b1; cs <= C_A0; end
        // ---- root tuple
        C_ROOT: if (k == nroot) begin
                    jdone <= jdone + 1'b1; jp <= jnext;
                    cs <= (jdone + 1'b1 == njobs) ? C_FIN : C_J0;
                end else begin r_ra <= rbase + k[RA-1:0]; ret <= C_ROOT1; cs <= C_WAIT; end
        C_ROOT1: begin   // fetch the root atom's value
            a_ra0 <= r_q[AA-1:0]; h_ra0 <= r_q[HA-1:0]; ret <= C_ROOT2; cs <= C_WAIT;
        end
        C_ROOT2:
            if (r_q[63:60] == `TAG_INT) begin val <= sext60(r_q); cs <= C_STORE; end
            else if (r_q[63:60] == `TAG_ARG) begin val <= a_q0; cs <= C_STORE; end
            else if (h_q0[EW+63:64] == epoch) begin val <= h_q0[63:0]; cs <= C_STORE; end
            else begin top <= r_q[HA-1:0]; sp <= 1; cs <= C_R0; end   // reduce it
        C_STORE: begin
            res_wd <= val;
            if (k < nreg) begin n_we <= 1'b1; n_wa <= sbase + k[SA-1:0]; end
            else if (k < nreg + nout) begin o_we <= 1'b1; o_wa <= obase + (k[OA-1:0] - nreg[OA-1:0]); end
            else if (k < nreg + nout + nasrt) begin
                if (val == 64'd0) begin
                    record_fail(1'b0, k - nreg - nout, 64'd0);
                    failed_job <= 1'b1;
                end
            end
            k <= k + 1'b1; cs <= C_ROOT;
        end
        // ---- reduce the node on top of the stack
        C_R0: begin c_ra <= cbase + top; ret <= C_R1; cs <= C_WAIT; end
        C_R1: begin
            h0 <= c0_q; o1 <= c1_q; o2 <= c2_q; o3 <= c3_q;
            h_ra1 <= c1_q[HA-1:0]; h_ra2 <= c2_q[HA-1:0]; h_ra3 <= c3_q[HA-1:0];
            a_ra1 <= c1_q[AA-1:0]; a_ra2 <= c2_q[AA-1:0]; a_ra3 <= c3_q[AA-1:0];
            t_ra <= c0_q[8+TA-1:8];
            ret <= C_R2; cs <= C_WAIT;
        end
        C_R2:
            if (!e1) begin k_we <= 1'b1; k_wa <= sp - 1'b1; k_wd <= top; top <= o1[HA-1:0]; sp <= sp + 1'b1; cs <= C_R0; end
            else if (nargs >= 2 && !e2) begin k_we <= 1'b1; k_wa <= sp - 1'b1; k_wd <= top; top <= o2[HA-1:0]; sp <= sp + 1'b1; cs <= C_R0; end
            else if (nargs == 3 && !e3) begin k_we <= 1'b1; k_wa <= sp - 1'b1; k_wd <= top; top <= o3[HA-1:0]; sp <= sp + 1'b1; cs <= C_R0; end
            else begin
                alu_op <= opc; ax <= v1; ay <= v2; az <= v3; alu_go <= 1'b1; cs <= C_R3;
            end
        C_R3: if (alu_done) begin
            h_we <= 1'b1; h_wa <= top; h_wd <= {epoch, alu_v};     // update in place
            reductions <= reductions + 1'b1;
            if (alu_nfail) begin record_fail(1'b1, {{(16-HA){1'b0}}, top}, ax); failed_job <= 1'b1; end
            if (sp == 1) begin sp <= 0; cs <= C_ROOT; end           // back to the same root atom
            else begin sp <= sp - 1'b1; k_ra <= sp - 2'd2; ret <= C_POP; cs <= C_WAIT; end
        end
        C_POP: begin top <= k_q; cs <= C_R0; end
        C_FIN: begin done <= 1'b1; cs <= C_IDLE; end
        default: cs <= C_IDLE;
        endcase
    end
endmodule
