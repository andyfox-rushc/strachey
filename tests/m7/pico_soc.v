// M7 test system: picorv32 (rtl/third_party, ISC licence) with a 4 KiB RAM holding a program,
// an input word at 0x1000_0000 and an output register at 0x1000_0004. The stimulus drives the
// input word and a wait state (`stall`); the outputs show the bus and the output register.
module pico_soc (
    input  wire        clk,
    input  wire [31:0] in_data,
    input  wire        stall,
    output reg  [31:0] out_data,
    output wire        trap,
    output wire        mem_valid,
    output wire [31:0] mem_addr,
    output wire [31:0] mem_wdata,
    output wire [3:0]  mem_wstrb
);
    // power-on reset: held for 8 cycles
    reg [3:0] rst_cnt = 0;
    wire resetn = rst_cnt[3];
    always @(posedge clk) if (!resetn) rst_cnt <= rst_cnt + 1'b1;

    wire        mem_instr;
    wire        mem_ready = mem_valid && !stall;
    reg  [31:0] ram [0:1023];
    `include "pico_prog.vh"
    wire        io = mem_addr[28];
    wire [31:0] mem_rdata = io ? (mem_addr[2] ? out_data : in_data) : ram[mem_addr[11:2]];

    always @(posedge clk) begin
        if (mem_valid && mem_ready && !io) begin
            if (mem_wstrb[0]) ram[mem_addr[11:2]][ 7: 0] <= mem_wdata[ 7: 0];
            if (mem_wstrb[1]) ram[mem_addr[11:2]][15: 8] <= mem_wdata[15: 8];
            if (mem_wstrb[2]) ram[mem_addr[11:2]][23:16] <= mem_wdata[23:16];
            if (mem_wstrb[3]) ram[mem_addr[11:2]][31:24] <= mem_wdata[31:24];
        end
        if (!resetn) out_data <= 0;
        else if (mem_valid && mem_ready && io && mem_addr[2] && mem_wstrb == 4'b1111) out_data <= mem_wdata;
    end

    picorv32 #(
        .ENABLE_COUNTERS(0), .ENABLE_COUNTERS64(0), .ENABLE_REGS_DUALPORT(1), .TWO_STAGE_SHIFT(1),
        .CATCH_MISALIGN(1), .CATCH_ILLINSN(1), .PROGADDR_RESET(32'h0), .STACKADDR(32'h1000)
    ) cpu (
        .clk(clk), .resetn(resetn), .trap(trap),
        .mem_valid(mem_valid), .mem_instr(mem_instr), .mem_ready(mem_ready),
        .mem_addr(mem_addr), .mem_wdata(mem_wdata), .mem_wstrb(mem_wstrb), .mem_rdata(mem_rdata),
        .pcpi_wr(1'b0), .pcpi_rd(32'b0), .pcpi_wait(1'b0), .pcpi_ready(1'b0),
        .irq(32'b0)
    );
endmodule
