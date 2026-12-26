// SPDX-License-Identifier: MIT
// SYS.PCIE_LINK / PCIE_EVENTS: negotiated PCIe speed and width, read through the XDMA configuration
// management port (cfg_mgmt, DWORD address). The PCI Express capability is found by walking the capability
// list, so no fixed offset of the 7-series block is assumed. Read only: the port is never written.
// FSM in the PCIe user clock; results cross to pkt_clk as a snapshot and are counted there.
`timescale 1ns/1ps
`default_nettype none
module pcie_link_mon #(
  parameter POLL_CLKS    = 250000,    // 1 ms at 250 MHz
  parameter TIMEOUT_CLKS = 4096       // give up on a read that is never acknowledged
) (
  input  wire        pcie_clk,
  input  wire        pcie_rstn,
  output reg  [18:0] cfg_addr,
  output reg         cfg_read,
  input  wire [31:0] cfg_read_data,
  input  wire        cfg_done,
  input  wire        pkt_clk,
  input  wire        pkt_rst,
  input  wire        link_up,          // user_lnk_up, already synchronised to pkt_clk
  output wire [31:0] pcie_link,
  output wire [31:0] pcie_events
);
  localparam [1:0] S_WAIT = 2'd0, S_PTR = 2'd1, S_CAP = 2'd2, S_LINK = 2'd3;
  reg  [1:0]  st = S_WAIT;
  reg  [31:0] tmr = 32'd0;
  reg  [7:0]  cap_at = 8'd0;          // byte offset of the capability being read
  reg  [5:0]  hops = 6'd0;
  reg  [9:0]  res = 10'd0;            // {width[5:0], speed[3:0]}
  reg         res_tog = 1'b0;         // flips with every completed reading
  reg  [31:0] word = 32'd0;           // the dword just read
  always @(posedge pcie_clk) if (cfg_done && cfg_read) word <= cfg_read_data;

  always @(posedge pcie_clk) begin
    if (!pcie_rstn) begin
      st <= S_WAIT; tmr <= 0; cfg_read <= 1'b0; cfg_addr <= 0;
    end else if (st == S_WAIT) begin
      if (tmr >= POLL_CLKS - 1) begin
        tmr <= 0; cfg_addr <= 19'h0D; cfg_read <= 1'b1; st <= S_PTR;     // 0x34: capability pointer
      end else tmr <= tmr + 1;
    end else if (cfg_done && cfg_read) begin
      cfg_read <= 1'b0;
      tmr      <= 0;
    end else if (!cfg_read) begin
      // one idle clock between requests: decode the word just read (cfg_read_data is held by the core)
      case (st)
        S_PTR: begin
          if (word[7:2] == 6'd0) st <= S_WAIT;
          else begin
            cap_at <= {word[7:2], 2'b00}; hops <= 0;
            cfg_addr <= {13'd0, word[7:2]}; cfg_read <= 1'b1; st <= S_CAP;
          end
        end
        S_CAP: begin
          if (word[7:0] == 8'h10) begin                                   // PCI Express capability
            cfg_addr <= {13'd0, cap_at[7:2]} + 19'd4; cfg_read <= 1'b1; st <= S_LINK;
          end else if (word[15:10] == 6'd0 || hops == 6'd47) st <= S_WAIT;
          else begin
            cap_at <= {word[15:10], 2'b00}; hops <= hops + 1;
            cfg_addr <= {13'd0, word[15:10]}; cfg_read <= 1'b1;
          end
        end
        default: begin                                                    // Link Control / Status
          res <= word[25:16];
          res_tog <= ~res_tog;
          st <= S_WAIT;
        end
      endcase
    end else begin
      if (tmr >= TIMEOUT_CLKS - 1) begin cfg_read <= 1'b0; tmr <= 0; st <= S_WAIT; end
      else tmr <= tmr + 1;
    end
  end

  // ---------------- pkt_clk side ----------------
  wire [10:0] snap;
  cdc_snapshot #(.W(11)) u_s (.src_clk(pcie_clk), .d({res_tog, res}), .dst_clk(pkt_clk), .q(snap));
  reg         tog_q = 1'b0, up_q = 1'b0, valid = 1'b0, seen = 1'b0;
  reg  [9:0]  cur = 10'd0;
  reg  [15:0] downs = 16'd0, changes = 16'd0;
  always @(posedge pkt_clk) begin
    tog_q <= snap[10];
    up_q  <= link_up;
    if (pkt_rst) begin
      valid <= 0; seen <= 0; cur <= 0; downs <= 0; changes <= 0;
    end else begin
      if (up_q && !link_up) downs <= downs + 1;
      if (!link_up) valid <= 0;
      else if (snap[10] != tog_q) begin
        cur <= snap[9:0];
        valid <= 1;
        seen <= 1;
        if (seen && snap[9:0] != cur) changes <= changes + 1;
      end
    end
  end
  assign pcie_link   = {14'd0, valid, up_q, 6'd0, cur};
  assign pcie_events = {changes, downs};
endmodule
`default_nettype wire
