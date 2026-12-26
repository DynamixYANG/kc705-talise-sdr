// SPDX-License-Identifier: MIT
// Packet-level token bucket (interface contract §3.3): refills rate_q bytes per clock (Q8.24) up to
// bucket_bytes. A packet may start while tokens >= 0; its whole cost is taken at the start, so a
// started packet never stalls and the long-term rate is exactly rate_q.
`timescale 1ns/1ps
`default_nettype none
module token_bucket (
  input  wire        clk,
  input  wire        rst,
  input  wire        en,             // 0: no limit
  input  wire [31:0] rate_q,
  input  wire [31:0] bucket_bytes,   // <= 1 MiB
  input  wire        take,           // pulse: a packet of cost bytes starts
  input  wire [16:0] cost,
  output wire        ok
);
  // bytes in Q24.24, signed: -128 KiB .. +1 MiB
  reg signed [45:0] tokens = 46'sd0;
  reg signed [45:0] cap = 46'sd0;
  reg below = 1'b0;                 // registered (timing); the bucket may overshoot by one refill
  always @(posedge clk) begin
    below <= tokens < cap;
    cap <= $signed({1'b0, bucket_bytes[20:0], 24'd0});
    if (rst || !en)          tokens <= 46'sd0;
    else if (take)           tokens <= tokens - $signed({5'd0, cost, 24'd0});
    else if (below)          tokens <= tokens + $signed({14'd0, rate_q});
  end
  assign ok = !en || !tokens[45];
endmodule
`default_nettype wire
