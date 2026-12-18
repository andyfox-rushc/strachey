// M7 test design: the constructs the translator handles, in one module (division and
// remainder, unsigned and signed, since the attention example).
module probe (
    input  wire        clk,
    input  wire        rst_n,       // asynchronous reset, active low
    input  wire [7:0]  a, b,
    input  wire [2:0]  s,
    input  wire [1:0]  op,
    input  wire [3:0]  addr,
    input  wire [1:0]  be,          // byte enables of the memory write
    output reg  [7:0]  acc,
    output wire [15:0] word,
    output wire        lt_s, lt_u, par, any, all,
    output wire [7:0]  sh_l, sh_r, sh_a,
    output wire [7:0]  div_u, mod_u, div_s, mod_s,   // the divisor is often 0: Verilator's 0
    output reg  [3:0]  cnt
);
    reg [15:0] m [0:15];
    initial m[3] = 16'hBEEF;
    reg [7:0] r = 8'h5A;
    always @(posedge clk or negedge rst_n)
        if (!rst_n) begin acc <= 8'd0; cnt <= 4'd9; end
        else begin
            case (op)
                2'd0: acc <= acc + a;
                2'd1: acc <= acc - b;
                2'd2: acc <= acc ^ (a & b);
                default: acc <= {acc[6:0], acc[7]};
            endcase
            cnt <= cnt + 1'b1;
        end
    always @(posedge clk) begin
        r <= r + 1'b1;
        if (be[0]) m[addr][7:0]  <= a;
        if (be[1]) m[addr][15:8] <= b ^ r;
    end
    assign word = m[addr];
    assign lt_s = $signed(a) < $signed(b);
    assign lt_u = a < b;
    assign par  = ^a;
    assign any  = |b;
    assign all  = &{a[3:0], s};
    assign sh_l = a << s;
    assign sh_r = b >> s;
    assign sh_a = $signed(b) >>> s;
    wire [7:0] dv = b >> s;                      // 0 for most large shifts
    assign div_u = a / dv;
    assign mod_u = a % dv;
    assign div_s = $signed(a) / $signed(dv ^ {8{s[0]}});   // negative divisors too
    assign mod_s = $signed(a) % $signed(dv ^ {8{s[0]}});
endmodule
