// SPDX-License-Identifier: MIT
// Config data channel (CFG block, interface contract §1.3 / §3): DDR3 readback and waveform upload on a
// path of its own, next to the Soapy streams. Packet-clock only; the clock crossings are in dp_core.
//
//   readback : burst engine words (s_rb) -> BURST_RB packets (type 4, word 7 = offset in the ORx region)
//   load     : BURST_LOAD packets (type 5, word 7 = offset) -> payload words (m_ld); only the next
//              expected offset is accepted (go-back-N), CFG_ACK packets (type 6) report it
//   egress / ingress go to PCIe (LINK = 1) or UDP port 49707 (LINK = 2), rate limited by token buckets
// Readback data is always sc16, the format the DDR3 capture region holds.
`timescale 1ns/1ps
`default_nettype none
module cfg_chan #(
  parameter integer CLK_HZ     = 200000000,   // THRU_BPS window
  parameter integer FLUSH_CLKS = 1024         // readback FIFO drain after an abort
) (
  input  wire         clk,
  input  wire         rst,
  // registers (kc705_regs)
  input  wire         ld_route, pace_en,
  input  wire [1:0]   link,
  input  wire         rb_start, abort, ack_now, clr, drops_clr, link_err,
  input  wire [31:0]  rate_q, rate_q_tx, rate_q_rx, bucket_bytes, rb_offset, rb_len, pkt_bytes,
  input  wire [15:0]  ack_every,
  output wire [6:0]   status,      // {ddr_busy, ld_seq_err, link_up, cfg_err, ld_active, rb_done, busy}
  output reg  [31:0]  ld_expect = 32'd0,
  output reg  [31:0]  rb_bytes = 32'd0,
  output reg  [31:0]  tx_pkts = 32'd0,
  output reg  [31:0]  rx_pkts = 32'd0,
  output reg  [31:0]  drops = 32'd0,
  output reg  [31:0]  thru_bps = 32'd0,
  // burst engine context
  input  wire         b_load, b_abort,      // BURST.CTRL pulses
  input  wire [8:0]   b_status,
  input  wire         b_rb_busy,            // a DDR3 capture is armed / running (either lane): refuse a CFG readback
  input  wire [31:0]  orx_len,
  input  wire [63:0]  cap_time,             // latched at ARM (static afterwards)
  input  wire [1:0]   cap_mask, cap_log2,
  output reg          eng_rb_start = 1'b0,  // pulse: values below are stable
  output reg  [31:0]  eng_rb_offset = 32'd0,
  output reg  [31:0]  eng_rb_len = 32'd0,
  output wire         eng_abort,            // pulse
  input  wire         pcie_up, sfp_up, e1g_up,  // link 2 and 3 share the UDP streams
  // readback words from the engine
  input  wire [127:0] s_rb_tdata,
  input  wire         s_rb_tvalid,
  output wire         s_rb_tready,
  // load words to the engine
  output wire [127:0] m_ld_tdata,
  output wire         m_ld_tvalid,
  input  wire         m_ld_tready,
  // packets out: PCIe and UDP
  output wire [127:0] m_tdata,
  output wire         m_tlast,
  output wire         m_pcie_tvalid, m_udp_tvalid,
  input  wire         m_pcie_tready, m_udp_tready,
  // packets in
  input  wire [127:0] s_pcie_tdata,
  input  wire         s_pcie_tvalid, s_pcie_tlast,
  output wire         s_pcie_tready,
  input  wire [127:0] s_udp_tdata,
  input  wire         s_udp_tvalid, s_udp_tlast,
  output wire         s_udp_tready
);
  localparam [1:0] L_PCIE = 2'd1, L_SFP = 2'd2, L_E1G = 2'd3;
  reg  [1:0] link_r = 2'd0;                                    // local copy (timing)
  always @(posedge clk) link_r <= link;
  wire link_udp = link_r[1];                                     // SFP or 1GbE
  wire link_ok = link_r != 2'd0;
  wire b_busy  = b_status[0] | b_status[1] | b_status[4];     // armed / running / loading

  // ---------------------------------------------------------------- readback control
  reg         rb_req = 1'b0, rb_active = 1'b0, rb_done = 1'b0, cfg_err = 1'b0, ld_active = 1'b0;
  reg         rb_chk = 1'b0, rb_chk0 = 1'b0, bad_rng = 1'b0;
  reg  [31:0] rb_off = 32'd0, rb_left = 32'd0, rb_seq = 32'd0;
  reg         rb_first = 1'b0;
  reg  [31:0] len_eff = 32'd0;
  reg  [32:0] end_eff = 33'd0;
  reg  [10:0] flush_cnt = 11'd0;
  wire        flushing = (flush_cnt != 11'd0);
  reg  [2:0]  f_st = 3'd0;                                     // framer state (below)
  localparam [2:0] F_IDLE = 3'd0, F_HDR0 = 3'd1, F_HDR1 = 3'd2, F_PAY = 3'd3, F_ACK0 = 3'd4, F_ACK1 = 3'd5;
  wire        do_abort = abort || (b_abort && (rb_active || rb_req || ld_active));
  assign eng_abort = abort;

  // two stages ahead of the check (one carry chain each)
  always @(posedge clk) begin
    len_eff <= (rb_len != 0) ? rb_len : orx_len - rb_offset;
    end_eff <= {1'b0, rb_offset} + {1'b0, rb_len};
    bad_rng <= rb_offset >= orx_len || (rb_len != 0 && end_eff > {1'b0, orx_len});
  end

  // ---------------------------------------------------------------- framer
  wire        out_ready = (link_r == L_PCIE) ? m_pcie_tready : m_udp_tready;
  wire        eg_ok;
  reg         eg_take = 1'b0;
  reg  [16:0] eg_cost = 17'd0;
  wire [31:0] rate_tx = (rate_q_tx != 0) ? rate_q_tx : rate_q;
  wire [31:0] rate_rx = (rate_q_rx != 0) ? rate_q_rx : rate_q;
  token_bucket u_eg (.clk(clk), .rst(rst), .en(pace_en), .rate_q(rate_tx), .bucket_bytes(bucket_bytes),
                     .take(eg_take), .cost(eg_cost), .ok(eg_ok));

  // next packet, registered every clock while idle
  reg  [31:0] plen = 32'd0;
  reg  [27:0] pkt_q = 28'd0;
  reg         b_load_ok = 1'b0, b_load_bad = 1'b0;
  reg         plast = 1'b0, pready = 1'b0;
  wire [2:0]  tshift = {1'b0, cap_log2} + ((cap_mask == 2'b11) ? 3'd1 : 3'd2);
  reg  [63:0] ts = 64'd0, ts_off = 64'd0;
  always @(posedge clk) begin
    ts_off <= {36'd0, rb_off[31:4]} << tshift;
    ts     <= cap_time + ts_off;
  end
  reg         ack_pend = 1'b0, ack_done_flag = 1'b0;
  reg         seq_err = 1'b0;
  reg  [31:0] last_seq = 32'd0;
  reg  [31:0] pay_left = 32'd0;           // words left in the packet
  reg         padding = 1'b0;             // abort mid-packet: finish it with zeros
  reg  [2:0]  idle_cnt = 3'd0;            // clocks in F_IDLE (the registers above have settled)
  reg  [127:0] hdr0 = 128'd0, hdr1 = 128'd0;

  wire pay_valid = padding || s_rb_tvalid;
  wire out_valid = (f_st == F_HDR0) || (f_st == F_HDR1) || (f_st == F_ACK0) || (f_st == F_ACK1) ||
                   (f_st == F_PAY && pay_valid);
  assign m_tdata = (f_st == F_PAY) ? (padding ? 128'd0 : s_rb_tdata) :
                   (f_st == F_HDR0 || f_st == F_ACK0) ? hdr0 : hdr1;
  assign m_tlast = (f_st == F_ACK1) || (f_st == F_PAY && pay_left == 32'd1);
  assign m_pcie_tvalid = out_valid && link_r == L_PCIE;
  assign m_udp_tvalid  = out_valid && link_udp;
  wire   out_beat = out_valid && out_ready;
  assign s_rb_tready = flushing || (f_st == F_PAY && !padding && out_ready);

  wire [31:0] w0 = {16'hC705, 16'h0002};
  reg         pkt_is_rb = 1'b0, pkt_is_last = 1'b0;
  reg         rb_sent_evt = 1'b0;          // last beat of a readback packet left
  reg         tx_evt = 1'b0;
  reg  [31:0] tx_len_evt = 32'd0;

  // ---------------------------------------------------------------- ingress
  wire [127:0] in_tdata  = link_udp ? s_udp_tdata  : s_pcie_tdata;
  wire         in_tvalid = link_udp ? s_udp_tvalid : (link_r == L_PCIE) ? s_pcie_tvalid : 1'b0;
  wire         in_tlast  = link_udp ? s_udp_tlast  : s_pcie_tlast;
  localparam [1:0] I_HDR0 = 2'd0, I_HDR1 = 2'd1, I_PAY = 2'd2, I_SKIP = 2'd3;
  reg  [1:0]  i_st = I_HDR0, link_q = 2'd0;
  reg         h_good = 1'b0;
  reg  [31:0] h_seq = 32'd0, h_len = 32'd0;
  reg  [27:0] in_left = 28'd0;
  wire        ing_ok;
  reg         ing_take = 1'b0;
  reg  [16:0] ing_cost = 17'd0;
  token_bucket u_ig (.clk(clk), .rst(rst), .en(pace_en && link_r == L_PCIE), .rate_q(rate_rx),
                     .bucket_bytes(bucket_bytes), .take(ing_take), .cost(ing_cost), .ok(ing_ok));
  wire in_ready = (i_st == I_HDR0) ? (ing_ok && !ing_take) : (i_st == I_PAY) ? (m_ld_tready && ld_active) : 1'b1;
  assign s_pcie_tready = (link_r == L_PCIE) ? in_ready : 1'b1;     // a link_r that is not selected is drained
  assign s_udp_tready  = link_udp ? in_ready : 1'b1;
  assign m_ld_tdata  = in_tdata;
  assign m_ld_tvalid = (i_st == I_PAY) && in_tvalid && ld_active;
  wire   in_beat     = in_tvalid && in_ready;
  wire   off_ok      = (in_tdata[127:96] == ld_expect);
  reg    acc_evt = 1'b0, drop_evt = 1'b0;

  always @(posedge clk) begin
    ing_take <= 1'b0; acc_evt <= 1'b0; drop_evt <= 1'b0;
    link_q <= link_r;
    if (rst || link_r != link_q) i_st <= I_HDR0;
    else case (i_st)
      I_HDR0: if (in_beat) begin
        h_good <= (in_tdata[31:0] == w0) && (in_tdata[35:32] == 4'd5) && (in_tdata[99:96] == 4'd0) &&
                  (in_tdata[127:96] != 32'd0);
        h_seq  <= in_tdata[95:64];
        h_len  <= in_tdata[127:96];
        ing_take <= 1'b1;
        ing_cost <= (|in_tdata[127:113]) ? 17'h1FFFF : in_tdata[112:96] + 17'd32;
        if (in_tlast) drop_evt <= 1'b1; else i_st <= I_HDR1;
      end
      I_HDR1: if (in_beat) begin
        if (h_good && ld_active && off_ok && !in_tlast) begin
          in_left <= h_len[31:4];
          i_st <= I_PAY;
        end else begin
          drop_evt <= 1'b1;
          i_st <= in_tlast ? I_HDR0 : I_SKIP;
        end
      end
      I_PAY: if (!ld_active) i_st <= I_SKIP;          // aborted
             else if (in_beat) begin
        in_left <= in_left - 28'd1;
        if (in_left == 28'd1 || in_tlast) begin
          acc_evt <= 1'b1;
          i_st <= in_tlast ? I_HDR0 : I_SKIP;
        end
      end
      I_SKIP: if (in_beat && in_tlast) i_st <= I_HDR0;
    endcase
  end

  // ---------------------------------------------------------------- control, framer, counters
  reg         loading_seen = 1'b0;
  reg  [15:0] ack_cnt = 16'd0;
  reg         rb_req_ok = 1'b0;
  reg  [31:0] win_cnt = 32'd0, win_bytes = 32'd0;

  always @(posedge clk) begin
    eg_take <= 1'b0; eng_rb_start <= 1'b0; rb_sent_evt <= 1'b0; tx_evt <= 1'b0;
    if (flushing) flush_cnt <= flush_cnt - 11'd1;

    // ---- readback request: registered parameters, one clock to settle, then check
    if (rb_start) begin rb_req <= 1'b1; rb_done <= 1'b0; end
    rb_chk0 <= rb_req && !rb_chk0 && !rb_chk && !flushing;
    rb_chk <= rb_chk0;
    if (rb_chk && rb_req) begin
      rb_req <= 1'b0;
      if (!link_ok || rb_active || ld_active || b_rb_busy || rb_offset[5:0] != 0 || len_eff[5:0] != 0 ||
          bad_rng) cfg_err <= 1'b1;
      else begin
        rb_active <= 1'b1;
        rb_off <= rb_offset; rb_left <= len_eff; rb_first <= 1'b1; rb_seq <= 32'd0; rb_bytes <= 32'd0;
        eng_rb_offset <= rb_offset; eng_rb_len <= len_eff; eng_rb_start <= 1'b1;
      end
    end

    // ---- load: LD_ROUTE decides at BURST.CTRL.LOAD; done when the engine stops loading
    // decided at the pulse, acted on a clock later (timing: LOAD_EXPECT is 32 bits wide)
    b_load_ok  <= b_load && ld_route && !b_busy;
    b_load_bad <= b_load && ld_route && b_busy;              // the engine would ignore this LOAD
    if (b_load_bad) cfg_err <= 1'b1;
    else if (b_load_ok) begin
      ld_active <= 1'b1; loading_seen <= 1'b0; ld_expect <= 32'd0; seq_err <= 1'b0; ack_cnt <= 16'd0;
      last_seq <= 32'd0; ack_done_flag <= 1'b0;
    end else if (ld_active) begin
      if (b_status[4]) loading_seen <= 1'b1;
      else if (loading_seen) begin ld_active <= 1'b0; ack_pend <= 1'b1; ack_done_flag <= 1'b1; end
    end
    if (m_ld_tvalid && m_ld_tready) ld_expect <= ld_expect + 32'd16;
    if (acc_evt) begin
      rx_pkts <= rx_pkts + 32'd1;
      last_seq <= h_seq;
      if (ack_every != 0 && ack_cnt >= ack_every - 16'd1) begin ack_cnt <= 16'd0; ack_pend <= 1'b1; end
      else ack_cnt <= ack_cnt + 16'd1;
    end
    if (drop_evt) begin
      drops <= drops + 32'd1;
      if (ld_active) seq_err <= 1'b1;
    end
    if (ack_now) ack_pend <= 1'b1;
    if (link_err) cfg_err <= 1'b1;

    // ---- framer
    pkt_q <= pkt_bytes[31:4];
    plen  <= (rb_left < {pkt_q, 4'd0}) ? rb_left : {pkt_q, 4'd0};
    plast <= (rb_left <= {pkt_q, 4'd0});
    idle_cnt <= (f_st != F_IDLE || rst) ? 3'd0 : (idle_cnt == 3'd4) ? 3'd4 : idle_cnt + 3'd1;
    pready <= (f_st == F_IDLE) && (idle_cnt == 3'd4) && eg_ok && !eg_take && link_ok;
    case (f_st)
      F_IDLE: if (pready && ack_pend) begin
        hdr0 <= {32'd0, last_seq, 8'd0, 5'd0, 1'b0, 2'b00, 8'd0, 4'd0, 4'd6, w0};
        hdr1 <= {29'd0, b_status[3], ack_done_flag, seq_err, ld_expect, 64'd0};
        ack_pend <= 1'b0; ack_done_flag <= 1'b0; pkt_is_rb <= 1'b0;
        eg_take <= 1'b1; eg_cost <= 17'd32; pready <= 1'b0;
        f_st <= F_ACK0;
      end else if (pready && rb_active && !flushing && s_rb_tvalid && !do_abort) begin
        //      w3    w2      w1: 18 HAS_TIME, 17 EOB, 16 SOB, 11:8 format, 7:4 chan_mask, 3:0 type
        hdr0 <= {plen, rb_seq, 13'd0, 1'b1, plast, rb_first, 8'd0, 2'b00, cap_mask, 4'd4, w0};
        hdr1 <= {rb_off, 32'd0, ts};
        pay_left <= {4'd0, plen[31:4]}; pkt_is_rb <= 1'b1; pkt_is_last <= plast;
        eg_take <= 1'b1; eg_cost <= plen[16:0] + 17'd32; pready <= 1'b0;
        tx_len_evt <= plen;
        rb_off <= rb_off + plen; rb_left <= rb_left - plen; rb_first <= 1'b0; rb_seq <= rb_seq + 32'd1;
        f_st <= F_HDR0;
      end
      F_HDR0: if (out_beat) f_st <= F_HDR1;
      F_HDR1: if (out_beat) f_st <= F_PAY;
      F_PAY:  if (out_beat) begin
        pay_left <= pay_left - 32'd1;
        if (pay_left == 32'd1) begin f_st <= F_IDLE; tx_evt <= 1'b1; rb_sent_evt <= 1'b1; end
      end
      F_ACK0: if (out_beat) f_st <= F_ACK1;
      F_ACK1: if (out_beat) begin f_st <= F_IDLE; tx_evt <= 1'b1; end
      default: f_st <= F_IDLE;
    endcase
    if (tx_evt) tx_pkts <= tx_pkts + 32'd1;
    if (rb_sent_evt && !padding) begin
      rb_bytes <= rb_bytes + tx_len_evt;
      if (pkt_is_last && rb_active) begin rb_active <= 1'b0; rb_done <= 1'b1; end
    end
    if (rb_sent_evt) padding <= 1'b0;

    if (do_abort) begin
      rb_req <= 1'b0; rb_chk0 <= 1'b0; rb_chk <= 1'b0; rb_active <= 1'b0; ld_active <= 1'b0; ack_pend <= 1'b0;
      eng_rb_start <= 1'b0;
      flush_cnt <= FLUSH_CLKS;
      if (pkt_is_rb && (f_st == F_HDR0 || f_st == F_HDR1 || f_st == F_PAY)) padding <= 1'b1;
    end
    if (clr) begin cfg_err <= 1'b0; seq_err <= 1'b0; rb_done <= 1'b0; tx_pkts <= 32'd0; rx_pkts <= 32'd0; end
    if (clr || drops_clr) drops <= 32'd0;

    // ---- throughput: payload bytes of the last full second
    if (win_cnt == CLK_HZ - 1) begin
      win_cnt <= 32'd0; thru_bps <= win_bytes; win_bytes <= 32'd0;
    end else begin
      win_cnt <= win_cnt + 32'd1;
      win_bytes <= win_bytes + ((rb_sent_evt && !padding) ? tx_len_evt : 32'd0) +
                   ((m_ld_tvalid && m_ld_tready) ? 32'd16 : 32'd0);
    end

    if (rst) begin
      rb_req <= 1'b0; rb_chk0 <= 1'b0; rb_chk <= 1'b0; rb_active <= 1'b0; rb_done <= 1'b0; cfg_err <= 1'b0; ld_active <= 1'b0;
      ack_pend <= 1'b0; seq_err <= 1'b0; f_st <= F_IDLE; padding <= 1'b0; flush_cnt <= 11'd0; pkt_is_rb <= 1'b0;
      ld_expect <= 32'd0; rb_bytes <= 32'd0; tx_pkts <= 32'd0; rx_pkts <= 32'd0; drops <= 32'd0;
      thru_bps <= 32'd0; win_cnt <= 32'd0; win_bytes <= 32'd0;
    end
  end

  wire busy = rb_req || rb_active || ld_active || flushing || (f_st != F_IDLE);
  wire link_up = (link_r == L_PCIE) ? pcie_up : (link_r == L_SFP) ? sfp_up : (link_r == L_E1G) ? e1g_up : 1'b0;
  assign status = {b_busy, seq_err, link_up, cfg_err, ld_active, rb_done, busy};
endmodule
`default_nettype wire
