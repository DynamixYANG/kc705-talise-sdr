// SPDX-License-Identifier: MIT
// Time-shared power meters (T27 / O12): one pm_meter engine measures N taps in turn, one window each.
// Replaces N parallel pm_meter instances (each ~1.2-1.6 k LUT, 1.2-1.5 k FF, 4-8 DSP) with one engine (NS = 4,
// or NS = 2 when every tap has 2 samples per word),
// an N:1 input mux and N result registers. Results keep the pm_meter layout; [175:144] is the per-tap
// window counter, which now advances once per scan round instead of once per window.
//
// Scan: for each tap, hold the engine in reset for FLUSH clocks (empties its pipeline of the previous
// tap's words), then run one window on the tap. The result is stored when the engine finishes. A tap
// that shows no valid word within IDLE_CLKS of its start is skipped (its last result is kept), so an idle
// host stream does not stall the scan; a tap that stops in the middle of a window is abandoned after
// 2^(log2n + 6) clocks. RUN = 0 holds the scan and all results.
// Taps with 2 samples per word (NS4_MASK bit = 0) use the low 64 bits; the engine divides by 2 per word.
`timescale 1ns/1ps
`default_nettype none
module pm_scan #(
  parameter N         = 5,
  parameter NS4_MASK  = 5'b10010,   // bit n = 1: tap n carries 4 samples per word, else 2
  parameter FLUSH     = 8,
  parameter IDLE_CLKS = 64
) (
  input  wire             clk,
  input  wire             rst,
  input  wire [N*128-1:0] samples,  // tap n in [128n +: 128] (2-sample taps in the low 64 bits)
  input  wire [N-1:0]     valid,
  input  wire             run,
  input  wire [4:0]       log2n,
  input  wire [15:0]      clip,
  output reg  [N*176-1:0] res = 0
);
  localparam SW = (N > 1) ? $clog2(N) : 1;
  localparam [1:0] S_FLUSH = 2'd0, S_RUN = 2'd1;
  localparam ENS = (NS4_MASK != 0) ? 4 : 2;   // engine width: 2-sample taps only -> a 2-sample engine

  reg  [SW-1:0] sel = 0;
  reg  [1:0]    st = S_FLUSH;
  reg  [7:0]    fl = 8'd0;
  reg           seen = 1'b0;
  reg  [7:0]    idle = 8'd0;
  reg  [30:0]   wd = 31'd0;
  reg  [30:0]   wd_max = 31'd0;
  always @(posedge clk) wd_max <= (31'd1 << (log2n + 5'd6));

  // input mux, registered (one 128-bit N:1 mux)
  reg  [127:0]  x = 128'd0;
  reg           xv = 1'b0;
  reg  [1:0]    lns = 2'd1;
  always @(posedge clk) begin
    x   <= NS4_MASK[sel] ? samples[128*sel +: 128] : {64'd0, samples[128*sel +: 64]};
    xv  <= valid[sel] && run && (st == S_RUN);
    lns <= NS4_MASK[sel] ? 2'd2 : 2'd1;
  end

  wire          e_rst = rst || (st == S_FLUSH);
  wire [175:0]  e_res;
  pm_meter #(.NS(ENS), .RUNTIME_LNS(1)) u_eng (.clk(clk), .rst(e_rst), .samples(x[ENS*32-1:0]), .valid(xv), .log2n(log2n),
                                             .clip(clip), .lns(lns), .res(e_res));
  reg  [31:0]   e_seq_q = 32'd0;
  always @(posedge clk) e_seq_q <= e_res[175:144];
  wire          e_done = (st == S_RUN) && (e_res[175:144] != e_seq_q) && (e_res[175:144] != 32'd0);

  wire [SW-1:0] nxt = (sel == N - 1) ? {SW{1'b0}} : sel + 1'b1;
  integer n;
  always @(posedge clk) begin
    if (rst) begin
      sel <= 0; st <= S_FLUSH; fl <= 8'd0; seen <= 1'b0; idle <= 8'd0; wd <= 31'd0;
      res <= 0;
    end else if (run) begin
      case (st)
        S_FLUSH: begin
          seen <= 1'b0; idle <= 8'd0; wd <= 31'd0;
          if (fl >= FLUSH - 1) begin fl <= 8'd0; st <= S_RUN; end
          else fl <= fl + 8'd1;
        end
        default: begin
          wd <= wd + 31'd1;
          if (valid[sel]) seen <= 1'b1;
          if (!seen && idle != 8'hFF) idle <= idle + 8'd1;
          if (e_done) begin
            for (n = 0; n < N; n = n + 1)
              if (n == sel) res[176*n +: 176] <= {res[176*n + 144 +: 32] + 32'd1, e_res[143:0]};
            sel <= nxt; st <= S_FLUSH;
          end else if ((!seen && idle >= IDLE_CLKS) || wd >= wd_max) begin
            sel <= nxt; st <= S_FLUSH;
          end
        end
      endcase
    end
  end
endmodule
`default_nettype wire
