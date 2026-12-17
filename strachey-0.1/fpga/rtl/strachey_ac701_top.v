// strachey_ac701_top -- Strachey overlay on the AMD AC701 evaluation board
// (Artix-7 XC7A200T-2FBG676C).
//
//   SYSCLK_P/N  200 MHz differential system clock -> MMCM -> CLK_MHZ core clock
//   CPU_RESET   push button, active high
//   uart_rxd/txd  USB-UART bridge (the board's "USB UART" micro-USB port)
//   LED[0] heartbeat  LED[1] running  LED[2] failure  LED[3] UART activity
module strachey_ac701_top #(
    parameter NPE = 16,
    parameter W = 64,
    parameter AW = 10,
    parameter IW = 10,
    parameter CLK_MHZ = 80,            // 1000/CLK_MHZ must be a multiple of 0.125
    parameter BAUD = 115200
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

    // reset: button or MMCM not locked, synchronised to clk
    (* ASYNC_REG = "TRUE" *) reg [3:0] rst_sync = 4'hF;
    always @(posedge clk or posedge CPU_RESET)
        if (CPU_RESET) rst_sync <= 4'hF;
        else rst_sync <= {rst_sync[2:0], ~locked};
    wire rst = rst_sync[3];

    wire busy, failed, activity;
    strachey_system #(.NPE(NPE), .W(W), .AW(AW), .IW(IW),
                  .CLKS_PER_BIT(CLK_MHZ * 1000000 / BAUD)) sys (
        .clk(clk), .rst(rst), .uart_rxd(uart_rxd), .uart_txd(uart_txd),
        .busy(busy), .failed(failed), .activity(activity));

    reg [26:0] beat;
    always @(posedge clk) beat <= beat + 1'b1;
    assign LED = {activity, failed, busy, beat[26]};
endmodule
