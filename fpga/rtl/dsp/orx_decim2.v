// SPDX-License-Identifier: MIT
// Two-slot decimation by 2^log2d (T17 / T18): the same halfband chain on slot 0 and on slot 1 of the JESD bus,
// merged into the two-channel stream format {s1 t+D, s0 t+D, s1 t, s0 t} (orx_packetizer with chan_mask = 11 and
// tpw_log2 = log2d). Both chains see the same bus_t and phases, so their words are valid in the same clock; the
// merge emits two output words on consecutive clocks (the chain makes a word at most every 4 clocks).
// log2d = 0 is not handled here (iq_pack is used).
`timescale 1ns/1ps
`default_nettype none
module orx_decim2 #(
  parameter [63:0] LAT_1 = 64'd41,
  parameter [63:0] LAT_2 = 64'd101,
  parameter [63:0] LAT_3 = 64'd199,
  parameter [7:0]  GRID = 8'd1,
  parameter        PH_2 = 1'b0,
  parameter        PH_3 = 1'b0
) (
  input  wire         clk,
  input  wire         rst,
  input  wire [1:0]   log2d,
  input  wire [127:0] bus,
  input  wire [63:0]  bus_t,
  output reg  [127:0] data,
  output reg          valid,
  output reg  [63:0]  data_t,
  // slot 0 alone (the one-channel stream): the same chain, so the two modes share the DSPs
  output wire [127:0] s0_data,
  output wire         s0_valid,
  output wire [63:0]  s0_t
);
  wire [127:0] bus1 = {32'd0, bus[127:96], 32'd0, bus[63:32]};   // slot 1 as "channel 0" of a second chain
  wire [127:0] a_d, b_d;
  wire         a_v, b_v;
  wire [63:0]  a_t, b_t;
  orx_decim #(.LAT_1(LAT_1), .LAT_2(LAT_2), .LAT_3(LAT_3), .GRID(GRID), .PH_2(PH_2), .PH_3(PH_3)) u_a (
    .clk(clk), .rst(rst), .log2d(log2d), .bus(bus), .bus_t(bus_t), .data(a_d), .valid(a_v), .data_t(a_t));
  orx_decim #(.LAT_1(LAT_1), .LAT_2(LAT_2), .LAT_3(LAT_3), .GRID(GRID), .PH_2(PH_2), .PH_3(PH_3)) u_b (
    .clk(clk), .rst(rst), .log2d(log2d), .bus(bus1), .bus_t(bus_t), .data(b_d), .valid(b_v), .data_t(b_t));

  assign s0_data = a_d; assign s0_valid = a_v; assign s0_t = a_t;

  // second word of the pair, and the time step between the two words (2 samples x D ticks)
  reg         pend = 1'b0;
  reg  [127:0] d2;
  reg  [63:0]  t2;
  wire [63:0]  step = (log2d == 2'd1) ? 64'd4 : (log2d == 2'd2) ? 64'd8 : 64'd16;
  always @(posedge clk) begin
    valid <= 1'b0;
    pend  <= 1'b0;
    if (rst) begin
      pend <= 1'b0;
    end else if (a_v && b_v) begin
      data   <= {b_d[63:32], a_d[63:32], b_d[31:0], a_d[31:0]};
      data_t <= a_t;
      valid  <= 1'b1;
      d2     <= {b_d[127:96], a_d[127:96], b_d[95:64], a_d[95:64]};
      t2     <= a_t + step;
      pend   <= 1'b1;
    end else if (pend) begin
      data   <= d2;
      data_t <= t2;
      valid  <= 1'b1;
    end
  end
endmodule
`default_nettype wire
