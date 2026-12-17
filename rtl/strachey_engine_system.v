// strachey_engine_system -- the vendor-independent unit every platform instantiates: the serial
// line, the host link, the engine and (MONITOR=1) the processor that runs the FPGA-resident
// prompt. A platform layer adds only a clock, a reset and pins (platform/<board>/), so the same
// RTL, and the same .sti images, run on every FPGA.
//
// The one serial line carries both the host link's framed commands (strachey_uart_bridge) and
// the prompt's console. With MONITOR=0 console bytes are ignored.
module strachey_engine_system #(
    parameter NCORES = 2,
    parameter CLKS_PER_BIT = 868,     // clock Hz / baud
    parameter MONITOR = 0,
    parameter FIRMWARE = "firmware.hex",
    parameter RAM_WORDS = 65536,
    parameter CLK_HZ = 80000000,
    parameter CA = 12, parameter RA = 12, parameter TA = 8, parameter JA = 12,
    parameter SA = 12, parameter OA = 10, parameter HA = 10, parameter AA = 8, parameter XA = 8,
    parameter NBG = 4,                // background units; DIVB: dividers' quotient bits per step
    parameter DIVB = 4
) (
    input  wire clk,
    input  wire rst,
    input  wire uart_rxd,
    output wire uart_txd,
    output wire busy,
    output wire failed,
    output wire activity
);
    // ---- the serial line
    wire       rx_valid;  wire [7:0] rx_byte;
    reg        tx_req;    reg  [7:0] tx_byte;  wire tx_ack;
    strachey_uart #(.CLKS_PER_BIT(CLKS_PER_BIT)) uart (
        .clk(clk), .rst(rst), .rxd(uart_rxd), .txd(uart_txd),
        .rx_valid(rx_valid), .rx_byte(rx_byte), .tx_req(tx_req), .tx_byte(tx_byte), .tx_ack(tx_ack));

    // ---- the host link
    wire        con_valid;  wire [7:0] con_byte;
    wire        b_tx_req;   wire [7:0] b_tx_byte;
    wire        b_req, b_we, b_ack, b_busy;
    wire [25:0] b_addr;     wire [63:0] b_wdata;
    strachey_uart_bridge bridge (
        .clk(clk), .rst(rst), .rx_valid(rx_valid), .rx_byte(rx_byte),
        .con_valid(con_valid), .con_byte(con_byte),
        .tx_req(b_tx_req), .tx_byte(b_tx_byte), .tx_ack(tx_ack & !tx_owner),
        .m_req(b_req), .m_we(b_we), .m_addr(b_addr), .m_wdata(b_wdata), .m_ack(b_ack), .m_rdata(a_rdata),
        .busy(b_busy), .activity(activity));

    // ---- the engine bus, shared by the host link (priority) and the monitor
    wire        p_req, p_we, p_ack;
    wire [25:0] p_addr;     wire [63:0] p_wdata;
    wire [63:0] a_rdata;
    wire        e_we;       wire [25:0] e_addr;  wire [63:0] e_wdata, e_rdata;
    wire [31:0] host_writes;
    strachey_bus_arb arb (
        .clk(clk), .rst(rst),
        .m0_req(b_req), .m0_we(b_we), .m0_addr(b_addr), .m0_wdata(b_wdata), .m0_ack(b_ack),
        .m1_req(p_req), .m1_we(p_we), .m1_addr(p_addr), .m1_wdata(p_wdata), .m1_ack(p_ack),
        .rdata(a_rdata),
        .e_we(e_we), .e_addr(e_addr), .e_wdata(e_wdata), .e_rdata(e_rdata), .host_writes(host_writes));

    strachey_engine #(.NCORES(NCORES), .CA(CA), .RA(RA), .TA(TA), .JA(JA), .SA(SA), .OA(OA),
                      .HA(HA), .AA(AA), .XA(XA), .NBG(NBG), .DIVB(DIVB)) engine (
        .clk(clk), .rst(rst), .host_we(e_we), .host_addr(e_addr), .host_wdata(e_wdata),
        .host_rdata(e_rdata), .busy(busy), .failed(failed));

    // ---- the monitor and its console
    wire       c_tx_req;  wire [7:0] c_tx_byte;
    generate if (MONITOR) begin : mon
        strachey_monitor #(.RAM_WORDS(RAM_WORDS), .FIRMWARE(FIRMWARE), .CLK_HZ(CLK_HZ)) cpu (
            .clk(clk), .rst(rst),
            .con_rx_valid(con_valid), .con_rx_byte(con_byte),
            .tx_req(c_tx_req), .tx_byte(c_tx_byte), .tx_ack(tx_ack & tx_owner),
            .m_req(p_req), .m_we(p_we), .m_addr(p_addr), .m_wdata(p_wdata), .m_ack(p_ack), .m_rdata(a_rdata),
            .host_writes(host_writes));
    end else begin : nomon
        assign c_tx_req = 1'b0; assign c_tx_byte = 8'd0;
        assign p_req = 1'b0; assign p_we = 1'b0; assign p_addr = 26'd0; assign p_wdata = 64'd0;
    end endgenerate

    // ---- the transmitter: the host link's replies first; the console only between frames.
    // tx_owner records who was offered the byte the transmitter accepted (its ack comes a cycle later).
    reg tx_owner;              // 0 host link, 1 console
    wire sel_con = !b_tx_req && !b_busy && c_tx_req;
    always @(*) begin
        tx_req  = b_tx_req | sel_con;
        tx_byte = b_tx_req ? b_tx_byte : c_tx_byte;
    end
    always @(posedge clk) if (tx_req && !tx_ack) tx_owner <= sel_con;
endmodule
