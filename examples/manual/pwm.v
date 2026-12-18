// The manual's Verilog example: a PWM generator. `load` latches a new duty cycle (0..255);
// `out` is high for `duty` clocks of every 256. `wraps` counts completed periods, and
// `level` shows the duty cycle in force.
module pwm (
    input  wire       clk,
    input  wire       rst,
    input  wire       load,
    input  wire [7:0] duty_in,
    output reg        out,
    output reg [15:0] wraps,
    output wire [7:0] level
);
    reg [7:0] duty;
    reg [7:0] count;
    assign level = duty;
    always @(posedge clk) begin
        if (rst) begin
            duty <= 8'd0; count <= 8'd0; out <= 1'b0; wraps <= 16'd0;
        end else begin
            if (load) duty <= duty_in;
            count <= count + 8'd1;
            out <= count < duty;
            if (count == 8'hff) wraps <= wraps + 16'd1;
        end
    end
endmodule
