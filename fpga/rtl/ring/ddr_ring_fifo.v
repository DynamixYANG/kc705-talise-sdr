// SPDX-License-Identifier: MIT
// Drop-in replacement for a big 128-bit async FIFO (T9): packer (s_clk, 4 words -> one 512-bit beat), stage FIFO
// of beats (s_clk -> ui_clk), DDR ring (ddr_ring), beat FIFO (ui_clk -> m_clk), unpacker (m_clk, one word per clock).
// The clock crossings carry 512-bit beats, so a stream of one 128-bit word per 245.76 MHz clock (3.9 GB/s) fits the
// 200 MHz ui_clk side (12.8 GB/s). AXI client port is in ui_clk.
// depth_words (s_clk) = beats in the stage FIFO x 4 + ring/FIFO occupancy sampled in ui_clk and handed over by a
// toggle handshake + MARGIN. The ring estimate lags: words moving from the stage FIFO into the ring are briefly
// under-counted, which the MARGIN (a few thousand words) absorbs.
`timescale 1ns/1ps
`default_nettype none
module ddr_ring_fifo #(
  parameter AW         = 30,
  parameter RING_LOG2  = 20,
  parameter STAGE_BEATS = 256,        // per direction (256 x 64 B = 16 KB)
  // s_clk cycles without a word before a partial beat is sent. It must be longer than the largest gap between words
  // of a live stream: every partial beat ends its AXI burst, and one-beat bursts cost a full DDR round trip each
  // (about 300 ns), so a stream of 1 word per 16 clocks (ORx /8) with PACK_T 8 made one burst per word and the
  // ring could not keep up (board, T13: ORx /8 and /16 stalled; /4 passed by one clock).
  parameter PACK_T     = 511,
  parameter MARGIN     = 4096         // words
) (
  input  wire          s_clk, input wire s_rst,
  input  wire          ui_clk, input wire ui_rst,
  input  wire          ui_flush_p, // pulse or level in ui_clk: restart the stream (finishes open AXI bursts first)
  input  wire          m_clk, input wire m_rst,
  input  wire [AW-1:0] base,
  input  wire [127:0]  s_tdata, input wire s_tvalid, output wire s_tready,
  output wire [127:0]  m_tdata, output wire m_tvalid, input wire m_tready,
  output wire [RING_LOG2+3:0] depth_words,   // s_clk
  output reg           s_hold,       // s_clk: the stage FIFO is half full (the DDR writes are slower than the source): a
                                     // lossless source must pause, a live one must not start a packet (T9 board finding)
  output reg           s_lost,       // s_clk pulse: a word was offered while s_tready was low (lost)
  // AXI client (ui_clk)
  output wire [AW-1:0] m_awaddr, output wire [7:0] m_awlen, output wire m_awvalid, input wire m_awready,
  output wire [511:0]  m_wdata,  output wire m_wlast, output wire m_wvalid, input wire m_wready,
  input  wire          m_bvalid, output wire m_bready,
  output wire [AW-1:0] m_araddr, output wire [7:0] m_arlen, output wire m_arvalid, input wire m_arready,
  input  wire [511:0]  m_rdata,  input wire m_rlast, input wire m_rvalid, output wire m_rready,
  output wire          ring_full_seen,
  output wire          empty_m      // m_clk: nothing buffered anywhere (packer, stage, ring, beat FIFO)
);
  localparam SL = $clog2(STAGE_BEATS);
  // burst descriptors: one per 4 KB of ring at most (64-beat bursts), 8 BRAM at 128 MiB
  localparam DQL = (RING_LOG2 - 6 > 15) ? 15 : ((RING_LOG2 - 6 < 3) ? 3 : RING_LOG2 - 6);
  // a flush pulse is latched until the ring has actually cleared
  reg  fl_q = 1'b0;
  wire flushed;
  wire ui_flush = ui_flush_p | fl_q;
  always @(posedge ui_clk) begin
    if (ui_rst) fl_q <= 1'b0;
    else if (ui_flush_p) fl_q <= 1'b1;
    else if (flushed) fl_q <= 1'b0;
  end

  // ---- packer (s_clk): words -> beats {cnt[1:0], part, data[511:0]}
  reg [511:0] pk = 512'd0;
  reg [1:0]   pk_n = 2'd0;
  reg         pk_have = 1'b0;
  reg [9:0]   pk_t = 10'd0;
  reg         b_valid = 1'b0;
  reg [514:0] b_data = 515'd0;
  wire        b_ready;
  assign s_tready = !b_valid || b_ready;
  always @(posedge s_clk) begin
    if (s_rst) begin pk_n <= 0; pk_have <= 0; b_valid <= 0; pk_t <= 0; end
    else begin
      if (b_valid && b_ready) b_valid <= 1'b0;
      if (s_tvalid && s_tready) begin
        pk_t <= 0;
        pk[{pk_n, 7'd0} +: 128] <= s_tdata;
        if (pk_n == 2'd3) begin
          b_data <= {2'b00, 1'b0, s_tdata, pk[383:0]}; b_valid <= 1'b1;
          pk_n <= 0; pk_have <= 0;
        end else begin pk_n <= pk_n + 1'b1; pk_have <= 1'b1; end
      end else if (pk_have && !b_valid) begin
        pk_t <= pk_t + 1'b1;
        if (pk_t == PACK_T) begin
          b_data <= {(pk_n - 2'd1), 1'b1, pk}; b_valid <= 1'b1;
          pk_n <= 0; pk_have <= 0; pk_t <= 0;
        end
      end
    end
  end

  // ---- stage FIFO (beats) s_clk -> ui_clk
  wire [514:0] a_data; wire a_valid; wire a_ready;
  wire [SL:0]  a_depth;
  axis_async_fifo_rf #(.DEPTH(STAGE_BEATS), .DATA_WIDTH(515), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0),
                       .RAM_PIPELINE(1), .FRAME_FIFO(0)) u_in (
    .s_clk(s_clk), .s_rst(s_rst), .s_axis_tdata(b_data), .s_axis_tkeep({65{1'b1}}), .s_axis_tvalid(b_valid),
    .s_axis_tready(b_ready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(ui_clk), .m_rst(ui_rst || ui_flush), .m_axis_tdata(a_data), .m_axis_tkeep(), .m_axis_tvalid(a_valid),
    .m_axis_tready(a_ready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(a_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  always @(posedge s_clk) begin
    s_hold <= (a_depth >= (STAGE_BEATS / 2)) || s_rst;
    s_lost <= s_tvalid && !s_tready && !s_rst;
  end

  // ---- ring
  wire [511:0] r_data; wire r_valid; wire r_ready; wire [2:0] r_nw;
  wire [RING_LOG2:0] used_beats;
  wire ring_idle;
  wire w_ready;
  assign a_ready = w_ready;
  ddr_ring #(.AW(AW), .RING_LOG2(RING_LOG2), .DQ_LOG2(DQL)) u_ring (
    .clk(ui_clk), .rst(ui_rst), .flush(ui_flush), .base(base),
    .w_data(a_data[511:0]), .w_valid(a_valid), .w_ready(w_ready), .w_part(a_data[512]), .w_cnt(a_data[514:513]),
    .r_data(r_data), .r_valid(r_valid), .r_ready(r_ready), .r_nw(r_nw),
    .used_beats(used_beats), .all_idle(ring_idle), .flushed(flushed), .bursts_w(), .ring_full_seen(ring_full_seen),
    .m_awaddr(m_awaddr), .m_awlen(m_awlen), .m_awvalid(m_awvalid), .m_awready(m_awready),
    .m_wdata(m_wdata), .m_wlast(m_wlast), .m_wvalid(m_wvalid), .m_wready(m_wready),
    .m_bvalid(m_bvalid), .m_bready(m_bready),
    .m_araddr(m_araddr), .m_arlen(m_arlen), .m_arvalid(m_arvalid), .m_arready(m_arready),
    .m_rdata(m_rdata), .m_rlast(m_rlast), .m_rvalid(m_rvalid), .m_rready(m_rready));

  // ---- beat FIFO ui_clk -> m_clk, then the unpacker
  wire [514:0] o_data; wire o_valid; reg o_ready;
  wire [SL:0]  o_depth;
  axis_async_fifo_rf #(.DEPTH(STAGE_BEATS), .DATA_WIDTH(515), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0),
                       .RAM_PIPELINE(2), .FRAME_FIFO(0)) u_out (
    .s_clk(ui_clk), .s_rst(ui_rst || ui_flush), .s_axis_tdata({r_nw, r_data}), .s_axis_tkeep({65{1'b1}}), .s_axis_tvalid(r_valid),
    .s_axis_tready(r_ready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(m_clk), .m_rst(m_rst || blk), .m_axis_tdata(o_data), .m_axis_tkeep(), .m_axis_tvalid(o_valid),
    .m_axis_tready(o_ready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(o_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());

  // Flush seen from m_clk (T9 board finding): u_out restarts with ui_flush, but the unpacker word counter and a beat
  // that is already at the output must not survive it. A toggle crosses to m_clk and opens a short window that
  // holds the unpacker at word 0 and the output idle until u_out's own reset has taken effect (a few clocks);
  // the first new beat needs a DDR round trip (microseconds), so nothing real is lost.
  reg  ui_flush_q = 1'b0, ftog = 1'b0;
  always @(posedge ui_clk) begin
    ui_flush_q <= ui_flush;
    if (ui_flush && !ui_flush_q) ftog <= !ftog;
  end
  reg [1:0] ft_s = 2'b00;
  reg       ft_q = 1'b0;
  reg [5:0] blk_cnt = 6'd0;
  always @(posedge m_clk) begin
    ft_s <= {ft_s[0], ftog};
    ft_q <= ft_s[1];
    if (m_rst) blk_cnt <= 6'd0;
    else if (ft_s[1] != ft_q) blk_cnt <= 6'd40;
    else if (blk_cnt != 0) blk_cnt <= blk_cnt - 1'b1;
  end
  reg  blk = 1'b0;                  // registered: also drives u_out's asynchronous read-side reset
  always @(posedge m_clk) blk <= !m_rst && ((ft_s[1] != ft_q) || (blk_cnt > 6'd1));

  reg [1:0] uj = 2'd0;
  wire [2:0] o_nw = o_data[514:512];
  assign m_tdata  = o_data[{uj, 7'd0} +: 128];
  assign m_tvalid = o_valid && !blk;
  wire last_word = (uj == 2'd3) || ({1'b0, uj} + 3'd1 >= o_nw);
  always @(*) o_ready = m_tready && last_word && !blk;
  always @(posedge m_clk) begin
    if (m_rst || blk) uj <= 0;
    else if (o_valid && m_tready) uj <= last_word ? 2'd0 : uj + 1'b1;
  end

  // ---- empty flag to the output clock (Tx LOAD_DONE waits on it)
  reg [1:0] pk_s = 2'b00;                                   // packer state seen from ui_clk
  always @(posedge ui_clk) pk_s <= {pk_s[0], pk_have | b_valid};
  wire empty_ui = !a_valid && !pk_s[1] && ring_idle && !r_valid && (o_depth == 0) && (a_depth == 0);
  reg [1:0] empty_s = 2'b00;
  always @(posedge m_clk) empty_s <= {empty_s[0], empty_ui};
  assign empty_m = empty_s[1] && !m_tvalid;

  // ---- occupancy hand-over ui_clk -> s_clk (toggle handshake)
  reg [RING_LOG2+3:0] occ_hold = 0;
  reg         tgl = 1'b0;
  reg [5:0]   tmr = 6'd0;
  wire        ack_sync;
  always @(posedge ui_clk) begin
    if (ui_rst) begin tgl <= 1'b0; tmr <= 0; end
    else begin
      tmr <= tmr + 1'b1;
      // new sample only when the previous one was acknowledged
      if (tmr == 6'd0 && tgl == ack_sync) begin
        occ_hold <= {used_beats, 2'b00} + {{(RING_LOG2+3-SL-2){1'b0}}, o_depth, 2'b00} + 6'd8;
        tgl <= !tgl;
      end
    end
  end
  reg [1:0] tgl_s = 2'b00;
  reg [RING_LOG2+3:0] occ_s = 0;
  reg tgl_s_q = 1'b0, ack_r = 1'b0;
  always @(posedge s_clk) begin
    tgl_s <= {tgl_s[0], tgl};
    tgl_s_q <= tgl_s[1];
    if (tgl_s[1] != tgl_s_q) occ_s <= occ_hold;      // occ_hold is stable: ui_clk only changes it after the ack
    ack_r <= tgl_s[1];
  end
  reg [1:0] ack_u = 2'b00;
  always @(posedge ui_clk) ack_u <= {ack_u[0], ack_r};
  assign ack_sync = ack_u[1];
  // registered (timing, T9 r2): one clock of staleness is covered by MARGIN
  reg [RING_LOG2+3:0] depth_r = 0;
  always @(posedge s_clk) depth_r <= {{(RING_LOG2+3-SL-2){1'b0}}, a_depth, 2'b00} + {{(RING_LOG2+4-4){1'b0}}, 4'd0} + occ_s + MARGIN
                       + {{(RING_LOG2+3){1'b0}}, pk_have | b_valid} * 4;
  assign depth_words = depth_r;
endmodule
`default_nettype wire
