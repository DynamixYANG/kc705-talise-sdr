// SPDX-License-Identifier: MIT
// Per-channel Tx source merge (TX.SRC_SEL != 0).
// Each Tx channel takes either the DDR3 playback word or the host stream word. Both are 1-channel words
// ({s t+3, s t+2, s t+1, s t} of one channel, docs/protocol.md); the module turns the pair into the
// 2-channel stream word {ch1 t+1, ch0 t+1, ch1 t, ch0 t} (two output words per pair, the second one on
// the next take). If both channels select the playback, the same playback word feeds both (copy).
// A channel whose source has no data gets zeros.
`timescale 1ns/1ps
`default_nettype none
module iq_split (
  input  wire         clk,
  input  wire         rst,
  input  wire [1:0]   sel,            // bit n: channel n takes the playback word
  input  wire [127:0] play_word,      // valid in the cycle play_take is high (0 if the engine has nothing)
  input  wire         play_active,
  input  wire [127:0] host_word,
  input  wire         host_valid,
  input  wire         take,           // downstream takes the current output word this cycle
  output wire [127:0] word,           // 2-channel stream word
  output wire         play_take,
  output wire         host_take       // host stream ready (consumed only if host_valid)
);
  // Two stages (timing): a staging register n0/n1 takes the next pair from the sources whenever it is empty
  // (play_take / host_take depend on registers only, not on the downstream ready), and the output stage w0/w1
  // loads from it when idle or while its second half is being taken. If the staging register is empty at that
  // moment the output stage goes idle (zero words) until the next pair is staged.
  reg         primed = 1'b0;
  reg         phase  = 1'b0;           // 0: first half of the pair, 1: second half
  reg         nv     = 1'b0;           // staging register holds a pair
  reg  [127:0] w0 = 128'd0, w1 = 128'd0, n0 = 128'd0, n1 = 128'd0;
  wire        need_play = |sel;
  wire        need_host = ~&sel;
  wire        fill = !nv;
  assign play_take = fill && need_play && play_active;
  assign host_take = fill && need_host;
  wire [127:0] pw = (need_play && play_active) ? play_word : 128'd0;
  wire [127:0] hw = (need_host && host_valid) ? host_word : 128'd0;
  wire        load = !primed || (phase && take);
  always @(posedge clk) begin
    if (rst) begin
      primed <= 1'b0; phase <= 1'b0; nv <= 1'b0;
      w0 <= 128'd0; w1 <= 128'd0; n0 <= 128'd0; n1 <= 128'd0;
    end else begin
      if (fill) begin
        n0 <= sel[0] ? pw : hw;
        n1 <= sel[1] ? pw : hw;
        nv <= 1'b1;
      end
      if (load) begin
        primed <= nv;
        phase  <= 1'b0;
        if (nv) begin
          w0 <= n0; w1 <= n1;
          nv <= 1'b0;
        end
      end else if (take) begin
        phase <= 1'b1;
      end
    end
  end
  // samples are {Q,I} 32 bit; word 0 carries samples 0,1 of both channels, word 1 samples 2,3
  assign word = !primed ? 128'd0 :
                !phase  ? {w1[63:32],  w0[63:32],  w1[31:0],   w0[31:0]} :
                          {w1[127:96], w0[127:96], w1[95:64],  w0[95:64]};
endmodule
`default_nettype wire
