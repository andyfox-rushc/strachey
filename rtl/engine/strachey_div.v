// strachey_div -- sequential unsigned divider: q = n / d, r = n % d, for a 128-bit
// dividend and a 64-bit divisor (one quotient bit per cycle).
//
// Only as many iterations as the dividend has significant bits: the operands of a
// design are usually small (a wrap of a 6-bit product takes 6 cycles, not 128).
// d = 0 gives an all-ones quotient; the type checker excludes it.
module strachey_div (
    input  wire         clk,
    input  wire         rst,
    input  wire         start,
    input  wire [127:0] n,
    input  wire [63:0]  d,
    output reg          done,     // one-cycle pulse
    output reg  [127:0] q,
    output reg  [63:0]  r
);
    reg          busy;
    reg  [7:0]   cnt;
    reg  [127:0] sh;
    reg  [64:0]  rem;
    reg  [63:0]  dv;

    // number of significant bits of n
    reg  [7:0]   len;
    integer      i;
    always @(*) begin
        len = 8'd0;
        for (i = 0; i < 128; i = i + 1)
            if (n[i]) len = i[7:0] + 8'd1;
    end

    wire [64:0] rem2 = {rem[63:0], sh[127]};
    wire        ge   = rem2 >= {1'b0, dv};

    always @(posedge clk) begin
        done <= 1'b0;
        if (rst) begin
            busy <= 1'b0;
        end else if (!busy) begin
            if (start) begin
                dv  <= d;
                rem <= 65'd0;
                q   <= 128'd0;
                if (len == 8'd0) begin
                    r <= 64'd0;
                    done <= 1'b1;
                end else begin
                    sh   <= n << (8'd128 - len);
                    cnt  <= len;
                    busy <= 1'b1;
                end
            end
        end else begin
            rem <= ge ? rem2 - {1'b0, dv} : rem2;
            q   <= {q[126:0], ge};
            sh  <= sh << 1;
            cnt <= cnt - 8'd1;
            if (cnt == 8'd1) begin
                busy <= 1'b0;
                done <= 1'b1;
                r    <= ge ? (rem2[63:0] - dv) : rem2[63:0];
            end
        end
    end
endmodule
