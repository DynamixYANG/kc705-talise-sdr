// SPDX-License-Identifier: MIT
// KC705 host-visible register file, 0x0000-0xFFFF of the map in docs/regmap/regmap.yaml.
// One AXI-Lite slave on the 250 MHz packet clock; the AXI interconnect in the block design gives
// the XDMA BAR, the UDP control port and the MicroBlaze the same view.
// Everything here is in pkt_clk; the core does the CDC to the device clock.
`timescale 1ns/1ps
`default_nettype none
`include "kc705_regmap.vh"
module kc705_regs #(
  parameter [31:0] FPGA_VERSION = 32'h00_01_0000,
  parameter [31:0] GIT_HASH     = 32'h0000_0000,
  parameter [31:0] BUILD_TIME   = 32'h0000_0000,
  parameter [31:0] CAPS         = 32'h0000_12DF,   // 1 ORx (ADRV9008-2: one ORx path), 2 Tx, DBG|RESAMP|TDD|SC12|DDR3|SFP|PCIE
  parameter [31:0] DDR_SIZE     = 32'h3C00_0000,   // 960 MB for Tx + ORx regions
  parameter [31:0] TX_FIFO_BYTES = 32'd262144,
  parameter [31:0] FEATURES     = 32'h0000_0000,   // SYS.FEATURES: set a bit only once the feature is verified
  parameter [31:0] PKT_CLK_HZ   = 32'd200000000,
  parameter [31:0] LB_A_LAT     = 32'd16,          // DBG loopback A latency at LB_DELAY 0, ticks (cocotb)
  parameter        HAS_CFG      = 1,               // CFG block (0xC000) present
  parameter        HAS_E1G      = 1,               // E1G block (0xD000) present
  parameter [47:0] E1G_MAC      = 48'h02_0A_35_07_05_02
) (
  input  wire        clk,
  input  wire        rst,
  // AXI-Lite slave (16-bit byte address)
  input  wire [15:0] s_axil_awaddr,
  input  wire        s_axil_awvalid,
  output reg         s_axil_awready,
  input  wire [31:0] s_axil_wdata,
  input  wire [3:0]  s_axil_wstrb,
  input  wire        s_axil_wvalid,
  output reg         s_axil_wready,
  output reg  [1:0]  s_axil_bresp,
  output reg         s_axil_bvalid,
  input  wire        s_axil_bready,
  input  wire [15:0] s_axil_araddr,
  input  wire        s_axil_arvalid,
  output reg         s_axil_arready,
  output reg  [31:0] s_axil_rdata,
  output reg  [1:0]  s_axil_rresp,
  output reg         s_axil_rvalid,
  input  wire        s_axil_rready,
  // SYS
  input  wire [56:0] dna,
  output reg  [31:0] sample_rate,
  // XPORT
  output reg  [1:0]  xport_sel,
  input  wire [1:0]  xport_active,
  input  wire        pcie_up,
  input  wire        sfp_up,
  output reg  [47:0] mac_addr,
  output reg  [31:0] ip_addr,
  output reg  [31:0] netmask,
  output reg  [31:0] host_ip,
  output reg  [15:0] host_rx_port,
  output reg  [15:0] host_tx_port,
  output reg  [31:0] credit_interval,
  output reg  [31:0] udp_payload,
  input  wire        udp_rx_pkt,      // pulses (pkt_clk)
  input  wire        udp_tx_pkt,
  input  wire        udp_drop,
  // TIME
  input  wire [63:0] time_now,        // snapshot
  output reg  [63:0] time_set,
  output reg         time_set_now,    // pulse
  output reg         time_set_pps,    // pulse
  output reg  [1:0]  pps_src,
  input  wire [31:0] pps_count,
  input  wire [63:0] pps_last,
  // TX
  output reg         tx_enable,
  output reg         tx_flush,        // pulse
  output reg  [1:0]  tx_chan_mask,
  output reg         tx_sc12,
  input  wire        tx_running,
  input  wire        tx_in_burst,
  input  wire [31:0] tx_underflows,   // free-running counts (from the device domain)
  input  wire [31:0] tx_late,
  input  wire [31:0] tx_eob_acks,
  input  wire        tx_seqerr,       // pulse
  input  wire [31:0] tx_fifo_level,
  input  wire [31:0] tx_last_seq,
  // ORX
  output reg         orx_enable,
  output reg         orx_flush,       // pulse
  output reg         orx_timed,
  output reg  [1:0]  orx_chan_mask,
  output reg         orx_sc12,
  input  wire        orx_running,
  input  wire        orx_done,
  input  wire [31:0] orx_overflows,   // free-running count
  output reg  [31:0] orx_pkt_bytes,
  output reg  [63:0] orx_start_time,
  output reg  [63:0] orx_num_samps,
  input  wire [31:0] orx_fifo_level,
  input  wire [31:0] orx_lost_samps,  // free-running count
  input  wire [31:0] c2h_level,       // bytes in the PCIe C2H FIFO
  input  wire [31:0] pcie_link,       // SYS.PCIE_LINK / PCIE_EVENTS (pcie_link_mon)
  input  wire [31:0] pcie_events,
  input  wire [127:0] dbg_rb,        // SYS.DBG_RB0..3: readback / RX-lane debug words (asynchronous snapshot)
  output reg  [2:0]  orx_src,
  output reg  [1:0]  tx_interp,       // TX.INTERP.LOG2
  output reg  [1:0]  tx_src_sel,      // TX.SRC_SEL.DDR
  output reg  [1:0]  orx_decim,       // ORX.DECIM.LOG2
  output reg         orx_mode,        // ORX.MODE: 0 ORx, 1 Rx1 / Rx2
  output reg  [3:0]  orx_input,       // ORX.INPUT: ORx input the firmware selected (header v2 word1[31:28])
  // BURST
  output reg         burst_arm,       // pulses
  output reg         burst_abort,
  output reg         burst_load,
  output reg         burst_load_done,
  output reg         burst_readback,
  output reg         burst_arm_rx,    // pulses: RX lane (FEATURES[12])
  output reg         burst_abort_rx,
  output reg         burst_readback_rx,
  output reg  [2:0]  burst_mode,
  output reg  [31:0] burst_tx_base,
  output reg  [31:0] burst_tx_len,
  output reg  [31:0] burst_tx_repeat,
  output reg  [31:0] burst_orx_base,
  output reg  [31:0] burst_orx_len,
  output reg  [63:0] burst_trig_time,
  input  wire [8:0]  burst_status,    // {calib, 3'b0, loading, error, done, running, armed}
  input  wire [31:0] burst_errors,    // free-running count
  input  wire [31:0] burst_loaded_bytes,
  input  wire [8:0]  burst_rx_status,
  input  wire [31:0] burst_rx_errors,
  // TDD
  output reg  [1:0]  tdd_ctrl,
  output reg  [31:0] tdd_frame_len,
  output reg  [31:0] tdd_tx_on, tdd_tx_off, tdd_orx_on, tdd_orx_off,
  output reg  [31:0] tdd_pa_on, tdd_pa_off, tdd_lna_on, tdd_lna_off,
  output reg  [31:0] tdd_gpio_out,
  output reg  [31:0] tdd_gpio_pol,
  output reg  [31:0] tdd_rx1_on, tdd_rx1_off, tdd_rx2_on, tdd_rx2_off,
  output reg         tdd_rx_gate,
  // MBOX
  output reg         mbox_irq,        // pulse on DOORBELL write
  // PANEL
  output reg  [1:0]  panel_ctrl,      // {LCD_FW, LED_FW}
  output reg         panel_err_clr,   // pulse on ERRORS write
  input  wire [6:0]  panel_errors,
  input  wire [31:0] panel_tx_rate,
  input  wire [31:0] panel_orx_rate,
  input  wire [7:0]  panel_leds,
  // DBG (present when CAPS.DBG; otherwise the block reads 0)
  output reg  [15:0] dbg_cap_ctrl,
  input  wire [9:0]  dbg_cap_status,  // {chan_mask[1:0], 2'b0, rate_log2[1:0], 3'b0, cfg_err}
  output reg  [8:0]  dbg_lb_ctrl,
  output reg  [15:0] dbg_lb_gain,
  output reg  [15:0] dbg_lb_timeout,
  output reg  [7:0]  dbg_lb_delay,
  input  wire [2:0]  dbg_lb_status,
  input  wire [31:0] dbg_cap_lat,     // CAP_LAT of TAP_A (ticks)
  output reg  [4:0]  dbg_pm_log2n,
  output reg         dbg_pm_run,
  output reg  [15:0] dbg_pm_clip,
  input  wire [5*176-1:0] dbg_pm,     // per meter {seq[31:0], dc_q, dc_i, clips[31:0], peak, pwr[63:0]}
  input  wire [8*64+16-1:0] dbg_gp,   // {level, sticky, high[7..0], edges[7..0]}
  output reg         dbg_gp_clr,      // pulse on GPMON_STICKY write
  // STAT (rtl/dp/stat_core.v): words for offsets 0x08 .. 0x6C, frozen by CTRL.SNAP
  input  wire [26*32-1:0] stat_w,
  output reg         stat_snap = 1'b0, stat_clr = 1'b0,   // pulses (CTRL.SNAP / CTRL.CLR)
  // CFG (config data channel, rtl/cfg/cfg_chan.v)
  output reg         cfg_rb_route, cfg_ld_route, cfg_pace_en,
  output reg  [1:0]  cfg_link,
  output reg         cfg_rb_start,    // pulses
  output reg         cfg_abort,
  output reg         cfg_ack_now,
  output reg         cfg_clr,
  output reg         cfg_drops_clr,
  output reg         cfg_link_err,    // LINK change while busy
  // 1GbE port
  output reg         e1g_en,
  output reg         e1g_phy_rst,
  output reg  [47:0] e1g_mac,
  output reg  [31:0] e1g_ip,
  output reg  [31:0] e1g_mask,
  output reg         e1g_mdio_go,
  output reg         e1g_mdio_write,
  output reg  [4:0]  e1g_mdio_phy,
  output reg  [4:0]  e1g_mdio_reg,
  output reg  [15:0] e1g_mdio_wdata,
  input  wire        e1g_link,
  input  wire [1:0]  e1g_speed,
  input  wire        e1g_duplex,
  input  wire        e1g_mdio_busy,
  input  wire [15:0] e1g_mdio_rdata,
  input  wire        e1g_rx_p,
  input  wire        e1g_tx_p,
  input  wire        e1g_drop_p,
  input  wire        e1g_err_p,
  output reg  [31:0] cfg_rate_q, cfg_rate_q_tx, cfg_rate_q_rx,
  output reg  [31:0] cfg_bucket_bytes,
  output reg  [31:0] cfg_rb_offset, cfg_rb_len,
  output wire [31:0] cfg_pkt_bytes,
  output reg  [31:0] cfg_host_ip,
  output reg  [15:0] cfg_host_port,
  output reg  [15:0] cfg_ack_every,
  input  wire [6:0]  cfg_status,      // {ddr_busy, ld_seq_err, link_up, cfg_err, ld_active, rb_done, busy}
  input  wire [31:0] cfg_ld_expect, cfg_rb_bytes, cfg_tx_pkts, cfg_rx_pkts, cfg_drops, cfg_thru,
  // MON storage (dual-clock RAM outside, written by the MicroBlaze on its own port): host read port
  output wire [6:0]  mon_raddr,       // word address, valid in read stage 1
  input  wire [31:0] mon_rdata        // RAM output, registered (read stage 2)
);
  reg [31:0] rate_rx = 32'd0, rate_orx = 32'd0;
  localparam HAS_DBG = CAPS[7];
  // ORx channel slots that exist (SYS.CAPS.NUM_ORX); the ADRV9008-2 streams one ORx path at a time
  localparam [1:0] ORX_MASK_VALID = (CAPS[15:12] >= 4'd2) ? 2'b11 : 2'b01;
  // with SYS.CAPS.NUM_RX >= 2 the stream has two slots (ORX.MODE = 1, or ORx plus a digital second slot)
  localparam [1:0] ORX_MASK_WR = (CAPS[15:12] >= 4'd2 || CAPS[20:17] >= 4'd2) ? 2'b11 : 2'b01;
  // ------------------------------------------------------------------ write channel
  (* max_fanout = 24 *) reg [15:0] aw_addr;
  reg        aw_have, w_have;
  reg [31:0] w_data;
  reg [3:0]  w_strb;
  wire       do_write = aw_have && w_have && !s_axil_bvalid;

  // ------------------------------------------------------------------ storage
  reg  [31:0] scratch, radio_state, fw_heartbeat, fw_features;
  reg  [31:0] mac_lo_w, time_set_hi_w, start_hi_w, nsamp_hi_w, trig_hi_w;
  reg  [31:0] cnt_rx, cnt_tx, cnt_drop, cnt_seqerr;
  reg  [31:0] base_underflows, base_late, base_overflows, base_burst_err, base_burst_rx_err;   // "rc" = remember value at clear
  reg  [31:0] base_lost;
  // FIFO high-water marks (rc: a write restarts them from the current level)
  reg  [31:0] orx_hwm = 32'd0, c2h_hwm = 32'd0;
  reg         orx_hwm_clr = 1'b0, c2h_hwm_clr = 1'b0;
  always @(posedge clk) begin
    orx_hwm <= (orx_hwm_clr || orx_fifo_level > orx_hwm) ? orx_fifo_level : orx_hwm;
    c2h_hwm <= (c2h_hwm_clr || c2h_level > c2h_hwm) ? c2h_level : c2h_hwm;
  end
  // ORX.OVF_TOTAL: its own accumulator, so it keeps counting when the device-domain count restarts from 0 (a
  // step "backwards", bit 31 of the difference, is that restart and is not added)
  reg  [31:0] ovf_prev = 32'd0, ovf_diff = 32'd0, ovf_total = 32'd0;
  always @(posedge clk) begin
    ovf_prev  <= orx_overflows;
    ovf_diff  <= orx_overflows - ovf_prev;
    ovf_total <= ovf_total + (ovf_diff[31] ? 32'd0 : ovf_diff);
  end
  // PKT_BYTES write value: 16-byte aligned, at most 65504 (header + payload in one 64 KB C2H descriptor)
  wire [31:0] pkt_wr = (w_data[31:4] > 28'h0000FFE) ? 32'd65504 : {w_data[31:4], 4'd0};
  // CFG.PKT_BYTES / BUCKET_BYTES: 16-byte aligned and clamped; the UDP limit applies while LINK = SFP
  reg  [31:0] cfg_pkt_w = 32'd1440, cfg_owner = 32'd0;
  assign cfg_pkt_bytes = (cfg_link == 2'd2 && cfg_pkt_w > 32'd8160) ? 32'd8160 :
                         (cfg_link == 2'd3 && cfg_pkt_w > 32'd1440) ? 32'd1440 : cfg_pkt_w;
  reg  [31:0] e1g_cnt_rx = 32'd0, e1g_cnt_tx = 32'd0, e1g_cnt_drop = 32'd0, e1g_cnt_err = 32'd0;
  wire        e1g_up = e1g_en && !e1g_phy_rst && e1g_link;
  function [31:0] clamp16(input [31:0] v, input [31:0] hi);
    clamp16 = (v < 32'd16) ? 32'd16 : (v >= hi) ? hi : {v[31:4], 4'd0};
  endfunction
  reg  [31:0] spec_ctrl, spec_log2, spec_avg, spec_window;
  reg  [31:0] mbox_doorbell, mbox_resp_status, mbox_lock;
  reg  [31:0] mbox_ram [0:1019];     // 0x000-0xFEF
  reg  [143:0] pm_frz [0:4];        // DBG PM_PWR_HI .. PM_SEQ frozen by the PM_PWR_LO read

  wire [3:0]  blk  = aw_addr[15:12];
  wire [11:0] off  = aw_addr[11:0];

  // apply byte strobes to a 32-bit register
  function [31:0] wmask(input [31:0] old, input [31:0] nw, input [3:0] st);
    integer i;
    begin
      for (i = 0; i < 4; i = i + 1)
        wmask[8*i +: 8] = st[i] ? nw[8*i +: 8] : old[8*i +: 8];
    end
  endfunction

  always @(posedge clk) begin
    // self-clearing pulses
    time_set_now <= 1'b0; time_set_pps <= 1'b0;
    tx_flush <= 1'b0; orx_flush <= 1'b0;
    burst_arm <= 1'b0; burst_abort <= 1'b0; burst_load <= 1'b0; burst_load_done <= 1'b0; burst_readback <= 1'b0;
    burst_arm_rx <= 1'b0; burst_abort_rx <= 1'b0; burst_readback_rx <= 1'b0;
    mbox_irq <= 1'b0;
    panel_err_clr <= 1'b0;
    orx_hwm_clr <= 1'b0; c2h_hwm_clr <= 1'b0;
    dbg_gp_clr <= 1'b0;
    stat_snap <= 1'b0; stat_clr <= 1'b0;
    cfg_rb_start <= 1'b0; cfg_abort <= 1'b0; cfg_ack_now <= 1'b0; cfg_clr <= 1'b0; cfg_drops_clr <= 1'b0;
    cfg_link_err <= 1'b0;
    e1g_mdio_go <= 1'b0;
    if (e1g_rx_p)   e1g_cnt_rx <= e1g_cnt_rx + 1;
    if (e1g_tx_p)   e1g_cnt_tx <= e1g_cnt_tx + 1;
    if (e1g_drop_p) e1g_cnt_drop <= e1g_cnt_drop + 1;
    if (e1g_err_p)  e1g_cnt_err <= e1g_cnt_err + 1;

    if (udp_rx_pkt) cnt_rx <= cnt_rx + 1;
    if (udp_tx_pkt) cnt_tx <= cnt_tx + 1;
    if (udp_drop)   cnt_drop <= cnt_drop + 1;
    if (tx_seqerr)  cnt_seqerr <= cnt_seqerr + 1;

    if (rst) begin
      scratch <= 0; radio_state <= 0; fw_heartbeat <= 0; fw_features <= 0; sample_rate <= 32'd491520000;
      xport_sel <= 0; mac_addr <= 48'h02_0A_35_00_07_05; mac_lo_w <= 0;
      ip_addr <= `KC705_XPORT_IP_ADDR_RST; netmask <= `KC705_XPORT_NETMASK_RST;
      host_ip <= 0; host_rx_port <= 16'd49707; host_tx_port <= 16'd49708;
      credit_interval <= `KC705_XPORT_CREDIT_INTERVAL_RST; udp_payload <= `KC705_XPORT_UDP_PAYLOAD_RST;
      cnt_rx <= 0; cnt_tx <= 0; cnt_drop <= 0; cnt_seqerr <= 0;
      time_set <= 0; time_set_hi_w <= 0; pps_src <= 0;
      tx_enable <= 0; tx_chan_mask <= 2'b11; tx_sc12 <= 0;
      orx_enable <= 0; orx_timed <= 0; orx_chan_mask <= ORX_MASK_VALID; orx_sc12 <= 0;
      orx_pkt_bytes <= `KC705_ORX_PKT_BYTES_RST; orx_start_time <= 0; start_hi_w <= 0;
      orx_num_samps <= 0; nsamp_hi_w <= 0; orx_src <= 0; tx_interp <= 0; tx_src_sel <= 0; orx_decim <= 0; orx_mode <= 0; orx_input <= 4'd0; rate_rx <= 0; rate_orx <= 0;
      base_underflows <= 0; base_late <= 0; base_overflows <= 0; base_burst_err <= 0; base_burst_rx_err <= 0; base_lost <= 0;
      burst_mode <= 0; burst_tx_base <= 0; burst_tx_len <= 0; burst_tx_repeat <= 0;
      burst_orx_base <= 32'h1E00_0000; burst_orx_len <= 0; burst_trig_time <= 0; trig_hi_w <= 0;
      tdd_ctrl <= 0; tdd_frame_len <= 0; tdd_tx_on <= 0; tdd_tx_off <= 0; tdd_orx_on <= 0; tdd_orx_off <= 0;
      tdd_pa_on <= 0; tdd_pa_off <= 0; tdd_lna_on <= 0; tdd_lna_off <= 0; tdd_gpio_out <= 0; tdd_gpio_pol <= 0;
      tdd_rx1_on <= 0; tdd_rx1_off <= 0; tdd_rx2_on <= 0; tdd_rx2_off <= 0; tdd_rx_gate <= 0;
      spec_ctrl <= 0; spec_log2 <= 32'd12; spec_avg <= 32'd16; spec_window <= 0;
      mbox_doorbell <= 0; mbox_resp_status <= 0; mbox_lock <= 0;
      panel_ctrl <= 0;
      cfg_rb_route <= 0; cfg_ld_route <= 0; cfg_pace_en <= 1'b1; cfg_link <= 0; cfg_rate_q <= `KC705_CFG_RATE_Q_RST;
      cfg_rate_q_tx <= 0; cfg_rate_q_rx <= 0; cfg_bucket_bytes <= `KC705_CFG_BUCKET_BYTES_RST; cfg_rb_offset <= 0;
      cfg_rb_len <= 0; cfg_pkt_w <= `KC705_CFG_PKT_BYTES_RST; cfg_host_ip <= 0; cfg_host_port <= 0;
      cfg_ack_every <= `KC705_CFG_LD_ACK_EVERY_RST; cfg_owner <= 0;
      e1g_en <= 1'b1; e1g_phy_rst <= 1'b0; e1g_mac <= E1G_MAC; e1g_ip <= `KC705_E1G_FALLBACK_IP_RST;
      e1g_mask <= `KC705_E1G_FALLBACK_MASK_RST; e1g_mdio_write <= 0; e1g_mdio_phy <= 5'd7; e1g_mdio_reg <= 0;
      e1g_mdio_wdata <= 0; e1g_cnt_rx <= 0; e1g_cnt_tx <= 0; e1g_cnt_drop <= 0; e1g_cnt_err <= 0;
      dbg_cap_ctrl <= 0; dbg_lb_ctrl <= 0; dbg_lb_gain <= 0; dbg_lb_timeout <= 16'd10; dbg_lb_delay <= 8'd0;
      dbg_pm_log2n <= 5'd16; dbg_pm_run <= 1'b1; dbg_pm_clip <= 16'd32767;
    end else if (do_write) begin
      case (blk)
        4'h0: case (off)
          `KC705_SYS_SCRATCH:      scratch      <= wmask(scratch, w_data, w_strb);
          `KC705_SYS_SAMPLE_RATE:  sample_rate  <= wmask(sample_rate, w_data, w_strb);
          `KC705_SYS_RATE_RX:      rate_rx      <= wmask(rate_rx, w_data, w_strb);
          `KC705_SYS_RATE_ORX:     rate_orx     <= wmask(rate_orx, w_data, w_strb);
          `KC705_SYS_RADIO_STATE:  radio_state  <= wmask(radio_state, w_data, w_strb);
          `KC705_SYS_FW_HEARTBEAT: fw_heartbeat <= wmask(fw_heartbeat, w_data, w_strb);
          `KC705_SYS_FW_FEATURES:  fw_features  <= wmask(fw_features, w_data, w_strb);
          default: ;
        endcase
        4'h1: case (off)
          `KC705_XPORT_SEL:             xport_sel <= w_data[1:0];
          `KC705_XPORT_MAC_LO:          mac_addr[31:0] <= w_data;
          `KC705_XPORT_MAC_HI:          mac_addr[47:32] <= w_data[15:0];
          `KC705_XPORT_IP_ADDR:         ip_addr <= w_data;
          `KC705_XPORT_NETMASK:         netmask <= w_data;
          `KC705_XPORT_HOST_IP:         host_ip <= w_data;
          `KC705_XPORT_HOST_RX_PORT:    host_rx_port <= w_data[15:0];
          `KC705_XPORT_HOST_TX_PORT:    host_tx_port <= w_data[15:0];
          `KC705_XPORT_CREDIT_INTERVAL: credit_interval <= w_data;
          `KC705_XPORT_UDP_PAYLOAD:     udp_payload <= {w_data[31:4], 4'd0};
          `KC705_XPORT_DROPS:           cnt_drop <= 0;
          `KC705_XPORT_C2H_HWM:         c2h_hwm_clr <= 1'b1;
          default: ;
        endcase
        4'h2: case (off)
          `KC705_TIME_SET_LO: time_set <= {time_set_hi_w, w_data};
          `KC705_TIME_SET_HI: time_set_hi_w <= w_data;
          `KC705_TIME_CTRL: begin time_set_now <= w_data[0]; time_set_pps <= w_data[1]; end
          `KC705_TIME_CFG:  pps_src <= w_data[1:0];
          default: ;
        endcase
        4'h3: case (off)
          `KC705_TX_CTRL: begin tx_enable <= w_data[0]; tx_flush <= w_data[1]; end
          `KC705_TX_CHAN_MASK: tx_chan_mask <= w_data[1:0];
          `KC705_TX_FORMAT:    tx_sc12 <= w_data[0];
          `KC705_TX_INTERP:    tx_interp <= CAPS[6] ? w_data[1:0] : 2'd0;
          `KC705_TX_SRC_SEL:   tx_src_sel <= FEATURES[11] ? w_data[1:0] : 2'd0;
          `KC705_TX_UNDERFLOWS: base_underflows <= tx_underflows;
          `KC705_TX_LATE:       base_late <= tx_late;
          `KC705_TX_SEQ_ERRS:   cnt_seqerr <= 0;
          default: ;
        endcase
        4'h4: case (off)
          `KC705_ORX_CTRL: begin orx_enable <= w_data[0]; orx_flush <= w_data[1]; orx_timed <= w_data[2]; end
          `KC705_ORX_CHAN_MASK:     orx_chan_mask <= w_data[1:0] & ORX_MASK_WR;
          `KC705_ORX_FORMAT:        orx_sc12 <= w_data[0];
          `KC705_ORX_OVERFLOWS:     base_overflows <= orx_overflows;
          `KC705_ORX_LOST_SAMPS:    base_lost <= orx_lost_samps;
          `KC705_ORX_FIFO_HWM:      orx_hwm_clr <= 1'b1;
          `KC705_ORX_PKT_BYTES:     orx_pkt_bytes <= pkt_wr;
          `KC705_ORX_START_TIME_LO: orx_start_time <= {start_hi_w, w_data};
          `KC705_ORX_START_TIME_HI: start_hi_w <= w_data;
          `KC705_ORX_NUM_SAMPS_LO:  orx_num_samps <= {nsamp_hi_w, w_data};
          `KC705_ORX_NUM_SAMPS_HI:  nsamp_hi_w <= w_data;
          `KC705_ORX_SRC:           orx_src <= (w_data[2:0] < 3'd4 || (HAS_DBG && w_data[2:0] == 3'd4)) ? w_data[2:0] : 3'd0;
          `KC705_ORX_DECIM:         orx_decim <= CAPS[6] ? w_data[1:0] : 2'd0;
          `KC705_ORX_MODE:          orx_mode <= w_data[0];
          `KC705_ORX_INPUT:         orx_input <= w_data[3:0];
          default: ;
        endcase
        4'h5: case (off)
          `KC705_BURST_CTRL: begin
            burst_arm <= w_data[0]; burst_abort <= w_data[1]; burst_load <= w_data[2];
            burst_load_done <= w_data[3]; burst_readback <= w_data[4];
            burst_arm_rx <= FEATURES[12] && w_data[5]; burst_abort_rx <= FEATURES[12] && w_data[6];
            burst_readback_rx <= FEATURES[12] && w_data[7];
          end
          `KC705_BURST_MODE:         burst_mode <= w_data[2:0];
          `KC705_BURST_TX_BASE:      burst_tx_base <= {w_data[31:6], 6'd0};
          `KC705_BURST_TX_LEN:       burst_tx_len <= {w_data[31:6], 6'd0};   // whole 64-byte DDR3 beats
          `KC705_BURST_TX_REPEAT:    burst_tx_repeat <= w_data;
          `KC705_BURST_ORX_BASE:     burst_orx_base <= {w_data[31:6], 6'd0};
          `KC705_BURST_ORX_LEN:      burst_orx_len <= {w_data[31:6], 6'd0};
          `KC705_BURST_TRIG_TIME_LO: burst_trig_time <= {trig_hi_w, w_data};
          `KC705_BURST_TRIG_TIME_HI: trig_hi_w <= w_data;
          `KC705_BURST_ERR_COUNT:    base_burst_err <= burst_errors;
          `KC705_BURST_ERR_COUNT_RX: base_burst_rx_err <= burst_rx_errors;
          default: ;
        endcase
        4'h6: case (off)
          `KC705_TDD_CTRL:      tdd_ctrl <= w_data[1:0];
          `KC705_TDD_FRAME_LEN: tdd_frame_len <= w_data;
          `KC705_TDD_TX_ON:     tdd_tx_on <= w_data;
          `KC705_TDD_TX_OFF:    tdd_tx_off <= w_data;
          `KC705_TDD_ORX_ON:    tdd_orx_on <= w_data;
          `KC705_TDD_ORX_OFF:   tdd_orx_off <= w_data;
          `KC705_TDD_RX1_ON:    tdd_rx1_on <= w_data;
          `KC705_TDD_RX1_OFF:   tdd_rx1_off <= w_data;
          `KC705_TDD_RX2_ON:    tdd_rx2_on <= w_data;
          `KC705_TDD_RX2_OFF:   tdd_rx2_off <= w_data;
          `KC705_TDD_RX_CTRL:   tdd_rx_gate <= w_data[0];
          `KC705_TDD_PA_ON:     tdd_pa_on <= w_data;
          `KC705_TDD_PA_OFF:    tdd_pa_off <= w_data;
          `KC705_TDD_LNA_ON:    tdd_lna_on <= w_data;
          `KC705_TDD_LNA_OFF:   tdd_lna_off <= w_data;
          `KC705_TDD_GPIO_OUT:  tdd_gpio_out <= w_data;
          `KC705_TDD_GPIO_POL:  tdd_gpio_pol <= w_data;
          default: ;
        endcase
        4'h7: case (off)
          `KC705_SPEC_CTRL:     spec_ctrl <= w_data;
          `KC705_SPEC_FFT_LOG2: spec_log2 <= w_data;
          `KC705_SPEC_AVG:      spec_avg <= w_data;
          `KC705_SPEC_WINDOW:   spec_window <= w_data;
          default: ;
        endcase
        4'h8: case (off)
          `KC705_MBOX_DOORBELL:    begin mbox_doorbell <= w_data; mbox_irq <= 1'b1; end
          `KC705_MBOX_RESP_STATUS: mbox_resp_status <= w_data;
          `KC705_MBOX_LOCK:        mbox_lock <= w_data;
          default: ;
        endcase
        4'h9: case (off)
          `KC705_PANEL_CTRL:   panel_ctrl <= w_data[1:0];
          `KC705_PANEL_ERRORS: panel_err_clr <= 1'b1;
          default: ;
        endcase
        4'hC: if (HAS_CFG) case (off)
          `KC705_CFG_CTRL: begin
            cfg_rb_route <= w_data[0]; cfg_ld_route <= w_data[1]; cfg_pace_en <= w_data[2];
            if (w_data[5:4] != cfg_link) begin
              if (cfg_status[0]) cfg_link_err <= 1'b1;
              else cfg_link <= w_data[5:4];
            end
          end
          `KC705_CFG_CMD: begin
            cfg_rb_start <= w_data[0]; cfg_abort <= w_data[1]; cfg_ack_now <= w_data[2]; cfg_clr <= w_data[3];
          end
          `KC705_CFG_RATE_Q:       cfg_rate_q <= w_data;
          `KC705_CFG_BUCKET_BYTES: cfg_bucket_bytes <= clamp16(w_data, 32'd1048576);
          `KC705_CFG_RB_OFFSET:    cfg_rb_offset <= w_data;
          `KC705_CFG_RB_LEN:       cfg_rb_len <= w_data;
          `KC705_CFG_PKT_BYTES:    cfg_pkt_w <= clamp16(w_data, 32'd65472);
          `KC705_CFG_HOST_IP:      cfg_host_ip <= w_data;
          `KC705_CFG_HOST_PORT:    cfg_host_port <= w_data[15:0];
          `KC705_CFG_LD_ACK_EVERY: cfg_ack_every <= w_data[15:0];
          `KC705_CFG_DROPS:        cfg_drops_clr <= 1'b1;
          `KC705_CFG_OWNER:        cfg_owner <= w_data;
          `KC705_CFG_RATE_Q_TX:    cfg_rate_q_tx <= w_data;
          `KC705_CFG_RATE_Q_RX:    cfg_rate_q_rx <= w_data;
          default: ;
        endcase
        4'hE: if (off == `KC705_STAT_CTRL) begin stat_snap <= w_data[0]; stat_clr <= w_data[1]; end
        4'hD: if (HAS_E1G) case (off)
          `KC705_E1G_CTRL: begin e1g_en <= w_data[0]; e1g_phy_rst <= w_data[1]; end
          `KC705_E1G_MAC_LO:        e1g_mac[31:0]  <= w_data;
          `KC705_E1G_MAC_HI:        e1g_mac[47:32] <= w_data[15:0];
          `KC705_E1G_MDIO_CMD: begin
            e1g_mdio_reg <= w_data[4:0]; e1g_mdio_phy <= w_data[9:5]; e1g_mdio_write <= w_data[10];
            e1g_mdio_go <= w_data[31];
          end
          `KC705_E1G_MDIO_DATA:     e1g_mdio_wdata <= w_data[15:0];
          `KC705_E1G_FALLBACK_IP:   e1g_ip <= w_data;
          `KC705_E1G_FALLBACK_MASK: e1g_mask <= w_data;
          `KC705_E1G_DROPS:         e1g_cnt_drop <= 0;
          `KC705_E1G_RX_ERRS:       e1g_cnt_err <= 0;
          default: ;
        endcase
        // 4'hA MON: host writes are ignored (firmware writes through its own port)
        4'hB: if (HAS_DBG) case (off)
          `KC705_DBG_CAP_CTRL:     dbg_cap_ctrl <= w_data[15:0] & 16'hFF07;   // reserved bits read 0
          `KC705_DBG_LB_CTRL:      dbg_lb_ctrl <= w_data[8:0] & 9'h133;
          `KC705_DBG_LB_GAIN:      dbg_lb_gain <= w_data[15:0];
          `KC705_DBG_LB_DELAY:     dbg_lb_delay <= w_data[7:0];
          `KC705_DBG_LB_TIMEOUT:   dbg_lb_timeout <= w_data[15:0];
          `KC705_DBG_PM_CTRL: begin
            dbg_pm_log2n <= (w_data[4:0] < 5'd10) ? 5'd10 : (w_data[4:0] > 5'd24) ? 5'd24 : w_data[4:0];
            dbg_pm_run   <= w_data[8];
          end
          `KC705_DBG_PM_CLIP:      dbg_pm_clip <= w_data[15:0];
          `KC705_DBG_GPMON_STICKY: dbg_gp_clr <= 1'b1;
          default: ;
        endcase
        default: ;
      endcase
    end
  end

  // mailbox RAM: separate always block so it maps to block RAM
  wire ram_we = do_write && blk == 4'h8 && off < 12'hFF0;
  always @(posedge clk) begin
    if (ram_we) mbox_ram[off[11:2]] <= wmask(mbox_ram[off[11:2]], w_data, w_strb);
  end

  // AXI write handshake
  always @(posedge clk) begin
    if (rst) begin
      aw_have <= 0; w_have <= 0;
      s_axil_awready <= 0; s_axil_wready <= 0; s_axil_bvalid <= 0; s_axil_bresp <= 0;
    end else begin
      s_axil_awready <= !aw_have && !s_axil_awready;
      s_axil_wready  <= !w_have && !s_axil_wready;
      if (s_axil_awvalid && s_axil_awready) begin aw_addr <= {s_axil_awaddr[15:2], 2'b00}; aw_have <= 1; s_axil_awready <= 0; end
      if (s_axil_wvalid && s_axil_wready) begin w_data <= s_axil_wdata; w_strb <= s_axil_wstrb; w_have <= 1; s_axil_wready <= 0; end
      if (do_write) begin
        aw_have <= 0; w_have <= 0;
        s_axil_bvalid <= 1;
      end
      if (s_axil_bvalid && s_axil_bready) s_axil_bvalid <= 0;
    end
  end

  // ------------------------------------------------------------------ read channel
  (* max_fanout = 32 *) reg [15:0] ar_addr;
  reg  [1:0]  rstage;
  reg  [31:0] rd_ram;
  reg  [31:0] now_hi_l, ppsl_hi_l;
  wire [3:0]  rblk = ar_addr[15:12];
  wire [11:0] roff = ar_addr[11:0];

  always @(posedge clk) rd_ram <= mbox_ram[roff[11:2]];
  assign mon_raddr = roff[8:2];
  // DBG meter reads: meter m at 0x100 + 0x20*m, word roff[4:2] of the set
  wire [2:0]   pm_i  = roff[7:5];
  wire         pm_rd = (roff[11:8] == 4'h1) && (pm_i < 3'd5);
  wire [175:0] pm_w  = (pm_i < 3'd5) ? dbg_pm[pm_i*176 +: 176] : 176'd0;
  // CAP_LAT / LB_LAT
  wire [31:0]  lb_lat = (dbg_lb_ctrl[1:0] == 2'd1) ? LB_A_LAT + {23'd0, dbg_lb_delay, 1'b0} : 32'd0;

  // Read mux, one register per block (timing): every block is decoded from roff on its own and registered; the
  // block select (rblk) only picks among the registered words in the next cycle. DBG has a second word for the
  // meter / GPMON windows.
  reg [31:0] rd_mux_0, rd_mux_1, rd_mux_2, rd_mux_3, rd_mux_4, rd_mux_5, rd_mux_6, rd_mux_7, rd_mux_8, rd_mux_9, rd_mux_A, rd_mux_B, rd_mux_D, rd_mux_C, rd_mux_B2, rd_mux_E;
  reg [31:0] rd_q_0, rd_q_1, rd_q_2, rd_q_3, rd_q_4, rd_q_5, rd_q_6, rd_q_7, rd_q_8, rd_q_9, rd_q_A, rd_q_B, rd_q_D, rd_q_C, rd_q_B2, rd_q_E;
  reg        rd_q_b2v;
  always @(*) begin
    rd_mux_0 = 32'd0; rd_mux_1 = 32'd0; rd_mux_2 = 32'd0; rd_mux_3 = 32'd0; rd_mux_4 = 32'd0; rd_mux_5 = 32'd0; rd_mux_6 = 32'd0; rd_mux_7 = 32'd0; rd_mux_8 = 32'd0; rd_mux_9 = 32'd0; rd_mux_A = 32'd0; rd_mux_B = 32'd0; rd_mux_D = 32'd0; rd_mux_C = 32'd0; rd_mux_B2 = 32'd0; rd_mux_E = 32'd0;
    case (roff)
        `KC705_SYS_BLOCK_ID:      rd_mux_0 = `KC705_SYS_BLOCK_ID_RST;
        `KC705_SYS_DEVICE_ID:     rd_mux_0 = `KC705_SYS_DEVICE_ID_RST;
        `KC705_SYS_FPGA_VERSION:  rd_mux_0 = FPGA_VERSION;
        `KC705_SYS_GIT_HASH:      rd_mux_0 = GIT_HASH;
        `KC705_SYS_BUILD_TIME:    rd_mux_0 = BUILD_TIME;
        `KC705_SYS_PROTO_VERSION: rd_mux_0 = `KC705_SYS_PROTO_VERSION_RST;
        `KC705_SYS_SCRATCH:       rd_mux_0 = scratch;
        `KC705_SYS_CAPS:          rd_mux_0 = CAPS;
        `KC705_SYS_DNA_LO:        rd_mux_0 = dna[31:0];
        `KC705_SYS_DNA_HI:        rd_mux_0 = {7'd0, dna[56:32]};
        `KC705_SYS_SAMPLE_RATE:   rd_mux_0 = sample_rate;
        `KC705_SYS_RATE_RX:       rd_mux_0 = rate_rx;
        `KC705_SYS_RATE_ORX:      rd_mux_0 = rate_orx;
        `KC705_SYS_RADIO_STATE:   rd_mux_0 = radio_state;
        `KC705_SYS_FW_HEARTBEAT:  rd_mux_0 = fw_heartbeat;
        `KC705_SYS_FEATURES:      rd_mux_0 = FEATURES;
        `KC705_SYS_CONTRACT_VERSION: rd_mux_0 = `KC705_SYS_CONTRACT_VERSION_RST;
        `KC705_SYS_FW_FEATURES:   rd_mux_0 = fw_features;
        `KC705_SYS_PKT_CLK_HZ:    rd_mux_0 = PKT_CLK_HZ;
        `KC705_SYS_PCIE_LINK:     rd_mux_0 = pcie_link;
        `KC705_SYS_PCIE_EVENTS:   rd_mux_0 = pcie_events;
        `KC705_SYS_DBG_RB0:       rd_mux_0 = dbg_rb[31:0];
        `KC705_SYS_DBG_RB1:       rd_mux_0 = dbg_rb[63:32];
        `KC705_SYS_DBG_RB2:       rd_mux_0 = dbg_rb[95:64];
        `KC705_SYS_DBG_RB3:       rd_mux_0 = dbg_rb[127:96];
        default: ;
      endcase
    case (roff)
        `KC705_XPORT_BLOCK_ID:        rd_mux_1 = `KC705_XPORT_BLOCK_ID_RST;
        `KC705_XPORT_SEL:             rd_mux_1 = {30'd0, xport_sel};
        `KC705_XPORT_STATUS:          rd_mux_1 = {26'd0, xport_active, 1'b0, (tx_running | orx_running), sfp_up, pcie_up};
        `KC705_XPORT_MAC_LO:          rd_mux_1 = mac_addr[31:0];
        `KC705_XPORT_MAC_HI:          rd_mux_1 = {16'd0, mac_addr[47:32]};
        `KC705_XPORT_IP_ADDR:         rd_mux_1 = ip_addr;
        `KC705_XPORT_NETMASK:         rd_mux_1 = netmask;
        `KC705_XPORT_HOST_IP:         rd_mux_1 = host_ip;
        `KC705_XPORT_HOST_RX_PORT:    rd_mux_1 = {16'd0, host_rx_port};
        `KC705_XPORT_HOST_TX_PORT:    rd_mux_1 = {16'd0, host_tx_port};
        `KC705_XPORT_CREDIT_INTERVAL: rd_mux_1 = credit_interval;
        `KC705_XPORT_UDP_PAYLOAD:     rd_mux_1 = udp_payload;
        `KC705_XPORT_RX_PKTS:         rd_mux_1 = cnt_rx;
        `KC705_XPORT_TX_PKTS:         rd_mux_1 = cnt_tx;
        `KC705_XPORT_DROPS:           rd_mux_1 = cnt_drop;
        `KC705_XPORT_C2H_LEVEL:       rd_mux_1 = c2h_level;
        `KC705_XPORT_C2H_HWM:         rd_mux_1 = c2h_hwm;
        default: ;
      endcase
    case (roff)
        `KC705_TIME_BLOCK_ID:    rd_mux_2 = `KC705_TIME_BLOCK_ID_RST;
        `KC705_TIME_NOW_LO:      rd_mux_2 = time_now[31:0];
        `KC705_TIME_NOW_HI:      rd_mux_2 = now_hi_l;
        `KC705_TIME_SET_LO:      rd_mux_2 = time_set[31:0];
        `KC705_TIME_SET_HI:      rd_mux_2 = time_set_hi_w;
        `KC705_TIME_CFG:         rd_mux_2 = {30'd0, pps_src};
        `KC705_TIME_PPS_COUNT:   rd_mux_2 = pps_count;
        `KC705_TIME_PPS_LAST_LO: rd_mux_2 = pps_last[31:0];
        `KC705_TIME_PPS_LAST_HI: rd_mux_2 = ppsl_hi_l;
        default: ;
      endcase
    case (roff)
        `KC705_TX_BLOCK_ID:   rd_mux_3 = `KC705_TX_BLOCK_ID_RST;
        `KC705_TX_CTRL:       rd_mux_3 = {31'd0, tx_enable};
        `KC705_TX_CHAN_MASK:  rd_mux_3 = {30'd0, tx_chan_mask};
        `KC705_TX_FORMAT:     rd_mux_3 = {31'd0, tx_sc12};
        `KC705_TX_STATUS:     rd_mux_3 = {30'd0, tx_in_burst, tx_running};
        `KC705_TX_UNDERFLOWS: rd_mux_3 = tx_underflows - base_underflows;
        `KC705_TX_LATE:       rd_mux_3 = tx_late - base_late;
        `KC705_TX_EOB_ACKS:   rd_mux_3 = tx_eob_acks;
        `KC705_TX_SEQ_ERRS:   rd_mux_3 = cnt_seqerr;
        `KC705_TX_FIFO_LEVEL: rd_mux_3 = tx_fifo_level;
        `KC705_TX_FIFO_SIZE:  rd_mux_3 = TX_FIFO_BYTES;
        `KC705_TX_LAST_SEQ:   rd_mux_3 = tx_last_seq;
        `KC705_TX_INTERP:     rd_mux_3 = {30'd0, tx_interp};
        `KC705_TX_SRC_SEL:    rd_mux_3 = {30'd0, tx_src_sel};
        default: ;
      endcase
    case (roff)
        `KC705_ORX_BLOCK_ID:      rd_mux_4 = `KC705_ORX_BLOCK_ID_RST;
        `KC705_ORX_CTRL:          rd_mux_4 = {29'd0, orx_timed, 1'b0, orx_enable};
        `KC705_ORX_CHAN_MASK:     rd_mux_4 = {30'd0, orx_chan_mask};
        `KC705_ORX_FORMAT:        rd_mux_4 = {31'd0, orx_sc12};
        `KC705_ORX_STATUS:        rd_mux_4 = {29'd0, (orx_overflows != base_overflows), orx_done, orx_running};
        `KC705_ORX_OVERFLOWS:     rd_mux_4 = orx_overflows - base_overflows;
        `KC705_ORX_PKT_BYTES:     rd_mux_4 = orx_pkt_bytes;
        `KC705_ORX_START_TIME_LO: rd_mux_4 = orx_start_time[31:0];
        `KC705_ORX_START_TIME_HI: rd_mux_4 = start_hi_w;
        `KC705_ORX_NUM_SAMPS_LO:  rd_mux_4 = orx_num_samps[31:0];
        `KC705_ORX_NUM_SAMPS_HI:  rd_mux_4 = nsamp_hi_w;
        `KC705_ORX_FIFO_LEVEL:    rd_mux_4 = orx_fifo_level;
        `KC705_ORX_SRC:           rd_mux_4 = {29'd0, orx_src};
        `KC705_ORX_DECIM:         rd_mux_4 = {30'd0, orx_decim};
        `KC705_ORX_MODE:          rd_mux_4 = {31'd0, orx_mode};
        `KC705_ORX_INPUT:         rd_mux_4 = {28'd0, orx_input};
        `KC705_ORX_LOST_SAMPS:    rd_mux_4 = orx_lost_samps - base_lost;
        `KC705_ORX_FIFO_HWM:      rd_mux_4 = orx_hwm;
        `KC705_ORX_OVF_TOTAL:     rd_mux_4 = ovf_total;
        default: ;
      endcase
    case (roff)
        `KC705_BURST_BLOCK_ID:     rd_mux_5 = `KC705_BURST_BLOCK_ID_RST;
        `KC705_BURST_MODE:         rd_mux_5 = {29'd0, burst_mode};
        `KC705_BURST_TX_BASE:      rd_mux_5 = burst_tx_base;
        `KC705_BURST_TX_LEN:       rd_mux_5 = burst_tx_len;
        `KC705_BURST_TX_REPEAT:    rd_mux_5 = burst_tx_repeat;
        `KC705_BURST_ORX_BASE:     rd_mux_5 = burst_orx_base;
        `KC705_BURST_ORX_LEN:      rd_mux_5 = burst_orx_len;
        `KC705_BURST_TRIG_TIME_LO: rd_mux_5 = burst_trig_time[31:0];
        `KC705_BURST_TRIG_TIME_HI: rd_mux_5 = trig_hi_w;
        `KC705_BURST_STATUS:       rd_mux_5 = {23'd0, burst_status};
        `KC705_BURST_ERR_COUNT:    rd_mux_5 = burst_errors - base_burst_err;
        `KC705_BURST_LOADED_BYTES: rd_mux_5 = burst_loaded_bytes;
        `KC705_BURST_DDR_SIZE:     rd_mux_5 = DDR_SIZE;
        `KC705_BURST_STATUS_RX:    rd_mux_5 = FEATURES[12] ? {23'd0, burst_rx_status} : 32'd0;
        `KC705_BURST_ERR_COUNT_RX: rd_mux_5 = FEATURES[12] ? burst_rx_errors - base_burst_rx_err : 32'd0;
        default: ;
      endcase
    case (roff)
        `KC705_TDD_BLOCK_ID:  rd_mux_6 = `KC705_TDD_BLOCK_ID_RST;
        `KC705_TDD_CTRL:      rd_mux_6 = {30'd0, tdd_ctrl};
        `KC705_TDD_FRAME_LEN: rd_mux_6 = tdd_frame_len;
        `KC705_TDD_TX_ON:     rd_mux_6 = tdd_tx_on;
        `KC705_TDD_TX_OFF:    rd_mux_6 = tdd_tx_off;
        `KC705_TDD_ORX_ON:    rd_mux_6 = tdd_orx_on;
        `KC705_TDD_ORX_OFF:   rd_mux_6 = tdd_orx_off;
        `KC705_TDD_RX1_ON:    rd_mux_6 = tdd_rx1_on;
        `KC705_TDD_RX1_OFF:   rd_mux_6 = tdd_rx1_off;
        `KC705_TDD_RX2_ON:    rd_mux_6 = tdd_rx2_on;
        `KC705_TDD_RX2_OFF:   rd_mux_6 = tdd_rx2_off;
        `KC705_TDD_RX_CTRL:   rd_mux_6 = {31'd0, tdd_rx_gate};
        `KC705_TDD_PA_ON:     rd_mux_6 = tdd_pa_on;
        `KC705_TDD_PA_OFF:    rd_mux_6 = tdd_pa_off;
        `KC705_TDD_LNA_ON:    rd_mux_6 = tdd_lna_on;
        `KC705_TDD_LNA_OFF:   rd_mux_6 = tdd_lna_off;
        `KC705_TDD_GPIO_OUT:  rd_mux_6 = tdd_gpio_out;
        `KC705_TDD_GPIO_POL:  rd_mux_6 = tdd_gpio_pol;
        default: ;
      endcase
    case (roff)
        `KC705_SPEC_BLOCK_ID: rd_mux_7 = `KC705_SPEC_BLOCK_ID_RST;
        `KC705_SPEC_CTRL:     rd_mux_7 = spec_ctrl;
        `KC705_SPEC_FFT_LOG2: rd_mux_7 = spec_log2;
        `KC705_SPEC_AVG:      rd_mux_7 = spec_avg;
        `KC705_SPEC_WINDOW:   rd_mux_7 = spec_window;
        `KC705_SPEC_FRAMES:   rd_mux_7 = 32'd0;
        default: ;
      endcase
    case (roff)
        `KC705_MBOX_DOORBELL:    rd_mux_8 = mbox_doorbell;
        `KC705_MBOX_RESP_STATUS: rd_mux_8 = mbox_resp_status;
        `KC705_MBOX_LOCK:        rd_mux_8 = mbox_lock;
        `KC705_MBOX_BLOCK_ID:    rd_mux_8 = `KC705_MBOX_BLOCK_ID_RST;
        default: ;
      endcase
    case (roff)
        `KC705_PANEL_BLOCK_ID: rd_mux_9 = `KC705_PANEL_BLOCK_ID_RST;
        `KC705_PANEL_CTRL:     rd_mux_9 = {30'd0, panel_ctrl};
        `KC705_PANEL_ERRORS:   rd_mux_9 = {25'd0, panel_errors};
        `KC705_PANEL_TX_RATE:  rd_mux_9 = panel_tx_rate;
        `KC705_PANEL_ORX_RATE: rd_mux_9 = panel_orx_rate;
        `KC705_PANEL_LEDS:     rd_mux_9 = {24'd0, panel_leds};
        default: ;
      endcase
    if (HAS_DBG && roff == `KC705_MON_BLOCK_ID) rd_mux_A = `KC705_MON_BLOCK_ID_RST;
    if (HAS_DBG) begin
        case (roff)
          `KC705_DBG_BLOCK_ID:     rd_mux_B = `KC705_DBG_BLOCK_ID_RST;
          `KC705_DBG_CAP_LAT:      rd_mux_B = dbg_cap_lat;
          `KC705_DBG_LB_DELAY:     rd_mux_B = {24'd0, dbg_lb_delay};
          `KC705_DBG_LB_LAT:       rd_mux_B = lb_lat;
          `KC705_DBG_CAP_CTRL:     rd_mux_B = {16'd0, dbg_cap_ctrl};
          `KC705_DBG_CAP_STATUS:   rd_mux_B = {22'd0, dbg_cap_status};
          `KC705_DBG_LB_CTRL:      rd_mux_B = {23'd0, dbg_lb_ctrl};
          `KC705_DBG_LB_GAIN:      rd_mux_B = {16'd0, dbg_lb_gain};
          `KC705_DBG_LB_TIMEOUT:   rd_mux_B = {16'd0, dbg_lb_timeout};
          `KC705_DBG_LB_STATUS:    rd_mux_B = {29'd0, dbg_lb_status};
          `KC705_DBG_PM_CTRL:      rd_mux_B = {23'd0, dbg_pm_run, 3'd0, dbg_pm_log2n};
          `KC705_DBG_PM_CLIP:      rd_mux_B = {16'd0, dbg_pm_clip};
          `KC705_DBG_GPMON_STICKY: rd_mux_B = {24'd0, dbg_gp[512 +: 8]};
          `KC705_DBG_GPMON_LEVEL:  rd_mux_B = {24'd0, dbg_gp[520 +: 8]};
          default: ;
        endcase
        if (pm_rd) case (roff[4:2])
          3'd0: rd_mux_B2 = pm_w[31:0];                                   // PM_PWR_LO (live; freezes the rest)
          3'd1: rd_mux_B2 = pm_frz[pm_i][31:0];                           // PM_PWR_HI
          3'd2: rd_mux_B2 = {16'd0, pm_frz[pm_i][47:32]};                 // PM_PEAK
          3'd3: rd_mux_B2 = pm_frz[pm_i][79:48];                          // PM_CLIPS
          3'd4: rd_mux_B2 = {{16{pm_frz[pm_i][95]}}, pm_frz[pm_i][95:80]};   // PM_DC_I
          3'd5: rd_mux_B2 = {{16{pm_frz[pm_i][111]}}, pm_frz[pm_i][111:96]}; // PM_DC_Q
          3'd6: rd_mux_B2 = pm_frz[pm_i][143:112];                        // PM_SEQ
          default: ;
        endcase
        case (roff[11:5])
          7'h10: rd_mux_B2 = dbg_gp[32*roff[4:2] +: 32];          // GPMON_EDGES 0x200
          7'h11: rd_mux_B2 = dbg_gp[256 + 32*roff[4:2] +: 32];    // GPMON_HIGH  0x220
          default: ;
        endcase
      end
    if (HAS_E1G) case (roff)
        `KC705_E1G_BLOCK_ID:      rd_mux_D = `KC705_E1G_BLOCK_ID_RST;
        `KC705_E1G_CTRL:          rd_mux_D = {30'd0, e1g_phy_rst, e1g_en};
        `KC705_E1G_STATUS:        rd_mux_D = {27'd0, e1g_mdio_busy, e1g_duplex, e1g_speed, e1g_link};
        `KC705_E1G_IP_CFG:        rd_mux_D = e1g_up ? 32'd5 : 32'd0;
        `KC705_E1G_MAC_LO:        rd_mux_D = e1g_mac[31:0];
        `KC705_E1G_MAC_HI:        rd_mux_D = {16'd0, e1g_mac[47:32]};
        `KC705_E1G_IP_ADDR:       rd_mux_D = e1g_ip;
        `KC705_E1G_NETMASK:       rd_mux_D = e1g_mask;
        `KC705_E1G_MDIO_CMD:      rd_mux_D = {21'd0, e1g_mdio_write, e1g_mdio_phy, e1g_mdio_reg};
        `KC705_E1G_MDIO_DATA:     rd_mux_D = {16'd0, e1g_mdio_rdata};
        `KC705_E1G_FALLBACK_IP:   rd_mux_D = e1g_ip;
        `KC705_E1G_FALLBACK_MASK: rd_mux_D = e1g_mask;
        `KC705_E1G_RX_PKTS:       rd_mux_D = e1g_cnt_rx;
        `KC705_E1G_TX_PKTS:       rd_mux_D = e1g_cnt_tx;
        `KC705_E1G_DROPS:         rd_mux_D = e1g_cnt_drop;
        `KC705_E1G_RX_ERRS:       rd_mux_D = e1g_cnt_err;
        default: ;
      endcase
    if (HAS_CFG) case (roff)
        `KC705_CFG_BLOCK_ID:     rd_mux_C = `KC705_CFG_BLOCK_ID_RST;
        `KC705_CFG_CTRL:         rd_mux_C = {26'd0, cfg_link, 1'b0, cfg_pace_en, cfg_ld_route, cfg_rb_route};
        `KC705_CFG_STATUS:       rd_mux_C = {25'd0, cfg_status};
        `KC705_CFG_RATE_Q:       rd_mux_C = cfg_rate_q;
        `KC705_CFG_BUCKET_BYTES: rd_mux_C = cfg_bucket_bytes;
        `KC705_CFG_RB_OFFSET:    rd_mux_C = cfg_rb_offset;
        `KC705_CFG_RB_LEN:       rd_mux_C = cfg_rb_len;
        `KC705_CFG_PKT_BYTES:    rd_mux_C = cfg_pkt_bytes;
        `KC705_CFG_HOST_IP:      rd_mux_C = cfg_host_ip;
        `KC705_CFG_HOST_PORT:    rd_mux_C = {16'd0, cfg_host_port};
        `KC705_CFG_LD_EXPECT:    rd_mux_C = cfg_ld_expect;
        `KC705_CFG_LD_ACK_EVERY: rd_mux_C = {16'd0, cfg_ack_every};
        `KC705_CFG_RB_BYTES:     rd_mux_C = cfg_rb_bytes;
        `KC705_CFG_TX_PKTS:      rd_mux_C = cfg_tx_pkts;
        `KC705_CFG_RX_PKTS:      rd_mux_C = cfg_rx_pkts;
        `KC705_CFG_DROPS:        rd_mux_C = cfg_drops;
        `KC705_CFG_OWNER:        rd_mux_C = cfg_owner;
        `KC705_CFG_THRU_BPS:     rd_mux_C = cfg_thru;
        `KC705_CFG_RATE_Q_TX:    rd_mux_C = cfg_rate_q_tx;
        `KC705_CFG_RATE_Q_RX:    rd_mux_C = cfg_rate_q_rx;
        default: ;
      endcase
    // STAT: BLOCK_ID, then the frozen words at 0x08 .. 0x6C (CTRL reads 0)
    if (roff == `KC705_STAT_BLOCK_ID) rd_mux_E = `KC705_STAT_BLOCK_ID_RST;
    else if (roff >= 12'h008 && roff <= 12'h06C && roff[1:0] == 2'b00) rd_mux_E = stat_w[32*((roff - 12'h008) >> 2) +: 32];
  end
  wire rd_b2v = pm_rd || roff[11:5] == 7'h10 || roff[11:5] == 7'h11;
  always @(posedge clk) begin
    rd_q_0 <= rd_mux_0;
    rd_q_1 <= rd_mux_1;
    rd_q_2 <= rd_mux_2;
    rd_q_3 <= rd_mux_3;
    rd_q_4 <= rd_mux_4;
    rd_q_5 <= rd_mux_5;
    rd_q_6 <= rd_mux_6;
    rd_q_7 <= rd_mux_7;
    rd_q_8 <= rd_mux_8;
    rd_q_9 <= rd_mux_9;
    rd_q_A <= rd_mux_A;
    rd_q_B <= rd_mux_B;
    rd_q_D <= rd_mux_D;
    rd_q_C <= rd_mux_C;
    rd_q_E <= rd_mux_E;
    rd_q_B2 <= rd_mux_B2; rd_q_b2v <= rd_b2v;
  end
  reg [31:0] rd_mux_q;
  always @(*) begin
    case (rblk)
      4'h0: rd_mux_q = rd_q_0;
      4'h1: rd_mux_q = rd_q_1;
      4'h2: rd_mux_q = rd_q_2;
      4'h3: rd_mux_q = rd_q_3;
      4'h4: rd_mux_q = rd_q_4;
      4'h5: rd_mux_q = rd_q_5;
      4'h6: rd_mux_q = rd_q_6;
      4'h7: rd_mux_q = rd_q_7;
      4'h8: rd_mux_q = rd_q_8;
      4'h9: rd_mux_q = rd_q_9;
      4'hA: rd_mux_q = rd_q_A;
      4'hB: rd_mux_q = rd_q_b2v ? rd_q_B2 : rd_q_B;
      4'hD: rd_mux_q = rd_q_D;
      4'hC: rd_mux_q = rd_q_C;
      4'hE: rd_mux_q = rd_q_E;
      default: rd_mux_q = 32'd0;
    endcase
  end

  always @(posedge clk) begin
    if (rst) begin
      s_axil_arready <= 0; s_axil_rvalid <= 0; s_axil_rresp <= 0; rstage <= 0;
      now_hi_l <= 0; ppsl_hi_l <= 0;
    end else begin
      s_axil_arready <= 0;
      case (rstage)
        2'd0: if (s_axil_arvalid && !s_axil_arready) begin
          ar_addr <= {s_axil_araddr[15:2], 2'b00};
          s_axil_arready <= 1;
          rstage <= 2'd1;
        end
        2'd1: begin                        // RAM read address and read mux registered
          // reading a _LO latches the matching _HI (same clock as the LO value is sampled)
          if (rblk == 4'h2 && roff == `KC705_TIME_NOW_LO)      now_hi_l  <= time_now[63:32];
          if (rblk == 4'h2 && roff == `KC705_TIME_PPS_LAST_LO) ppsl_hi_l <= pps_last[63:32];
          // reading PM_PWR[m] freezes that window's PEAK / CLIPS / DC for the reads that follow
          if (rblk == 4'hB && pm_rd && roff[4:2] == 3'd0) pm_frz[pm_i] <= pm_w[175:32];
          rstage <= 2'd2;
        end
        2'd2: begin
          s_axil_rdata  <= (rblk == 4'h8 && roff < 12'hFF0) ? rd_ram :
                           (HAS_DBG && rblk == 4'hA && roff < 12'h200 && roff != 12'h000) ? mon_rdata : rd_mux_q;
          s_axil_rvalid <= 1;
          rstage <= 2'd3;
        end
        2'd3: if (s_axil_rready) begin s_axil_rvalid <= 0; rstage <= 2'd0; end
      endcase
    end
  end
endmodule
`default_nettype wire
