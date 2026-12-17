// strachey_gowin_top -- platform layer for Gowin GW2A boards (reference: Sipeed Tang Primer
// 20K, GW2A-LV18PG256C8/I7, 27 MHz oscillator, USB-UART on the dock's BL616).
//
// The thinnest possible layer: the oscillator drives the engine directly (no PLL), a reset
// synchroniser and pins. The engine RTL and the .sti images are the same as on every FPGA.
module strachey_gowin_top #(
    parameter NCORES = 1,
    parameter NBG = 1,             // one background unit and radix-2 dividers: the GW2A-18 is small
    parameter DIVB = 1,
    parameter CLK_HZ = 27000000,
    parameter BAUD = 115200
) (
    input  wire       clk,         // 27 MHz
    input  wire       rst_n,       // push button, active low
    input  wire       uart_rx,
    output wire       uart_tx,
    output wire [3:0] led          // active low on the dock
);
    reg [3:0] rst_sync = 4'hF;
    always @(posedge clk or negedge rst_n)
        if (!rst_n) rst_sync <= 4'hF;
        else rst_sync <= {rst_sync[2:0], 1'b0};
    wire rst = rst_sync[3];

    wire busy, failed, activity;
    strachey_engine_system #(.NCORES(NCORES), .CLKS_PER_BIT(CLK_HZ / BAUD),
                             .CA(9), .RA(9), .JA(9), .SA(9), .OA(8), .HA(8), .AA(6), .TA(6), .XA(5), .NBG(NBG), .DIVB(DIVB)) sys (
        .clk(clk), .rst(rst), .uart_rxd(uart_rx), .uart_txd(uart_tx),
        .busy(busy), .failed(failed), .activity(activity));

    reg [24:0] beat;
    always @(posedge clk) beat <= beat + 1'b1;
    assign led = ~{activity, failed, busy, beat[24]};
endmodule
