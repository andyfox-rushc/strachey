// strachey_system -- overlay + UART host bridge: everything except board clocking.
// This is the unit simulated end to end (fpga/sim/strachey_uart_sim.cpp) and the
// core instantiated by board top levels such as strachey_ac701_top.
module strachey_system #(
    parameter NPE = 8,
    parameter W = 64,
    parameter AW = 10,
    parameter IW = 10,
    parameter CLKS_PER_BIT = 868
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
    strachey_overlay #(.NPE(NPE), .W(W), .AW(AW), .IW(IW)) overlay (
        .clk(clk), .rst(rst), .host_we(host_we), .host_addr(host_addr),
        .host_wdata(host_wdata), .host_rdata(host_rdata), .busy(busy), .failed_o(failed));
endmodule
