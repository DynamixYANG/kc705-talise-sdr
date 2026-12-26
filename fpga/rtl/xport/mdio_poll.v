// SPDX-License-Identifier: MIT
// MDIO (IEEE 802.3 clause 22) master for the 1GbE PHY (88E1111, address 7): polls the PHY specific
// status register (17: [15:14] speed, [13] duplex, [10] link) and runs host commands (E1G.MDIO_CMD).
`timescale 1ns/1ps
`default_nettype none
module mdio_poll #(
  parameter CLK_DIV   = 125,          // clk cycles per MDC half period (200 MHz -> 1 MHz MDC)
  parameter POLL_BITS = 4096,         // MDC periods between status polls
  parameter [4:0] PHY_ADDR = 5'd7
) (
  input  wire        clk,
  input  wire        rst,             // also while the PHY is held in reset
  input  wire        cmd_go,          // pulse
  input  wire        cmd_write,
  input  wire [4:0]  cmd_phy,
  input  wire [4:0]  cmd_reg,
  input  wire [15:0] cmd_wdata,
  output wire        busy,            // host command pending or running
  output reg  [15:0] rdata = 16'd0,   // result of the last host read
  output reg         link_up = 1'b0,
  output reg  [1:0]  speed = 2'd0,
  output reg         full_duplex = 1'b0,
  output reg         mdc = 1'b0,
  output wire        mdio_o,
  output wire        mdio_t,          // 1 = released
  input  wire        mdio_i
);
  reg [$clog2(CLK_DIV)-1:0] div = 0;
  wire tick = (div == CLK_DIV - 1);
  reg        run = 1'b0, is_cmd = 1'b0, wr = 1'b0, pend = 1'b0;
  reg [6:0]  bitn = 7'd0;             // 0..63 of the frame
  reg [63:0] sh = {64{1'b1}};
  reg [63:0] oe = 64'd0;
  reg [15:0] rsh = 16'd0;
  reg [15:0] gap = 16'd0;
  reg        miso = 1'b1;
  reg        p_wr = 1'b0;
  reg [4:0]  p_phy = 5'd0, p_reg = 5'd0;
  reg [15:0] p_wdata = 16'd0;

  assign busy   = pend || (run && is_cmd);
  assign mdio_o = sh[63];
  assign mdio_t = !(run && oe[63]);
  always @(posedge clk) miso <= mdio_i;

  wire        start_cmd = !run && pend;
  wire        start_poll = !run && !pend && gap == POLL_BITS;
  wire        s_wr = start_cmd && p_wr;
  wire [4:0]  s_phy = start_cmd ? p_phy : PHY_ADDR;
  wire [4:0]  s_reg = start_cmd ? p_reg : 5'd17;
  // preamble, start 01, op, phy, reg, turnaround, data
  wire [63:0] frame = {32'hFFFF_FFFF, 2'b01, s_wr ? 2'b01 : 2'b10, s_phy, s_reg,
                       s_wr ? 2'b10 : 2'b11, s_wr ? p_wdata : 16'hFFFF};
  wire [63:0] drive = s_wr ? {64{1'b1}} : {{46{1'b1}}, 18'd0};

  always @(posedge clk) begin
    div <= tick ? 0 : div + 1'b1;
    if (cmd_go && !busy) begin
      pend <= 1'b1; p_wr <= cmd_write; p_phy <= cmd_phy; p_reg <= cmd_reg; p_wdata <= cmd_wdata;
    end
    if (tick) begin
      mdc <= !mdc;
      if (mdc) begin                                   // falling edge: next bit / new frame
        if (run) begin
          sh <= {sh[62:0], 1'b1};
          oe <= {oe[62:0], 1'b0};
          if (bitn == 7'd63) begin
            run <= 1'b0;
            if (!wr) begin
              if (is_cmd) rdata <= rsh;
              else begin
                speed <= rsh[15:14]; full_duplex <= rsh[13]; link_up <= rsh[10] && rsh != 16'hFFFF;
              end
            end
          end
          bitn <= bitn + 1'b1;
        end else if (start_cmd || start_poll) begin
          run <= 1'b1; bitn <= 7'd0; sh <= frame; oe <= drive; wr <= s_wr; is_cmd <= start_cmd;
          gap <= 16'd0;
          if (start_cmd) pend <= 1'b0;
        end else gap <= gap + 1'b1;
      end else if (run) begin                          // rising edge: sample read data
        if (bitn >= 7'd48) rsh <= {rsh[14:0], miso};
      end
    end
    if (rst) begin
      run <= 1'b0; pend <= 1'b0; gap <= 16'd0; link_up <= 1'b0; speed <= 2'd0; full_duplex <= 1'b0; mdc <= 1'b0;
    end
  end
endmodule
`default_nettype wire
