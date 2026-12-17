// strachey_uart_bridge -- host bus master driven over a UART (8N1).
//
// Protocol (all multi-byte fields little-endian):
//   'W' a0 a1 a2 a3 d0..d7   write 64-bit d to word address a    (no reply)
//   'R' a0 a1 a2 a3          read word address a                  -> d0..d7
//   'P'                      ping                                 -> 'p'
// Other bytes are ignored, so a host can resynchronise by sending a few
// 'P's and waiting for the 'p's.
module strachey_uart_bridge #(
    parameter CLKS_PER_BIT = 868          // clk Hz / baud (100 MHz / 115200)
) (
    input  wire        clk,
    input  wire        rst,
    input  wire        rxd,
    output reg         txd,
    output reg         host_we,
    output wire [25:0] host_addr,
    output reg  [63:0] host_wdata,
    input  wire [63:0] host_rdata,
    output reg         activity
);
    localparam CW = $clog2(CLKS_PER_BIT + 1);

    // ------------------------------------------------------------ receiver
    reg [2:0]    rx_sync;
    reg [CW-1:0] rx_cnt;
    reg [3:0]    rx_bit;
    reg [7:0]    rx_sh;
    reg          rx_busy, rx_valid;
    reg [7:0]    rx_byte;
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
    reg          tx_busy, tx_go;
    reg [7:0]    tx_byte;
    always @(posedge clk) begin
        if (rst) begin
            tx_busy <= 1'b0;
            txd <= 1'b1;
        end else if (!tx_busy) begin
            txd <= 1'b1;
            if (tx_go) begin
                tx_sh   <= {1'b1, tx_byte, 1'b0};
                tx_busy <= 1'b1;
                tx_bit  <= 4'd0;
                tx_cnt  <= 0;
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

    // -------------------------------------------------------- command FSM
    localparam C_IDLE = 0, C_ADDR = 1, C_DATA = 2, C_RWAIT = 3, C_SEND = 4, C_SWAIT = 5;
    reg [2:0]  st;
    reg        is_read;
    reg [3:0]  n;
    reg [63:0] rdata;
    reg [1:0]  wcnt;
    reg [31:0] addr32;
    assign host_addr = addr32[25:0];
    always @(posedge clk) begin
        host_we <= 1'b0;
        tx_go   <= 1'b0;
        if (rx_valid) activity <= ~activity;
        if (rst) begin
            st <= C_IDLE;
            activity <= 1'b0;
        end else case (st)
            C_IDLE: if (rx_valid) begin
                n <= 4'd0;
                if (rx_byte == "W") begin is_read <= 1'b0; st <= C_ADDR; end
                else if (rx_byte == "R") begin is_read <= 1'b1; st <= C_ADDR; end
                else if (rx_byte == "P") begin
                    rdata <= {56'd0, "p"}; n <= 4'd7; st <= C_SEND;   // send 1 byte
                end
            end
            C_ADDR: if (rx_valid) begin
                addr32[n*8 +: 8] <= rx_byte;
                n <= n + 1'b1;
                if (n == 4'd3) begin
                    n <= 4'd0;
                    if (is_read) begin wcnt <= 2'd3; st <= C_RWAIT; end
                    else st <= C_DATA;
                end
            end
            C_DATA: if (rx_valid) begin
                host_wdata[n*8 +: 8] <= rx_byte;
                n <= n + 1'b1;
                if (n == 4'd7) begin host_we <= 1'b1; st <= C_IDLE; end
            end
            C_RWAIT:                         // host bus read latency is 2 cycles
                if (wcnt != 0) wcnt <= wcnt - 1'b1;
                else begin rdata <= host_rdata; n <= 4'd0; st <= C_SEND; end
            C_SEND: if (!tx_busy && !tx_go) begin
                tx_byte <= rdata[7:0];
                rdata   <= rdata >> 8;
                tx_go   <= 1'b1;
                st      <= C_SWAIT;
            end
            C_SWAIT: if (tx_busy) begin       // wait until the byte is accepted
                if (n == 4'd7) st <= C_IDLE;
                else begin n <= n + 1'b1; st <= C_SEND; end
            end
            default: st <= C_IDLE;
        endcase
    end
endmodule
