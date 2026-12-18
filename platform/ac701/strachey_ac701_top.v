// strachey_ac701_top -- platform layer for the AMD AC701 (Artix-7 XC7A200T-2FBG676C).
//
// Everything vendor-specific is here: the differential 200 MHz clock, an MMCM, the reset
// button and the pins. The engine itself (rtl/strachey_engine_system.v) is the same RTL on
// every FPGA, and it runs the same .sti images.
//
//   SYSCLK_P/N  200 MHz -> MMCM -> CLK_MHZ        CPU_RESET  push button, active high
//   uart_rxd/txd  the board's USB-UART (CP2103)   LED[0] heartbeat [1] running [2] failed [3] UART
//
// The USB-UART carries both the prompt (a terminal: strachey term /dev/ttyUSB0) and the host link
// (strachey run x.sti --device /dev/ttyUSB0).
module strachey_ac701_top #(
    parameter NCORES = 4,
    parameter CLK_MHZ = 80,            // 1000 / CLK_MHZ must be a multiple of 0.125
    parameter BAUD = 115200,
    parameter FIRMWARE = "firmware.hex", // the prompt (firmware/build/firmware.hex)
    parameter CA = 11,                 // code store: 2^CA template nodes (12 in the large build)
    parameter HA = 10                  // local heap: 2^HA locals a template (11 in the large build)
) (
    input  wire       SYSCLK_P,
    input  wire       SYSCLK_N,
    input  wire       CPU_RESET,
    input  wire       uart_rxd,
    output wire       uart_txd,
    output wire [3:0] LED
);
    wire clk200, clkfb, clk_mmcm, clk, locked;
    IBUFDS ibuf (.I(SYSCLK_P), .IB(SYSCLK_N), .O(clk200));
    MMCME2_BASE #(
        .CLKIN1_PERIOD(5.0),
        .DIVCLK_DIVIDE(1),
        .CLKFBOUT_MULT_F(5.0),                    // VCO 1000 MHz
        .CLKOUT0_DIVIDE_F(1000.0 / CLK_MHZ)
    ) mmcm (
        .CLKIN1(clk200), .CLKFBIN(clkfb), .CLKFBOUT(clkfb), .CLKOUT0(clk_mmcm),
        .LOCKED(locked), .RST(1'b0), .PWRDWN(1'b0),
        .CLKOUT0B(), .CLKOUT1(), .CLKOUT1B(), .CLKOUT2(), .CLKOUT2B(), .CLKOUT3(),
        .CLKOUT3B(), .CLKOUT4(), .CLKOUT5(), .CLKOUT6(), .CLKFBOUTB());
    BUFG bufg (.I(clk_mmcm), .O(clk));

    (* ASYNC_REG = "TRUE" *) reg [3:0] rst_sync = 4'hF;
    always @(posedge clk or posedge CPU_RESET)
        if (CPU_RESET) rst_sync <= 4'hF;
        else rst_sync <= {rst_sync[2:0], ~locked};
    wire rst = rst_sync[3];

    wire busy, failed, activity;
    strachey_engine_system #(.NCORES(NCORES), .CLKS_PER_BIT(CLK_MHZ * 1000000 / BAUD),
                             .MONITOR(1), .FIRMWARE(FIRMWARE), .RAM_WORDS(65536), .CLK_HZ(CLK_MHZ * 1000000),
                             .CA(CA), .RA(11), .JA(11), .SA(11), .OA(10), .HA(HA), .AA(8), .TA(8), .XA(8)) sys (
        .clk(clk), .rst(rst), .uart_rxd(uart_rxd), .uart_txd(uart_txd),
        .busy(busy), .failed(failed), .activity(activity));

    reg [26:0] beat;
    always @(posedge clk) beat <= beat + 1'b1;
    assign LED = {activity, failed, busy, beat[26]};
endmodule
