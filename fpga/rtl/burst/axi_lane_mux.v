// SPDX-License-Identifier: MIT
// 2:1 AXI4 master mux for the two burst lanes (burst_dma with constant IDs, bready always 1) onto the single
// DDR3 interconnect slave port. Writes are serialised per burst (AW granted -> that lane's W beats -> done),
// reads are arbitrated per request and routed back by rid[0]. The lane number travels in the ID LSB.
// Saves the second 512-bit slave port (about 4 k LUT / 5 k FF in the interconnect, see the T7 build).
`timescale 1ns/1ps
`default_nettype none
module axi_lane_mux #(
  parameter AW = 30
) (
  input  wire          clk,
  input  wire          rst,
  // lane 0 and lane 1 slave ports (flattened: [0] lane 0, [1] lane 1)
  input  wire [2*AW-1:0]  s_awaddr,  input wire [15:0] s_awlen,  input wire [1:0] s_awvalid, output wire [1:0] s_awready,
  input  wire [1023:0]    s_wdata,   input wire [127:0] s_wstrb, input wire [1:0] s_wlast, input wire [1:0] s_wvalid,
  output wire [1:0]       s_wready,
  input  wire [2*AW-1:0]  s_araddr,  input wire [15:0] s_arlen,  input wire [1:0] s_arvalid, output wire [1:0] s_arready,
  output wire [1023:0]    s_rdata,   output wire [1:0] s_rlast,  output wire [1:0] s_rvalid, input wire [1:0] s_rready,
  // master port
  output wire [3:0]    m_awid,    output wire [AW-1:0] m_awaddr, output wire [7:0] m_awlen, output wire m_awvalid,
  input  wire          m_awready,
  output wire [511:0]  m_wdata,   output wire [63:0] m_wstrb, output wire m_wlast, output wire m_wvalid,
  input  wire          m_wready,
  input  wire [3:0]    m_bid,     input  wire [1:0] m_bresp, input wire m_bvalid, output wire m_bready,
  output wire [1:0]    s_bvalid,  output wire [3:0] s_bresp,
  output wire [3:0]    m_arid,    output wire [AW-1:0] m_araddr, output wire [7:0] m_arlen, output wire m_arvalid,
  input  wire          m_arready,
  input  wire [3:0]    m_rid,     input  wire [511:0] m_rdata, input wire [1:0] m_rresp, input wire m_rlast,
  input  wire          m_rvalid,  output wire m_rready
);
  // ---------------- write side
  localparam [1:0] W_IDLE = 2'd0, W_AW = 2'd1, W_DATA = 2'd2;
  reg [1:0] wst = W_IDLE;
  reg       wlane = 1'b0;          // lane that owns the write channel
  reg       wprio = 1'b0;          // round robin: lane that goes first next time
  reg       aw_v = 1'b0;           // registered AW to the master
  reg [AW-1:0] aw_a = {AW{1'b0}};
  reg [7:0]    aw_l = 8'd0;
  wire [1:0] want = s_awvalid;
  wire       pick1 = want[1] && (!want[0] || wprio);
  wire       any   = |want;
  always @(posedge clk) begin
    if (rst) begin
      wst <= W_IDLE; aw_v <= 1'b0; wprio <= 1'b0; wlane <= 1'b0;
    end else case (wst)
      W_IDLE: if (any) begin
        wlane <= pick1; wprio <= !pick1;
        aw_a <= pick1 ? s_awaddr[2*AW-1:AW] : s_awaddr[AW-1:0];
        aw_l <= pick1 ? s_awlen[15:8] : s_awlen[7:0];
        aw_v <= 1'b1; wst <= W_AW;
      end
      W_AW: if (m_awready) begin aw_v <= 1'b0; wst <= W_DATA; end
      W_DATA: if (m_wvalid && m_wready && m_wlast) wst <= W_IDLE;
      default: wst <= W_IDLE;
    endcase
  end
  // the lane's AW is accepted when the master-side register takes it (W_IDLE grants exactly one)
  assign s_awready[0] = (wst == W_IDLE) && any && !pick1;
  assign s_awready[1] = (wst == W_IDLE) && any && pick1;
  assign m_awid    = {3'd0, wlane};
  assign m_awaddr  = aw_a;
  assign m_awlen   = aw_l;
  assign m_awvalid = aw_v;
  wire wsel_on = (wst == W_DATA) || (wst == W_AW);
  assign m_wdata   = wlane ? s_wdata[1023:512] : s_wdata[511:0];
  assign m_wstrb   = wlane ? s_wstrb[127:64] : s_wstrb[63:0];
  assign m_wlast   = wlane ? s_wlast[1] : s_wlast[0];
  assign m_wvalid  = (wst == W_DATA) && (wlane ? s_wvalid[1] : s_wvalid[0]);
  assign s_wready[0] = (wst == W_DATA) && !wlane && m_wready;
  assign s_wready[1] = (wst == W_DATA) &&  wlane && m_wready;
  // ---------------- read side
  reg        ar_v = 1'b0;
  reg        ar_lane = 1'b0, rprio = 1'b0;
  reg [AW-1:0] ar_a = {AW{1'b0}};
  reg [7:0]    ar_l = 8'd0;
  wire [1:0] rwant = s_arvalid;
  wire       rpick1 = rwant[1] && (!rwant[0] || rprio);
  wire       grant  = (|rwant) && !ar_v;
  always @(posedge clk) begin
    if (rst) begin ar_v <= 1'b0; rprio <= 1'b0; end
    else if (grant) begin
      ar_v <= 1'b1; ar_lane <= rpick1; rprio <= !rpick1;
      ar_a <= rpick1 ? s_araddr[2*AW-1:AW] : s_araddr[AW-1:0];
      ar_l <= rpick1 ? s_arlen[15:8] : s_arlen[7:0];
    end else if (ar_v && m_arready) ar_v <= 1'b0;
  end
  assign s_arready[0] = grant && !rpick1;
  assign s_arready[1] = grant &&  rpick1;
  assign m_arid    = {3'd0, ar_lane};
  assign m_araddr  = ar_a;
  assign m_arlen   = ar_l;
  assign m_arvalid = ar_v;
  // write responses back to the lane named by bid[0]; both lanes keep bready high
  assign m_bready = 1'b1;
  assign s_bvalid = {m_bvalid && m_bid[0], m_bvalid && !m_bid[0]};
  assign s_bresp  = {m_bresp, m_bresp};
  // read data back to the lane named by rid[0]
  wire rl = m_rid[0];
  assign s_rdata  = {m_rdata, m_rdata};
  assign s_rlast  = {2{m_rlast}};
  assign s_rvalid = {m_rvalid && rl, m_rvalid && !rl};
  assign m_rready = rl ? s_rready[1] : s_rready[0];
endmodule
`default_nettype wire
