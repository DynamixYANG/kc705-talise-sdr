// SPDX-License-Identifier: MIT
// DDR3 ring buffer controller (T9), ui_clk, 512-bit AXI4 master.
// Write side: beat stream in (w_*), collected in a beat FIFO, written to the ring in bursts of up to 4 KB (never
//   across a 4 KB boundary). A burst starts when a full burst is available, or when nothing was pushed for
//   IDLE_T clocks (flush of what is there). A flushed burst may end with a partial beat (w_part/w_cnt on its
//   last beat): the burst's exact word count goes into a descriptor FIFO when its B response arrives.
// Read side: one committed burst at a time: AR for the descriptor's beats, data into an output beat FIFO with
//   a per-beat valid-word count (4, except the last beat of a burst), so a downsizer outputs only real words.
// The ring is RING_BEATS (power of two) 64-byte beats at byte offset `base` (64 B aligned, ring aligned to 4 KB).
`timescale 1ns/1ps
`default_nettype none
module ddr_ring #(
  parameter AW         = 30,
  parameter RING_LOG2  = 20,          // ring size in beats (2^20 x 64 B = 64 MiB)
  parameter IDLE_T     = 64,
  parameter WF_LOG2    = 7,           // write beat FIFO 128 beats
  parameter RF_LOG2    = 7,           // read beat FIFO 128 beats
  parameter DQ_LOG2    = 6            // committed-burst descriptors (block RAM); the writer stops when they are used up
) (
  input  wire              clk,
  input  wire              rst,        // hard reset (MIG reset): only with no AXI burst open
  input  wire              flush,      // level: finish the open bursts, then empty the ring (restart of a stream)
  input  wire [AW-1:0]     base,
  // write stream
  input  wire [511:0]      w_data,
  input  wire              w_valid,
  output wire              w_ready,
  input  wire              w_part,     // partial beat (only valid on the last beat before an idle gap)
  input  wire [1:0]        w_cnt,      // valid words - 1 when w_part
  // read stream
  output wire [511:0]      r_data,
  output wire              r_valid,
  input  wire              r_ready,
  output wire [2:0]        r_nw,       // valid 128-bit words in this beat, 1..4
  // status
  output wire [RING_LOG2:0] used_beats, // beats in the write FIFO + in the ring (not yet read back)
  output wire              all_idle,   // nothing buffered, no burst open (both FIFOs and the descriptor queue empty)
  output wire              flushed,    // the clear cycle of a flush (one clock per flush cycle)
  output reg  [31:0]       bursts_w,
  output reg               ring_full_seen,
  // AXI4 master
  output reg  [AW-1:0]     m_awaddr, output reg [7:0] m_awlen, output reg m_awvalid, input wire m_awready,
  output wire [511:0]      m_wdata,  output wire m_wlast, output wire m_wvalid, input wire m_wready,
  input  wire              m_bvalid, output wire m_bready,
  output reg  [AW-1:0]     m_araddr, output reg [7:0] m_arlen, output reg m_arvalid, input wire m_arready,
  input  wire [511:0]      m_rdata,  input wire m_rlast, input wire m_rvalid, output wire m_rready
);
  localparam WFD = 1 << WF_LOG2, RFD = 1 << RF_LOG2;
  localparam [2:0] WS_IDLE = 0, WS_AW = 1, WS_W = 2, WS_B = 3;
  localparam [1:0] RS_IDLE = 0, RS_AR = 1, RS_R = 2;
  reg [1:0]  rst_s = RS_IDLE;
  localparam [RING_LOG2:0] RING = 1 << RING_LOG2;
  // flush: no new bursts; once the open ones are done, all pointers restart
  wire idle_both = (ws == WS_IDLE) && (rst_s == RS_IDLE) && !m_awvalid && !m_arvalid;
  assign flushed = flush && idle_both;
  wire rst_i = rst || (flush && idle_both);
  assign m_bready = 1'b1;
  assign m_rready = 1'b1;           // the read FIFO is reserved per burst: never back-pressures

  // ------------------------------------------------------------------ write beat FIFO
  reg [514:0] wf [0:WFD-1];
  reg [WF_LOG2:0] wf_wp = 0, wf_rp = 0;
  wire [WF_LOG2:0] wf_cnt = wf_wp - wf_rp;
  assign w_ready = (wf_cnt < WFD - 8) && (pq_cnt < 5'd12) && !flush;
  wire w_push = w_valid && w_ready;
  // partial beats: position (write pointer at push) and valid-word count, in push order. A burst always ends at a
  // partial beat, so the stream may continue right after one.
  reg [WF_LOG2:0] pq_pos [0:15];
  reg [1:0]       pq_cn  [0:15];
  reg [4:0] pq_wp = 0, pq_rp = 0;
  wire [4:0] pq_cnt = pq_wp - pq_rp;
  wire       pq_pop;
  reg [15:0] idle = 16'd0;
  always @(posedge clk) begin
    if (rst_i) begin wf_wp <= 0; idle <= 0; pq_wp <= 0; end
    else begin
      if (w_push) begin
        wf[wf_wp[WF_LOG2-1:0]] <= {w_cnt, w_part, w_data};
        wf_wp <= wf_wp + 1'b1;
        idle <= 0;
        if (w_part) begin pq_pos[pq_wp[3:0]] <= wf_wp; pq_cn[pq_wp[3:0]] <= w_cnt; pq_wp <= pq_wp + 1'b1; end
      end else if (idle != 16'hFFFF) idle <= idle + 1'b1;
    end
    if (!rst_i && pq_pop) pq_rp <= pq_rp + 1'b1;
    if (rst_i) pq_rp <= 0;
  end

  // ------------------------------------------------------------------ ring bookkeeping
  reg [RING_LOG2:0] wr_tot = 0, rd_tot = 0;   // beats committed (B response) / freed by the reader
  wire [RING_LOG2:0] issued = wr_tot - rd_tot;
  reg [RING_LOG2:0] inflight_w = 0; // beats of the burst being written
  reg [RING_LOG2-1:0] waddr = 0, raddr = 0;   // beat index in the ring
  assign used_beats = {{(RING_LOG2-WF_LOG2){1'b0}}, wf_cnt} + issued + inflight_w;

  // ------------------------------------------------------------------ descriptor FIFO (committed bursts)
  // One descriptor (exact word count) per committed burst, in a RAM with a registered read. A full 4 KB burst is 64
  // beats, so 2^DQ_LOG2 descriptors hold 2^DQ_LOG2 x 4 KB of ring; the writer waits when they run out (T9 board
  // finding: 64 entries overflowed as soon as the host read slower than the readback, 256 KB were enough).
  localparam DQD = 1 << DQ_LOG2;
  reg [8:0] dq [0:DQD-1];
  reg [DQ_LOG2:0] dq_wp = 0, dq_rp = 0;
  reg [DQ_LOG2:0] dq_wp_d1 = 0, dq_wp_d2 = 0;   // the reader sees an entry two clocks after its write
  wire [DQ_LOG2:0] dq_cnt = dq_wp_d2 - dq_rp;
  wire [DQ_LOG2:0] dq_used = dq_wp - dq_rp;
  reg  [8:0] dq_q = 9'd0;
  reg        dq_hold = 1'b0;                    // dq_q is stale for a clock after dq_rp moved
  always @(posedge clk) dq_q <= dq[dq_rp[DQ_LOG2-1:0]];
  always @(posedge clk) begin
    if (rst_i) begin dq_wp_d1 <= 0; dq_wp_d2 <= 0; end
    else begin dq_wp_d1 <= dq_wp; dq_wp_d2 <= dq_wp_d1; end
  end

  // ------------------------------------------------------------------ writer
  reg [2:0]  ws = WS_IDLE;
  reg [7:0]  w_len = 0, w_left = 0;
  reg [8:0]  w_words = 0;
  // The burst decision is pipelined (timing, T9 build): stage 1 registers the raw counts, stage 2 the compares. Both
  // lag by a clock, so a decision is taken only `settle` clocks after anything it depends on changed (end of a burst,
  // reset / flush); counts only grow while idle, so a stale value only makes a burst smaller or later.
  reg [WF_LOG2:0] avail1 = 0, prel1 = 0;
  reg [6:0] bnd1 = 7'd64;
  reg       havep1 = 1'b0, idleok1 = 1'b0, space1 = 1'b0;
  reg [1:0] pcn1 = 2'd0;
  wire [RING_LOG2:0] free_beats = RING - issued - inflight_w;
  always @(posedge clk) begin
    avail1  <= wf_cnt;
    bnd1    <= 7'd64 - {1'b0, waddr[5:0]};
    havep1  <= (pq_cnt != 0);
    prel1   <= pq_pos[pq_rp[3:0]] - wf_rp + 1'b1;       // beats up to and including the first partial
    pcn1    <= pq_cn[pq_rp[3:0]];
    idleok1 <= (idle >= IDLE_T);
    space1  <= (free_beats >= 64) && (dq_used < DQD - 2);
  end
  reg [6:0] maxb = 7'd0;
  reg       p_in = 1'b0, full_burst = 1'b0, flush_burst = 1'b0, space_ok = 1'b0;
  reg [1:0] pcn2 = 2'd0;
  wire      full1 = (avail1 >= {1'b0, bnd1});
  wire [6:0] maxb01 = full1 ? bnd1 : avail1[6:0];
  wire      pin1 = havep1 && (prel1 <= {1'b0, maxb01});
  always @(posedge clk) begin
    full_burst  <= full1;
    flush_burst <= (avail1 != 0) && idleok1;
    p_in        <= pin1;
    maxb        <= pin1 ? prel1[6:0] : maxb01;
    pcn2        <= pcn1;
    space_ok    <= space1;
  end
  reg [1:0] settle = 2'd3;
  always @(posedge clk) begin
    if (rst_i) settle <= 2'd3;
    else if (ws == WS_B && m_bvalid) settle <= 2'd3;
    else if (settle != 0) settle <= settle - 1'b1;
  end
  wire go = (settle == 0) && (full_burst || flush_burst || p_in);
  assign pq_pop = (ws == WS_IDLE) && go && space_ok && p_in && !flush && !rst;
  assign m_wvalid = (ws == WS_W) && (w_left != 0);
  assign m_wdata  = wf[wf_rp[WF_LOG2-1:0]][511:0];
  assign m_wlast  = (w_left == 8'd1);
  always @(posedge clk) begin
    if (rst_i) begin
      ws <= WS_IDLE; m_awvalid <= 0; wf_rp <= 0; wr_tot <= 0; inflight_w <= 0; waddr <= 0; dq_wp <= 0;
      bursts_w <= 0; ring_full_seen <= 0;
    end else begin
      case (ws)
        WS_IDLE: if (go && space_ok && !flush) begin
          w_len <= maxb - 1'b1; w_left <= maxb;
          m_awaddr <= base + {waddr, 6'd0}; m_awlen <= maxb - 1'b1; m_awvalid <= 1'b1;
          // exact words: the last beat is partial only when the whole FIFO content is the burst
          w_words <= p_in ? {maxb, 2'b00} - 9'd3 + {7'd0, pcn2} : {maxb, 2'b00};
          inflight_w <= maxb;
          ws <= WS_AW;
        end else if (go && !space_ok) ring_full_seen <= 1'b1;
        WS_AW: if (m_awready) begin m_awvalid <= 1'b0; ws <= WS_W; end
        WS_W: if (m_wvalid && m_wready) begin
          wf_rp <= wf_rp + 1'b1; w_left <= w_left - 1'b1;
          if (w_left == 8'd1) ws <= WS_B;
        end
        WS_B: if (m_bvalid) begin
          dq[dq_wp[DQ_LOG2-1:0]] <= w_words; dq_wp <= dq_wp + 1'b1;
          wr_tot <= wr_tot + inflight_w; inflight_w <= 0;
          waddr <= waddr + w_len + 1'b1; bursts_w <= bursts_w + 1'b1;
          ws <= WS_IDLE;
        end
        default: ws <= WS_IDLE;
      endcase
    end
  end

  // ------------------------------------------------------------------ read beat FIFO
  reg [514:0] rf [0:RFD-1];
  reg [RF_LOG2:0] rf_wp = 0, rf_rp = 0;
  wire [RF_LOG2:0] rf_cnt = rf_wp - rf_rp;
  reg [7:0]  r_beats = 0, r_idx = 0;
  reg [2:0]  r_lastnw = 3'd4;
  wire [8:0] d_words = dq_q;
  wire [7:0] d_beats = d_words[8:2] + (d_words[1:0] != 0);
  wire [2:0] d_lastnw = (d_words[1:0] == 0) ? 3'd4 : {1'b0, d_words[1:0]};
  always @(posedge clk) begin
    if (rst_i) begin rst_s <= RS_IDLE; m_arvalid <= 0; dq_rp <= 0; rf_wp <= 0; raddr <= 0; rd_tot <= 0; dq_hold <= 1'b0; end
    else begin
      dq_hold <= 1'b0;
      case (rst_s)
        RS_IDLE: if (!flush && !dq_hold && dq_cnt != 0 && (rf_cnt + d_beats <= RFD - 2)) begin
          r_beats <= d_beats; r_idx <= 0; r_lastnw <= d_lastnw;
          m_araddr <= base + {raddr, 6'd0}; m_arlen <= d_beats - 1'b1; m_arvalid <= 1'b1;
          rst_s <= RS_AR;
        end
        RS_AR: if (m_arready) begin m_arvalid <= 1'b0; rst_s <= RS_R; end
        RS_R: if (m_rvalid) begin
          rf[rf_wp[RF_LOG2-1:0]] <= {((r_idx == r_beats - 1'b1) ? r_lastnw : 3'd4), m_rdata};
          rf_wp <= rf_wp + 1'b1; r_idx <= r_idx + 1'b1;
          if (m_rlast) begin
            raddr <= raddr + r_beats; dq_rp <= dq_rp + 1'b1; dq_hold <= 1'b1; rd_tot <= rd_tot + r_beats;
            rst_s <= RS_IDLE;
          end
        end
        default: rst_s <= RS_IDLE;
      endcase
    end
  end
  // output: registered FWFT-ish stage
  reg        ov = 1'b0;
  reg [514:0] od;
  always @(posedge clk) begin
    if (rst_i) begin rf_rp <= 0; ov <= 1'b0; end
    else if (!ov || r_ready) begin
      if (rf_cnt != 0) begin od <= rf[rf_rp[RF_LOG2-1:0]]; rf_rp <= rf_rp + 1'b1; ov <= 1'b1; end
      else ov <= 1'b0;
    end
  end
  assign r_valid = ov;
  assign r_data  = od[511:0];
  assign r_nw    = od[514:512];
  assign all_idle = (wf_wp == wf_rp) && (dq_wp == dq_rp) && (rf_wp == rf_rp) && !ov && idle_both && !m_wvalid;
endmodule
`default_nettype wire
