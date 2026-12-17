// strachey_engine_system -- the vendor-independent unit every platform instantiates:
// the UART host link and the engine. A platform layer adds only a clock, a reset and pins
// (platform/<board>/), so the same RTL, and the same .sti images, run on every FPGA.
module strachey_engine_system #(
    parameter NCORES = 2,
    parameter CLKS_PER_BIT = 868,     // clock Hz / baud
    parameter CA = 12, parameter RA = 12, parameter TA = 8, parameter JA = 12,
    parameter SA = 12, parameter OA = 10, parameter HA = 10, parameter AA = 8, parameter XA = 8
) (
    input  wire clk,
    input  wire rst,
    input  wire uart_rxd,
    output wire uart_txd,
    output wire busy,
    output wire failed,
    output wire activity
);
    wire        host_we;
    wire [25:0] host_addr;
    wire [63:0] host_wdata, host_rdata;
    strachey_uart_bridge #(.CLKS_PER_BIT(CLKS_PER_BIT)) bridge (
        .clk(clk), .rst(rst), .rxd(uart_rxd), .txd(uart_txd),
        .host_we(host_we), .host_addr(host_addr), .host_wdata(host_wdata),
        .host_rdata(host_rdata), .activity(activity));
    strachey_engine #(.NCORES(NCORES), .CA(CA), .RA(RA), .TA(TA), .JA(JA), .SA(SA), .OA(OA),
                      .HA(HA), .AA(AA), .XA(XA)) engine (
        .clk(clk), .rst(rst), .host_we(host_we), .host_addr(host_addr), .host_wdata(host_wdata),
        .host_rdata(host_rdata), .busy(busy), .failed(failed));
endmodule
