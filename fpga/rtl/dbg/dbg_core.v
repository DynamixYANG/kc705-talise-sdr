// SPDX-License-Identifier: MIT
// BIST / debug core (device clock): DDR3 capture taps, digital loopbacks, power meters, ADRV9008 GPIO
// monitor counters. Register map: DBG block in docs/regmap/regmap.yaml; design: docs/handover/bist-debug-plan.md.
//
// Bus format (as in kc705_dp_core): 128 bits per clock = {ch1 t+1, ch0 t+1, ch1 t, ch0 t}, samples {Q, I}.
// Every device-rate input is registered once here together with time_now, so taps 0, 1, 3, 5 all carry the
// same sample time and a dual capture of two of them lines up sample for sample.
//
// Timing (245.76 MHz): inputs are registered before any selection, selections use one-hot registered
// codes, the loopback gain uses fully pipelined DSP multipliers, and the outputs are registers.
`timescale 1ns/1ps
`default_nettype none
module dbg_core (
  input  wire         clk,
  input  wire         rst,
  input  wire [63:0]  time_now,
  // device-rate buses
  input  wire [127:0] adc_bus,        // ADC TPL samples at time_now (unregistered port bus)
  input  wire [127:0] orx_bus,        // after ORX.SRC: registered copy of the source at time_now - 2
  input  wire [127:0] dac_bus,        // DAC TPL samples at time_now (dac_bus_q)
  // host-rate words
  input  wire [127:0] orxh_data,      // ORx words after ORX.DECIM (pk_data_r)
  input  wire         orxh_valid,
  input  wire [63:0]  orxh_time,
  input  wire [1:0]   orxh_mask,
  input  wire [1:0]   orxh_log2,
  input  wire [127:0] txh_data,       // Tx words taken by the unpacker / interpolator
  input  wire         txh_valid,
  input  wire [63:0]  txh_time,
  input  wire [1:0]   txh_mask,
  input  wire [1:0]   txh_log2,
  // Rx JESD ports for meters 1 / 4 (T27, the author 2026-12-20): {Rx2 pair, Rx1 pair}, 2 samples per word.
  // Tied off until the ADRV9009 Rx link (T24): rx_valid = 0 makes the scan skip them.
  input  wire [127:0] rx_bus,
  input  wire [1:0]   rx_valid,
  // ORX.DECIM output for loopback mode 2
  input  wire [127:0] dec_data,
  input  wire         dec_valid,
  input  wire         pps,
  input  wire [7:0]   gpio_async,     // ADRV9008 GPIO_7..0 (asynchronous)
  // configuration (device domain, quasi-static)
  input  wire [15:0]  cap_ctrl,
  input  wire [8:0]   lb_ctrl,
  input  wire [15:0]  lb_gain,
  input  wire [15:0]  lb_timeout,
  input  wire [7:0]   lb_delay,       // mode A extra delay, dev clocks
  input  wire [4:0]   pm_log2n,
  input  wire         pm_run,
  input  wire [15:0]  pm_clip,
  input  wire         gp_clr,         // pulse
  // capture to the burst engine
  output reg  [127:0] cap_data,
  output reg          cap_valid = 1'b0,
  output reg  [63:0]  cap_time,
  output reg  [1:0]   cap_mask = 2'b01,
  output reg  [1:0]   cap_log2 = 2'd0,
  // loopbacks
  output wire         lb_dev_active,  // TX_SRC 1: lb_dev_bus replaces the DAC bus
  output reg  [127:0] lb_dev_bus,
  output wire         lb_host_active, // TX_SRC 2: lb_host_word feeds the Tx unpacker / interpolator
  input  wire         lb_host_pull,   // the interpolator takes a word this clock
  output wire [127:0] lb_host_word,
  output wire         lb_zero,        // TX_SRC 3: zeros to the DAC
  output wire [2:0]   lb_status,      // {underrun, expired, active}
  // results (snapshotted into the register domain by the caller)
  output wire [5*176-1:0] pm_res,
  output reg  [8*64+16-1:0] gp_res   // {level, sticky, high[7..0], edges[7..0]}
);
  // ================================================================ configuration decode
  wire       cap_en   = cap_ctrl[0];
  wire       cap_dual = cap_ctrl[1];
  wire       cap_txch = cap_ctrl[2];
  wire [3:0] tap_a    = cap_ctrl[11:8];
  wire [3:0] tap_b    = cap_ctrl[15:12];
  localparam T_ORX_JESD = 4'd0, T_ORX_SRC = 4'd1, T_ORX_HOST = 4'd2, T_TX_JESD = 4'd3, T_TX_HOST = 4'd4,
             T_TX_LB = 4'd5, T_RAMP = 4'd6;
  wire [1:0] lb_src_c = lb_ctrl[1:0];
  // TX_LB_SRC is device rate except in loopback mode B, where it is the host-rate word fed to TX.INTERP
  function is_dev(input [3:0] t, input [1:0] lbs);
    is_dev = (t == T_ORX_JESD) || (t == T_ORX_SRC) || (t == T_TX_JESD) || (t == T_RAMP) ||
             (t == T_TX_LB && lbs != 2'd2);
  endfunction
  // registered decode
  reg [6:0] a_oh = 7'd1, b_oh = 7'd1;    // one-hot tap codes (device taps use bits 0, 1, 3, 5, 6)
  reg       dual_ok = 1'b0, a_host_orx = 1'b0, a_host_tx = 1'b0, txch_q = 1'b0;
  always @(posedge clk) begin
    a_oh       <= (tap_a <= 4'd6) ? (7'd1 << tap_a) : 7'd1;
    b_oh       <= (tap_b <= 4'd6) ? (7'd1 << tap_b) : 7'd1;
    dual_ok    <= cap_dual && is_dev(tap_a, lb_src_c) && is_dev(tap_b, lb_src_c);
    a_host_orx <= (tap_a == T_ORX_HOST);
    a_host_tx  <= (tap_a == T_TX_HOST) || (tap_a == T_TX_LB && lb_src_c == 2'd2);
    txch_q     <= cap_txch;
  end

  // ================================================================ device-rate taps (aligned)
  reg  [127:0] adc_r, dac_r;
  reg  [63:0]  t_r;
  always @(posedge clk) begin
    adc_r <= adc_bus;
    dac_r <= dac_bus;
    t_r   <= time_now;
  end
  // orx_bus already holds the source of time_now - 2, i.e. the sample time of adc_r / dac_r: no register
  wire [15:0] r0 = t_r[15:0], r1 = t_r[15:0] + 16'd1;
  // (s1, s0) of one channel: {sample t+1, sample t}
  function [63:0] pair(input [127:0] bus, input ch);
    pair = ch ? {bus[127:96], bus[63:32]} : {bus[95:64], bus[31:0]};
  endfunction
  wire [63:0] p_orx  = pair(adc_r, 1'b0);
  wire [63:0] p_src  = pair(orx_bus, 1'b0);
  wire [63:0] p_tx   = pair(dac_r, txch_q);
  wire [63:0] p_ramp = {~r1, r1, ~r0, r0};
  wire [63:0] p_lb;                      // TX_LB_SRC (device rate), aligned with dac_r (defined below)
  function [63:0] sel_pair(input [6:0] oh, input [63:0] a0, input [63:0] a1, input [63:0] a3, input [63:0] a5,
                           input [63:0] a6);
    sel_pair = ({64{oh[0]}} & a0) | ({64{oh[1]}} & a1) | ({64{oh[3]}} & a3) | ({64{oh[5]}} & a5) |
               ({64{oh[6]}} & a6);
  endfunction
  reg  [63:0] pa, pb;
  reg  [63:0] t2;
  always @(posedge clk) begin
    pa <= sel_pair(a_oh, p_orx, p_src, p_tx, p_lb, p_ramp);
    pb <= sel_pair(b_oh, p_orx, p_src, p_tx, p_lb, p_ramp);
    t2 <= t_r;
  end
  // host-rate taps, registered
  reg  [127:0] h_data;
  reg          h_valid = 1'b0;
  reg  [63:0]  h_time;
  reg  [1:0]   h_mask, h_log2;
  always @(posedge clk) begin
    h_data  <= a_host_tx ? txh_data  : orxh_data;
    h_valid <= a_host_tx ? txh_valid : orxh_valid;
    h_time  <= a_host_tx ? txh_time  : orxh_time;
    h_mask  <= a_host_tx ? txh_mask  : orxh_mask;
    h_log2  <= a_host_tx ? txh_log2  : orxh_log2;
  end
  wire host_tap = a_host_orx || a_host_tx;
  // single device tap: two clocks of (s0, s1) make one word of 4 consecutive samples
  reg         ph = 1'b0;
  reg  [63:0] lo_pair;
  reg  [63:0] lo_t;
  always @(posedge clk) begin
    cap_valid <= 1'b0;
    if (rst || !cap_en) begin
      ph <= 1'b0;
    end else if (host_tap) begin
      cap_data  <= h_data;
      cap_valid <= h_valid;
      cap_time  <= h_time;
      cap_mask  <= h_mask;
      cap_log2  <= h_log2;
    end else if (dual_ok) begin
      cap_data  <= {pb[63:32], pa[63:32], pb[31:0], pa[31:0]};
      cap_valid <= 1'b1;
      cap_time  <= t2;
      cap_mask  <= 2'b11;
      cap_log2  <= 2'd0;
    end else begin
      ph <= ~ph;
      if (!ph) begin
        lo_pair <= pa;
        lo_t    <= t2;
      end else begin
        cap_data  <= {pa, lo_pair};
        cap_valid <= 1'b1;
        cap_time  <= lo_t;
      end
      cap_mask <= 2'b01;
      cap_log2 <= 2'd0;
    end
  end

  // ================================================================ loopbacks
  wire [1:0] lb_src = lb_ctrl[1:0];
  wire [1:0] lb_map = lb_ctrl[5:4];
  wire       lb_arm = lb_ctrl[8];
  reg        arm_d = 1'b0, expired = 1'b0;
  reg [15:0] secs = 16'd0;
  always @(posedge clk) begin
    arm_d <= lb_arm;
    if (rst || !lb_arm) begin
      secs <= 16'd0; expired <= 1'b0;
    end else if (pps && lb_timeout != 16'd0) begin
      if (secs + 16'd1 >= lb_timeout) expired <= 1'b1;
      secs <= secs + 16'd1;
    end
  end
  reg  active = 1'b0, act_dev = 1'b0, act_host = 1'b0, act_zero = 1'b0;
  always @(posedge clk) begin
    active   <= lb_arm && arm_d && !expired && (lb_src != 2'd0) && !rst;
    act_dev  <= lb_arm && arm_d && !expired && (lb_src == 2'd1) && !rst;
    act_host <= lb_arm && arm_d && !expired && (lb_src == 2'd2) && !rst;
    act_zero <= lb_arm && arm_d && !expired && (lb_src == 2'd3) && !rst;
  end
  assign lb_dev_active  = act_dev;
  assign lb_zero        = act_zero;

  // gain: 4 lanes, signed Q1.15, round half up, saturate. Lanes 0/1 carry ORx slot 0 (t, t+1) in mode 1,
  // lanes 0..3 the decimated word (t .. t+3) in mode 2.
  reg  [127:0] g_in;
  reg          g_v0 = 1'b0;
  always @(posedge clk) begin
    g_in <= (lb_src == 2'd2) ? dec_data : {64'd0, pair(adc_r, 1'b0)};
    g_v0 <= (lb_src == 2'd2) ? dec_valid : 1'b1;
  end
  reg signed [15:0] gain_q = 16'sd0;
  always @(posedge clk) gain_q <= lb_gain;
  reg signed [15:0] ga [0:7];        // DSP A input register
  reg signed [15:0] gb [0:7];        // DSP B input register
  reg signed [31:0] gm [0:7];        // DSP M register
  reg signed [31:0] gp [0:7];        // DSP P register (+ rounding constant)
  reg [127:0] g_out;
  reg [4:0]   g_v = 5'd0;
  integer j;
  function [15:0] sat(input signed [31:0] p);   // p = x * g + 2^14, Q1.15 -> 16 bits
    reg signed [16:0] y;
    begin
      y = p >>> 15;
      sat = (y > 17'sd32767) ? 16'h7FFF : (y < -17'sd32768) ? 16'h8000 : y[15:0];
    end
  endfunction
  always @(posedge clk) begin
    for (j = 0; j < 8; j = j + 1) begin : gl
      ga[j] <= g_in[16*j +: 16];
      gb[j] <= gain_q;
      gm[j] <= ga[j] * gb[j];
      gp[j] <= gm[j] + 32'sd16384;
      g_out[16*j +: 16] <= sat(gp[j]);
    end
    g_v <= {g_v[3:0], g_v0 && !rst};
  end
  // mode 1: LB_DELAY (0-255 dev clocks) in a 256 x 64 block RAM ring, then the mapped Tx channels
  (* ram_style = "block" *) reg [63:0] dly_ram [0:255];
  reg  [7:0]  dly_wp = 8'd0, dly_q = 8'd0;
  reg  [63:0] dly_rd, dly_out;
  wire [7:0]  dly_ra = dly_wp - dly_q;          // explicit 8 bits: the ring wraps
  always @(posedge clk) begin
    dly_q   <= lb_delay;
    dly_ram[dly_wp] <= g_out[63:0];
    dly_rd  <= dly_ram[dly_ra];                 // read-first: delay 0 returns the word written 256 clocks ago
    dly_wp  <= dly_wp + 8'd1;
  end
  // read address wp - d gives the word written d clocks before this write; the read is in parallel with the
  // write to that same address when d = 0, so delay 0 bypasses the RAM
  reg         dly0 = 1'b1;
  reg  [63:0] g_out_d;
  always @(posedge clk) begin
    dly0    <= (dly_q == 8'd0);
    g_out_d <= g_out[63:0];
    dly_out <= dly0 ? g_out_d : dly_rd;
  end
  always @(posedge clk) begin
    lb_dev_bus <= {lb_map[1] ? dly_out[63:32] : 32'd0, lb_map[0] ? dly_out[63:32] : 32'd0,
                   lb_map[1] ? dly_out[31:0]  : 32'd0, lb_map[0] ? dly_out[31:0]  : 32'd0};
  end
  // TX_LB_SRC tap (device rate): the loopback word in step with the DAC path (lb_dev_bus -> dac_bus_q ->
  // dac_r), zeros unless mode A is driving
  reg  [63:0] lbs1, lbs2, lbs3;
  always @(posedge clk) begin
    lbs1 <= act_dev ? dly_out : 64'd0;
    lbs2 <= lbs1;
    lbs3 <= lbs2;
  end
  assign p_lb = lbs3;
  // mode 2: words into a small FIFO; the interpolator pulls once the FIFO holds 8 words
  wire        lf_tvalid;
  wire [127:0] lf_tdata;
  wire [5:0]  lf_depth;
  reg         primed = 1'b0, underrun = 1'b0;
  wire        lf_take = act_host && primed && lb_host_pull && lf_tvalid;
  axis_fifo #(.DEPTH(32), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0), .ID_ENABLE(0), .DEST_ENABLE(0),
              .USER_ENABLE(0), .FRAME_FIFO(0)) u_lbf (
    .clk(clk), .rst(rst || !act_host),
    .s_axis_tdata(g_out), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(g_v[4] && act_host), .s_axis_tready(),
    .s_axis_tlast(1'b0), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(lf_tdata), .m_axis_tkeep(), .m_axis_tvalid(lf_tvalid), .m_axis_tready(lf_take),
    .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .pause_req(1'b0), .pause_ack(),
    .status_depth(lf_depth), .status_depth_commit(), .status_overflow(), .status_bad_frame(), .status_good_frame());
  always @(posedge clk) begin
    if (rst || !act_host) begin
      primed <= 1'b0; underrun <= 1'b0;
    end else begin
      if (lf_depth >= 6'd8) primed <= 1'b1;
      if (primed && lb_host_pull && !lf_tvalid) underrun <= 1'b1;
    end
  end
  assign lb_host_active = act_host;
  assign lb_host_word   = (primed && lf_tvalid) ? lf_tdata : 128'd0;
  assign lb_status      = {underrun, expired, active};

  // ================================================================ power meters
  reg          run_q = 1'b1;
  always @(posedge clk) run_q <= pm_run;
  reg  [127:0] rx_q;
  reg  [1:0]   rx_vq = 2'b00;
  always @(posedge clk) begin
    rx_q <= rx_bus; rx_vq <= rx_valid;
  end
  // one time-shared engine for the five JESD-port meters (pm_scan, T27): each meter gets one window per
  // scan round. 0 ORX_JESD, 1 RX1_JESD, 2 TX1_JESD, 3 TX2_JESD, 4 RX2_JESD (all 2 samples per word)
  wire [63:0] pm_tx1 = pair(dac_r, 1'b0);
  wire [63:0] pm_tx2 = pair(dac_r, 1'b1);
  pm_scan #(.N(5), .NS4_MASK(5'b00000)) u_pms (.clk(clk), .rst(rst),
    .samples({64'd0, rx_q[127:64], 64'd0, pm_tx2, 64'd0, pm_tx1, 64'd0, rx_q[63:0], 64'd0, p_orx}),
    .valid({rx_vq[1], 1'b1, 1'b1, rx_vq[0], 1'b1}), .run(run_q), .log2n(pm_log2n), .clip(pm_clip), .res(pm_res));

  // ================================================================ ADRV9008 GPIO monitor
  (* ASYNC_REG = "TRUE" *) reg [7:0] gs0 = 8'd0, gs1 = 8'd0;
  reg  [7:0]  gq = 8'd0, gq_d = 8'd0, sticky = 8'd0;
  reg  [31:0] g_edges [0:7];
  reg  [31:0] g_high [0:7];
  reg  [24:0] gw = 25'd0, gw_last = 25'd0;
  integer n;
  always @(posedge clk) begin
    gs0 <= gpio_async; gs1 <= gs0; gq <= gs1; gq_d <= gq;
    gw_last <= (25'd1 << pm_log2n) - 25'd1;
    if (rst || gp_clr) sticky <= 8'd0;
    else sticky <= sticky | gq;
    if (rst) begin
      gw <= 25'd0;
      for (n = 0; n < 8; n = n + 1) begin g_edges[n] <= 32'd0; g_high[n] <= 32'd0; end
      gp_res <= 0;
    end else begin
      gp_res[8*64 +: 16] <= {gq, sticky};
      if (!run_q) begin
        // hold the last window
      end else if (gw >= gw_last) begin
        gw <= 25'd0;
        for (n = 0; n < 8; n = n + 1) begin
          gp_res[32*n +: 32]       <= g_edges[n] + (gq[n] && !gq_d[n]);
          gp_res[256 + 32*n +: 32] <= g_high[n] + gq[n];
          g_edges[n] <= 32'd0;
          g_high[n]  <= 32'd0;
        end
      end else begin
        gw <= gw + 25'd1;
        for (n = 0; n < 8; n = n + 1) begin
          g_edges[n] <= g_edges[n] + (gq[n] && !gq_d[n]);
          g_high[n]  <= g_high[n] + gq[n];
        end
      end
    end
  end
endmodule
`default_nettype wire
