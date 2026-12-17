// strachey_div -- sequential unsigned divider: q = n / d, r = n % d, for a 128-bit
// dividend and a 64-bit divisor, B quotient bits per cycle (radix 2^B; B = 4 by default, 1 or 2
// on a small FPGA: the results are the same, only the cycle count differs).
//
// At the start the multiples k*d (k = 1..2^B-1) are formed once. Each step shifts the next B
// dividend bits into the partial remainder and subtracts all the multiples in parallel; the
// largest that does not borrow gives the quotient digit and the new remainder. One step is one
// carry chain per multiple and a 2^B:1 multiplexer.
//
// Only as many steps as the dividend has significant bits, rounded up to B: the operands of
// a design are usually small (mmul mod 65521 reduces a 32-bit product in 8 steps at B = 4).
// d = 0 is excluded by the type checker; it gives some quotient and no hang.
module strachey_div #(
    parameter B = 4                // quotient bits per step: 1, 2 or 4
) (
    input  wire         clk,
    input  wire         rst,
    input  wire         start,
    input  wire [127:0] n,
    input  wire [63:0]  d,
    output reg          done,     // one-cycle pulse
    output reg  [127:0] q,
    output reg  [63:0]  r
);
    localparam K = 1 << B;
    reg          busy;
    reg  [7:0]   cnt;             // steps left
    reg  [127:0] sh;              // dividend digits not yet used, top-aligned
    reg  [63:0]  rem;             // partial remainder, < d
    reg  [63+B:0] mul [1:K-1];    // k*d

    // Leading zero digits give quotient digits 0 and leave the remainder 0, so they are skipped.
    // B = 4: the number of significant bits of n gives the steps, and n is shifted to the top
    // at the start (a 128-bit priority encoder and barrel shifter). B < 4, for a small FPGA: n is
    // loaded as it is, and while its top 16 bits are zero they are shifted out in one cycle.
    localparam SKIP = (B < 4);
    localparam [7:0] ALL = 128 / B;          // steps of a full dividend
    localparam [7:0] S16 = 16 / B;           // steps skipped by one 16-bit shift
    reg          norm;            // B < 4: skipping zero digits
    reg  [7:0]   len;
    integer      i;
    always @(*) begin
        len = 8'd0;
        if (!SKIP)
            for (i = 0; i < 128; i = i + 1)
                if (n[i]) len = i[7:0] + 8'd1;
    end
    wire [8:0]   steps = ({1'b0, len} + (B - 1)) / B;

    // one radix-2^B step
    wire [63+B:0] rs = {rem, sh[127 -: B]};
    reg  [64+B:0] diff [1:K-1];
    reg  [B-1:0]  digit;
    reg  [63+B:0] rnext;
    integer       k, j;           // loop indices: k combinational, j clocked
    always @(*) begin
        digit = {B{1'b0}};
        rnext = rs;
        for (k = 1; k < K; k = k + 1) begin
            diff[k] = {1'b0, rs} - {1'b0, mul[k]};
            if (!diff[k][64+B]) begin digit = k[B-1:0]; rnext = diff[k][63+B:0]; end
        end
    end

    always @(posedge clk) begin
        done <= 1'b0;
        if (rst) begin
            busy <= 1'b0;
        end else if (!busy) begin
            if (start) begin
                for (j = 1; j < K; j = j + 1) mul[j] <= d * j[B:0];
                rem <= 64'd0;
                q   <= 128'd0;
                if (SKIP) begin
                    sh <= n; cnt <= ALL; norm <= 1'b1; busy <= 1'b1;
                end else if (len == 8'd0) begin
                    r <= 64'd0;
                    done <= 1'b1;
                end else begin
                    sh   <= n << (9'd128 - steps * B);
                    cnt  <= steps[7:0];
                    norm <= 1'b0;
                    busy <= 1'b1;
                end
            end
        end else if (norm) begin
            if (sh[127:112] == 16'd0 && cnt > S16) begin sh <= sh << 16; cnt <= cnt - S16; end
            else norm <= 1'b0;
        end else begin
            rem <= rnext[63:0];
            q   <= {q[127-B:0], digit};
            sh  <= sh << B;
            cnt <= cnt - 8'd1;
            if (cnt == 8'd1) begin
                busy <= 1'b0;
                done <= 1'b1;
                r    <= rnext[63:0];
            end
        end
    end
endmodule
