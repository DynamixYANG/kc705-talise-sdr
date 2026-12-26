// SPDX-License-Identifier: MIT
// MON telemetry storage (regmap MON, 0xA000; interface contract §1.5): 128 words of dual-clock RAM.
// Port A: the firmware's private AXI-Lite slave (MicroBlaze only, sys_cpu clock), read / write, byte strobes.
// Port B: read only, for the host register window in kc705_regs (pkt_clk): hosts cannot write MON.
// Word 0 is never read by hosts (kc705_regs returns MON.BLOCK_ID there).
`timescale 1ns/1ps
`default_nettype none
module mon_store (
  // firmware port (AXI-Lite, 4 KB window, word address = addr[8:2])
  input  wire        fw_clk,
  input  wire        fw_rst,
  input  wire [11:0] s_awaddr,
  input  wire        s_awvalid,
  output reg         s_awready = 1'b0,
  input  wire [31:0] s_wdata,
  input  wire [3:0]  s_wstrb,
  input  wire        s_wvalid,
  output reg         s_wready = 1'b0,
  output wire [1:0]  s_bresp,
  output reg         s_bvalid = 1'b0,
  input  wire        s_bready,
  input  wire [11:0] s_araddr,
  input  wire        s_arvalid,
  output reg         s_arready = 1'b0,
  output reg  [31:0] s_rdata = 32'd0,
  output wire [1:0]  s_rresp,
  output reg         s_rvalid = 1'b0,
  input  wire        s_rready,
  // host read port
  input  wire        rd_clk,
  input  wire [6:0]  rd_addr,
  output reg  [31:0] rd_data = 32'd0
);
  assign s_bresp = 2'b00;
  assign s_rresp = 2'b00;

  (* ram_style = "block" *) reg [31:0] ram [0:127];
  integer i;
  initial for (i = 0; i < 128; i = i + 1) ram[i] = 32'd0;

  // ---- write: accept AW and W independently, write when both are held
  reg  [6:0]  aw_a;
  reg         aw_have = 1'b0, w_have = 1'b0;
  reg  [31:0] w_d;
  reg  [3:0]  w_s;
  wire        do_wr = aw_have && w_have && !s_bvalid;
  always @(posedge fw_clk) begin
    s_awready <= 1'b0;
    s_wready  <= 1'b0;
    if (fw_rst) begin
      aw_have <= 1'b0; w_have <= 1'b0; s_bvalid <= 1'b0;
    end else begin
      if (s_awvalid && !aw_have && !s_awready) begin aw_a <= s_awaddr[8:2]; aw_have <= 1'b1; s_awready <= 1'b1; end
      if (s_wvalid && !w_have && !s_wready) begin w_d <= s_wdata; w_s <= s_wstrb; w_have <= 1'b1; s_wready <= 1'b1; end
      if (do_wr) begin aw_have <= 1'b0; w_have <= 1'b0; s_bvalid <= 1'b1; end
      if (s_bvalid && s_bready) s_bvalid <= 1'b0;
    end
  end
  // byte-enable write and port-A read share the RAM port (one access per clock: writes win, reads wait)
  reg  [6:0]  ar_a;
  reg  [1:0]  rst_st = 2'd0;          // read: 0 idle, 1 address held, 2 data
  wire        rd_go = (rst_st == 2'd1) && !do_wr;
  always @(posedge fw_clk) begin
    if (do_wr) begin
      if (w_s[0]) ram[aw_a][7:0]   <= w_d[7:0];
      if (w_s[1]) ram[aw_a][15:8]  <= w_d[15:8];
      if (w_s[2]) ram[aw_a][23:16] <= w_d[23:16];
      if (w_s[3]) ram[aw_a][31:24] <= w_d[31:24];
    end
    if (rd_go) s_rdata <= ram[ar_a];
  end
  always @(posedge fw_clk) begin
    s_arready <= 1'b0;
    if (fw_rst) begin
      rst_st <= 2'd0; s_rvalid <= 1'b0;
    end else case (rst_st)
      2'd0: if (s_arvalid && !s_arready) begin ar_a <= s_araddr[8:2]; s_arready <= 1'b1; rst_st <= 2'd1; end
      2'd1: if (rd_go) begin s_rvalid <= 1'b1; rst_st <= 2'd2; end
      default: if (s_rvalid && s_rready) begin s_rvalid <= 1'b0; rst_st <= 2'd0; end
    endcase
  end

  // ---- host read port
  always @(posedge rd_clk) rd_data <= ram[rd_addr];
endmodule
`default_nettype wire
