// strachey_uart -- 8N1 receiver and transmitter, one byte at a time.
//   rx: rx_valid pulses for one cycle with rx_byte.
//   tx: hold tx_req with tx_byte until tx_ack (one cycle); the byte is then on its way.
module strachey_uart #(
    parameter CLKS_PER_BIT = 868          // clk Hz / baud (100 MHz / 115200)
) (
    input  wire       clk,
    input  wire       rst,
    input  wire       rxd,
    output reg        txd,
    output reg        rx_valid,
    output reg  [7:0] rx_byte,
    input  wire       tx_req,
    input  wire [7:0] tx_byte,
    output reg        tx_ack
);
    localparam CW = $clog2(CLKS_PER_BIT + 1);

    // ------------------------------------------------------------ receiver
    reg [2:0]    rx_sync;
    reg [CW-1:0] rx_cnt;
    reg [3:0]    rx_bit;
    reg [7:0]    rx_sh;
    reg          rx_busy;
    wire         rx_in = rx_sync[2];
    always @(posedge clk) begin
        rx_sync <= {rx_sync[1:0], rxd};
        rx_valid <= 1'b0;
        if (rst) begin
            rx_busy <= 1'b0;
            rx_sync <= 3'b111;
        end else if (!rx_busy) begin
            if (!rx_in) begin                       // start bit edge
                rx_busy <= 1'b1;
                rx_cnt  <= CLKS_PER_BIT / 2;
                rx_bit  <= 4'd0;
            end
        end else if (rx_cnt != 0) begin
            rx_cnt <= rx_cnt - 1'b1;
        end else begin
            rx_cnt <= CLKS_PER_BIT - 1;
            if (rx_bit == 4'd0) begin
                if (rx_in) rx_busy <= 1'b0;           // false start
                rx_bit <= 4'd1;
            end else if (rx_bit <= 4'd8) begin
                rx_sh  <= {rx_in, rx_sh[7:1]};
                rx_bit <= rx_bit + 1'b1;
            end else begin                            // stop bit
                rx_busy <= 1'b0;
                if (rx_in) begin rx_valid <= 1'b1; rx_byte <= rx_sh; end
            end
        end
    end

    // --------------------------------------------------------- transmitter
    reg [CW-1:0] tx_cnt;
    reg [3:0]    tx_bit;
    reg [9:0]    tx_sh;
    reg          tx_busy;
    always @(posedge clk) begin
        tx_ack <= 1'b0;
        if (rst) begin
            tx_busy <= 1'b0;
            txd <= 1'b1;
        end else if (!tx_busy) begin
            txd <= 1'b1;
            if (tx_req && !tx_ack) begin
                tx_sh   <= {1'b1, tx_byte, 1'b0};
                tx_busy <= 1'b1;
                tx_bit  <= 4'd0;
                tx_cnt  <= 0;
                tx_ack  <= 1'b1;
            end
        end else if (tx_cnt != 0) begin
            tx_cnt <= tx_cnt - 1'b1;
        end else begin
            if (tx_bit == 4'd10) tx_busy <= 1'b0;
            else begin
                txd    <= tx_sh[0];
                tx_sh  <= {1'b1, tx_sh[9:1]};
                tx_bit <= tx_bit + 1'b1;
                tx_cnt <= CLKS_PER_BIT - 1;
            end
        end
    end
endmodule
