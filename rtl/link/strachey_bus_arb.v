// strachey_bus_arb -- two bus masters share the engine's host bus.
// Master 0 (the host link) has priority over master 1 (the monitor processor). A master holds
// req (with we, addr, wdata) until ack, a one-cycle pulse that also carries rdata for a read.
// The engine's read data is valid two cycles after the address (engine_map.md).
// `host_writes` counts master 0's writes, so the monitor can see that the host has reloaded the
// engine behind its back.
module strachey_bus_arb (
    input  wire        clk,
    input  wire        rst,
    input  wire        m0_req, m0_we,
    input  wire [25:0] m0_addr,
    input  wire [63:0] m0_wdata,
    output reg         m0_ack,
    input  wire        m1_req, m1_we,
    input  wire [25:0] m1_addr,
    input  wire [63:0] m1_wdata,
    output reg         m1_ack,
    output reg  [63:0] rdata,
    // the engine
    output reg         e_we,
    output reg  [25:0] e_addr,
    output reg  [63:0] e_wdata,
    input  wire [63:0] e_rdata,
    output reg  [31:0] host_writes
);
    localparam A_IDLE = 0, A_W1 = 1, A_W2 = 2, A_ACK = 3;
    reg [1:0] st;
    reg       who;
    always @(posedge clk) begin
        e_we <= 1'b0; m0_ack <= 1'b0; m1_ack <= 1'b0;
        if (rst) begin
            st <= A_IDLE; host_writes <= 32'd0;
        end else case (st)
            A_IDLE:
                if (m0_req) begin
                    who <= 1'b0; e_we <= m0_we; e_addr <= m0_addr; e_wdata <= m0_wdata; st <= A_W1;
                    if (m0_we) host_writes <= host_writes + 1'b1;
                end else if (m1_req) begin
                    who <= 1'b1; e_we <= m1_we; e_addr <= m1_addr; e_wdata <= m1_wdata; st <= A_W1;
                end
            A_W1: st <= A_W2;                    // the engine samples the address in this cycle
            A_W2: st <= A_ACK;
            A_ACK: begin
                rdata <= e_rdata;
                if (who) m1_ack <= 1'b1; else m0_ack <= 1'b1;
                st <= A_IDLE;
            end
        endcase
    end
endmodule
