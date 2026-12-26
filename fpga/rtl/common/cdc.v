// SPDX-License-Identifier: MIT
// Clock-domain-crossing helpers used between the 250 MHz packet/register clock and the JESD
// device clock (and the 156.25 MHz 10GbE clock). All of them are Vivado-friendly: synchronizer
// flops carry ASYNC_REG, and system_constr.xdc puts the domains in asynchronous clock groups.
`timescale 1ns/1ps
`default_nettype none

// Quasi-static bus: each bit through 2 flops. Use only for values that change while the consumer
// does not look (configuration written before an enable), or single bits.
module cdc_bits #(parameter W = 1, parameter [W-1:0] INIT = {W{1'b0}}) (
  input  wire         clk,
  input  wire [W-1:0] d,
  output wire [W-1:0] q
);
  (* ASYNC_REG = "TRUE" *) reg [W-1:0] s0 = INIT;
  (* ASYNC_REG = "TRUE" *) reg [W-1:0] s1 = INIT;
  always @(posedge clk) begin
    s0 <= d;
    s1 <= s0;
  end
  assign q = s1;
endmodule

// Single-cycle pulse from src_clk to dst_clk (toggle synchronizer). Pulses closer than
// ~3 dst cycles merge; use for events that are rarer than that.
module cdc_pulse (
  input  wire src_clk,
  input  wire src_pulse,
  input  wire dst_clk,
  output wire dst_pulse
);
  reg t = 1'b0;
  always @(posedge src_clk) if (src_pulse) t <= ~t;
  (* ASYNC_REG = "TRUE" *) reg [2:0] s = 3'd0;
  always @(posedge dst_clk) s <= {s[1:0], t};
  assign dst_pulse = s[2] ^ s[1];
endmodule

// Event counter in dst_clk fed by pulses in src_clk, without losing back-to-back events:
// counts in the source domain and transfers the count through a handshake snapshot.
module cdc_count #(parameter W = 32) (
  input  wire         src_clk,
  input  wire         src_rst,
  input  wire         src_pulse,
  input  wire         dst_clk,
  output wire [W-1:0] dst_count
);
  reg [W-1:0] cnt = {W{1'b0}};
  always @(posedge src_clk) begin
    if (src_rst) cnt <= {W{1'b0}};
    else if (src_pulse) cnt <= cnt + 1'b1;
  end
  cdc_snapshot #(.W(W)) u_s (.src_clk(src_clk), .d(cnt), .dst_clk(dst_clk), .q(dst_count));
endmodule

// Continuously refreshed snapshot of a multi-bit value (req/ack handshake, ~6-8 dst cycles old).
module cdc_snapshot #(parameter W = 64) (
  input  wire         src_clk,
  input  wire [W-1:0] d,
  input  wire         dst_clk,
  output reg  [W-1:0] q = {W{1'b0}}
);
  reg req = 1'b0;
  reg ack = 1'b0;
  reg [W-1:0] hold = {W{1'b0}};
  (* ASYNC_REG = "TRUE" *) reg [1:0] req_s = 2'b00;
  (* ASYNC_REG = "TRUE" *) reg [1:0] ack_s = 2'b00;
  reg ack_d = 1'b0;
  // source: on a new request, capture and acknowledge
  always @(posedge src_clk) begin
    req_s <= {req_s[0], req};
    if (req_s[1] != ack) begin
      hold <= d;
      ack  <= req_s[1];
    end
  end
  // destination: when the acknowledge arrives, take the held value and ask again
  always @(posedge dst_clk) begin
    ack_s <= {ack_s[0], ack};
    ack_d <= ack_s[1];
    if (ack_s[1] == req && ack_d == ack_s[1]) begin
      q   <= hold;
      req <= ~req;
    end
  end
endmodule

// Configuration shadow (T12 / O4): a wide quasi-static bus plus command events, moved together as one
// coherent snapshot. The source side keeps one toggle per event; the destination loads the whole
// shadow at once (cdc_snapshot handshake, refreshed every ~8 dst cycles) and turns each toggle change
// into a one-cycle pulse. A command is therefore never seen before a setting written ahead of it, and
// no ASYNC_REG flop drives the destination domain: the shadow register is the only copy there
// (replicated by synthesis, max_fanout). Two events of the same kind closer than one refresh merge.
module cdc_shadow #(parameter W = 32, parameter NE = 1) (
  input  wire          src_clk,
  input  wire [W-1:0]  d,
  input  wire [NE-1:0] ev,       // src_clk pulses
  input  wire          dst_clk,
  output wire [W-1:0]  q,
  output reg  [NE-1:0] ev_q = {NE{1'b0}}   // dst_clk pulses
);
  reg  [NE-1:0] t = {NE{1'b0}};
  genvar gi;
  generate for (gi = 0; gi < NE; gi = gi + 1) begin : g_t
    always @(posedge src_clk) if (ev[gi]) t[gi] <= ~t[gi];   // (an unknown ev before reset leaves t known)
  end endgenerate
  wire [W+NE-1:0] sh;
  cdc_shadow_reg #(.W(W + NE)) u_s (.src_clk(src_clk), .d({t, d}), .dst_clk(dst_clk), .q(sh));
  reg  [NE-1:0] t_d = {NE{1'b0}};
  always @(posedge dst_clk) begin
    t_d  <= sh[W +: NE];
    ev_q <= sh[W +: NE] ^ t_d;
  end
  assign q = sh[W-1:0];
endmodule

// cdc_snapshot whose destination register may be replicated for fan-out (the shadow of cdc_shadow).
module cdc_shadow_reg #(parameter W = 64) (
  input  wire         src_clk,
  input  wire [W-1:0] d,
  input  wire         dst_clk,
  output wire [W-1:0] q
);
  reg req = 1'b0;
  reg ack = 1'b0;
  reg [W-1:0] hold = {W{1'b0}};
  (* ASYNC_REG = "TRUE" *) reg [1:0] req_s = 2'b00;
  (* ASYNC_REG = "TRUE" *) reg [1:0] ack_s = 2'b00;
  reg ack_d = 1'b0;
  (* max_fanout = 32 *) reg [W-1:0] q_r = {W{1'b0}};
  always @(posedge src_clk) begin
    req_s <= {req_s[0], req};
    if (req_s[1] != ack) begin
      hold <= d;
      ack  <= req_s[1];
    end
  end
  always @(posedge dst_clk) begin
    ack_s <= {ack_s[0], ack};
    ack_d <= ack_s[1];
    if (ack_s[1] == req && ack_d == ack_s[1]) begin
      q_r <= hold;
      req <= ~req;
    end
  end
  assign q = q_r;
endmodule
`default_nettype wire
