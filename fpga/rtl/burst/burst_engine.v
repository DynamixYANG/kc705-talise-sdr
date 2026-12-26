// SPDX-License-Identifier: MIT
// DDR3 burst engine (BURST block): Tx playback and ORx capture from one trigger, waveform upload,
// capture readback. Control and sample ports in the JESD device clock (clk); burst_dma runs in the
// MIG ui_clk with the 512-bit AXI4 port. Bases/lengths are multiples of 64 bytes.
//
//  LOAD      : CTRL.LOAD routes the Tx stream (tx_engine load port) into DDR3 from TX_BASE until
//              CTRL.LOAD_DONE; the tail is zero padded to 64 bytes. LOADED_BYTES = bytes received.
//  ARM       : prefetches the Tx region, then at TRIG_TIME (or at once with MODE.IMMEDIATE) starts
//              playback (TX_LEN x TX_REPEAT, 0 = until ABORT) and capture of ORX_LEN bytes in the
//              same clock cycle. Play underrun / capture overrun count in ERR_COUNT.
//  READBACK  : streams ORX_LEN bytes from ORX_BASE to the ORx stream engine (ORX.SRC = 3).
`timescale 1ns/1ps
`default_nettype none
module burst_engine #(
  parameter AW = 30,
  parameter FIFO_BYTES = 32768,
  parameter PREFILL_WORDS = 1024,
  // ABORT waits for the DDR side to go quiet; past this many clocks (~1 ms at 245.76 MHz) it sets
  // STATUS.ERROR and returns to idle anyway
  parameter ABORT_TIMEOUT = 262144
) (
  input  wire          clk,
  input  wire          rst,
  input  wire [63:0]   time_now,
  // exact DAC time of a play word taken this cycle (time_now is the Tx engine's rounded release time);
  // capture starts at the ORx sample stamped with the first played sample's time
  input  wire [63:0]   play_time,
  // control (clk domain; pulses already synchronized)
  input  wire          arm, abort, load, load_done, readback,
  // CFG channel (dp_core cfg_chan): partial readback and load routed past the Tx engine
  input  wire          cfg_rb_start,      // pulse, with cfg_rb_offset / cfg_rb_len stable
  input  wire          cfg_abort,         // pulse: stops only a CFG readback or CFG load
  input  wire          cfg_load_sel,      // the load stream comes from the CFG channel
  input  wire [31:0]   cfg_rb_offset, cfg_rb_len,
  output reg           rb_cfg = 1'b0,     // the current readback belongs to the CFG channel
  input  wire [2:0]    mode,              // {immediate, capture, play}
  input  wire [31:0]   tx_base, tx_len, tx_repeat, orx_base, orx_len,
  input  wire [63:0]   trig_time,
  output wire [8:0]    status,            // {calib, 3'b0, loading, error, done, running, armed}
  output wire          cap_busy,          // a capture owns the DDR3 write side (armed / running / draining)
  output reg           err_pulse,
  output reg  [31:0]   loaded_bytes,
  // waveform upload from tx_engine
  output wire          load_mode,
  input  wire [127:0]  s_load_tdata,
  input  wire          s_load_tvalid,
  output wire          s_load_tready,
  // playback to the DAC mux
  output wire          play_active,
  output wire [127:0]  m_play_tdata,
  input  wire          m_play_tready,
  // capture from ORx (valid-only)
  input  wire [127:0]  s_cap_data,
  input  wire          s_cap_valid,
  input  wire [63:0]   s_cap_time,        // timestamp of the first sample in s_cap_data
  output reg  [63:0]   cap_time = 64'd0,  // timestamp of the first captured sample (for readback)
  // readback to the ORx engine
  output wire [127:0]  m_rb_tdata,
  output wire          m_rb_tvalid,
  input  wire          m_rb_room,         // packetizer has room for more words
  output wire          rb_active,
  output wire [127:0]  dbg,               // debug words (asynchronous snapshot, read through SYS.DBG_RB0..3)
  input  wire [15:0]   dbg_ext,           // extra flags from the packetizer side
  // MIG
  input  wire          ui_clk,
  input  wire          ui_rst,
  input  wire          calib_done,
  output wire [3:0]    m_axi_awid,   output wire [AW-1:0] m_axi_awaddr, output wire [7:0] m_axi_awlen,
  output wire [2:0]    m_axi_awsize, output wire [1:0] m_axi_awburst, output wire m_axi_awlock,
  output wire [3:0]    m_axi_awcache, output wire [2:0] m_axi_awprot, output wire m_axi_awvalid,
  input  wire          m_axi_awready,
  output wire [511:0]  m_axi_wdata,  output wire [63:0] m_axi_wstrb, output wire m_axi_wlast,
  output wire          m_axi_wvalid, input  wire m_axi_wready,
  input  wire [3:0]    m_axi_bid,    input  wire [1:0] m_axi_bresp, input wire m_axi_bvalid,
  output wire          m_axi_bready,
  output wire [3:0]    m_axi_arid,   output wire [AW-1:0] m_axi_araddr, output wire [7:0] m_axi_arlen,
  output wire [2:0]    m_axi_arsize, output wire [1:0] m_axi_arburst, output wire m_axi_arlock,
  output wire [3:0]    m_axi_arcache, output wire [2:0] m_axi_arprot, output wire m_axi_arvalid,
  input  wire          m_axi_arready,
  input  wire [3:0]    m_axi_rid,    input  wire [511:0] m_axi_rdata, input wire [1:0] m_axi_rresp,
  input  wire          m_axi_rlast,  input  wire m_axi_rvalid, output wire m_axi_rready
);
  localparam FW = $clog2(FIFO_BYTES);
  localparam [2:0] B_IDLE = 3'd0, B_LOAD = 3'd1, B_LOADPAD = 3'd2, B_ARMED = 3'd3, B_RUN = 3'd4,
                   B_DRAIN = 3'd5, B_RB = 3'd6, B_ABORT = 3'd7;
  reg  [2:0]  st;
  reg         done_l, err_l;
  reg  [31:0] cap_words;
  // play / capture progress as down counters with registered non-zero flags (timing: the play ready
  // fans out to the whole read FIFO, so it must not come from a 32-bit compare)
  reg  [31:0] play_left, cap_left;
  reg         play_nz, cap_nz, cap_first;
  // play length = (tx_len / 16) * repeat, pipelined from the static configuration
  // (two registers after the multiply so Vivado can fill the DSP M/P and cascade registers)
  reg  [31:0] pw_a = 32'd0, pw_b = 32'd0, pw_m1 = 32'd0, pw_m2 = 32'd0;
  reg  [31:0] play_words_c = 32'd0, prefill_c = 32'd0, prefill;
  always @(posedge clk) begin
    pw_a         <= tx_len >> 4;
    pw_b         <= (tx_repeat == 0) ? 32'd1 : tx_repeat;
    pw_m1        <= pw_a * pw_b;
    pw_m2        <= pw_m1;
    play_words_c <= pw_m2;
    prefill_c    <= (tx_repeat == 0 || play_words_c > PREFILL_WORDS) ? PREFILL_WORDS : play_words_c;
  end
  reg         play_inf, do_play, do_cap;
  reg  [31:0] wr_expect;
  reg  [1:0]  pad_left;

  // ---------------- commands to the MIG domain ----------------
  // Command pulses leave 3 cycles after the values they refer to, so the quasi-static values have
  // settled in ui_clk before the pulse arrives.
  reg rd_start_d, rd_stop_d, wr_start_d, wr_flush_d;
  reg [11:0] cmd_dly;
  // time_now + 2 (time_now advances by 2 per clock), registered so the trigger compare starts from registers
  reg [63:0] t_next = 64'd0;
  always @(posedge clk) t_next <= time_now + 64'd4;
  always @(posedge clk) cmd_dly <= {cmd_dly[7:0], rd_start_d, rd_stop_d, wr_start_d, wr_flush_d};
  wire rd_start_u, rd_stop_u, wr_start_u, wr_flush_u;
  cdc_pulse u_p0 (.src_clk(clk), .src_pulse(cmd_dly[11]), .dst_clk(ui_clk), .dst_pulse(rd_start_u));
  cdc_pulse u_p1 (.src_clk(clk), .src_pulse(cmd_dly[10]), .dst_clk(ui_clk), .dst_pulse(rd_stop_u));
  cdc_pulse u_p2 (.src_clk(clk), .src_pulse(cmd_dly[9]),  .dst_clk(ui_clk), .dst_pulse(wr_start_u));
  cdc_pulse u_p3 (.src_clk(clk), .src_pulse(cmd_dly[8]),  .dst_clk(ui_clk), .dst_pulse(wr_flush_u));
  reg  [31:0] rd_base_d, rd_len_d, rd_rep_d, wr_base_d;
  wire [31:0] rd_base_u, rd_len_u, rd_rep_u, wr_base_u;
  // R-5: wr_bytes crosses back together with a generation bit that the MIG side copies at wr_start, so DRAIN
  // never accepts the byte count of the previous transfer (a very short upload gets there first)
  reg         wr_gen = 1'b0;
  wire        wr_gen_u, wr_gen_back;
  reg         wr_gen_ack = 1'b0;
  cdc_bits #(.W(129)) u_cfg (.clk(ui_clk), .d({wr_gen, rd_base_d, rd_len_d, rd_rep_d, wr_base_d}),
                             .q({wr_gen_u, rd_base_u, rd_len_u, rd_rep_u, wr_base_u}));
  wire [31:0] wr_bytes_u, wr_bytes;
  wire        rd_busy_u, rd_busy_d, wr_idle_u, wr_idle_d;
  cdc_bits #(.W(1)) u_rbz (.clk(clk), .d(rd_busy_u), .q(rd_busy_d));
  cdc_bits #(.W(1)) u_wiz (.clk(clk), .d(wr_idle_u), .q(wr_idle_d));
  // ARM / READBACK requests are held until the read side is quiet
  reg arm_q, rb_q, load_q;
  reg crb_q = 1'b0;
  reg [31:0] crb_base = 32'd0;
  always @(posedge clk) crb_base <= orx_base + cfg_rb_offset;
  // a CFG abort is an engine abort only while the engine works for the CFG channel
  // registered: it joins the engine's abort term, which is on a long path at 245.76 MHz
  reg cfg_stop = 1'b0;
  always @(posedge clk)
    cfg_stop <= cfg_abort && ((st == B_RB && rb_cfg) || crb_q ||
                              (cfg_load_sel && (load_q || st == B_LOAD || st == B_LOADPAD ||
                                                (st == B_DRAIN && drain_load))));
  wire        calib_d;
  reg wr_start_seen = 1'b0;                  // one clock after wr_start_u, when burst_dma has cleared wr_bytes
  always @(posedge ui_clk) begin
    wr_start_seen <= wr_start_u;
    if (wr_start_seen) wr_gen_ack <= wr_gen_u;
  end
  cdc_snapshot #(.W(33)) u_wb (.src_clk(ui_clk), .d({wr_gen_ack, wr_bytes_u}), .dst_clk(clk),
                               .q({wr_gen_back, wr_bytes}));
  cdc_bits #(.W(1)) u_cal (.clk(clk), .d(calib_done), .q(calib_d));

  // ---------------- FIFOs ----------------
  // The read FIFO is never reset on its own (resetting one side of an async FIFO can replay stale
  // RAM words). Instead it is drained while idle, and a new read waits until the DMA is quiet.
  wire        rd_fifo_rst = rst;
  wire [127:0] rq_tdata;
  wire        rq_tvalid;
  wire        rq_tready;
  wire [FW:0] rq_depth_dev, rq_depth_u;
  wire [511:0] rd_u_tdata;
  wire        rd_u_tvalid;
  axis_async_fifo_adapter #(
    .DEPTH(FIFO_BYTES), .S_DATA_WIDTH(512), .M_DATA_WIDTH(128), .ID_ENABLE(0), .DEST_ENABLE(0),
    .USER_ENABLE(0), .FRAME_FIFO(0), .RAM_PIPELINE(2)
  ) u_rq (
    .s_clk(ui_clk), .s_rst(ui_rst), .s_axis_tdata(rd_u_tdata), .s_axis_tkeep({64{1'b1}}),
    .s_axis_tvalid(rd_u_tvalid), .s_axis_tready(), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(clk), .m_rst(rd_fifo_rst), .m_axis_tdata(rq_tdata), .m_axis_tkeep(), .m_axis_tvalid(rq_tvalid),
    .m_axis_tready(rq_tready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(rq_depth_u), .s_status_depth_commit(), .s_status_overflow(rq_ovf_w), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(rq_depth_dev), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  // Beats of room for the read credit. The FIFO depth does not count the beats in its output pipeline and in the
  // 512->128 adapter (up to ~16 with RAM_PIPELINE 2), so the exact room overstates by that much: a full FIFO then drops beats (board
  // finding T13: READBACK_RX lost 2 beats while a slow sink / DDR contention filled u_rq, DONE never came).
  // RD_MARGIN beats are kept back.
  localparam RD_MARGIN = 24;
  wire [31:0] dbg_rd_u;
  reg  rq_ovf_seen = 1'b0;       // u_rq lost a beat (sticky until reset)
  wire rq_ovf_w;
  always @(posedge ui_clk) if (ui_rst) rq_ovf_seen <= 1'b0; else if (rq_ovf_w) rq_ovf_seen <= 1'b1;
  wire [15:0] rd_room_x = (FIFO_BYTES - rq_depth_u) >> 6;
  wire [15:0] rd_room_u = (rd_room_x > RD_MARGIN) ? (rd_room_x - RD_MARGIN) : 16'd0;

  reg  [127:0] wq_tdata;
  reg          wq_tvalid;
  wire         wq_tready;
  wire [511:0] wr_u_tdata;
  wire         wr_u_tvalid, wr_u_tready;
  wire [FW:0]  wq_depth_u, wq_depth_dev;
  // 128-bit words accepted mod 4: the 128->512 adapter holds a partial 64-byte word until it is full,
  // so an ABORT mid-capture pads it out (else stale words would lead the next capture)
  reg  [1:0]   wq_cnt = 2'd0;
  // axis_async_fifo_adapter_rf: registered full flag (T9 r7: the exact full compare from the pointer synchronizer
  // drove the BRAM write enables at -0.18 ns)
  axis_async_fifo_adapter_rf #(
    .DEPTH(FIFO_BYTES), .S_DATA_WIDTH(128), .M_DATA_WIDTH(512), .ID_ENABLE(0), .DEST_ENABLE(0),
    .USER_ENABLE(0), .FRAME_FIFO(0), .RAM_PIPELINE(2)
  ) u_wq (
    .s_clk(clk), .s_rst(rst), .s_axis_tdata(wq_tdata), .s_axis_tkeep({16{1'b1}}),
    .s_axis_tvalid(wq_tvalid), .s_axis_tready(wq_tready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(ui_clk), .m_rst(ui_rst), .m_axis_tdata(wr_u_tdata), .m_axis_tkeep(), .m_axis_tvalid(wr_u_tvalid),
    .m_axis_tready(wr_u_tready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(wq_depth_dev), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(wq_depth_u), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  wire [15:0] wr_avail_u = wq_depth_u >> 6;

  burst_dma #(.AW(AW), .DW(512), .IDW(4)) u_dma (
    .clk(ui_clk), .rst(ui_rst),
    .rd_start(rd_start_u), .rd_stop(rd_stop_u), .rd_base(rd_base_u), .rd_len(rd_len_u), .rd_repeat(rd_rep_u),
    .rd_busy(), .rd_active(rd_busy_u), .dbg_rd(dbg_rd_u), .rd_room(rd_room_u),
    .wr_start(wr_start_u), .wr_flush(wr_flush_u), .wr_base(wr_base_u), .wr_bytes(wr_bytes_u), .wr_idle(wr_idle_u),
    .m_axis_tdata(rd_u_tdata), .m_axis_tvalid(rd_u_tvalid),
    .s_axis_tdata(wr_u_tdata), .s_axis_tvalid(wr_u_tvalid), .s_axis_tready(wr_u_tready), .s_axis_avail(wr_avail_u),
    .m_axi_awid(m_axi_awid), .m_axi_awaddr(m_axi_awaddr), .m_axi_awlen(m_axi_awlen), .m_axi_awsize(m_axi_awsize),
    .m_axi_awburst(m_axi_awburst), .m_axi_awlock(m_axi_awlock), .m_axi_awcache(m_axi_awcache),
    .m_axi_awprot(m_axi_awprot), .m_axi_awvalid(m_axi_awvalid), .m_axi_awready(m_axi_awready),
    .m_axi_wdata(m_axi_wdata), .m_axi_wstrb(m_axi_wstrb), .m_axi_wlast(m_axi_wlast), .m_axi_wvalid(m_axi_wvalid),
    .m_axi_wready(m_axi_wready), .m_axi_bid(m_axi_bid), .m_axi_bresp(m_axi_bresp), .m_axi_bvalid(m_axi_bvalid),
    .m_axi_bready(m_axi_bready), .m_axi_arid(m_axi_arid), .m_axi_araddr(m_axi_araddr), .m_axi_arlen(m_axi_arlen),
    .m_axi_arsize(m_axi_arsize), .m_axi_arburst(m_axi_arburst), .m_axi_arlock(m_axi_arlock),
    .m_axi_arcache(m_axi_arcache), .m_axi_arprot(m_axi_arprot), .m_axi_arvalid(m_axi_arvalid),
    .m_axi_arready(m_axi_arready), .m_axi_rid(m_axi_rid), .m_axi_rdata(m_axi_rdata), .m_axi_rresp(m_axi_rresp),
    .m_axi_rlast(m_axi_rlast), .m_axi_rvalid(m_axi_rvalid), .m_axi_rready(m_axi_rready));

  // ---------------- device-clock control ----------------
  assign load_mode     = (st == B_LOAD);
  assign s_load_tready = (st == B_LOAD) && wq_tready;
  // timing: (st == B_RUN) && do_play && (play_inf || play_nz), kept as a flag (set on entering B_RUN,
  // cleared with the last play word or on leaving B_RUN): it fans out to the read FIFO and the DAC muxes
  reg    play_on = 1'b0;
  assign play_active   = play_on;
  // flags for "the next take is the last one", so the B_RUN / B_RB end tests are not 32-bit compares
  reg    play_last = 1'b0, cap_last = 1'b0, rb_last = 1'b0, rb_nz = 1'b0;
  reg    [31:0] rb_left = 32'd0;
  reg    rq_idle = 1'b1;                       // read FIFO is drained: B_IDLE / B_ABORT, one clock late
  always @(posedge clk) rq_idle <= (st == B_IDLE) || (st == B_ABORT);
  reg    drain_ok = 1'b0;                      // B_DRAIN: all bytes written (registered compare)
  reg    abort_to = 1'b0;                      // B_ABORT: ABORT_TIMEOUT reached (registered compare)
  reg    t_hit = 1'b0;                         // same value as (t_next >= trig_time)
  wire   play_take     = play_active && m_play_tready;
  assign rq_tready     = play_take ? 1'b1 : ((st == B_RB) && m_rb_room) || rq_idle;          // drain
  reg    rq_tvalid_q = 1'b0;                   // timing: quiet is judged on a registered copy (quiet_cnt needs 31 clocks)
  always @(posedge clk) rq_tvalid_q <= rq_tvalid;
  wire   rd_quiet      = !rd_busy_d && !rq_tvalid_q && (cmd_dly == 12'd0);
  // the write side: DMA idle and the write FIFO empty on the device side (its depth lags a few clocks,
  // so idle must hold for a while: see quiet_cnt)
  wire   wr_quiet      = wr_idle_d && !wq_tvalid && (wq_depth_dev == 0) && (cmd_dly == 12'd0);
  reg  [4:0]  quiet_cnt = 5'd0;              // clocks rd_quiet && wr_quiet have held
  reg  [19:0] abort_cnt;
  always @(posedge clk) quiet_cnt <= rst ? 5'd0 : (rd_quiet && wr_quiet) ? (quiet_cnt == 5'd31 ? 5'd31 : quiet_cnt + 5'd1) : 5'd0;
  wire   all_quiet     = (quiet_cnt == 5'd31);
  assign m_play_tdata  = (play_take && rq_tvalid) ? rq_tdata : 128'd0;
  assign rb_active     = (st == B_RB);
  assign dbg = {dbg_ext, 7'd0, st, rb_last, rb_nz, rd_busy_d, rq_tvalid, m_rb_room, rq_ovf_seen,
                dbg_rd_u,
                {{(16-FW-1){1'b0}}, rq_depth_u}, {{(16-FW-1){1'b0}}, rq_depth_dev},
                rb_left};
  assign m_rb_tdata    = rq_tdata;
  assign m_rb_tvalid   = (st == B_RB) && m_rb_room && rq_tvalid;
  reg         cap_wait;   // play + capture: capture waits for the first play take (it sets cap_t0)
  // timing: the capture source and its 64-bit "stamped at or after the start" compare are registered first
  // (the compare used to run from the tap's registers into the write-FIFO data in one clock)
  reg         t0_set = 1'b0;                 // cap_t0 was already valid in the previous clock
  reg         cq_valid = 1'b0, cq_hit = 1'b0;
  reg  [127:0] cq_data;
  reg  [63:0] cq_time;
  wire   cap_on        = (st == B_RUN) && do_cap && cap_nz && !cap_wait && t0_set;
  // ORx words reach the engine later than the time base (which is the DAC time of play data taken
  // now), so capture starts at the first word stamped at or after the RUN start time.
  reg  [63:0] cap_t0;
  wire   cap_take      = cap_on && cq_valid && cq_hit;
  always @(posedge clk) begin
    t0_set   <= (st == B_RUN) && !cap_wait;
    cq_valid <= s_cap_valid;
    cq_hit   <= (s_cap_time >= cap_t0);
    cq_data  <= s_cap_data;
    cq_time  <= s_cap_time;
  end
  wire [31:0] rq_words = rq_depth_dev >> 4;
  // prefetch level reached, registered (timing: the FIFO depth is a long path); the FIFO only fills
  // while ARMED, so a one-clock-old flag only delays the start. armed_dly skips the first clocks of
  // ARMED, while the flag still refers to the previous prefill value.
  reg         pre_ok = 1'b0;
  reg  [2:0]  armed_dly = 3'd0;
  always @(posedge clk)
    pre_ok <= (rq_words >= prefill) || (rq_tvalid && rq_words + 32'd16 >= prefill);

  reg drain_load;                     // B_DRAIN after an upload (reported as LOADING, not RUNNING)
  assign cap_busy = do_cap && (st == B_ARMED || st == B_RUN || (st == B_DRAIN && !drain_load));
  assign status = {calib_d, 3'd0, (st == B_LOAD || st == B_LOADPAD || (st == B_DRAIN && drain_load)), err_l,
                   done_l, (st == B_RUN || (st == B_DRAIN && !drain_load)), (st == B_ARMED || arm_q)};

  always @(posedge clk)
    if (rst) wq_cnt <= 2'd0; else if (wq_tvalid && wq_tready) wq_cnt <= wq_cnt + 2'd1;

  always @(posedge clk) begin
    rd_start_d <= 0; rd_stop_d <= 0; wr_start_d <= 0; wr_flush_d <= 0;
    drain_ok   <= (st == B_DRAIN) && wr_gen_back == wr_gen && wr_bytes >= wr_expect;
    abort_to   <= (st == B_ABORT) && abort_cnt >= ABORT_TIMEOUT - 2;
    t_hit      <= (time_now + 64'd4) >= trig_time;
    err_pulse  <= 0;
    wq_tvalid  <= 0;
    if (wr_start_d) wr_gen <= ~wr_gen;       // settles in ui_clk long before the delayed wr_start pulse
    if (rst) begin
      st <= B_IDLE; done_l <= 0; err_l <= 0; loaded_bytes <= 0; arm_q <= 0; rb_q <= 0; load_q <= 0;
      crb_q <= 0; rb_cfg <= 0; play_on <= 0;
    end else begin
      if (arm) begin arm_q <= 1; done_l <= 0; end        // DONE refers to the latest command
      if (readback) begin rb_q <= 1; done_l <= 0; end
      if (load && (st == B_IDLE || st == B_ABORT)) load_q <= 1;   // run once the DMA is quiet
      if (cfg_rb_start) crb_q <= 1;
      // capture words / load words into the write FIFO (one register stage)
      if (st == B_LOAD && s_load_tvalid && wq_tready) begin
        wq_tdata <= s_load_tdata; wq_tvalid <= 1; loaded_bytes <= loaded_bytes + 16;
      end
      if (cap_take) begin
        if (cap_first) cap_time <= cq_time;
        cap_first <= 1'b0;
        cap_left <= cap_left - 32'd1;
        cap_nz   <= (cap_left != 32'd1);
        cap_last <= (cap_left == 32'd2);
        wq_tdata <= cq_data; wq_tvalid <= 1;
        if (!wq_tready) begin err_pulse <= 1; err_l <= 1; end
      end
      if (play_take && cap_wait) begin
        cap_t0   <= play_time;
        cap_wait <= 1'b0;
      end
      if (play_take) begin
        play_left <= play_left - 32'd1;
        play_nz   <= (play_left != 32'd1);
        play_last <= (play_left == 32'd2);
        if (!play_inf && play_last) play_on <= 1'b0;
        if (!rq_tvalid) begin err_pulse <= 1; err_l <= 1; end
      end
      if (abort || cfg_stop) begin
        // R1: stop both DMA engines and wait in B_ABORT until the read data in flight is dropped and the
        // write FIFO is flushed; only then can a new command reuse the DMA (see burst_dma)
        arm_q <= 0; rb_q <= 0; load_q <= 0; crb_q <= 0;
        rd_stop_d <= 1;
        wr_flush_d <= 1;
        abort_cnt <= 20'd0;
        abort_to <= 1'b0;
        play_on <= 1'b0;
        st <= B_ABORT;
      end else case (st)
        B_ABORT: begin
          // pad a partial 64-byte write word (the DMA is still flushing, w_flushing is sticky)
          if (!wq_tvalid && wq_cnt != 2'd0 && wq_tready) begin wq_tdata <= 128'd0; wq_tvalid <= 1; end
          abort_cnt <= abort_cnt + 20'd1;
          if (all_quiet && wq_cnt == 2'd0 && !wq_tvalid) begin
            st <= B_IDLE;
          end else if (abort_to) begin
            err_pulse <= 1; err_l <= 1;
            st <= B_IDLE;
          end
        end
        B_IDLE: begin
          if (load_q && all_quiet) begin
            load_q <= 0;
            st <= B_LOAD; loaded_bytes <= 0; done_l <= 0;
            wr_base_d <= tx_base; wr_start_d <= 1;
          end else if ((arm || arm_q) && all_quiet) begin
            arm_q <= 0;
            done_l <= 0; err_l <= 0;
            do_play <= mode[0]; do_cap <= mode[1];
            play_inf <= (tx_repeat == 0);
            cap_words <= orx_len >> 4; cap_left <= orx_len >> 4; cap_nz <= ((orx_len >> 4) != 0);
            cap_last <= ((orx_len >> 4) == 32'd1);
            cap_first <= 1'b1;
            rd_base_d <= tx_base; rd_len_d <= tx_len; rd_rep_d <= tx_repeat;
            wr_base_d <= orx_base;
            wr_expect <= {orx_len[31:4], 4'd0};    // capture: bytes B_DRAIN waits for
            if (mode[0]) rd_start_d <= 1;
            if (mode[1]) wr_start_d <= 1;
            prefill <= prefill_c;
            armed_dly <= 3'd7;   // > the play-length pipeline depth
            st <= B_ARMED;
          end else if ((readback || rb_q) && all_quiet) begin
            rb_q <= 0;
            done_l <= 0;
            rd_base_d <= orx_base; rd_len_d <= orx_len; rd_rep_d <= 32'd1;
            rd_start_d <= 1;
            rb_left <= orx_len >> 4; rb_nz <= ((orx_len >> 4) != 0); rb_last <= ((orx_len >> 4) == 32'd1);
            cap_words <= orx_len >> 4;
            rb_cfg <= 0;
            st <= B_RB;
          end else if (crb_q && all_quiet) begin
            crb_q <= 0;
            rd_base_d <= crb_base; rd_len_d <= cfg_rb_len; rd_rep_d <= 32'd1;
            rd_start_d <= 1;
            rb_left <= cfg_rb_len >> 4; rb_nz <= ((cfg_rb_len >> 4) != 0); rb_last <= ((cfg_rb_len >> 4) == 32'd1);
            cap_words <= cfg_rb_len >> 4;
            rb_cfg <= 1;
            st <= B_RB;
          end
        end
        B_LOAD: if (load_done) begin
          pad_left <= 2'd0 - loaded_bytes[5:4];      // zero words to reach 64 bytes
          st <= B_LOADPAD;
        end
        B_LOADPAD: begin
          if (pad_left != 0) begin
            if (wq_tready) begin wq_tdata <= 128'd0; wq_tvalid <= 1; pad_left <= pad_left - 1; end
          end else begin
            wr_flush_d <= 1;
            wr_expect  <= (loaded_bytes + 32'd63) & ~32'd63;
            drain_load <= 1'b1;
            st <= B_DRAIN;
          end
        end
        B_ARMED: begin
          // the pipelined play length settles while the prefetch is on its way (many clocks)
          play_left <= play_words_c; play_nz <= (play_words_c != 0); prefill <= prefill_c;
          play_last <= (play_words_c == 32'd1);
          // wait for prefetch, then for the trigger time (the first RUN cycle has time_now == trig)
          // (FIFO depth excludes up to 16 words held in its output registers and width adapter)
          if (armed_dly != 3'd0) armed_dly <= armed_dly - 3'd1;
          if (armed_dly == 3'd0 && (!do_play || pre_ok) &&
              (mode[2] || t_hit)) begin
            st <= B_RUN;
            play_on <= do_play && (play_inf || play_words_c != 0);
            cap_t0 <= t_next;
            cap_wait <= do_play;
          end
        end
        B_RUN: begin
          // both finish with this clock's word (or already have)
          if ((!do_play || (!play_inf && !(play_take ? !play_last : play_nz))) &&
              (!do_cap || !(cap_take ? !cap_last : cap_nz))) begin
            play_on <= 1'b0;
            if (do_cap) begin
              wr_flush_d <= 1;
              drain_load <= 1'b0;
              st <= B_DRAIN;
            end else begin
              done_l <= 1;
              st <= B_IDLE;
            end
          end
        end
        B_DRAIN: if (drain_ok) begin
          done_l <= 1;
          st <= B_IDLE;
        end
        B_RB: begin
          if (m_rb_tvalid) begin
            rb_left <= rb_left - 32'd1;
            rb_nz   <= (rb_left != 32'd1);
            rb_last <= (rb_left == 32'd2);
          end
          if (!rb_nz || (m_rb_tvalid && rb_last)) begin done_l <= 1; st <= B_IDLE; end
        end
        default: st <= B_IDLE;
      endcase
    end
  end
endmodule
`default_nettype wire
