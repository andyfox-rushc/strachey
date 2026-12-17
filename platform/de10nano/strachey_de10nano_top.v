// strachey_de10nano_top -- platform layer for the Terasic DE10-Nano (Cyclone V SE,
// 5CSEBA6U23I7).
//
// Only the clock, reset, pins and memory sizes are here: the engine, the monitor and the .sti
// images are the same as on every FPGA. The board's USB-UART belongs to the ARM (HPS) side, so
// the FPGA's serial line is on the GPIO_0 header, for a 3.3 V USB-serial adapter:
//
//   FPGA_CLK1_50  50 MHz, used directly (no PLL)    KEY[0]  reset, active low
//   GPIO_0[0]  uart_rx (adapter TX)  GPIO_0[2]  uart_tx (adapter RX)  (pins in de10nano.qsf)
//   LED[0] heartbeat [1] running [2] failed [3] serial activity
module strachey_de10nano_top #(
    parameter NCORES = 2,
    // the engine's sizes (address bits; see strachey_core) and background units: the Cyclone V's
    // 553 M10K blocks hold the monitor's 256 KiB and these
    parameter CA = 10, parameter RA = 11, parameter JA = 11, parameter SA = 11, parameter OA = 10,
    parameter HA = 10, parameter AA = 8, parameter TA = 8, parameter XA = 8, parameter NBG = 2,
    parameter CLK_HZ = 50000000,
    parameter BAUD = 115200,
    parameter FIRMWARE = "firmware.hex"  // the prompt (firmware/build/firmware.hex)
) (
    input  wire       FPGA_CLK1_50,
    input  wire [1:0] KEY,
    input  wire       uart_rx,
    output wire       uart_tx,
    output wire [7:0] LED
);
    wire clk = FPGA_CLK1_50;
    reg [3:0] rst_sync = 4'hF;
    always @(posedge clk or negedge KEY[0])
        if (!KEY[0]) rst_sync <= 4'hF;
        else rst_sync <= {rst_sync[2:0], 1'b0};
    wire rst = rst_sync[3];

    wire busy, failed, activity;
    strachey_engine_system #(.NCORES(NCORES), .CLKS_PER_BIT(CLK_HZ / BAUD),
                             .MONITOR(1), .FIRMWARE(FIRMWARE), .RAM_WORDS(65536), .CLK_HZ(CLK_HZ),
                             .CA(CA), .RA(RA), .JA(JA), .SA(SA), .OA(OA), .HA(HA), .AA(AA), .TA(TA), .XA(XA), .NBG(NBG)) sys (
        .clk(clk), .rst(rst), .uart_rxd(uart_rx), .uart_txd(uart_tx),
        .busy(busy), .failed(failed), .activity(activity));

    reg [25:0] beat;
    always @(posedge clk) beat <= beat + 1'b1;
    assign LED = {4'd0, activity, failed, busy, beat[25]};
endmodule
