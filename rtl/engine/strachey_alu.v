// strachey_alu -- the primitive operators of FCore (spec §3.1), bit-exact with
// cpp/include/strachey/core.hpp `apply`.
//
// x, y, z are the operands (sign-extended 60-bit values); lo, hi the result type's range.
// Most operators take one cycle. mul and mmul use a pipelined 64x64 multiplier; div, mod,
// mmul and (out-of-range) wrap use the sequential divider.
`include "strachey_engine_defs.vh"
module strachey_alu (
    input  wire        clk,
    input  wire        rst,
    input  wire        start,
    input  wire [4:0]  op,
    input  wire [63:0] x,
    input  wire [63:0] y,
    input  wire [63:0] z,
    input  wire [63:0] lo,
    input  wire [63:0] hi,
    output reg         done,     // one-cycle pulse; v, nfail valid with it
    output reg  [63:0] v,
    output reg         nfail     // a narrow obligation failed (guard true, value out of range)
);
    // ---------------------------------------------------------------- multiplier
    reg  [63:0]  ma, mb, m1a, m1b;
    reg  [127:0] p1, p2, p3;
    always @(posedge clk) begin
        m1a <= ma; m1b <= mb;
        p1 <= m1a * m1b;
        p2 <= p1;
        p3 <= p2;
    end

    // ---------------------------------------------------------------- divider
    reg          dstart;
    reg  [127:0] dn;
    reg  [63:0]  dd;
    wire         ddone;
    wire [127:0] dq;
    wire [63:0]  dr;
    strachey_div div (.clk(clk), .rst(rst), .start(dstart), .n(dn), .d(dd), .done(ddone), .q(dq), .r(dr));

    // ---------------------------------------------------------------- control
    localparam S_IDLE = 3'd0, S_MUL = 3'd1, S_DIV = 3'd2, S_MMULP = 3'd3;
    reg [2:0]  st;
    reg [2:0]  wait_n;
    reg [4:0]  opr;
    reg [63:0] xr, yr, lor, mr, wd;   // wd: x - lo for wrap
    reg        xneg, yneg;

    wire signed [63:0] sx = x, sy = y, slo = lo, shi = hi;
    wire [63:0] m     = hi + 64'd1;            // modulus of a Mod type (lo = 0)
    wire [63:0] span  = hi - lo + 64'd1;       // cardinality of an Int range
    wire [63:0] d_wr  = x - lo;
    wire signed [63:0] sd_wr = d_wr;
    wire [63:0] ax    = x[63] ? -x : x;
    wire [63:0] ay    = y[63] ? -y : y;
    wire [63:0] s_add = x + y;
    wire [63:0] s_sub = x - y;

    always @(posedge clk) begin
        done   <= 1'b0;
        nfail  <= 1'b0;
        dstart <= 1'b0;
        if (rst) begin
            st <= S_IDLE;
        end else case (st)
        S_IDLE: if (start) begin
            opr <= op; xr <= x; yr <= y; lor <= lo; mr <= m;
            xneg <= x[63]; yneg <= y[63];
            case (op)
            `P_ADD:  begin v <= s_add; done <= 1'b1; end
            `P_SUB:  begin v <= s_sub; done <= 1'b1; end
            `P_MIN:  begin v <= (sx < sy) ? x : y; done <= 1'b1; end
            `P_MAX:  begin v <= (sx > sy) ? x : y; done <= 1'b1; end
            `P_EQ:   begin v <= {63'd0, x == y}; done <= 1'b1; end
            `P_NE:   begin v <= {63'd0, x != y}; done <= 1'b1; end
            `P_LT:   begin v <= {63'd0, sx < sy}; done <= 1'b1; end
            `P_LE:   begin v <= {63'd0, sx <= sy}; done <= 1'b1; end
            `P_AND:  begin v <= x & y; done <= 1'b1; end
            `P_OR:   begin v <= x | y; done <= 1'b1; end
            `P_XOR:  begin v <= x ^ y; done <= 1'b1; end
            `P_MADD: begin v <= (s_add >= m) ? s_add - m : s_add; done <= 1'b1; end
            `P_MSUB: begin v <= s_sub[63] ? s_sub + m : s_sub; done <= 1'b1; end
            `P_NEG:  begin v <= -x; done <= 1'b1; end
            `P_ABS:  begin v <= ax; done <= 1'b1; end
            `P_NOT:  begin v <= 64'd1 - x; done <= 1'b1; end
            `P_VAL:  begin v <= x; done <= 1'b1; end
            `P_MNEG: begin v <= (x == 64'd0) ? 64'd0 : m - x; done <= 1'b1; end
            `P_SAT:  begin v <= (sx < slo) ? lo : (sx > shi) ? hi : x; done <= 1'b1; end
            `P_MUX:  begin v <= (x != 64'd0) ? y : z; done <= 1'b1; end
            `P_NARROW: begin
                v <= (sx < slo) ? lo : (sx > shi) ? hi : x;
                nfail <= ((sx < slo) || (sx > shi)) && (y != 64'd0);
                done <= 1'b1;
            end
            `P_WRAP:
                if (!sd_wr[63] && d_wr < span) begin v <= x; done <= 1'b1; end   // already in range
                else begin
                    wd <= d_wr; mr <= span;
                    dn <= {64'd0, sd_wr[63] ? -d_wr : d_wr}; dd <= span; dstart <= 1'b1;
                    st <= S_DIV;
                end
            `P_MUL, `P_MMUL: begin
                ma <= x; mb <= y; wait_n <= 3'd5; st <= S_MUL;
            end
            `P_DIV, `P_MOD: begin
                dn <= {64'd0, ax}; dd <= ay; dstart <= 1'b1; st <= S_DIV;
            end
            default: begin v <= 64'd0; done <= 1'b1; end
            endcase
        end
        S_MUL:
            if (wait_n != 3'd0) wait_n <= wait_n - 3'd1;
            else if (opr == `P_MUL) begin v <= p3[63:0]; done <= 1'b1; st <= S_IDLE; end
            else if (p3 < {64'd0, mr}) begin v <= p3[63:0]; done <= 1'b1; st <= S_IDLE; end
            else begin dn <= p3; dd <= mr; dstart <= 1'b1; st <= S_DIV; end
        S_DIV: if (ddone) begin
            done <= 1'b1;
            st <= S_IDLE;
            case (opr)
            `P_DIV:   // floor division
                if (xneg == yneg) v <= dq[63:0];
                else v <= -dq[63:0] - {63'd0, dr != 64'd0};
            `P_MOD:   // floor modulus: the result has the sign of the divisor
                if (dr == 64'd0) v <= 64'd0;
                else if (xneg == yneg) v <= yneg ? -dr : dr;
                else v <= yneg ? dr - ay : ay - dr;
            `P_WRAP:  // lo + ((x - lo) mod span)
                v <= lor + ((wd[63] && dr != 64'd0) ? mr - dr : dr);
            default:  // mmul
                v <= dr;
            endcase
        end
        default: st <= S_IDLE;
        endcase
    end
endmodule
