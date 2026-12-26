// SPDX-License-Identifier: MIT
// 4:1 AXI4 master mux for the DDR3 clients (T9): TX lane, RX lane, ORx ring, Tx ring. Same scheme as axi_lane_mux:
// clients use constant IDs and bready=1; writes are serialised per burst (AW granted -> that client's W beats ->
// done); reads are arbitrated per request and routed back by rid[1:0]. Round-robin priority.
`timescale 1ns/1ps
`default_nettype none
module axi_mux4 #(
  parameter AW = 30
) (
  input  wire          clk,
  input  wire          rst,
  input  wire [4*AW-1:0]  s_awaddr,  input wire [31:0] s_awlen,  input wire [3:0] s_awvalid, output wire [3:0] s_awready,
  input  wire [2047:0]    s_wdata,   input wire [255:0] s_wstrb, input wire [3:0] s_wlast, input wire [3:0] s_wvalid,
  output wire [3:0]       s_wready,
  input  wire [4*AW-1:0]  s_araddr,  input wire [31:0] s_arlen,  input wire [3:0] s_arvalid, output wire [3:0] s_arready,
  output wire [2047:0]    s_rdata,   output wire [3:0] s_rlast,  output wire [3:0] s_rvalid, input wire [3:0] s_rready,
  output wire [3:0]       s_bvalid,
  output wire [3:0]    m_awid,    output wire [AW-1:0] m_awaddr, output wire [7:0] m_awlen, output wire m_awvalid,
  input  wire          m_awready,
  output wire [511:0]  m_wdata,   output wire [63:0] m_wstrb, output wire m_wlast, output wire m_wvalid,
  input  wire          m_wready,
  input  wire [3:0]    m_bid,     input  wire [1:0] m_bresp, input wire m_bvalid, output wire m_bready,
  output wire [3:0]    m_arid,    output wire [AW-1:0] m_araddr, output wire [7:0] m_arlen, output wire m_arvalid,
  input  wire          m_arready,
  input  wire [3:0]    m_rid,     input  wire [511:0] m_rdata, input wire [1:0] m_rresp, input wire m_rlast,
  input  wire          m_rvalid,  output wire m_rready
);
  // round-robin pick: first requester after the last winner
  function [2:0] pick;      // {valid, lane[1:0]}
    input [3:0] req;
    input [1:0] last;
    integer k;
    reg [1:0] c;
    begin
      pick = 3'b000;
      for (k = 1; k <= 4; k = k + 1) begin
        c = last + k[1:0];
        if (!pick[2] && req[c]) pick = {1'b1, c};
      end
    end
  endfunction

  // ---------------- write side
  localparam [1:0] W_IDLE = 2'd0, W_AW = 2'd1, W_DATA = 2'd2;
  reg [1:0] wst = W_IDLE;
  reg [1:0] wlane = 2'd0, wlast_lane = 2'd0;
  reg       aw_v = 1'b0;
  reg [AW-1:0] aw_a = {AW{1'b0}};
  reg [7:0]    aw_l = 8'd0;
  wire [2:0] wp = pick(s_awvalid, wlast_lane);
  always @(posedge clk) begin
    if (rst) begin
      wst <= W_IDLE; aw_v <= 1'b0; wlast_lane <= 2'd0; wlane <= 2'd0;
    end else case (wst)
      W_IDLE: if (wp[2]) begin
        wlane <= wp[1:0]; wlast_lane <= wp[1:0];
        aw_a <= s_awaddr[wp[1:0]*AW +: AW];
        aw_l <= s_awlen[wp[1:0]*8 +: 8];
        aw_v <= 1'b1; wst <= W_AW;
      end
      W_AW: if (m_awready) begin aw_v <= 1'b0; wst <= W_DATA; end
      W_DATA: if (m_wvalid && m_wready && m_wlast) wst <= W_IDLE;
      default: wst <= W_IDLE;
    endcase
  end
  genvar g;
  generate for (g = 0; g < 4; g = g + 1) begin : gl
    assign s_awready[g] = (wst == W_IDLE) && wp[2] && (wp[1:0] == g);
    assign s_wready[g]  = (wst == W_DATA) && (wlane == g) && m_wready;
  end endgenerate
  assign m_awid    = {2'd0, wlane};
  assign m_awaddr  = aw_a;
  assign m_awlen   = aw_l;
  assign m_awvalid = aw_v;
  assign m_wdata   = s_wdata[wlane*512 +: 512];
  assign m_wstrb   = s_wstrb[wlane*64 +: 64];
  assign m_wlast   = s_wlast[wlane];
  assign m_wvalid  = (wst == W_DATA) && s_wvalid[wlane];
  // ---------------- read side
  reg        ar_v = 1'b0;
  reg [1:0]  ar_lane = 2'd0, rlast_lane = 2'd0;
  reg [AW-1:0] ar_a = {AW{1'b0}};
  reg [7:0]    ar_l = 8'd0;
  wire [2:0] rp = pick(s_arvalid, rlast_lane);
  wire       grant = rp[2] && !ar_v;
  always @(posedge clk) begin
    if (rst) begin ar_v <= 1'b0; rlast_lane <= 2'd0; end
    else if (grant) begin
      ar_v <= 1'b1; ar_lane <= rp[1:0]; rlast_lane <= rp[1:0];
      ar_a <= s_araddr[rp[1:0]*AW +: AW];
      ar_l <= s_arlen[rp[1:0]*8 +: 8];
    end else if (ar_v && m_arready) ar_v <= 1'b0;
  end
  generate for (g = 0; g < 4; g = g + 1) begin : gr
    assign s_arready[g] = grant && (rp[1:0] == g);
    assign s_bvalid[g]  = m_bvalid && (m_bid[1:0] == g);
    assign s_rvalid[g]  = m_rvalid && (m_rid[1:0] == g);
    assign s_rdata[g*512 +: 512] = m_rdata;
  end endgenerate
  assign m_arid    = {2'd0, ar_lane};
  assign m_araddr  = ar_a;
  assign m_arlen   = ar_l;
  assign m_arvalid = ar_v;
  assign m_bready  = 1'b1;
  assign s_rlast   = {4{m_rlast}};
  assign m_rready  = m_rvalid ? s_rready[m_rid[1:0]] : 1'b1;     // rid is only meaningful with rvalid
endmodule
`default_nettype wire
