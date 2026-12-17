// strachey_hash -- y = sm64(a ^ sm64(b)), the splitmix64-based mixing function
// used for on-chip stimulus and output checksums (identical to strachey/ref.py).
// Sequential: one 64x64 constant multiplier with two pipeline registers is
// reused for all four multiplications; about 20 cycles per hash.
module strachey_hash (
    input  wire        clk,
    input  wire        rst,
    input  wire        start,
    input  wire [63:0] a,
    input  wire [63:0] b,
    output reg         done,      // one-cycle pulse; y valid while idle
    output reg  [63:0] y
);
    localparam [63:0] K0 = 64'h9E3779B97F4A7C15,
                      C1 = 64'hBF58476D1CE4E5B9,
                      C2 = 64'h94D049BB133111EB;
    localparam S_IDLE = 0, S_M1 = 1, S_M2 = 2, S_W = 3;
    reg [1:0]  state;
    reg        round;          // 0: inner sm64(b), 1: outer sm64(a ^ inner)
    reg [1:0]  wait_n;
    reg        second_mul;
    reg [63:0] ar, z, mop, mc, p1, p2;

    always @(posedge clk) begin
        p1 <= mop * mc;
        p2 <= p1;
    end

    wire [63:0] x_in = (round ? (ar ^ z) : z) + K0;

    always @(posedge clk) begin
        done <= 1'b0;
        if (rst) state <= S_IDLE;
        else case (state)
            S_IDLE: if (start) begin
                ar <= a; z <= b; round <= 1'b0; state <= S_M1;
            end
            S_M1: begin                       // z1 = (x ^ x>>30) * C1
                mop <= x_in ^ (x_in >> 30); mc <= C1;
                second_mul <= 1'b0; wait_n <= 2'd3; state <= S_W;
            end
            S_M2: begin                       // z2 = (z1 ^ z1>>27) * C2
                mop <= p2 ^ (p2 >> 27); mc <= C2;
                second_mul <= 1'b1; wait_n <= 2'd3; state <= S_W;
            end
            S_W: if (wait_n != 0) wait_n <= wait_n - 1'b1;
                 else if (!second_mul) state <= S_M2;
                 else begin
                     z <= p2 ^ (p2 >> 31);
                     if (!round) begin round <= 1'b1; state <= S_M1; end
                     else begin y <= p2 ^ (p2 >> 31); done <= 1'b1; state <= S_IDLE; end
                 end
        endcase
    end
endmodule
