// strachey_uart_bridge -- the host link: a bus master driven by framed commands on the UART,
// sharing the line with the prompt's console.
//
// Protocol 0.2 (all multi-byte fields little-endian; DLE = 0x10):
//   DLE 'W' a0 a1 a2 a3 d0..d7   write 64-bit d to engine word address a    (no reply)
//   DLE 'R' a0 a1 a2 a3          read engine word address a                  -> d0..d7
//   DLE 'P'                      ping                                        -> 'p'
// Every byte outside a frame is console input and goes to con_* (the monitor's terminal), so a
// person at a terminal and the host driver use the same serial line. A frame's payload is
// fixed-length, so it needs no escaping. A host resynchronises by sending a few DLE 'P' and
// waiting for the 'p'.
//
// `busy` holds the console transmitter back. It is high while a frame or its reply is in
// progress, and for HOLD cycles after the last frame. So the console cannot put bytes between
// a host session's replies either: a host reads replies as raw bytes, and console text there
// (the prompt's boot banner, say) would shift every later reply. The console's output waits,
// and appears once the host has been quiet for HOLD cycles (2^22: 52 ms at 80 MHz, far longer
// than the gaps between a host's commands). A person at a terminal never sends DLE, so typing
// is never held.
module strachey_uart_bridge #(
    parameter HOLD_BITS = 22
) (
    input  wire        clk,
    input  wire        rst,
    // from the receiver
    input  wire        rx_valid,
    input  wire [7:0]  rx_byte,
    // console input (bytes outside frames)
    output reg         con_valid,
    output reg  [7:0]  con_byte,
    // to the transmitter
    output reg         tx_req,
    output reg  [7:0]  tx_byte,
    input  wire        tx_ack,
    // bus master (see strachey_bus_arb)
    output reg         m_req,
    output reg         m_we,
    output wire [25:0] m_addr,
    output reg  [63:0] m_wdata,
    input  wire        m_ack,
    input  wire [63:0] m_rdata,
    output wire        busy,
    output reg         activity
);
    localparam [7:0] DLE = 8'h10;
    localparam C_IDLE = 0, C_CMD = 1, C_ADDR = 2, C_DATA = 3, C_BUS = 4, C_SEND = 5;
    reg [2:0]  st;
    reg        is_read;
    reg [3:0]  n, nsend;
    reg [63:0] rdata;
    reg [31:0] addr32;
    assign m_addr = addr32[25:0];
    reg [HOLD_BITS-1:0] hold;
    assign busy = st != C_IDLE || hold != {HOLD_BITS{1'b0}};

    always @(posedge clk) begin
        con_valid <= 1'b0;
        if (rx_valid) activity <= ~activity;
        if (st != C_IDLE || (rx_valid && rx_byte == DLE)) hold <= {HOLD_BITS{1'b1}};
        else if (hold != {HOLD_BITS{1'b0}}) hold <= hold - 1'b1;
        if (rst) begin
            st <= C_IDLE; m_req <= 1'b0; tx_req <= 1'b0; activity <= 1'b0; hold <= {HOLD_BITS{1'b0}};
        end else case (st)
            C_IDLE: if (rx_valid) begin
                if (rx_byte == DLE) st <= C_CMD;
                else begin con_valid <= 1'b1; con_byte <= rx_byte; end
            end
            C_CMD: if (rx_valid) begin
                n <= 4'd0;
                if (rx_byte == "W") begin is_read <= 1'b0; st <= C_ADDR; end
                else if (rx_byte == "R") begin is_read <= 1'b1; st <= C_ADDR; end
                else if (rx_byte == "P") begin rdata <= {56'd0, "p"}; nsend <= 4'd1; st <= C_SEND; end
                else st <= C_IDLE;
            end
            C_ADDR: if (rx_valid) begin
                addr32[n*8 +: 8] <= rx_byte;
                n <= n + 1'b1;
                if (n == 4'd3) begin
                    n <= 4'd0;
                    if (is_read) begin m_req <= 1'b1; m_we <= 1'b0; st <= C_BUS; end
                    else st <= C_DATA;
                end
            end
            C_DATA: if (rx_valid) begin
                m_wdata[n*8 +: 8] <= rx_byte;
                n <= n + 1'b1;
                if (n == 4'd7) begin m_req <= 1'b1; m_we <= 1'b1; st <= C_BUS; end
            end
            C_BUS: if (m_ack) begin
                m_req <= 1'b0;
                if (m_we) st <= C_IDLE;
                else begin rdata <= m_rdata; nsend <= 4'd8; n <= 4'd0; st <= C_SEND; end
            end
            C_SEND:
                if (!tx_req) begin
                    if (n == nsend) st <= C_IDLE;
                    else begin tx_req <= 1'b1; tx_byte <= rdata[7:0]; end
                end else if (tx_ack) begin
                    tx_req <= 1'b0; rdata <= rdata >> 8; n <= n + 1'b1;
                end
            default: st <= C_IDLE;
        endcase
    end
endmodule
