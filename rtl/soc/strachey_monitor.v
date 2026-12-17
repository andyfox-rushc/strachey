// strachey_monitor -- the processor that runs the FPGA-resident prompt (firmware/).
//
// A PicoRV32 (RV32IM) with RAM_WORDS words of RAM holding the firmware, and these devices:
//   0x0000_0000  RAM (firmware image FIRMWARE, loaded with $readmemh)
//   0x1000_0000  console data: write = send a byte (waits while the FIFO is full);
//                read = next received byte, or 0xFFFF_FFFF if none
//   0x1000_0004  console status: bit 0 a byte is waiting, bit 1 everything has been sent
//   0x1000_0008  cycle counter, low word (reading it latches the high word)
//   0x1000_000C  cycle counter, high word (as latched)
//   0x1000_0010  host writes: how many engine writes the host link has made
//   0x1000_0014  CLK_HZ
//   0x2000_0000  the engine's host bus, one 64-bit word per 8 bytes (engine word w at
//                0x2000_0000 + 8w). Write the low half, then the high half: writing the high half
//                performs the 64-bit write. Reading the low half performs the 64-bit read and
//                latches the high half, which a read of +4 returns.
// The engine bus is shared with the host link (strachey_bus_arb), which has priority.
module strachey_monitor #(
    parameter RAM_WORDS = 65536,                 // 256 KiB
    parameter FIRMWARE  = "firmware.hex",
    parameter CLK_HZ    = 80000000
) (
    input  wire        clk,
    input  wire        rst,
    // console
    input  wire        con_rx_valid,
    input  wire [7:0]  con_rx_byte,
    output wire        tx_req,
    output wire [7:0]  tx_byte,
    input  wire        tx_ack,
    // engine bus master
    output reg         m_req,
    output reg         m_we,
    output reg  [25:0] m_addr,
    output reg  [63:0] m_wdata,
    input  wire        m_ack,
    input  wire [63:0] m_rdata,
    input  wire [31:0] host_writes
);
    localparam RA = $clog2(RAM_WORDS);

    // ------------------------------------------------------------ the processor
    wire        mem_valid, mem_instr;
    reg         mem_ready;
    wire [31:0] mem_addr, mem_wdata;
    wire [3:0]  mem_wstrb;
    reg  [31:0] mem_rdata;
    picorv32 #(
        .ENABLE_COUNTERS(1), .ENABLE_COUNTERS64(1), .ENABLE_REGS_16_31(1), .ENABLE_REGS_DUALPORT(1),
        .BARREL_SHIFTER(1), .COMPRESSED_ISA(0), .ENABLE_MUL(1), .ENABLE_DIV(1), .ENABLE_IRQ(0),
        .CATCH_MISALIGN(1), .CATCH_ILLINSN(1),
        .PROGADDR_RESET(32'h0000_0000), .STACKADDR(4 * RAM_WORDS)
    ) cpu (
        .clk(clk), .resetn(!rst), .trap(),
        .mem_valid(mem_valid), .mem_instr(mem_instr), .mem_ready(mem_ready),
        .mem_addr(mem_addr), .mem_wdata(mem_wdata), .mem_wstrb(mem_wstrb), .mem_rdata(mem_rdata),
        .mem_la_read(), .mem_la_write(), .mem_la_addr(), .mem_la_wdata(), .mem_la_wstrb(),
        .pcpi_valid(), .pcpi_insn(), .pcpi_rs1(), .pcpi_rs2(),
        .pcpi_wr(1'b0), .pcpi_rd(32'd0), .pcpi_wait(1'b0), .pcpi_ready(1'b0),
        .irq(32'd0), .eoi(),
        .trace_valid(), .trace_data()
    );

    // ------------------------------------------------------------ RAM
    reg [31:0] ram [0:RAM_WORDS-1];
    initial $readmemh(FIRMWARE, ram);
    wire        is_ram = mem_addr[31:28] == 4'h0;
    wire        is_io  = mem_addr[31:28] == 4'h1;
    wire        is_eng = mem_addr[31:29] == 3'b001;
    reg  [31:0] ram_q;
    always @(posedge clk) begin
        if (mem_valid && is_ram && !mem_ready) begin
            if (mem_wstrb[0]) ram[mem_addr[RA+1:2]][7:0]   <= mem_wdata[7:0];
            if (mem_wstrb[1]) ram[mem_addr[RA+1:2]][15:8]  <= mem_wdata[15:8];
            if (mem_wstrb[2]) ram[mem_addr[RA+1:2]][23:16] <= mem_wdata[23:16];
            if (mem_wstrb[3]) ram[mem_addr[RA+1:2]][31:24] <= mem_wdata[31:24];
        end
        ram_q <= ram[mem_addr[RA+1:2]];
    end

    // ------------------------------------------------------------ console FIFOs
    reg [7:0] rxf [0:1023];  reg [9:0] rx_w, rx_r;
    reg [7:0] txf [0:255];   reg [7:0] tx_w, tx_r;
    wire rx_any  = rx_w != rx_r;
    wire tx_full = (tx_w + 8'd1) == tx_r;
    wire tx_any  = tx_w != tx_r;
    reg  [7:0] rx_q, tx_q;
    reg        rx_any_q, tx_any_q;   // FIFO reads are registered: wait one cycle after a write
    always @(posedge clk) begin
        rx_any_q <= rx_any; tx_any_q <= tx_any;
        if (con_rx_valid && (rx_w + 10'd1) != rx_r) begin rxf[rx_w] <= con_rx_byte; rx_w <= rx_w + 1'b1; end
        rx_q <= rxf[rx_r];
        tx_q <= txf[tx_r];
        if (rst) rx_w <= 10'd0;
    end
    // the transmitter takes bytes from the FIFO head (tx_q is valid one cycle after tx_r moves)
    reg tx_ok;
    assign tx_req  = tx_any && tx_any_q && tx_ok;
    assign tx_byte = tx_q;

    // ------------------------------------------------------------ cycle counter
    reg [63:0] cycles;
    reg [31:0] cyc_hi;
    always @(posedge clk) cycles <= rst ? 64'd0 : cycles + 1'b1;

    // ------------------------------------------------------------ bus
    reg [31:0] eng_lo, eng_hi;
    reg [1:0]  phase;
    always @(posedge clk) begin
        mem_ready <= 1'b0;
        tx_ok <= 1'b1;
        if (tx_ack) begin tx_r <= tx_r + 1'b1; tx_ok <= 1'b0; end
        if (rst) begin
            m_req <= 1'b0; phase <= 2'd0; rx_r <= 10'd0; tx_w <= 8'd0; tx_r <= 8'd0; tx_ok <= 1'b0;
        end else if (mem_valid && !mem_ready) begin
            if (is_ram) begin
                // the RAM read is registered: answer in the cycle after the address
                if (phase == 2'd0) phase <= 2'd1;
                else begin mem_rdata <= ram_q; mem_ready <= 1'b1; phase <= 2'd0; end
            end else if (is_io) begin
                case (mem_addr[7:0])
                    8'h00: if (|mem_wstrb) begin
                               if (!tx_full) begin txf[tx_w] <= mem_wdata[7:0]; tx_w <= tx_w + 1'b1; mem_ready <= 1'b1; end
                           end else if (phase == 2'd0) phase <= 2'd1;   // let rx_q catch up with rx_r
                           else begin
                               mem_rdata <= rx_any_q ? {24'd0, rx_q} : 32'hFFFF_FFFF;
                               if (rx_any_q) rx_r <= rx_r + 1'b1;
                               mem_ready <= 1'b1; phase <= 2'd0;
                           end
                    8'h04: begin mem_rdata <= {30'd0, !tx_any, rx_any_q}; mem_ready <= 1'b1; end
                    8'h08: begin mem_rdata <= cycles[31:0]; cyc_hi <= cycles[63:32]; mem_ready <= 1'b1; end
                    8'h0C: begin mem_rdata <= cyc_hi; mem_ready <= 1'b1; end
                    8'h10: begin mem_rdata <= host_writes; mem_ready <= 1'b1; end
                    8'h14: begin mem_rdata <= CLK_HZ; mem_ready <= 1'b1; end
                    default: begin mem_rdata <= 32'd0; mem_ready <= 1'b1; end
                endcase
            end else if (is_eng) begin
                if (|mem_wstrb) begin
                    if (!mem_addr[2]) begin eng_lo <= mem_wdata; mem_ready <= 1'b1; end
                    else if (!m_req) begin
                        m_req <= 1'b1; m_we <= 1'b1; m_addr <= mem_addr[28:3]; m_wdata <= {mem_wdata, eng_lo};
                    end else if (m_ack) begin m_req <= 1'b0; mem_ready <= 1'b1; end
                end else begin
                    if (mem_addr[2]) begin mem_rdata <= eng_hi; mem_ready <= 1'b1; end
                    else if (!m_req) begin m_req <= 1'b1; m_we <= 1'b0; m_addr <= mem_addr[28:3]; end
                    else if (m_ack) begin
                        m_req <= 1'b0; mem_rdata <= m_rdata[31:0]; eng_hi <= m_rdata[63:32]; mem_ready <= 1'b1;
                    end
                end
            end else begin
                mem_rdata <= 32'd0; mem_ready <= 1'b1;
            end
        end
    end
endmodule
