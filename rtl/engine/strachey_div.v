// strachey_div -- sequential unsigned divider: q = n / d, r = n % d, for a 128-bit
// dividend and a 64-bit divisor, four quotient bits per cycle (radix 16).
//
// At the start the multiples k*d (k = 1..15) are formed once. Each step shifts the next four
// dividend bits into the partial remainder and subtracts all fifteen multiples in parallel;
// the largest that does not borrow gives the quotient digit and the new remainder. One step is
// one carry chain and a 16:1 multiplexer.
//
// Only as many steps as the dividend has significant bits, rounded up to four: the operands of
// a design are usually small (mmul mod 65521 reduces a 32-bit product in 8 steps).
// d = 0 is excluded by the type checker; it gives some quotient and no hang.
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
    reg  [5:0]   cnt;             // steps left
    reg  [127:0] sh;              // dividend digits not yet used, top-aligned
    reg  [63:0]  rem;             // partial remainder, < d
    reg  [67:0]  mul [1:15];      // k*d

    // number of significant bits of n, and of steps
    reg  [7:0]   len;
    integer      i;
    always @(*) begin
        len = 8'd0;
        for (i = 0; i < 128; i = i + 1)
            if (n[i]) len = i[7:0] + 8'd1;
    end
    wire [5:0]   steps = (len + 8'd3) >> 2;

    // one radix-16 step
    wire [67:0]  rs = {rem, sh[127:124]};
    reg  [68:0]  diff [1:15];
    reg  [3:0]   digit;
    reg  [67:0]  rnext;
    integer      k;
    always @(*) begin
        digit = 4'd0;
        rnext = rs;
        for (k = 1; k < 16; k = k + 1) begin
            diff[k] = {1'b0, rs} - {1'b0, mul[k]};
            if (!diff[k][68]) begin digit = k[3:0]; rnext = diff[k][67:0]; end
        end
    end

    always @(posedge clk) begin
        done <= 1'b0;
        if (rst) begin
            busy <= 1'b0;
        end else if (!busy) begin
            if (start) begin
                for (k = 1; k < 16; k = k + 1) mul[k] <= d * k[3:0];
                rem <= 64'd0;
                q   <= 128'd0;
                if (len == 8'd0) begin
                    r <= 64'd0;
                    done <= 1'b1;
                end else begin
                    sh   <= n << (8'd128 - {steps, 2'b00});
                    cnt  <= steps;
                    busy <= 1'b1;
                end
            end
        end else begin
            rem <= rnext[63:0];
            q   <= {q[123:0], digit};
            sh  <= sh << 4;
            cnt <= cnt - 6'd1;
            if (cnt == 6'd1) begin
                busy <= 1'b0;
                done <= 1'b1;
                r    <= rnext[63:0];
            end
        end
    end
endmodule
