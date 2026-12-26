// SPDX-License-Identifier: MIT
// Power meter over a window of 2^log2n input words of NS complex samples ({Q,I}, 16-bit signed each):
// mean I^2+Q^2, max(|I|,|Q|), clip count, mean I / mean Q, window counter. Everything is pipelined
// (inputs, products, per-word sums, accumulators, result shift each in their own register stage) for
// the 245.76 MHz device clock. Results change once per window, together.
`timescale 1ns/1ps
`default_nettype none
module pm_meter #(
  parameter NS = 2,                // samples per input word: 2 or 4
  parameter RUNTIME_LNS = 0        // 1: the samples-per-word log2 comes from lns (pm_scan feeds 2-sample words as 4)
) (
  input  wire             clk,
  input  wire             rst,
  input  wire [NS*32-1:0] samples, // sample k in [32k +: 32] = {Q, I}
  input  wire             valid,
  input  wire [4:0]       log2n,   // window = 2^log2n words (quasi-static)
  input  wire [15:0]      clip,    // |I| or |Q| >= clip counts as a clip (quasi-static)
  input  wire [1:0]       lns,     // log2(samples per word) when RUNTIME_LNS = 1 (quasi-static), else unused
  output reg  [175:0]     res      // [63:0] mean power, [79:64] peak, [111:80] clips, [127:112] mean I,
                                   // [143:128] mean Q, [175:144] window counter
);
  localparam LNS = (NS == 4) ? 2 : 1;
  integer k2, k3, ks, kw;   // one loop variable per always block (a shared one races in simulation)

  // ---- stage 1: inputs
  reg [NS*32-1:0] x1;
  reg             v1 = 1'b0;
  always @(posedge clk) begin
    x1 <= samples;
    v1 <= valid && !rst;
  end

  // ---- stage 2: squares (DSP), magnitudes
  reg [31:0] i2 [0:NS-1];
  reg [31:0] q2 [0:NS-1];
  reg [16:0] ai [0:NS-1];
  reg [16:0] aq [0:NS-1];
  reg signed [15:0] xi2 [0:NS-1];
  reg signed [15:0] xq2 [0:NS-1];
  reg        v2 = 1'b0;
  always @(posedge clk) begin
    for (k2 = 0; k2 < NS; k2 = k2 + 1) begin
      i2[k2]  <= $signed(x1[32*k2 +: 16]) * $signed(x1[32*k2 +: 16]);
      q2[k2]  <= $signed(x1[32*k2+16 +: 16]) * $signed(x1[32*k2+16 +: 16]);
      ai[k2]  <= x1[32*k2+15]    ? (17'd0 - {x1[32*k2+15], x1[32*k2 +: 16]})    : {1'b0, x1[32*k2 +: 16]};
      aq[k2]  <= x1[32*k2+16+15] ? (17'd0 - {x1[32*k2+31], x1[32*k2+16 +: 16]}) : {1'b0, x1[32*k2+16 +: 16]};
      xi2[k2] <= x1[32*k2 +: 16];
      xq2[k2] <= x1[32*k2+16 +: 16];
    end
    v2 <= v1 && !rst;
  end

  // ---- stage 3: per sample power / peak / clip
  reg [16:0] clip17 = 17'h07FFF;
  always @(posedge clk) clip17 <= {1'b0, clip};
  reg [32:0] p3 [0:NS-1];
  reg [16:0] m3 [0:NS-1];
  reg        c3 [0:NS-1];
  reg signed [17:0] si3, sq3;
  reg        v3 = 1'b0;
  reg signed [17:0] si_t, sq_t;
  always @(*) begin
    si_t = 18'sd0; sq_t = 18'sd0;
    for (ks = 0; ks < NS; ks = ks + 1) begin
      si_t = si_t + xi2[ks];
      sq_t = sq_t + xq2[ks];
    end
  end
  always @(posedge clk) begin
    for (k3 = 0; k3 < NS; k3 = k3 + 1) begin
      p3[k3] <= i2[k3] + q2[k3];        // 33-bit context: no wrap
      m3[k3] <= (ai[k3] > aq[k3]) ? ai[k3] : aq[k3];
      c3[k3] <= (ai[k3] >= clip17) || (aq[k3] >= clip17);
    end
    si3 <= si_t;
    sq3 <= sq_t;
    v3  <= v2 && !rst;
  end

  // ---- stage 4: per word sums
  reg [34:0] p4;
  reg [16:0] m4;
  reg [2:0]  c4;
  reg signed [17:0] si4, sq4;
  reg        v4 = 1'b0;
  reg [34:0] p_t;
  reg [16:0] m_t;
  reg [2:0]  c_t;
  always @(*) begin
    p_t = 35'd0; m_t = 17'd0; c_t = 3'd0;
    for (kw = 0; kw < NS; kw = kw + 1) begin
      p_t = p_t + p3[kw];
      if (m3[kw] > m_t) m_t = m3[kw];
      c_t = c_t + c3[kw];
    end
  end
  always @(posedge clk) begin
    p4 <= p_t; m4 <= m_t; c4 <= c_t; si4 <= si3; sq4 <= sq3;
    v4 <= v3 && !rst;
  end

  // ---- stage 5: window accumulators
  reg [24:0] last_w = 25'd0;        // 2^log2n - 1, registered
  reg [4:0]  shift = 5'd0;          // log2n + log2(NS)
  always @(posedge clk) begin
    last_w <= (25'd1 << log2n) - 25'd1;
    shift  <= log2n + (RUNTIME_LNS ? {3'd0, lns} : LNS[4:0]);
  end
  reg [24:0] wcnt = 25'd0;
  // window end as a registered flag: the compare against last_w and the 64-bit accumulator clear it drives made a
  // 6-level path with 100+ fanout (T9 r6). at_last is the value of (wcnt >= last_w) for the NEXT sample.
  reg        at_last = 1'b0;
  reg [63:0] acc_p = 64'd0;
  reg [16:0] acc_m = 17'd0;
  reg [31:0] acc_c = 32'd0;
  reg signed [47:0] acc_i = 48'sd0, acc_q = 48'sd0;
  reg        fin = 1'b0;            // window complete: totals in fin_*
  reg [63:0] fin_p;
  reg [16:0] fin_m;
  reg [31:0] fin_c;
  reg signed [47:0] fin_i, fin_q;
  always @(posedge clk) begin
    fin <= 1'b0;
    if (rst) begin
      wcnt <= 25'd0; acc_p <= 64'd0; acc_m <= 17'd0; acc_c <= 32'd0; acc_i <= 48'sd0; acc_q <= 48'sd0;
      at_last <= (last_w == 25'd0);
    end else if (v4) begin
      if (at_last) begin
        fin   <= 1'b1;
        fin_p <= acc_p + p4;
        fin_m <= (m4 > acc_m) ? m4 : acc_m;
        fin_c <= acc_c + c4;
        fin_i <= acc_i + si4;
        fin_q <= acc_q + sq4;
        wcnt <= 25'd0; acc_p <= 64'd0; acc_m <= 17'd0; acc_c <= 32'd0; acc_i <= 48'sd0; acc_q <= 48'sd0;
        at_last <= (last_w == 25'd0);
      end else begin
        wcnt  <= wcnt + 25'd1;
        at_last <= ((wcnt + 25'd1) >= last_w);
        acc_p <= acc_p + p4;
        acc_m <= (m4 > acc_m) ? m4 : acc_m;
        acc_c <= acc_c + c4;
        acc_i <= acc_i + si4;
        acc_q <= acc_q + sq4;
      end
    end
  end

  // ---- stage 6: means (shift by the window size), results
  reg [31:0] seq = 32'd0;
  reg        fin6 = 1'b0;
  reg [63:0] sh_p;
  reg signed [47:0] sh_i, sh_q;
  reg [16:0] r_m;
  reg [31:0] r_c;
  always @(posedge clk) begin
    fin6 <= fin && !rst;
    if (fin) begin
      sh_p <= fin_p >> shift;
      sh_i <= fin_i >>> shift;
      sh_q <= fin_q >>> shift;
      r_m  <= fin_m;
      r_c  <= fin_c;
    end
    if (rst) begin
      seq <= 32'd0;
      res <= 176'd0;
    end else if (fin6) begin
      seq <= seq + 32'd1;
      res <= {seq + 32'd1, sh_q[15:0], sh_i[15:0], r_c,
              (r_m > 17'h0FFFF) ? 16'hFFFF : r_m[15:0], sh_p};
    end
  end
endmodule
`default_nettype wire
