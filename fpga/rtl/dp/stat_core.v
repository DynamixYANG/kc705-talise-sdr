// SPDX-License-Identifier: MIT
// STAT block (T28 + T32): data-path conservation counters and continuous peak / clip detectors.
//
// T28: free-running counters at each stage of the ORx and Tx paths, latched together by STAT.CTRL.SNAP, so
//      a host can reconcile "words in = words out + words dropped" after a stopped, drained stream and find
//      the stage where samples go missing (T5). The longest C2H stall (tvalid with !tready) is measured
//      per snapshot interval.
// T32: per JESD port (0 ORX, 1 RX1, 2 TX1, 3 TX2, 4 RX2; same order as the DBG meters) a peak hold of
//      max(|I|, |Q|) and a count of samples with |I| or |Q| >= clip, over every sample (not time-shared),
//      for the interval between two snapshots.
//
// stat_dev runs in the device clock, stat_pkt in the packet clock. SNAP / CLR are packet-clock pulses from
// the registers; dp_core carries them to stat_dev (cdc_pulse) and the frozen device values back
// (cdc_snapshot). SNAP_SEQ tells the host when both sides have latched.
`timescale 1ns/1ps
`default_nettype none

module stat_dev #(
  parameter NP = 5
) (
  input  wire            clk,
  input  wire            snap,          // pulse: latch everything, restart the peak / clip interval
  input  wire            clr,           // pulse: zero the free-running counters
  input  wire            orx_in,        // ORx word taken into a packetizer slot (kept or dropped)
  input  wire            orx_kept,      // ... into a kept slot
  input  wire            tx_taken,      // Tx host-stream payload word handed to the DAC path
  input  wire [NP*64-1:0] port,         // port p: {Q1, I1, Q0, I0} (2 samples per clock)
  input  wire [NP-1:0]   port_valid,
  input  wire [15:0]     clip,          // 0 = full scale (0x7FFF)
  output reg  [15:0]     seq = 16'd0,
  output reg  [47:0]     orx_words = 48'd0,
  output reg  [47:0]     orx_kept_words = 48'd0,
  output reg  [47:0]     tx_words = 48'd0,
  output reg  [NP*16-1:0] peak = 0,
  output reg  [NP*32-1:0] clips = 0
);
  reg [47:0] c_orx = 48'd0, c_kept = 48'd0, c_tx = 48'd0;
  reg [16:0] thr = 17'h07FFF;
  always @(posedge clk) begin
    thr <= {1'b0, (clip == 16'd0) ? 16'h7FFF : clip};
    if (clr) begin
      c_orx <= 48'd0; c_kept <= 48'd0; c_tx <= 48'd0;
    end else begin
      c_orx <= c_orx + {47'd0, orx_in};
      c_kept <= c_kept + {47'd0, orx_kept};
      c_tx  <= c_tx  + {47'd0, tx_taken};
    end
  end

  function [16:0] mag(input [15:0] v);
    mag = v[15] ? (17'd0 - {v[15], v}) : {1'b0, v};
  endfunction

  // per port: registered magnitudes, then peak / clip accumulation
  reg  [16:0] pk   [0:NP-1];
  reg  [31:0] ck   [0:NP-1];
  reg  [16:0] m1   [0:NP-1];
  reg  [1:0]  c1   [0:NP-1];
  reg  [16:0] ma   [0:NP-1][0:3];   // stage 0: |I| / |Q| of the two samples of a word
  reg  [NP-1:0] v0 = 0;
  reg  [NP-1:0] v1 = 0;
  integer p, q, k;
  initial for (q = 0; q < NP; q = q + 1) begin pk[q] = 17'd0; ck[q] = 32'd0; m1[q] = 17'd0; c1[q] = 2'd0;
    for (k = 0; k < 4; k = k + 1) ma[q][k] = 17'd0; end
  always @(posedge clk) begin
    for (p = 0; p < NP; p = p + 1) begin : g
      // stage 1: max(|I|, |Q|) of each sample, clip flags
      // stage 0 (timing: the port buses come from the ADC / DAC logic): magnitudes only
      ma[p][0] <= mag(port[64*p +: 16]);      ma[p][1] <= mag(port[64*p + 16 +: 16]);
      ma[p][2] <= mag(port[64*p + 32 +: 16]); ma[p][3] <= mag(port[64*p + 48 +: 16]);
      v0[p] <= port_valid[p];
      // stage 1: max(|I|, |Q|) of the word, clip flags
      m1[p] <= max4(ma[p][0], ma[p][1], ma[p][2], ma[p][3]);
      c1[p] <= {1'b0, (ma[p][0] >= thr) || (ma[p][1] >= thr)} + {1'b0, (ma[p][2] >= thr) || (ma[p][3] >= thr)};
      v1[p] <= v0[p];
      // stage 2: interval peak / clip count (SNAP restarts the interval with this clock's word)
      if (snap) begin
        pk[p] <= v1[p] ? m1[p] : 17'd0;
        ck[p] <= v1[p] ? {30'd0, c1[p]} : 32'd0;
      end else if (v1[p]) begin
        if (m1[p] > pk[p]) pk[p] <= m1[p];
        if (ck[p] != 32'hFFFFFFFF) ck[p] <= ck[p] + {30'd0, c1[p]};
      end
    end
    if (snap) begin
      seq       <= seq + 16'd1;
      orx_words <= c_orx;
      orx_kept_words <= c_kept;
      tx_words  <= c_tx;
      for (p = 0; p < NP; p = p + 1) begin
        peak[16*p +: 16]  <= (pk[p] > 17'h0FFFF) ? 16'hFFFF : pk[p][15:0];
        clips[32*p +: 32] <= ck[p];
      end
    end
  end

  function [16:0] max4(input [16:0] a, input [16:0] b, input [16:0] c, input [16:0] d);
    reg [16:0] x, y;
    begin
      x = (a > b) ? a : b;
      y = (c > d) ? c : d;
      max4 = (x > y) ? x : y;
    end
  endfunction
  function smp_clip(input [31:0] s, input [16:0] t);
    smp_clip = (mag(s[15:0]) >= t) || (mag(s[31:16]) >= t);
  endfunction
endmodule

module stat_pkt (
  input  wire         clk,
  input  wire         snap,
  input  wire         clr,
  // ORx packets leaving the packetizer (any transport)
  input  wire         pz_tvalid, pz_tready, pz_tlast,
  // PCIe C2H and H2C streams
  input  wire         c2h_tvalid, c2h_tready, c2h_tlast,
  input  wire         h2c_tvalid, h2c_tready, h2c_tlast,
  output reg  [15:0]  seq = 16'd0,
  output reg  [31:0]  pz_pkts = 32'd0,
  output reg  [31:0]  c2h_pkts = 32'd0,
  output reg  [47:0]  c2h_beats = 48'd0,
  output reg  [31:0]  c2h_stall_max = 32'd0,
  output reg  [31:0]  h2c_pkts = 32'd0,
  output reg  [47:0]  h2c_beats = 48'd0
);
  reg [31:0] n_pz = 0, n_c2h = 0, n_h2c = 0, run = 0, run_max = 0;
  reg [47:0] b_c2h = 0, b_h2c = 0;
  wire c2h_x = c2h_tvalid && c2h_tready;
  wire h2c_x = h2c_tvalid && h2c_tready;
  always @(posedge clk) begin
    if (clr) begin
      n_pz <= 0; n_c2h <= 0; n_h2c <= 0; b_c2h <= 0; b_h2c <= 0;
    end else begin
      if (pz_tvalid && pz_tready && pz_tlast) n_pz <= n_pz + 1;
      if (c2h_x && c2h_tlast) n_c2h <= n_c2h + 1;
      if (h2c_x && h2c_tlast) n_h2c <= n_h2c + 1;
      if (c2h_x) b_c2h <= b_c2h + 1;
      if (h2c_x) b_h2c <= b_h2c + 1;
    end
    // longest run of tvalid && !tready on C2H, per snapshot interval
    if (c2h_tvalid && !c2h_tready) run <= (run == 32'hFFFFFFFF) ? run : run + 1;
    else run <= 0;
    if (snap || clr) run_max <= 0;
    else if (run > run_max) run_max <= run;
    if (snap) begin
      seq <= seq + 16'd1;
      pz_pkts <= n_pz; c2h_pkts <= n_c2h; c2h_beats <= b_c2h; h2c_pkts <= n_h2c; h2c_beats <= b_h2c;
      c2h_stall_max <= (run > run_max) ? run : run_max;
    end
  end
endmodule
`default_nettype wire
