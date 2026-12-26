// SPDX-License-Identifier: MIT
// KC705 + ADRV9008 data-path core: everything between the ADI JESD transport layers, the DDR3 MIG,
// the XDMA streams and the 10GbE PCS, plus the host register file.
//
// Clock domains
//   dev_clk  245.76 MHz  JESD device clock, 2 samples per channel per clock (SPC = 2)
//   pkt_clk  200 MHz (= ui_clk, T13/O6)     registers, packet framing, transport selection, credits
//   eth_clk  156.25 MHz  XGMII / UDP stack
//   pcie_clk XDMA axi_aclk (AXI-ST H2C/C2H, 128-bit)
//   ui_clk   MIG user clock (AXI4 512-bit)
//
// Time base: time_now is the sample time of the samples on the adc_* and dac_* ports in this cycle.
//
// JESD ports follow the ADI TPL layout: one 32-bit word per converter per clock, earlier sample in
// [15:0]. Converters: 0 = I0, 1 = Q0, 2 = I1, 3 = Q1 (Tx and ORx alike).
`timescale 1ns/1ps
`default_nettype none
module kc705_dp_core #(
  parameter [31:0] FPGA_VERSION = 32'h00_01_0000,
  parameter [31:0] GIT_HASH     = 32'h0000_0000,
  parameter [31:0] BUILD_TIME   = 32'h0000_0000,
  parameter [31:0] CAPS         = 32'h0004_12DF,   // 1 ORx, 2 Tx, DBG|RESAMP|TDD|SC12|DDR3|SFP|PCIE
  parameter        DDR_AW       = 30,
  parameter [31:0] DDR_SIZE     = 32'h3C00_0000,   // burst region size reported in BURST.DDR_SIZE
  parameter [31:0] DDR_BASE     = 32'h0000_0000,   // AXI address of burst offset 0
  parameter [31:0] AXI_WINDOW   = 32'h7C00_0000,   // where the host register window sits on the AXI map
  parameter        TX_FIFO_WORDS  = 16384,    // 256 KB: about 266 us of host data at 983 MB/s (x2)
  parameter        ORX_RING_LOG2  = 0,        // >0: ORx payload buffer is a DDR3 ring of 2^N x 64 B (T9); 21 = 128 MiB
  parameter        TX_RING_LOG2   = 0,        // >0: Tx payload buffer is a DDR3 ring (T9); 20 = 64 MiB
  parameter [31:0] ORX_RING_OFF   = 32'h2C00_0000,   // ring offsets inside the burst region (ddr3-rework-plan.md)
  parameter [31:0] TX_RING_OFF    = 32'h2400_0000,
  parameter        ORX_FIFO_WORDS = 32768,   // 512 KB: 7 packets of 64 KB (a slot needs room for a whole packet)
  parameter        BURST_FIFO_BYTES = 32768,
  parameter        CREDIT_KEEPALIVE = 200000,
  parameter        LOAD_QUIET = 64,                 // dev cycles of no load data before LOAD_DONE acts
  parameter        PANEL_CLK_HZ = 200000000,        // pkt_clk rate for the panel's 1 s / LCD timing (scaled in sims)
  parameter [31:0] FEATURES     = 32'h0000_0000,   // SYS.FEATURES (contract §1.1): only verified features
  parameter [31:0] PKT_CLK_HZ   = 32'd200000000,
  parameter        PCIE_POLL_CLKS = 250000,           // pcie_clk cycles between PCIe link status reads
  parameter        HAS_CFG      = 1,                  // CFG data channel (XDMA channel 1, UDP 49707)
  parameter        HAS_E1G      = 1,                  // 1GbE RJ45 port (register access + CFG over UDP)
  parameter [47:0] E1G_MAC      = 48'h02_0A_35_07_05_02,
  parameter        E1G_TARGET   = "GENERIC",          // "XILINX" on the board (IDDR / ODDR, BUFR)
  parameter        E1G_RST_CLKS = 2000000,            // pkt_clk cycles of PHY reset after power-up (10 ms)
  parameter        MDC_DIV      = 100                 // pkt_clk cycles per MDC half period
) (
  // ---------------------------------------------------------------- clocks / resets
  input  wire         pkt_clk,
  input  wire         pkt_rst,
  input  wire         dev_clk,
  input  wire         dev_rst,
  input  wire         eth_clk,
  input  wire         eth_rst,
  input  wire         pcie_clk,
  input  wire         pcie_rst,
  input  wire         ui_clk,
  input  wire         ui_rst,
  // ---------------------------------------------------------------- register slave (pkt_clk)
  input  wire [15:0]  s_axil_awaddr,
  input  wire         s_axil_awvalid,
  output wire         s_axil_awready,
  input  wire [31:0]  s_axil_wdata,
  input  wire [3:0]   s_axil_wstrb,
  input  wire         s_axil_wvalid,
  output wire         s_axil_wready,
  output wire [1:0]   s_axil_bresp,
  output wire         s_axil_bvalid,
  input  wire         s_axil_bready,
  input  wire [15:0]  s_axil_araddr,
  input  wire         s_axil_arvalid,
  output wire         s_axil_arready,
  output wire [31:0]  s_axil_rdata,
  output wire [1:0]   s_axil_rresp,
  output wire         s_axil_rvalid,
  input  wire         s_axil_rready,
  output wire         mbox_irq,           // pkt_clk pulse, to the MicroBlaze interrupt controller
  // ---------------------------------------------------------------- MON firmware port (fw_clk, MicroBlaze only)
  input  wire         fw_clk,
  input  wire         fw_rst,
  input  wire [11:0]  s_fw_axil_awaddr,
  input  wire         s_fw_axil_awvalid,
  output wire         s_fw_axil_awready,
  input  wire [31:0]  s_fw_axil_wdata,
  input  wire [3:0]   s_fw_axil_wstrb,
  input  wire         s_fw_axil_wvalid,
  output wire         s_fw_axil_wready,
  output wire [1:0]   s_fw_axil_bresp,
  output wire         s_fw_axil_bvalid,
  input  wire         s_fw_axil_bready,
  input  wire [11:0]  s_fw_axil_araddr,
  input  wire         s_fw_axil_arvalid,
  output wire         s_fw_axil_arready,
  output wire [31:0]  s_fw_axil_rdata,
  output wire [1:0]   s_fw_axil_rresp,
  output wire         s_fw_axil_rvalid,
  input  wire         s_fw_axil_rready,
  // ---------------------------------------------------------------- UDP control master (eth_clk)
  output wire [31:0]  m_axil_awaddr,
  output wire         m_axil_awvalid,
  input  wire         m_axil_awready,
  output wire [31:0]  m_axil_wdata,
  output wire [3:0]   m_axil_wstrb,
  output wire         m_axil_wvalid,
  input  wire         m_axil_wready,
  input  wire [1:0]   m_axil_bresp,
  input  wire         m_axil_bvalid,
  output wire         m_axil_bready,
  output wire [31:0]  m_axil_araddr,
  output wire         m_axil_arvalid,
  input  wire         m_axil_arready,
  input  wire [31:0]  m_axil_rdata,
  input  wire [1:0]   m_axil_rresp,
  input  wire         m_axil_rvalid,
  output wire         m_axil_rready,
  // ---------------------------------------------------------------- 10GbE (eth_clk)
  input  wire [63:0]  xgmii_rxd,
  input  wire [7:0]   xgmii_rxc,
  output wire [63:0]  xgmii_txd,
  output wire [7:0]   xgmii_txc,
  input  wire         sfp_up,             // PCS block lock (any clock)
  // ---------------------------------------------------------------- XDMA AXI-ST (pcie_clk)
  // XDMA channel 1: CFG data channel (tie s_h2c1_tvalid / m_c2h1_tready low without it)
  input  wire [127:0] s_h2c1_tdata,
  input  wire         s_h2c1_tvalid,
  output wire         s_h2c1_tready,
  input  wire         s_h2c1_tlast,
  output wire [127:0] m_c2h1_tdata,
  output wire [15:0]  m_c2h1_tkeep,
  output wire         m_c2h1_tvalid,
  input  wire         m_c2h1_tready,
  output wire         m_c2h1_tlast,
  // ---------------------------------------------------------------- 1GbE RJ45 (tie inputs low without it)
  input  wire         g1_clk,            // 125 MHz: 1GbE logic and GMII transmit clock
  input  wire         g1_rst,
  input  wire         gmii_rx_clk,
  input  wire [7:0]   gmii_rxd,
  input  wire         gmii_rx_dv,
  input  wire         gmii_rx_er,
  input  wire         mii_tx_clk,
  output wire         gmii_tx_clk,
  output wire [7:0]   gmii_txd,
  output wire         gmii_tx_en,
  output wire         gmii_tx_er,
  output wire         phy_reset_n,
  output wire         mdc,
  output wire         mdio_o,
  output wire         mdio_t,
  input  wire         mdio_i,
  // register access from the 1GbE control port (g1_clk)
  output wire [31:0]  m_axil_e1g_awaddr,  output wire m_axil_e1g_awvalid, input wire m_axil_e1g_awready,
  output wire [31:0]  m_axil_e1g_wdata,   output wire [3:0] m_axil_e1g_wstrb, output wire m_axil_e1g_wvalid,
  input  wire         m_axil_e1g_wready,  input  wire [1:0] m_axil_e1g_bresp, input wire m_axil_e1g_bvalid,
  output wire         m_axil_e1g_bready,
  output wire [31:0]  m_axil_e1g_araddr,  output wire m_axil_e1g_arvalid, input wire m_axil_e1g_arready,
  input  wire [31:0]  m_axil_e1g_rdata,   input  wire [1:0] m_axil_e1g_rresp, input wire m_axil_e1g_rvalid,
  output wire         m_axil_e1g_rready,
  input  wire         pcie_up,            // user_lnk_up (any clock)
  output wire [18:0]  cfg_mgmt_addr,      // XDMA configuration management port, read only (pcie_link_mon)
  output wire         cfg_mgmt_read,
  input  wire [31:0]  cfg_mgmt_read_data,
  input  wire         cfg_mgmt_done,
  input  wire [127:0] s_h2c_tdata,
  input  wire         s_h2c_tvalid,
  output wire         s_h2c_tready,
  input  wire         s_h2c_tlast,
  output wire [127:0] m_c2h_tdata,
  output wire [15:0]  m_c2h_tkeep,
  output wire         m_c2h_tvalid,
  input  wire         m_c2h_tready,
  output wire         m_c2h_tlast,
  // ---------------------------------------------------------------- JESD TPL (dev_clk)
  input  wire [31:0]  adc_data_0, adc_data_1, adc_data_2, adc_data_3,
  output wire [31:0]  dac_data_0, dac_data_1, dac_data_2, dac_data_3,
  // ---------------------------------------------------------------- misc
  input  wire [56:0]  dna,                // device DNA (static after start-up)
  input  wire         pps_ext,            // asynchronous PPS input
  output wire [3:0]   tdd_pins,           // dev_clk: {lna, pa, orx_en, tx_en}
  output wire [63:0]  time_now_dev,       // dev_clk (for ILA / debug)
  // ---------------------------------------------------------------- KC705 front panel (pkt_clk)
  input  wire         jesd_tx_sync,       // ADRV9008 deframer SYNC~ (asynchronous)
  input  wire         jesd_orx_sync,      // FPGA ORx receiver SYNC~ (asynchronous)
  input  wire         panel_btn,          // centre push button GPIO_SW_C (asynchronous): clears errors
  input  wire [7:0]   ad_gpio,            // ADRV9008 GPIO_7..0 (asynchronous): Talise GPIO monitor outputs for DBG.GPMON
  output wire [7:0]   panel_led,          // GPIO_LED_7..0
  output wire [6:0]   panel_lcd,          // {E, RS, RW, DB7..DB4}
  output wire         panel_led_fw,       // PANEL.CTRL: LEDs belong to the firmware GPIO
  output wire         panel_lcd_fw,       // PANEL.CTRL: LCD belongs to the firmware axi_gpio_lcd
  // ---------------------------------------------------------------- DDR3 (ui_clk)
  input  wire         calib_done,
  output wire [3:0]   m_axi_awid,   output wire [DDR_AW-1:0] m_axi_awaddr, output wire [7:0] m_axi_awlen,
  output wire [2:0]   m_axi_awsize, output wire [1:0] m_axi_awburst, output wire m_axi_awlock,
  output wire [3:0]   m_axi_awcache, output wire [2:0] m_axi_awprot, output wire m_axi_awvalid,
  input  wire         m_axi_awready,
  output wire [511:0] m_axi_wdata,  output wire [63:0] m_axi_wstrb, output wire m_axi_wlast,
  output wire         m_axi_wvalid, input  wire m_axi_wready,
  input  wire [3:0]   m_axi_bid,    input  wire [1:0] m_axi_bresp, input wire m_axi_bvalid,
  output wire         m_axi_bready,
  output wire [3:0]   m_axi_arid,   output wire [DDR_AW-1:0] m_axi_araddr, output wire [7:0] m_axi_arlen,
  output wire [2:0]   m_axi_arsize, output wire [1:0] m_axi_arburst, output wire m_axi_arlock,
  output wire [3:0]   m_axi_arcache, output wire [2:0] m_axi_arprot, output wire m_axi_arvalid,
  input  wire         m_axi_arready,
  input  wire [3:0]   m_axi_rid,    input  wire [511:0] m_axi_rdata, input wire [1:0] m_axi_rresp,
  input  wire         m_axi_rlast,  input  wire m_axi_rvalid, output wire m_axi_rready
);
  localparam TXF_WORDS  = (TX_RING_LOG2  > 0) ? (1 << (TX_RING_LOG2 + 2))  : TX_FIFO_WORDS;
  localparam ORXF_WORDS = (ORX_RING_LOG2 > 0) ? (1 << (ORX_RING_LOG2 + 2)) : ORX_FIFO_WORDS;
  // ================================================================ register file (pkt_clk)
  wire [31:0] r_sample_rate;
  wire [1:0]  r_xport_sel;
  wire [47:0] r_mac;
  wire [31:0] r_ip, r_netmask, r_host_ip, r_credit_interval, r_udp_payload;
  wire [15:0] r_host_rx_port, r_host_tx_port;
  wire [63:0] r_time_set;
  wire        r_time_set_now, r_time_set_pps;
  wire [1:0]  r_pps_src;
  wire        r_tx_enable, r_tx_flush, r_tx_sc12;
  wire [1:0]  r_tx_mask;
  wire        r_orx_enable, r_orx_flush, r_orx_timed, r_orx_sc12;
  // dev_clk reset: registered and replicated (max_fanout) so no single net drives every dev_clk reset
  (* max_fanout = 128 *) reg dev_rst_q = 1'b1;
  always @(posedge dev_clk) dev_rst_q <= dev_rst;

  wire [1:0]  r_orx_mask, r_tx_interp, r_orx_decim, r_tx_src_sel;
  wire        r_orx_mode, d_orx_mode;
  wire [3:0]  r_orx_input, d_orx_input;
  wire [2:0]  r_orx_src;
  localparam HAS_DBG = CAPS[7];
  localparam [31:0] LB_A_LAT = 32'd20;   // DBG loopback A, ORx TPL -> Tx TPL at LB_DELAY 0, ticks (test_dbg_loopback_dev)
  // DBG block (register side)
  wire [15:0] r_cap_ctrl, r_lb_gain, r_lb_timeout, r_pm_clip;
  wire [8:0]  r_lb_ctrl;
  wire [7:0]  r_lb_delay;
  wire [4:0]  r_pm_log2n;
  wire        r_pm_run;
  wire        r_gp_clr;
  wire [9:0]  p_cap_status;
  wire [31:0] p_cap_lat;
  wire [2:0]  p_lb_status;
  wire [5*176-1:0] p_pm;
  wire [6:0]  mon_raddr;
  wire [31:0] mon_rdata;
  wire [8*64+16-1:0] p_gp;
  wire [31:0] r_orx_pkt_bytes;
  wire [63:0] r_orx_start, r_orx_nsamp;
  wire        r_b_arm, r_b_abort, r_b_load, r_b_load_done, r_b_readback;
  wire [2:0]  r_b_mode;
  wire [31:0] r_b_tx_base, r_b_tx_len, r_b_tx_rep, r_b_orx_base, r_b_orx_len;
  wire [63:0] r_b_trig;
  wire [1:0]  r_tdd_ctrl;
  wire [31:0] r_tdd_rx1_on, r_tdd_rx1_off, r_tdd_rx2_on, r_tdd_rx2_off;
  wire        r_tdd_rx_gate;
  wire [31:0] r_tdd_frame, r_tdd_tx_on, r_tdd_tx_off, r_tdd_orx_on, r_tdd_orx_off;
  wire [31:0] r_tdd_pa_on, r_tdd_pa_off, r_tdd_lna_on, r_tdd_lna_off, r_tdd_gpio, r_tdd_pol;

  // status into the register file (pkt_clk)
  wire [1:0]  p_xport_active;
  wire        p_pcie_up, p_sfp_up;
  wire [31:0] p_pcie_link, p_pcie_events;
  wire [15:0]  pz_dbg, x_dbg_ext;
  wire [127:0] x_dbg, t_dbg;
  wire        p_udp_rx, p_udp_tx, p_udp_drop;
  wire [63:0] p_time_now, p_pps_last;
  wire [31:0] p_pps_count;
  wire        p_tx_running, p_tx_in_burst;
  wire [31:0] p_tx_underflows, p_tx_late, p_tx_eob;
  wire        p_tx_seqerr;
  wire [31:0] p_tx_level, p_tx_size, p_tx_last_seq;
  wire        p_orx_running, p_orx_done;
  wire [31:0] p_orx_ovf, p_orx_level, p_orx_lost, p_c2h_level;
  wire [8:0]  p_b_status, p_b_rx_status;
  wire [31:0] p_b_errors, p_b_loaded, p_b_rx_errors;
  wire        r_b_arm_rx, r_b_abort_rx, r_b_readback_rx;
  wire        p_b_rb_busy;
  wire [1:0]  r_panel_ctrl;
  wire        r_panel_clr;
  wire [6:0]  p_panel_err;
  wire [31:0] p_panel_tx_rate, p_panel_orx_rate;

  // E1G block (register side, pkt_clk)
  wire        r_g_en, r_g_phy_rst, r_g_mdio_go, r_g_mdio_wr;
  wire [47:0] r_g_mac;
  wire [31:0] r_g_ip, r_g_mask;
  wire [4:0]  r_g_mdio_phy, r_g_mdio_reg;
  wire [15:0] r_g_mdio_wdata, p_g_mdio_rdata;
  wire        p_g_link, p_g_duplex, p_g_mdio_busy, p_g_rx, p_g_tx, p_g_drop, p_g_err;
  wire [1:0]  p_g_speed;

  // CFG block (register side, pkt_clk)
  wire        r_c_ld_route, r_c_pace, r_c_rb_start, r_c_abort, r_c_ack_now, r_c_clr, r_c_drops_clr, r_c_link_err;
  wire [1:0]  r_c_link;
  wire [31:0] r_c_rate, r_c_rate_tx, r_c_rate_rx, r_c_bucket, r_c_rb_off, r_c_rb_len, r_c_pkt, r_c_host_ip;
  wire [15:0] r_c_host_port, r_c_ack_every;
  wire [6:0]  p_c_status;
  wire [31:0] p_c_ld_expect, p_c_rb_bytes, p_c_tx_pkts, p_c_rx_pkts, p_c_drops, p_c_thru;

  wire             r_stat_snap, r_stat_clr;   // STAT block (T28 / T32, below)
  wire [26*32-1:0] p_stat_w;
  kc705_regs #(
    .FPGA_VERSION(FPGA_VERSION), .GIT_HASH(GIT_HASH), .BUILD_TIME(BUILD_TIME), .CAPS(CAPS),
    .DDR_SIZE(DDR_SIZE), .TX_FIFO_BYTES(TXF_WORDS * 16), .FEATURES(FEATURES), .PKT_CLK_HZ(PKT_CLK_HZ),
    .LB_A_LAT(LB_A_LAT), .HAS_CFG(HAS_CFG), .HAS_E1G(HAS_E1G), .E1G_MAC(E1G_MAC)
  ) u_regs (
    .clk(pkt_clk), .rst(pkt_rst),
    .e1g_en(r_g_en), .e1g_phy_rst(r_g_phy_rst), .e1g_mac(r_g_mac), .e1g_ip(r_g_ip), .e1g_mask(r_g_mask),
    .e1g_mdio_go(r_g_mdio_go), .e1g_mdio_write(r_g_mdio_wr), .e1g_mdio_phy(r_g_mdio_phy),
    .e1g_mdio_reg(r_g_mdio_reg), .e1g_mdio_wdata(r_g_mdio_wdata), .e1g_link(p_g_link), .e1g_speed(p_g_speed),
    .e1g_duplex(p_g_duplex), .e1g_mdio_busy(p_g_mdio_busy), .e1g_mdio_rdata(p_g_mdio_rdata),
    .e1g_rx_p(p_g_rx), .e1g_tx_p(p_g_tx), .e1g_drop_p(p_g_drop), .e1g_err_p(p_g_err),
    .cfg_rb_route(), .cfg_ld_route(r_c_ld_route), .cfg_pace_en(r_c_pace), .cfg_link(r_c_link),
    .cfg_rb_start(r_c_rb_start), .cfg_abort(r_c_abort), .cfg_ack_now(r_c_ack_now), .cfg_clr(r_c_clr),
    .cfg_drops_clr(r_c_drops_clr), .cfg_link_err(r_c_link_err), .cfg_rate_q(r_c_rate),
    .cfg_rate_q_tx(r_c_rate_tx), .cfg_rate_q_rx(r_c_rate_rx), .cfg_bucket_bytes(r_c_bucket),
    .cfg_rb_offset(r_c_rb_off), .cfg_rb_len(r_c_rb_len), .cfg_pkt_bytes(r_c_pkt), .cfg_host_ip(r_c_host_ip),
    .cfg_host_port(r_c_host_port), .cfg_ack_every(r_c_ack_every), .cfg_status(p_c_status),
    .cfg_ld_expect(p_c_ld_expect), .cfg_rb_bytes(p_c_rb_bytes), .cfg_tx_pkts(p_c_tx_pkts),
    .cfg_rx_pkts(p_c_rx_pkts), .cfg_drops(p_c_drops), .cfg_thru(p_c_thru),
    .s_axil_awaddr(s_axil_awaddr), .s_axil_awvalid(s_axil_awvalid), .s_axil_awready(s_axil_awready),
    .s_axil_wdata(s_axil_wdata), .s_axil_wstrb(s_axil_wstrb), .s_axil_wvalid(s_axil_wvalid),
    .s_axil_wready(s_axil_wready), .s_axil_bresp(s_axil_bresp), .s_axil_bvalid(s_axil_bvalid),
    .s_axil_bready(s_axil_bready), .s_axil_araddr(s_axil_araddr), .s_axil_arvalid(s_axil_arvalid),
    .s_axil_arready(s_axil_arready), .s_axil_rdata(s_axil_rdata), .s_axil_rresp(s_axil_rresp),
    .s_axil_rvalid(s_axil_rvalid), .s_axil_rready(s_axil_rready),
    .dna(dna), .sample_rate(r_sample_rate),
    .xport_sel(r_xport_sel), .xport_active(p_xport_active), .pcie_up(p_pcie_up), .sfp_up(p_sfp_up),
    .mac_addr(r_mac), .ip_addr(r_ip), .netmask(r_netmask), .host_ip(r_host_ip),
    .host_rx_port(r_host_rx_port), .host_tx_port(r_host_tx_port), .credit_interval(r_credit_interval),
    .udp_payload(r_udp_payload), .udp_rx_pkt(p_udp_rx), .udp_tx_pkt(p_udp_tx), .udp_drop(p_udp_drop),
    .time_now(p_time_now), .time_set(r_time_set), .time_set_now(r_time_set_now),
    .time_set_pps(r_time_set_pps), .pps_src(r_pps_src), .pps_count(p_pps_count), .pps_last(p_pps_last),
    .tx_enable(r_tx_enable), .tx_flush(r_tx_flush), .tx_chan_mask(r_tx_mask), .tx_sc12(r_tx_sc12),
    .tx_running(p_tx_running), .tx_in_burst(p_tx_in_burst), .tx_underflows(p_tx_underflows),
    .tx_late(p_tx_late), .tx_eob_acks(p_tx_eob), .tx_seqerr(p_tx_seqerr), .tx_fifo_level(p_tx_level),
    .tx_last_seq(p_tx_last_seq),
    .orx_enable(r_orx_enable), .orx_flush(r_orx_flush), .orx_timed(r_orx_timed),
    .orx_chan_mask(r_orx_mask), .orx_sc12(r_orx_sc12), .orx_running(p_orx_running),
    .orx_done(p_orx_done), .orx_overflows(p_orx_ovf), .orx_pkt_bytes(r_orx_pkt_bytes),
    .orx_start_time(r_orx_start), .orx_num_samps(r_orx_nsamp), .orx_fifo_level(p_orx_level),
    .orx_lost_samps(p_orx_lost), .c2h_level(p_c2h_level), .pcie_link(p_pcie_link), .pcie_events(p_pcie_events), .dbg_rb(x_dbg),
    .orx_src(r_orx_src), .tx_interp(r_tx_interp), .tx_src_sel(r_tx_src_sel), .orx_decim(r_orx_decim), .orx_mode(r_orx_mode), .orx_input(r_orx_input),
    .burst_arm(r_b_arm), .burst_abort(r_b_abort), .burst_load(r_b_load), .burst_load_done(r_b_load_done),
    .burst_readback(r_b_readback), .burst_arm_rx(r_b_arm_rx), .burst_abort_rx(r_b_abort_rx),
    .burst_readback_rx(r_b_readback_rx), .burst_rx_status(p_b_rx_status), .burst_rx_errors(p_b_rx_errors), .burst_mode(r_b_mode), .burst_tx_base(r_b_tx_base),
    .burst_tx_len(r_b_tx_len), .burst_tx_repeat(r_b_tx_rep), .burst_orx_base(r_b_orx_base),
    .burst_orx_len(r_b_orx_len), .burst_trig_time(r_b_trig), .burst_status(p_b_status),
    .burst_errors(p_b_errors), .burst_loaded_bytes(p_b_loaded),
    .tdd_ctrl(r_tdd_ctrl), .tdd_rx1_on(r_tdd_rx1_on), .tdd_rx1_off(r_tdd_rx1_off), .tdd_rx2_on(r_tdd_rx2_on), .tdd_rx2_off(r_tdd_rx2_off), .tdd_rx_gate(r_tdd_rx_gate), .tdd_frame_len(r_tdd_frame), .tdd_tx_on(r_tdd_tx_on), .tdd_tx_off(r_tdd_tx_off),
    .tdd_orx_on(r_tdd_orx_on), .tdd_orx_off(r_tdd_orx_off), .tdd_pa_on(r_tdd_pa_on), .tdd_pa_off(r_tdd_pa_off),
    .tdd_lna_on(r_tdd_lna_on), .tdd_lna_off(r_tdd_lna_off), .tdd_gpio_out(r_tdd_gpio),
    .tdd_gpio_pol(r_tdd_pol), .mbox_irq(mbox_irq),
    .panel_ctrl(r_panel_ctrl), .panel_err_clr(r_panel_clr), .panel_errors(p_panel_err),
    .panel_tx_rate(p_panel_tx_rate), .panel_orx_rate(p_panel_orx_rate), .panel_leds(panel_led),
    .dbg_cap_ctrl(r_cap_ctrl), .dbg_cap_status(p_cap_status), .dbg_lb_ctrl(r_lb_ctrl), .dbg_lb_gain(r_lb_gain),
    .dbg_lb_timeout(r_lb_timeout), .dbg_lb_delay(r_lb_delay), .dbg_lb_status(p_lb_status),
    .dbg_cap_lat(p_cap_lat), .dbg_pm_log2n(r_pm_log2n), .dbg_pm_run(r_pm_run), .dbg_pm_clip(r_pm_clip),
    .dbg_pm(p_pm), .dbg_gp(p_gp), .dbg_gp_clr(r_gp_clr), .mon_raddr(mon_raddr), .mon_rdata(mon_rdata),
    .stat_w(p_stat_w), .stat_snap(r_stat_snap), .stat_clr(r_stat_clr));

  // MON storage: the MicroBlaze writes it on its own port, hosts read it through u_regs (read only)
  generate if (HAS_DBG) begin : g_mon
    mon_store u_mon (
      .fw_clk(fw_clk), .fw_rst(fw_rst),
      .s_awaddr(s_fw_axil_awaddr), .s_awvalid(s_fw_axil_awvalid), .s_awready(s_fw_axil_awready),
      .s_wdata(s_fw_axil_wdata), .s_wstrb(s_fw_axil_wstrb), .s_wvalid(s_fw_axil_wvalid),
      .s_wready(s_fw_axil_wready), .s_bresp(s_fw_axil_bresp), .s_bvalid(s_fw_axil_bvalid),
      .s_bready(s_fw_axil_bready), .s_araddr(s_fw_axil_araddr), .s_arvalid(s_fw_axil_arvalid),
      .s_arready(s_fw_axil_arready), .s_rdata(s_fw_axil_rdata), .s_rresp(s_fw_axil_rresp),
      .s_rvalid(s_fw_axil_rvalid), .s_rready(s_fw_axil_rready),
      .rd_clk(pkt_clk), .rd_addr(mon_raddr), .rd_data(mon_rdata));
  end else begin : g_nomon
    // no storage: accept and drop writes, reads return 0
    reg fw_aw = 1'b0, fw_b = 1'b0, fw_r = 1'b0;
    always @(posedge fw_clk) begin
      fw_aw <= s_fw_axil_awvalid && s_fw_axil_wvalid && !fw_aw && !fw_b;
      if (fw_rst) fw_b <= 1'b0; else if (fw_aw) fw_b <= 1'b1; else if (s_fw_axil_bready) fw_b <= 1'b0;
      if (fw_rst) fw_r <= 1'b0; else if (s_fw_axil_arvalid && !fw_r) fw_r <= 1'b1; else if (s_fw_axil_rready) fw_r <= 1'b0;
    end
    assign s_fw_axil_awready = fw_aw; assign s_fw_axil_wready = fw_aw; assign s_fw_axil_bresp = 2'b00;
    assign s_fw_axil_bvalid = fw_b; assign s_fw_axil_arready = s_fw_axil_arvalid && !fw_r;
    assign s_fw_axil_rdata = 32'd0; assign s_fw_axil_rresp = 2'b00; assign s_fw_axil_rvalid = fw_r;
    assign mon_rdata = 32'd0;
  end endgenerate

  // ================================================================ pkt -> dev configuration
  // Settings, enables and command pulses cross together as one shadow register (cdc_shadow, T12):
  // the dev domain loads the whole set at once, so a command never overtakes a setting written
  // before it. Enables and commands keep their short dev-side delay (unchanged timing behaviour).
  wire [31:0] d_sample_rate;
  wire [63:0] d_time_set, d_orx_start, d_orx_nsamp, d_b_trig;
  wire [1:0]  d_pps_src, d_tx_mask, d_orx_mask, d_tdd_ctrl, d_tx_interp, d_orx_decim, d_tx_src_sel;
  wire [2:0]  d_orx_src;
  wire        d_tx_sc12, d_orx_sc12, d_orx_timed;
  wire [31:0] d_orx_pkt_bytes;
  wire [2:0]  d_b_mode;
  wire [31:0] d_b_tx_base, d_b_tx_len, d_b_tx_rep, d_b_orx_base, d_b_orx_len;
  wire [31:0] d_tdd_frame, d_tdd_tx_on, d_tdd_tx_off, d_tdd_orx_on, d_tdd_orx_off;
  wire [31:0] d_tdd_rx1_on, d_tdd_rx1_off, d_tdd_rx2_on, d_tdd_rx2_off;
  wire        d_tdd_rx_gate;
  wire [31:0] d_tdd_pa_on, d_tdd_pa_off, d_tdd_lna_on, d_tdd_lna_off, d_tdd_gpio, d_tdd_pol;
  wire        d_tx_en_raw, d_orx_en_raw;

  // PCIe and UDP packets have different payload sizes
  reg  [31:0] p_pkt_bytes;
  always @(posedge pkt_clk) p_pkt_bytes <= (p_xport_active == 2'd2) ? r_udp_payload : r_orx_pkt_bytes;

  localparam CFG_W = 4+1+128+1+2+32+64*4+2*6+3+3+32+3+32*5+32*11;
  wire [CFG_W+1:0] cfg_q;
  wire [11:0] d_cmd_raw;
  // DBG: an ARM / ARM_RX with CAP_CTRL.EN and CAP_STATUS.CFG_ERR is refused
  wire r_b_arm_ok    = r_b_arm    && !(HAS_DBG && r_cap_ctrl[0] && p_cap_status[0]);
  wire r_b_arm_rx_ok = r_b_arm_rx && !(HAS_DBG && r_cap_ctrl[0] && p_cap_status[0]);
  cdc_shadow #(.W(CFG_W + 2), .NE(12)) u_cfg_dev (.src_clk(pkt_clk), .dst_clk(dev_clk),
    .ev({r_b_readback_rx, r_b_abort_rx, r_b_arm_rx_ok, r_b_readback, r_b_load_done, r_b_load, r_b_abort,
         r_b_arm_ok, r_orx_flush, r_tx_flush, r_time_set_pps, r_time_set_now}),
    .ev_q(d_cmd_raw),
    .d({r_orx_input, r_tdd_rx1_on, r_tdd_rx1_off, r_tdd_rx2_on, r_tdd_rx2_off, r_tdd_rx_gate, r_orx_mode, r_tx_src_sel, r_tx_interp, r_orx_decim, r_sample_rate, r_time_set, r_orx_start, r_orx_nsamp, r_b_trig,
        r_pps_src, r_tx_mask, r_orx_mask, r_orx_src, r_tdd_ctrl,
        r_tx_sc12, r_orx_sc12, r_orx_timed, p_pkt_bytes, r_b_mode,
        r_b_tx_base, r_b_tx_len, r_b_tx_rep, r_b_orx_base, r_b_orx_len,
        r_tdd_frame, r_tdd_tx_on, r_tdd_tx_off, r_tdd_orx_on, r_tdd_orx_off,
        r_tdd_pa_on, r_tdd_pa_off, r_tdd_lna_on, r_tdd_lna_off, r_tdd_gpio, r_tdd_pol,
        r_tx_enable, r_orx_enable}),
    .q(cfg_q));
  assign {d_orx_input, d_tdd_rx1_on, d_tdd_rx1_off, d_tdd_rx2_on, d_tdd_rx2_off, d_tdd_rx_gate, d_orx_mode, d_tx_src_sel, d_tx_interp, d_orx_decim, d_sample_rate, d_time_set, d_orx_start, d_orx_nsamp, d_b_trig,
        d_pps_src, d_tx_mask, d_orx_mask, d_orx_src, d_tdd_ctrl,
        d_tx_sc12, d_orx_sc12, d_orx_timed, d_orx_pkt_bytes, d_b_mode,
        d_b_tx_base, d_b_tx_len, d_b_tx_rep, d_b_orx_base, d_b_orx_len,
        d_tdd_frame, d_tdd_tx_on, d_tdd_tx_off, d_tdd_orx_on, d_tdd_orx_off,
        d_tdd_pa_on, d_tdd_pa_off, d_tdd_lna_on, d_tdd_lna_off, d_tdd_gpio, d_tdd_pol,
        d_tx_en_raw, d_orx_en_raw} = cfg_q;
  // DBG configuration: its own shadow (kept out of u_cfg_dev's fan-out)
  localparam DCFG_W = 16+9+16+16+5+16+8+1;
  wire [DCFG_W-1:0] dcfg_sh, dcfg_q;
  wire d_gp_clr_sh;
  cdc_shadow #(.W(DCFG_W), .NE(1)) u_dcfg_dev (.src_clk(pkt_clk), .dst_clk(dev_clk),
    .d({r_cap_ctrl, r_lb_ctrl, r_lb_gain, r_lb_timeout, r_pm_log2n, r_pm_clip, r_lb_delay, r_pm_run}),
    .ev(r_gp_clr), .q(dcfg_sh), .ev_q(d_gp_clr_sh));
  assign dcfg_q = HAS_DBG ? dcfg_sh : {DCFG_W{1'b0}};
  wire [15:0] d_cap_ctrl, d_lb_gain, d_lb_timeout, d_pm_clip;
  wire [8:0]  d_lb_ctrl;
  wire [4:0]  d_pm_log2n;
  wire [7:0]  d_lb_delay;
  wire        d_pm_run;
  assign {d_cap_ctrl, d_lb_ctrl, d_lb_gain, d_lb_timeout, d_pm_log2n, d_pm_clip, d_lb_delay, d_pm_run} = dcfg_q;
  wire d_gp_clr = HAS_DBG && d_gp_clr_sh;


  reg [11:0] cmd_d1, cmd_d2, cmd_d3, cmd;
  reg [3:0] tx_en_sr, orx_en_sr;
  always @(posedge dev_clk) begin
    cmd_d1 <= d_cmd_raw; cmd_d2 <= cmd_d1; cmd_d3 <= cmd_d2; cmd <= cmd_d3;
    tx_en_sr  <= {tx_en_sr[2:0], d_tx_en_raw};
    orx_en_sr <= {orx_en_sr[2:0], d_orx_en_raw};
  end
  wire c_set_now = cmd[0], c_set_pps = cmd[1], c_tx_flush = cmd[2], c_orx_flush = cmd[3];
  wire c_arm = cmd[4], c_abort = cmd[5], c_load = cmd[6], c_load_done_req = cmd[7], c_readback = cmd[8];
  wire c_arm_rx = cmd[9], c_abort_rx = cmd[10], c_readback_rx = cmd[11];

  // TX.CTRL.FLUSH: drop the Tx engine's enable for a few clocks (empties FIFOs and timed state)
  reg [3:0] tx_flush_cnt;
  always @(posedge dev_clk) begin
    if (dev_rst_q) tx_flush_cnt <= 0;
    else if (c_tx_flush) tx_flush_cnt <= 4'd15;
    else if (tx_flush_cnt != 0) tx_flush_cnt <= tx_flush_cnt - 1;
  end
  wire        b_load_mode;
  wire        d_c_ld_route;     // CFG.CTRL.LD_ROUTE: uploads come from the CFG channel, not the Tx engine
  wire        tx_load = b_load_mode && !d_c_ld_route;
  wire        tx_en = (tx_en_sr[3] || tx_load) && (tx_flush_cnt == 0);
  wire        orx_en_reg = orx_en_sr[3];

  // ================================================================ time base (dev_clk)
  wire [63:0] time_now;
  wire        pps;
  wire [31:0] pps_count;
  wire [63:0] pps_last;
  timekeeper #(.SPC(2)) u_time (
    .clk(dev_clk), .rst(dev_rst_q), .set_val(d_time_set), .set_now(c_set_now), .set_next_pps(c_set_pps),
    .pps_src(d_pps_src), .sample_rate(d_sample_rate), .pps_ext(pps_ext),
    .time_now(time_now), .pps(pps), .pps_count(pps_count), .pps_last(pps_last), .set_armed());
  assign time_now_dev = time_now;
  // DAC time of a word taken this cycle: iq_unpack register (2 ticks), or the interpolator latency
  // (tx_interp.v; measured in test_resample.py)
  reg  [63:0] time_out = 64'd0;   // time_now advances by 2 per clock, so this register equals time_now + lat
  // Interpolated: the DAC delay is 51 / 117 / 225 ticks (tx_interp + the dac_bus register; tx_dly
  // below). tx_interp pulls on a grid phased so that a word stamped T (a multiple of the pull cadence)
  // reaches the DAC at T + 1, so the release offset is delay - 1.
  wire [63:0] tx_lat = (d_tx_interp == 2'd1) ? 64'd50 : (d_tx_interp == 2'd2) ? 64'd116 :
                       (d_tx_interp == 2'd3) ? 64'd224 : 64'd4;
  always @(posedge dev_clk) time_out <= time_now + tx_lat + 64'd2;
  // exact DAC time of a word taken this cycle (no cadence rounding): the burst engine starts its
  // capture at the first played sample's time, so a digital loopback lines up to the tick
  reg  [63:0] play_time = 64'd0;
  wire [63:0] tx_dly = (d_tx_interp == 2'd1) ? 64'd51 : (d_tx_interp == 2'd2) ? 64'd117 :
                       (d_tx_interp == 2'd3) ? 64'd225 : 64'd4;
  always @(posedge dev_clk) play_time <= time_now + tx_dly + 64'd2;

  // ================================================================ Tx path (pkt -> dev)
  wire [127:0] eng_rx_tdata;   // transport -> Tx engine
  wire         eng_rx_tvalid, eng_rx_tready, eng_rx_tlast;
  // skid register between the transport and the Tx engine (pkt_clk timing: the engine's FIFO-full
  // compare no longer reaches the transport's FIFO read enables)
  wire [127:0] eng_q_tdata;
  wire         eng_q_tvalid, eng_q_tready, eng_q_tlast;
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0), .REG_TYPE(2)) u_eng_reg (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata(eng_rx_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(eng_rx_tvalid), .s_axis_tready(eng_rx_tready),
    .s_axis_tlast(eng_rx_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(eng_q_tdata), .m_axis_tkeep(), .m_axis_tvalid(eng_q_tvalid), .m_axis_tready(eng_q_tready),
    .m_axis_tlast(eng_q_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());
  wire         tx_ring_empty;
  wire [127:0] tx_m_tdata, tx_ld_tdata;
  wire         tx_m_tready, tx_m_tvalid, tx_ld_tvalid, tx_ld_tready, tx_ld_tlast;
  wire         tx_in_burst, tx_uf_p, tx_late_p, tx_eob_p, tx_cons_p;
  wire         tx_seqerr_p, tx_bad_p, tx_word_p;
  tx_engine #(.FIFO_WORDS(TXF_WORDS), .RING_LOG2(TX_RING_LOG2), .AW(DDR_AW)) u_tx (
    .ring_empty(tx_ring_empty), .ui_clk(ui_clk), .ui_rst(ui_rst), .ring_base(DDR_BASE + TX_RING_OFF),
    .ra_awaddr(qa_awaddr), .ra_awlen(qa_awlen), .ra_awvalid(qa_awvalid), .ra_awready(qa_awready),
    .ra_wdata(qa_wdata), .ra_wlast(qa_wlast), .ra_wvalid(qa_wvalid), .ra_wready(qa_wready), .ra_bvalid(qa_bvalid),
    .ra_araddr(qa_araddr), .ra_arlen(qa_arlen), .ra_arvalid(qa_arvalid), .ra_arready(qa_arready),
    .ra_rdata(qa_rdata), .ra_rlast(qa_rlast), .ra_rvalid(qa_rvalid), .ra_rready(qa_rready),
    .pkt_clk(pkt_clk), .pkt_rst(pkt_rst),
    .s_axis_tdata(eng_q_tdata), .s_axis_tvalid(eng_q_tvalid), .s_axis_tready(eng_q_tready),
    .s_axis_tlast(eng_q_tlast), .last_seq(p_tx_last_seq), .seqerr_pulse(tx_seqerr_p), .badpkt_pulse(tx_bad_p),
    .fifo_level_bytes(p_tx_level), .fifo_size_bytes(p_tx_size),
    .clk(dev_clk), .rst(dev_rst_q), .enable(tx_en), .fmt_sc12(d_tx_sc12), .load_mode(tx_load),
    .time_now(time_out), .m_axis_tdata(tx_m_tdata), .m_axis_tvalid(tx_m_tvalid), .m_axis_tready(tx_m_tready),
    .m_load_tdata(tx_ld_tdata), .m_load_tvalid(tx_ld_tvalid), .m_load_tready(tx_ld_tready),
    .m_load_tlast(tx_ld_tlast), .in_burst(tx_in_burst), .underflow_pulse(tx_uf_p), .late_pulse(tx_late_p),
    .eob_pulse(tx_eob_p), .consumed_pulse(tx_cons_p), .word_taken(tx_word_p));
  assign p_tx_seqerr = tx_seqerr_p | tx_bad_p;

  // ================================================================ DDR3 burst engine (dev + ui)
  wire [127:0] b_play_tdata, b_rb_tdata;
  wire         b_play_active, b_play_tready, b_rb_tvalid, b_rb_room, b_rb_active, b_err_p;
  wire [8:0]   b_status;
  wire [31:0]  b_loaded;
  wire [63:0]  b_cap_time;
  // two lanes: the TX lane (u_burst: load, play, and the legacy combined play + capture) and the RX lane
  // (u_burst_rx: capture-only and readback). The b_rb_* / b_cap_time signals above are the merged view.
  wire [127:0] t_rb_tdata, x_rb_tdata;
  wire         t_rb_tvalid, x_rb_tvalid, t_rb_active, x_rb_active, t_rb_cfg, x_rb_cfg;
  wire [8:0]   x_status;
  wire         x_err_p, t_cap_busy, x_cap_busy;
  wire [63:0]  t_cap_time, x_cap_time;
  wire [31:0]  x_loaded;
  wire         x_load_mode, x_play_active, x_ld_tready;
  wire [127:0] x_play_tdata;
  reg          cap_from_rx = 1'b0;      // the last capture was armed on the RX lane (its cap_time is the one to use)
  always @(posedge dev_clk)
    if (dev_rst_q || c_arm) cap_from_rx <= 1'b0;
    else if (c_arm_rx) cap_from_rx <= 1'b1;
  wire [127:0] pk_data;
  wire         pk_valid;
  reg  [127:0] pk_data_r;            // registered ORx source (see the ORx section)
  reg          pk_valid_r = 1'b0;
  reg  [63:0]  pk_t_r, pk_tn_r;
  wire [63:0]  pk_t;
  // DBG (dbg_core below): capture tap and loopback outputs
  wire [127:0] g_cap_data, g_lb_dev_bus, g_lb_host_word;
  wire         g_cap_valid, g_lb_dev, g_lb_host, g_lb_zero;
  wire [63:0]  g_cap_time;
  wire [1:0]   g_cap_mask, g_cap_log2;
  wire         d_cap_en = HAS_DBG && d_cap_ctrl[0];

  // load stream of the burst engine: from the Tx engine, or from the CFG channel
  wire [127:0] c_ld_tdata;
  wire         c_ld_tvalid, c_ld_flush;
  wire         b_ld_tready, b_rb_cfg;
  wire         b_ld_tvalid = d_c_ld_route ? (c_ld_tvalid && !c_ld_flush) : tx_ld_tvalid;
  wire [127:0] b_ld_tdata  = d_c_ld_route ? c_ld_tdata : tx_ld_tdata;
  // register slice between the source mux and the engine (timing: 128 bits at 245.76 MHz); held in
  // reset outside LOAD, so nothing is left over after an abort
  wire         ldr_ready, e_ld_tready, e_ld_tvalid;
  wire [127:0] e_ld_tdata;
  reg          ldr_rst = 1'b1;
  always @(posedge dev_clk) ldr_rst <= dev_rst_q || !b_load_mode || c_abort || d_c_abort;
  assign tx_ld_tready = !d_c_ld_route && ldr_ready && !ldr_rst;
  wire         c_ld_tready = c_ld_flush || (d_c_ld_route && ldr_ready && !ldr_rst);
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0), .REG_TYPE(2)) u_ldreg (
    .clk(dev_clk), .rst(ldr_rst), .s_axis_tdata(b_ld_tdata), .s_axis_tkeep(16'hFFFF),
    .s_axis_tvalid(b_ld_tvalid && !ldr_rst), .s_axis_tready(ldr_ready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
    .s_axis_tdest(8'd0), .s_axis_tuser(1'b0), .m_axis_tdata(e_ld_tdata), .m_axis_tkeep(),
    .m_axis_tvalid(e_ld_tvalid), .m_axis_tready(e_ld_tready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(),
    .m_axis_tuser());
  assign b_ld_tready = e_ld_tready;
  wire         d_c_rb_start, d_c_abort;
  wire [31:0]  d_c_rb_off, d_c_rb_len;

  // LOAD_DONE acts only once the Tx engine's load stream has gone quiet: the host sends it after
  // TX.LAST_SEQ shows the last packet accepted, but those words may still be crossing clocks.
  reg        ld_pend;
  reg [7:0]  ld_quiet;
  reg        c_load_done;
  always @(posedge dev_clk) begin
    c_load_done <= 1'b0;
    if (dev_rst_q || c_abort) begin
      ld_pend <= 1'b0; ld_quiet <= 0;
    end else begin
      if (c_load_done_req) ld_pend <= 1'b1;
      ld_quiet <= (b_ld_tvalid || !tx_ring_empty) ? 8'd0 : (ld_quiet == 8'hFF ? ld_quiet : ld_quiet + 1);
      if (ld_pend && ld_quiet >= LOAD_QUIET) begin ld_pend <= 1'b0; c_load_done <= 1'b1; end
    end
  end

  // ---------------- DDR3 lanes -> one AXI master (axi_lane_mux): lane 0 = TX lane, lane 1 = RX lane
  wire [DDR_AW-1:0] ta_awaddr, xa_awaddr, ta_araddr, xa_araddr;
  wire [7:0]   ta_awlen, xa_awlen, ta_arlen, xa_arlen;
  wire         ta_awvalid, xa_awvalid, ta_awready, xa_awready, ta_arvalid, xa_arvalid, ta_arready, xa_arready;
  wire [511:0] ta_wdata, xa_wdata, ta_rdata, xa_rdata;
  wire [63:0]  ta_wstrb, xa_wstrb;
  wire         ta_wlast, xa_wlast, ta_wvalid, xa_wvalid, ta_wready, xa_wready, ta_bvalid, xa_bvalid;
  wire [1:0]   ta_bresp, xa_bresp;
  wire         ta_rlast, xa_rlast, ta_rvalid, xa_rvalid, ta_rready, xa_rready;
  // ring clients (ORx and Tx payload rings, T9): full-strobe writes, constant IDs, bready high
  wire [DDR_AW-1:0] oa_awaddr, qa_awaddr, oa_araddr, qa_araddr;
  wire [7:0]   oa_awlen, qa_awlen, oa_arlen, qa_arlen;
  wire         oa_awvalid, qa_awvalid, oa_awready, qa_awready, oa_arvalid, qa_arvalid, oa_arready, qa_arready;
  wire [511:0] oa_wdata, qa_wdata, oa_rdata, qa_rdata;
  wire         oa_wlast, qa_wlast, oa_wvalid, qa_wvalid, oa_wready, qa_wready, oa_bvalid, qa_bvalid;
  wire         oa_rlast, qa_rlast, oa_rvalid, qa_rvalid, oa_rready, qa_rready;
  wire [3:0]   lm_bvalid, lm_rlast_o, lm_rvalid_o, lm_awready, lm_wready, lm_arready;
  wire [2047:0] lm_rdata_o;
  axi_mux4 #(.AW(DDR_AW)) u_lane_mux (
    .clk(ui_clk), .rst(ui_rst),
    .s_awaddr({qa_awaddr, oa_awaddr, xa_awaddr, ta_awaddr}),
    .s_awlen({qa_awlen, oa_awlen, xa_awlen, ta_awlen}),
    .s_awvalid({qa_awvalid, oa_awvalid, xa_awvalid, ta_awvalid}), .s_awready(lm_awready),
    .s_wdata({qa_wdata, oa_wdata, xa_wdata, ta_wdata}),
    .s_wstrb({{64{1'b1}}, {64{1'b1}}, xa_wstrb, ta_wstrb}),
    .s_wlast({qa_wlast, oa_wlast, xa_wlast, ta_wlast}),
    .s_wvalid({qa_wvalid, oa_wvalid, xa_wvalid, ta_wvalid}), .s_wready(lm_wready),
    .s_araddr({qa_araddr, oa_araddr, xa_araddr, ta_araddr}),
    .s_arlen({qa_arlen, oa_arlen, xa_arlen, ta_arlen}),
    .s_arvalid({qa_arvalid, oa_arvalid, xa_arvalid, ta_arvalid}), .s_arready(lm_arready),
    .s_rdata(lm_rdata_o), .s_rlast(lm_rlast_o), .s_rvalid(lm_rvalid_o),
    .s_rready({qa_rready, oa_rready, xa_rready, ta_rready}), .s_bvalid(lm_bvalid),
    .m_awid(m_axi_awid), .m_awaddr(m_axi_awaddr), .m_awlen(m_axi_awlen), .m_awvalid(m_axi_awvalid),
    .m_awready(m_axi_awready),
    .m_wdata(m_axi_wdata), .m_wstrb(m_axi_wstrb), .m_wlast(m_axi_wlast), .m_wvalid(m_axi_wvalid),
    .m_wready(m_axi_wready),
    .m_bid(m_axi_bid), .m_bresp(m_axi_bresp), .m_bvalid(m_axi_bvalid), .m_bready(m_axi_bready),
    .m_arid(m_axi_arid), .m_araddr(m_axi_araddr), .m_arlen(m_axi_arlen), .m_arvalid(m_axi_arvalid),
    .m_arready(m_axi_arready),
    .m_rid(m_axi_rid), .m_rdata(m_axi_rdata), .m_rresp(m_axi_rresp), .m_rlast(m_axi_rlast),
    .m_rvalid(m_axi_rvalid), .m_rready(m_axi_rready));
  assign m_axi_awsize = 3'd6; assign m_axi_awburst = 2'b01; assign m_axi_awlock = 1'b0;
  assign m_axi_awcache = 4'b0011; assign m_axi_awprot = 3'b000;
  assign m_axi_arsize = 3'd6; assign m_axi_arburst = 2'b01; assign m_axi_arlock = 1'b0;
  assign m_axi_arcache = 4'b0011; assign m_axi_arprot = 3'b000;
  assign ta_awready = lm_awready[0], xa_awready = lm_awready[1], oa_awready = lm_awready[2], qa_awready = lm_awready[3];
  assign ta_wready = lm_wready[0],   xa_wready = lm_wready[1],   oa_wready = lm_wready[2],   qa_wready = lm_wready[3];
  assign ta_arready = lm_arready[0], xa_arready = lm_arready[1], oa_arready = lm_arready[2], qa_arready = lm_arready[3];
  assign ta_bvalid = lm_bvalid[0],   xa_bvalid = lm_bvalid[1],   oa_bvalid = lm_bvalid[2],   qa_bvalid = lm_bvalid[3];
  assign ta_bresp = m_axi_bresp,     xa_bresp = m_axi_bresp;
  assign ta_rdata = lm_rdata_o[511:0], xa_rdata = lm_rdata_o[1023:512], oa_rdata = lm_rdata_o[1535:1024], qa_rdata = lm_rdata_o[2047:1536];
  assign ta_rlast = lm_rlast_o[0],   xa_rlast = lm_rlast_o[1],   oa_rlast = lm_rlast_o[2],   qa_rlast = lm_rlast_o[3];
  assign ta_rvalid = lm_rvalid_o[0], xa_rvalid = lm_rvalid_o[1], oa_rvalid = lm_rvalid_o[2], qa_rvalid = lm_rvalid_o[3];

  burst_engine #(.AW(DDR_AW), .FIFO_BYTES(BURST_FIFO_BYTES)) u_burst (
    .clk(dev_clk), .rst(dev_rst_q), .time_now(time_out), .play_time(play_time),
    .arm(c_arm), .abort(c_abort), .load(c_load), .load_done(c_load_done), .readback(c_readback),
    .mode(d_b_mode), .tx_base(d_b_tx_base + DDR_BASE), .tx_len(d_b_tx_len), .tx_repeat(d_b_tx_rep),
    .orx_base(d_b_orx_base + DDR_BASE), .orx_len(d_b_orx_len), .trig_time(d_b_trig),
    .status(b_status), .cap_busy(t_cap_busy), .err_pulse(b_err_p), .loaded_bytes(b_loaded), .load_mode(b_load_mode),
    .s_load_tdata(e_ld_tdata), .s_load_tvalid(e_ld_tvalid), .s_load_tready(e_ld_tready),
    .cfg_rb_start(1'b0), .cfg_abort(d_c_abort), .cfg_load_sel(d_c_ld_route),
    .cfg_rb_offset(d_c_rb_off), .cfg_rb_len(d_c_rb_len), .rb_cfg(t_rb_cfg),
    .play_active(b_play_active), .m_play_tdata(b_play_tdata), .m_play_tready(b_play_tready),
    .s_cap_data(d_cap_en ? g_cap_data : pk_data_r), .s_cap_valid(d_cap_en ? g_cap_valid : pk_valid_r),
    .s_cap_time(d_cap_en ? g_cap_time : pk_t_r), .cap_time(t_cap_time),
    .m_rb_tdata(t_rb_tdata), .m_rb_tvalid(t_rb_tvalid), .m_rb_room(b_rb_room), .rb_active(t_rb_active),
    .dbg(t_dbg), .dbg_ext(16'd0),
    .ui_clk(ui_clk), .ui_rst(ui_rst), .calib_done(calib_done),
    .m_axi_awid(), .m_axi_awaddr(ta_awaddr), .m_axi_awlen(ta_awlen), .m_axi_awsize(),
    .m_axi_awburst(), .m_axi_awlock(), .m_axi_awcache(),
    .m_axi_awprot(), .m_axi_awvalid(ta_awvalid), .m_axi_awready(ta_awready),
    .m_axi_wdata(ta_wdata), .m_axi_wstrb(ta_wstrb), .m_axi_wlast(ta_wlast), .m_axi_wvalid(ta_wvalid),
    .m_axi_wready(ta_wready), .m_axi_bid(4'd0), .m_axi_bresp(ta_bresp), .m_axi_bvalid(ta_bvalid),
    .m_axi_bready(), .m_axi_arid(), .m_axi_araddr(ta_araddr), .m_axi_arlen(ta_arlen),
    .m_axi_arsize(), .m_axi_arburst(), .m_axi_arlock(),
    .m_axi_arcache(), .m_axi_arprot(), .m_axi_arvalid(ta_arvalid),
    .m_axi_arready(ta_arready), .m_axi_rid(4'd0), .m_axi_rdata(ta_rdata), .m_axi_rresp(2'b00),
    .m_axi_rlast(ta_rlast), .m_axi_rvalid(ta_rvalid), .m_axi_rready(ta_rready));

  // ---------------- RX lane: capture-only and readback, own AXI master (T7)
  // Same engine as the TX lane with the play / load side unused: it can capture and read back while the TX
  // lane loops a waveform. CFG readbacks (the GUI's ORx Capture) always run here. Capture length, region and
  // trigger come from the shared BURST registers; MODE.IMMEDIATE applies, PLAY / CAPTURE do not.
  wire [2:0] x_mode = {d_b_mode[2], 1'b1, 1'b0};
  burst_engine #(.AW(DDR_AW), .FIFO_BYTES(BURST_FIFO_BYTES)) u_burst_rx (
    .clk(dev_clk), .rst(dev_rst_q), .time_now(time_out), .play_time(time_out),
    .arm(c_arm_rx), .abort(c_abort || c_abort_rx), .load(1'b0), .load_done(1'b0), .readback(c_readback_rx),
    .mode(x_mode), .tx_base(32'd0), .tx_len(32'd0), .tx_repeat(32'd1),
    .orx_base(d_b_orx_base + DDR_BASE), .orx_len(d_b_orx_len), .trig_time(d_b_trig),
    .status(x_status), .cap_busy(x_cap_busy), .err_pulse(x_err_p), .loaded_bytes(x_loaded), .load_mode(x_load_mode),
    .s_load_tdata(128'd0), .s_load_tvalid(1'b0), .s_load_tready(x_ld_tready),
    .cfg_rb_start(d_c_rb_start), .cfg_abort(d_c_abort), .cfg_load_sel(1'b0),
    .cfg_rb_offset(d_c_rb_off), .cfg_rb_len(d_c_rb_len), .rb_cfg(x_rb_cfg),
    .play_active(x_play_active), .m_play_tdata(x_play_tdata), .m_play_tready(1'b0),
    .s_cap_data(d_cap_en ? g_cap_data : pk_data_r), .s_cap_valid(d_cap_en ? g_cap_valid : pk_valid_r),
    .s_cap_time(d_cap_en ? g_cap_time : pk_t_r), .cap_time(x_cap_time),
    .m_rb_tdata(x_rb_tdata), .m_rb_tvalid(x_rb_tvalid), .m_rb_room(b_rb_room), .rb_active(x_rb_active),
    .dbg(x_dbg), .dbg_ext(x_dbg_ext),
    .ui_clk(ui_clk), .ui_rst(ui_rst), .calib_done(calib_done),
    .m_axi_awid(), .m_axi_awaddr(xa_awaddr), .m_axi_awlen(xa_awlen), .m_axi_awsize(),
    .m_axi_awburst(), .m_axi_awlock(), .m_axi_awcache(),
    .m_axi_awprot(), .m_axi_awvalid(xa_awvalid), .m_axi_awready(xa_awready),
    .m_axi_wdata(xa_wdata), .m_axi_wstrb(xa_wstrb), .m_axi_wlast(xa_wlast), .m_axi_wvalid(xa_wvalid),
    .m_axi_wready(xa_wready), .m_axi_bid(4'd0), .m_axi_bresp(xa_bresp), .m_axi_bvalid(xa_bvalid),
    .m_axi_bready(), .m_axi_arid(), .m_axi_araddr(xa_araddr), .m_axi_arlen(xa_arlen),
    .m_axi_arsize(), .m_axi_arburst(), .m_axi_arlock(),
    .m_axi_arcache(), .m_axi_arprot(), .m_axi_arvalid(xa_arvalid),
    .m_axi_arready(xa_arready), .m_axi_rid(4'd0), .m_axi_rdata(xa_rdata), .m_axi_rresp(2'b00),
    .m_axi_rlast(xa_rlast), .m_axi_rvalid(xa_rvalid), .m_axi_rready(xa_rready));
  // merged readback view: whichever lane is reading back drives the packetizer / CFG channel
  assign b_rb_active = t_rb_active | x_rb_active;
  assign b_rb_tvalid = t_rb_tvalid | x_rb_tvalid;          // each is gated by its own B_RB state
  assign b_rb_tdata  = x_rb_active ? x_rb_tdata : t_rb_tdata;
  assign b_rb_cfg    = x_rb_active ? x_rb_cfg : t_rb_cfg;
  // capture start time of the last capture (readback header / timestamps), registered for timing
  reg  [63:0] b_cap_time_q = 64'd0;
  always @(posedge dev_clk) b_cap_time_q <= cap_from_rx ? x_cap_time : t_cap_time;
  assign b_cap_time = b_cap_time_q;
  // CFG readbacks wait while any capture is armed / running on either lane (the RX lane may be playing-free)
  wire d_b_rb_busy = x_status[0] | x_status[1] | t_cap_busy;

  // ================================================================ DAC: source select + channel unpack
  wire         up_ready, up_ready_1, up_ready_i;
  wire [127:0] dac_bus, dac_bus_1, dac_bus_i;   // {ch1 t+1, ch0 t+1, ch1 t, ch0 t}, samples {Q,I}
  // DBG.LB_CTRL.TX_SRC = 2: the decimated ORx words replace the Tx stream / playback at the unpacker and
  // interpolator input (which keep pulling at their own cadence; the stream and playback are held)
  // TX.SRC_SEL != 0: per-channel source (DDR3 playback / host stream), merged into 2-channel words by iq_split
  // (static configuration, registered once more for timing: the mask feeds the unpacker and the interpolator)
  reg          split_cfg = 1'b0;
  (* max_fanout = 8 *) reg  [1:0]   tx_mask_eff = 2'b00;
  always @(posedge dev_clk) begin
    split_cfg   <= (d_tx_src_sel != 2'd0);
    tx_mask_eff <= (d_tx_src_sel != 2'd0) ? 2'b11 : d_tx_mask;
  end
  wire         split = split_cfg && !g_lb_host;
  wire [127:0] split_word;
  wire         split_play_take, split_host_take;
  iq_split u_split (.clk(dev_clk), .rst(dev_rst_q), .sel(d_tx_src_sel),
                    .play_word(b_play_tdata), .play_active(b_play_active),
                    .host_word(tx_m_tdata), .host_valid(tx_m_tvalid),
                    .take(up_ready), .word(split_word), .play_take(split_play_take), .host_take(split_host_take));
  wire [127:0] dac_src = g_lb_host ? g_lb_host_word : split ? split_word :
                         b_play_active ? b_play_tdata : (tx_m_tvalid ? tx_m_tdata : 128'd0);
  assign b_play_tready = split ? (split_play_take && !g_lb_host) : (b_play_active && up_ready && !g_lb_host);
  assign tx_m_tready   = split ? (split_host_take && !g_lb_host) : (!b_play_active && up_ready && !g_lb_host);
  // Tx words as the unpacker / interpolator takes them (DBG tap TX_HOST, meter 4, ORX.SRC = 4)
  wire         txh_take = up_ready && (g_lb_host || split || b_play_active || tx_m_tvalid);
  iq_unpack u_unpack (.clk(dev_clk), .rst(dev_rst_q), .chan_mask(tx_mask_eff), .time_now(time_now),
                      .data(dac_src), .ready(up_ready_1), .bus(dac_bus_1));
  // TX.INTERP: host-rate words through x2/x4/x8 halfbands (DDR3 playback too)
  tx_interp u_interp (.clk(dev_clk), .rst(dev_rst_q), .log2d(d_tx_interp), .chan_mask(tx_mask_eff),
                      .time_now(time_now), .word(dac_src), .ready(up_ready_i), .bus(dac_bus_i));
  // static mode bit registered locally (timing: the cfg register sits far from the Tx FIFO / interpolator)
  reg          interp_on = 1'b0;
  always @(posedge dev_clk) interp_on <= (d_tx_interp != 2'd0);
  assign up_ready = interp_on ? up_ready_i : up_ready_1;
  // registered before the DAC TPL (timing; counted in tx_lat)
  reg  [127:0] dac_bus_q = 128'd0;
  // DBG.LB_CTRL.TX_SRC = 1 / 3: the ORx loopback bus or zeros replace the DAC samples
  always @(posedge dev_clk)
    dac_bus_q <= g_lb_dev ? g_lb_dev_bus : g_lb_zero ? 128'd0 : (d_tx_interp != 2'd0) ? dac_bus_i : dac_bus_1;
  assign dac_bus  = dac_bus_q;
  assign dac_data_0 = {dac_bus[79:64],   dac_bus[15:0]};    // I0
  assign dac_data_1 = {dac_bus[95:80],   dac_bus[31:16]};   // Q0
  assign dac_data_2 = {dac_bus[111:96],  dac_bus[47:32]};   // I1
  assign dac_data_3 = {dac_bus[127:112], dac_bus[63:48]};   // Q1

  // ================================================================ ORx: source select + channel pack
  // ORX.SRC: 0 JESD, 1 ramp (I = t, Q = ~t, both channels), 2 digital Tx loopback, 3 DDR3 readback
  wire [127:0] adc_bus = {adc_data_3[31:16], adc_data_2[31:16], adc_data_1[31:16], adc_data_0[31:16],
                          adc_data_3[15:0],  adc_data_2[15:0],  adc_data_1[15:0],  adc_data_0[15:0]};
  wire [15:0]  t0 = time_now[15:0];
  wire [15:0]  t1 = time_now[15:0] + 16'd1;
  wire [127:0] ramp_bus = {~t1, t1, ~t1, t1, ~t0, t0, ~t0, t0};
  reg  [127:0] orx_bus;
  reg  [63:0]  orx_bus_t;
  // T23: with TDD enabled, ORX.MODE = 1 and TDD.RX_CTRL.GATE an Rx slot reads zero outside its window
  wire tdd_rx1_win, tdd_rx2_win;
  reg  rx_gate = 1'b0, rx1_ok = 1'b1, rx2_ok = 1'b1;
  always @(posedge dev_clk) begin
    rx_gate <= d_tdd_rx_gate && d_tdd_ctrl[0] && d_orx_mode;
    rx1_ok  <= !(d_tdd_rx_gate && d_tdd_ctrl[0] && d_orx_mode) || tdd_rx1_win;
    rx2_ok  <= !(d_tdd_rx_gate && d_tdd_ctrl[0] && d_orx_mode) || tdd_rx2_win;
  end
  wire [127:0] rx_gate_mask = {{32{rx2_ok}}, {32{rx1_ok}}, {32{rx2_ok}}, {32{rx1_ok}}};
  always @(posedge dev_clk) begin
    case (d_orx_src)
      3'd1:    orx_bus <= ramp_bus & rx_gate_mask;
      3'd2:    orx_bus <= dac_bus & rx_gate_mask;
      // ORX.MODE = 1 (Rx1 / Rx2): the Rx JESD links are not in this image (T24), the slots read zero
      default: orx_bus <= d_orx_mode ? 128'd0 : adc_bus;
    endcase
    orx_bus_t <= time_now;
  end
  wire [127:0] pk_data_1, pk_data_d;
  wire         pk_valid_1, pk_valid_d;
  wire [63:0]  pk_t_1, pk_t_d;
  iq_pack u_pack (.clk(dev_clk), .rst(dev_rst_q), .chan_mask(d_orx_mask), .bus(orx_bus), .bus_t(orx_bus_t),
                  .data(pk_data_1), .valid(pk_valid_1), .data_t(pk_t_1));
  // ORX.DECIM: /2 /4 /8 halfbands on slot 0, for the stream and DDR3 capture alike
  // two-slot decimation (T17 / T18): ORX.CHAN_MASK = 11 with ORX.DECIM != 0 decimates both slots
  wire [127:0] pk_data_d2;
  wire         pk_valid_d2;
  wire [63:0]  pk_t_d2;
  orx_decim2 u_decim2 (.clk(dev_clk), .rst(dev_rst_q), .log2d(d_orx_decim), .bus(orx_bus), .bus_t(orx_bus_t),
                       .data(pk_data_d2), .valid(pk_valid_d2), .data_t(pk_t_d2),
                       .s0_data(pk_data_d), .s0_valid(pk_valid_d), .s0_t(pk_t_d));
  wire         decim_on = (d_orx_decim != 2'd0);
  reg          decim2 = 1'b0;                                    // both slots, decimated
  always @(posedge dev_clk) decim2 <= (d_orx_decim != 2'd0) && (d_orx_mask == 2'b11);
  // ORX.SRC = 4 (DBG interface loopback): the Tx words before TX.INTERP, stamped with their DAC time
  reg          src_txh = 1'b0;
  always @(posedge dev_clk) src_txh <= HAS_DBG && (d_orx_src == 3'd4);
  assign pk_data  = src_txh ? dac_src  : decim2 ? pk_data_d2  : decim_on ? pk_data_d  : pk_data_1;
  assign pk_valid = src_txh ? txh_take : decim2 ? pk_valid_d2 : decim_on ? pk_valid_d : pk_valid_1;
  assign pk_t     = src_txh ? play_time : decim2 ? pk_t_d2     : decim_on ? pk_t_d     : pk_t_1;
  // ORX.SRC = 4 carries the Tx words as the Tx stream packs them (TX.CHAN_MASK slots)
  wire [1:0] orx_mask_eff = src_txh ? tx_mask_eff : decim2 ? 2'b11 : decim_on ? 2'b01 : d_orx_mask;
  wire one_ch = (orx_mask_eff != 2'b11);
  // one register stage between the ORx sources and the packetizer / DDR3 capture (timing); the
  // timestamps travel with the data, so nothing downstream sees the extra clock
  always @(posedge dev_clk) begin
    pk_data_r  <= pk_data;
    pk_valid_r <= pk_valid && !dev_rst_q;
    pk_t_r     <= pk_t;
    pk_tn_r    <= pk_t + ((one_ch && !decim_on && !src_txh) ? 64'd2 : 64'd0);
  end

  // ================================================================ ORx packetizer (dev -> pkt)
  // DDR3 readback (BURST.CTRL.READBACK, or ORX.SRC = 3 for the same data) borrows the packetizer:
  // the capture is replayed as a finite stream stamped from the capture start time, with EOB.
  wire        pz_done, pz_running, pz_room, pz_ovf_p;
  wire [31:0] pz_lost;
  reg         rb_en;
  // readback words registered once before the packetizer (timing: the read FIFO's tvalid fanned out to the slot
  // logic). The packetizer's has_room keeps win_max + 16 words free, so the words in flight here always fit.
  reg         rb_v_q = 1'b0;
  reg [127:0] rb_d_q = 128'd0;
  always @(posedge dev_clk) begin rb_v_q <= b_rb_tvalid && !b_rb_cfg; rb_d_q <= b_rb_tdata; end
  wire [31:0] rb_words = d_b_orx_len >> 4;
  // a DBG tap capture replays with the slot mask and sample spacing latched at ARM
  reg         rb_dbg = 1'b0;
  reg  [1:0]  rb_dbg_mask = 2'b01, rb_dbg_log2 = 2'd0;
  always @(posedge dev_clk)
    if (c_arm || c_arm_rx) begin rb_dbg <= d_cap_en; rb_dbg_mask <= g_cap_mask; rb_dbg_log2 <= g_cap_log2; end
  wire        rb_use_dbg = rb_en && rb_dbg;
  wire [1:0]  pz_mask = rb_use_dbg ? rb_dbg_mask : orx_mask_eff;
  wire [1:0]  pz_log2 = rb_use_dbg ? rb_dbg_log2 : src_txh ? d_tx_interp : d_orx_decim;
  wire        rb_one_ch = rb_dbg ? (rb_dbg_mask != 2'b11) : one_ch;
  wire [63:0] rb_samps = rb_one_ch ? {30'd0, rb_words, 2'b00} : {31'd0, rb_words, 1'b0};   // host samples
  always @(posedge dev_clk) begin
    if (dev_rst_q || c_abort || c_abort_rx) rb_en <= 1'b0;
    else if ((c_readback || c_readback_rx) && !orx_en_reg) rb_en <= 1'b1;
    else if (rb_en && pz_done && !(b_rb_active && !b_rb_cfg)) rb_en <= 1'b0;
  end
  // registered (timing: packetizer state -> burst engine FSM was a 14-level dev_clk path); has_room
  // already keeps a 16-word margin, so one more clock of latency cannot overfill the FIFO
  reg b_rb_room_q = 1'b0;
  always @(posedge dev_clk) b_rb_room_q <= rb_en && pz_running && pz_room && !dev_rst_q;
  wire c_rb_room;
  assign x_dbg_ext = {pz_running, pz_done, rb_en, b_rb_room_q, pz_dbg[11:0]};
  assign b_rb_room = b_rb_cfg ? c_rb_room : b_rb_room_q;

  wire [127:0] pz_m_tdata;
  wire         pz_m_tvalid, pz_m_tready, pz_m_tlast;
  wire         pz_st_in, pz_st_kept;
  wire [31:0]  pz_level;
  orx_packetizer #(.FIFO_WORDS(ORXF_WORDS), .RING_LOG2(ORX_RING_LOG2), .AW(DDR_AW)) u_pz (
    .ui_clk(ui_clk), .ui_rst(ui_rst), .ring_base(DDR_BASE + ORX_RING_OFF),
    .ra_awaddr(oa_awaddr), .ra_awlen(oa_awlen), .ra_awvalid(oa_awvalid), .ra_awready(oa_awready),
    .ra_wdata(oa_wdata), .ra_wlast(oa_wlast), .ra_wvalid(oa_wvalid), .ra_wready(oa_wready), .ra_bvalid(oa_bvalid),
    .ra_araddr(oa_araddr), .ra_arlen(oa_arlen), .ra_arvalid(oa_arvalid), .ra_arready(oa_arready),
    .ra_rdata(oa_rdata), .ra_rlast(oa_rlast), .ra_rvalid(oa_rvalid), .ra_rready(oa_rready),
    .clk(dev_clk), .rst(dev_rst_q), .pkt_clk(pkt_clk), .pkt_rst(pkt_rst),
    .enable(rb_en || orx_en_reg), .flush(c_orx_flush), .timed(rb_en ? 1'b0 : d_orx_timed),
    .start_time(d_orx_start), .num_samps(rb_en ? rb_samps : d_orx_nsamp), .chan_mask(pz_mask),
    .fmt_sc12(d_orx_sc12), .pkt_bytes(d_orx_pkt_bytes), .src_rx(d_orx_mode), .orx_in(d_orx_input), .tpw_log2(pz_log2),
    .time_now(rb_en ? b_cap_time : pk_tn_r),
    .s_time(rb_en ? b_cap_time : pk_t_r),
    .s_data(rb_en ? rb_d_q : pk_data_r), .s_valid(rb_en ? rb_v_q : pk_valid_r),
    .m_axis_tdata(pz_m_tdata), .m_axis_tvalid(pz_m_tvalid), .m_axis_tready(pz_m_tready),
    .m_axis_tlast(pz_m_tlast), .running(pz_running), .done(pz_done), .ovf_pulse(pz_ovf_p), .lost_samps(pz_lost),
    .fifo_level_bytes(pz_level), .has_room(pz_room), .dbg(pz_dbg), .st_in(pz_st_in), .st_kept(pz_st_kept));

  // ================================================================ DBG: taps, loopbacks, meters, GPIO monitor
  wire [2:0]          g_lb_status;
  wire [5*176-1:0]    g_pm;
  wire [8*64+16-1:0]  g_gp;
  generate if (HAS_DBG) begin : g_dbg
    dbg_core u_dbg (
      .clk(dev_clk), .rst(dev_rst_q), .time_now(time_now),
      .adc_bus(adc_bus), .orx_bus(orx_bus), .dac_bus(dac_bus),
      .orxh_data(pk_data_r), .orxh_valid(pk_valid_r), .orxh_time(pk_t_r), .orxh_mask(orx_mask_eff),
      .orxh_log2(src_txh ? d_tx_interp : d_orx_decim),
      .txh_data(dac_src), .txh_valid(txh_take), .txh_time(play_time), .txh_mask(tx_mask_eff), .txh_log2(d_tx_interp),
      // Rx1 / Rx2 meters: the Rx slots of the stream in ORX.MODE = 1 (digital sources until the Rx JESD links, T24)
      .rx_bus({orx_bus[127:96], orx_bus[63:32], orx_bus[95:64], orx_bus[31:0]}), .rx_valid({2{d_orx_mode}}),
      .dec_data(pk_data_d), .dec_valid(pk_valid_d), .pps(pps), .gpio_async(ad_gpio),
      .cap_ctrl(d_cap_ctrl), .lb_ctrl(d_lb_ctrl), .lb_gain(d_lb_gain), .lb_timeout(d_lb_timeout),
      .lb_delay(d_lb_delay), .pm_log2n(d_pm_log2n), .pm_run(d_pm_run), .pm_clip(d_pm_clip), .gp_clr(d_gp_clr),
      .cap_data(g_cap_data), .cap_valid(g_cap_valid), .cap_time(g_cap_time), .cap_mask(g_cap_mask),
      .cap_log2(g_cap_log2),
      .lb_dev_active(g_lb_dev), .lb_dev_bus(g_lb_dev_bus), .lb_host_active(g_lb_host),
      .lb_host_pull(up_ready), .lb_host_word(g_lb_host_word), .lb_zero(g_lb_zero), .lb_status(g_lb_status),
      .pm_res(g_pm), .gp_res(g_gp));
    cdc_snapshot #(.W(5*176)) u_s_pm (.src_clk(dev_clk), .d(g_pm), .dst_clk(pkt_clk), .q(p_pm));
    cdc_snapshot #(.W(8*64+16)) u_s_gp (.src_clk(dev_clk), .d(g_gp), .dst_clk(pkt_clk), .q(p_gp));
    cdc_bits #(.W(3)) u_s_lb (.clk(pkt_clk), .d(g_lb_status), .q(p_lb_status));
  end else begin : g_nodbg
    assign g_cap_data = 128'd0; assign g_cap_valid = 1'b0; assign g_cap_time = 64'd0;
    assign g_cap_mask = 2'b01; assign g_cap_log2 = 2'd0;
    assign g_lb_dev = 1'b0; assign g_lb_dev_bus = 128'd0; assign g_lb_host = 1'b0; assign g_lb_host_word = 128'd0;
    assign g_lb_zero = 1'b0; assign g_lb_status = 3'd0; assign g_pm = 0; assign g_gp = 0;
    assign p_pm = 0; assign p_gp = 0; assign p_lb_status = 3'd0;
  end endgenerate

  // ================================================================ STAT (T28 conservation counters, T32 peak / clip)
  wire        d_stat_snap, d_stat_clr;
  cdc_pulse u_cst0 (.src_clk(pkt_clk), .src_pulse(r_stat_snap), .dst_clk(dev_clk), .dst_pulse(d_stat_snap));
  cdc_pulse u_cst1 (.src_clk(pkt_clk), .src_pulse(r_stat_clr),  .dst_clk(dev_clk), .dst_pulse(d_stat_clr));
  wire [15:0]  st_dseq;
  wire [47:0]  st_orx_w, st_kept_w, st_tx_w, st_c2h_b, st_h2c_b;
  wire [79:0]  st_peak;
  wire [159:0] st_clips;
  wire [31:0]  st_pz_p, st_c2h_p, st_c2h_s, st_h2c_p;
  // ports: 0 ORX_JESD (slot 0), 1 RX1 (ADRV9009, T24), 2 TX1, 3 TX2, 4 RX2
  stat_dev #(.NP(5)) u_stat_dev (.clk(dev_clk), .snap(d_stat_snap), .clr(d_stat_clr),
    .orx_in(pz_st_in), .orx_kept(pz_st_kept), .tx_taken(tx_word_p),
    .port({orx_bus[127:96], orx_bus[63:32], dac_bus[127:96], dac_bus[63:32], dac_bus[95:64], dac_bus[31:0],
           orx_bus[95:64], orx_bus[31:0], adc_bus[95:64], adc_bus[31:0]}),
    .port_valid({d_orx_mode, 1'b1, 1'b1, d_orx_mode, 1'b1}), .clip(d_pm_clip),
    .seq(st_dseq), .orx_words(st_orx_w), .orx_kept_words(st_kept_w), .tx_words(st_tx_w), .peak(st_peak), .clips(st_clips));
  wire [16+48+48+48+80+160-1:0] st_dev_p;
  cdc_snapshot #(.W(16+48+48+48+80+160)) u_s_stat (.src_clk(dev_clk), .d({st_dseq, st_orx_w, st_kept_w, st_tx_w, st_peak, st_clips}),
                                                .dst_clk(pkt_clk), .q(st_dev_p));
  wire [15:0]  p_st_dseq;
  wire [47:0]  p_st_orx_w, p_st_kept_w, p_st_tx_w;
  wire [79:0]  p_st_peak;
  wire [159:0] p_st_clips;
  assign {p_st_dseq, p_st_orx_w, p_st_kept_w, p_st_tx_w, p_st_peak, p_st_clips} = st_dev_p;
  // packetizer side (pkt_clk)
  wire [15:0] st_pseq_k;
  stat_pkt u_stat_pkt (.clk(pkt_clk), .snap(r_stat_snap), .clr(r_stat_clr),
    .pz_tvalid(pz_m_tvalid), .pz_tready(pz_m_tready), .pz_tlast(pz_m_tlast),
    .c2h_tvalid(1'b0), .c2h_tready(1'b0), .c2h_tlast(1'b0), .h2c_tvalid(1'b0), .h2c_tready(1'b0), .h2c_tlast(1'b0),
    .seq(st_pseq_k), .pz_pkts(st_pz_p), .c2h_pkts(), .c2h_beats(), .c2h_stall_max(), .h2c_pkts(), .h2c_beats());
  // XDMA side (pcie_clk): the C2H / H2C streams run in the XDMA user clock
  wire x_stat_snap, x_stat_clr;
  wire [7:0]  st_xseq;
  cdc_pulse u_cst2 (.src_clk(pkt_clk), .src_pulse(r_stat_snap), .dst_clk(pcie_clk), .dst_pulse(x_stat_snap));
  cdc_pulse u_cst3 (.src_clk(pkt_clk), .src_pulse(r_stat_clr),  .dst_clk(pcie_clk), .dst_pulse(x_stat_clr));
  wire [15:0] x_st_seq;
  wire [31:0] x_st_c2h_p, x_st_c2h_s, x_st_h2c_p;
  wire [47:0] x_st_c2h_b, x_st_h2c_b;
  stat_pkt u_stat_pcie (.clk(pcie_clk), .snap(x_stat_snap), .clr(x_stat_clr),
    .pz_tvalid(1'b0), .pz_tready(1'b0), .pz_tlast(1'b0),
    .c2h_tvalid(m_c2h_tvalid), .c2h_tready(m_c2h_tready), .c2h_tlast(m_c2h_tlast),
    .h2c_tvalid(s_h2c_tvalid), .h2c_tready(s_h2c_tready), .h2c_tlast(s_h2c_tlast),
    .seq(x_st_seq), .pz_pkts(), .c2h_pkts(x_st_c2h_p), .c2h_beats(x_st_c2h_b), .c2h_stall_max(x_st_c2h_s),
    .h2c_pkts(x_st_h2c_p), .h2c_beats(x_st_h2c_b));
  cdc_snapshot #(.W(8+32*3+48*2)) u_s_stx (.src_clk(pcie_clk),
    .d({x_st_seq[7:0], x_st_c2h_p, x_st_c2h_s, x_st_h2c_p, x_st_c2h_b, x_st_h2c_b}), .dst_clk(pkt_clk),
    .q({st_xseq, st_c2h_p, st_c2h_s, st_h2c_p, st_c2h_b, st_h2c_b}));
  wire [15:0] st_pseq = {st_xseq, st_pseq_k[7:0]};
  // STAT words 0x08 .. 0x6C (word k at offset 0x08 + 4k)
  wire [32*26-1:0] stw = {
    p_st_clips[159:128], {16'd0, p_st_peak[79:64]}, p_st_clips[127:96], {16'd0, p_st_peak[63:48]},   // 0x6C .. 0x60
    p_st_clips[95:64],   {16'd0, p_st_peak[47:32]}, p_st_clips[63:32],  {16'd0, p_st_peak[31:16]},   // 0x5C .. 0x50
    p_st_clips[31:0],    {16'd0, p_st_peak[15:0]},                                                    // 0x4C, 0x48
    {16'd0, st_h2c_b[47:32]}, st_h2c_b[31:0], st_h2c_p, st_c2h_s,                                     // 0x44 .. 0x38
    {16'd0, st_c2h_b[47:32]}, st_c2h_b[31:0], st_c2h_p, st_pz_p,                                      // 0x34 .. 0x28
    {16'd0, p_st_tx_w[47:32]}, p_st_tx_w[31:0], {16'd0, p_st_kept_w[47:32]}, p_st_kept_w[31:0],        // 0x24 .. 0x18
    {16'd0, p_st_orx_w[47:32]}, p_st_orx_w[31:0], 32'd0, {p_st_dseq, st_pseq}};                       // 0x14 .. 0x08
  assign p_stat_w = stw;
  // CAP_STATUS from the register-side settings (what an ARM now would latch)
  // taps: 0 ORX_JESD, 1 ORX_SRC, 2 ORX_HOST, 3 TX_JESD, 4 TX_HOST, 5 TX_LB_SRC, 6 RAMP
  wire [3:0] p_tap_a = r_cap_ctrl[11:8], p_tap_b = r_cap_ctrl[15:12];
  wire       p_lb_b  = (r_lb_ctrl[1:0] == 2'd2);       // loopback mode B: TX_LB_SRC is host rate
  wire p_dev_a = (p_tap_a == 4'd0) || (p_tap_a == 4'd1) || (p_tap_a == 4'd3) || (p_tap_a == 4'd6) ||
                 (p_tap_a == 4'd5 && !p_lb_b);
  wire p_dev_b = (p_tap_b == 4'd0) || (p_tap_b == 4'd1) || (p_tap_b == 4'd3) || (p_tap_b == 4'd6) ||
                 (p_tap_b == 4'd5 && !p_lb_b);
  wire p_txh_a = (p_tap_a == 4'd4) || (p_tap_a == 4'd5 && p_lb_b);
  wire p_dual_ok = r_cap_ctrl[1] && p_dev_a && p_dev_b;
  wire p_cap_err = (p_tap_a > 4'd6) || (r_cap_ctrl[1] && !p_dual_ok);
  wire [1:0] p_cap_mask = (p_tap_a == 4'd2) ? ((r_orx_src == 3'd4) ? r_tx_mask :
                                               (r_orx_decim != 2'd0) ? 2'b01 : r_orx_mask) :
                          p_txh_a ? r_tx_mask : p_dual_ok ? 2'b11 : 2'b01;
  wire [1:0] p_cap_log2 = (p_tap_a == 4'd2) ? ((r_orx_src == 3'd4) ? r_tx_interp : r_orx_decim) :
                          p_txh_a ? r_tx_interp : 2'd0;
  assign p_cap_status = HAS_DBG ? {p_cap_mask, 2'b00, p_cap_log2, 3'b000, p_cap_err} : 10'd0;
  // CAP_LAT (informative): clocks from the tap to the capture output, in ticks; host taps 2 clocks
  assign p_cap_lat = !HAS_DBG ? 32'd0 : (p_tap_a == 4'd2 || p_txh_a) ? 32'd4 : 32'd8;

  // ================================================================ TDD (dev_clk)
  tdd_ctrl #(.SPC(2)) u_tdd (
    .clk(dev_clk), .rst(dev_rst_q), .enable(d_tdd_ctrl[0]), .sync_pps(d_tdd_ctrl[1]), .pps(pps),
    .frame_len(d_tdd_frame), .tx_on(d_tdd_tx_on), .tx_off(d_tdd_tx_off), .orx_on(d_tdd_orx_on),
    .orx_off(d_tdd_orx_off), .pa_on(d_tdd_pa_on), .pa_off(d_tdd_pa_off), .lna_on(d_tdd_lna_on),
    .lna_off(d_tdd_lna_off), .gpio_out(d_tdd_gpio), .gpio_pol(d_tdd_pol), .rx1_on(d_tdd_rx1_on), .rx1_off(d_tdd_rx1_off), .rx2_on(d_tdd_rx2_on), .rx2_off(d_tdd_rx2_off),
    .tx_win(), .orx_win(), .rx1_win(tdd_rx1_win), .rx2_win(tdd_rx2_win),
    .pins(tdd_pins));

  // ================================================================ dev -> pkt status
  cdc_snapshot #(.W(64)) u_s_time (.src_clk(dev_clk), .d(time_now),  .dst_clk(pkt_clk), .q(p_time_now));
  cdc_snapshot #(.W(64)) u_s_ppsl (.src_clk(dev_clk), .d(pps_last),  .dst_clk(pkt_clk), .q(p_pps_last));
  cdc_snapshot #(.W(32)) u_s_ppsc (.src_clk(dev_clk), .d(pps_count), .dst_clk(pkt_clk), .q(p_pps_count));
  cdc_snapshot #(.W(32)) u_s_olvl (.src_clk(dev_clk), .d(pz_level),  .dst_clk(pkt_clk), .q(p_orx_level));
  cdc_snapshot #(.W(32)) u_s_bld  (.src_clk(dev_clk), .d(b_loaded),  .dst_clk(pkt_clk), .q(p_b_loaded));
  cdc_count #(.W(32)) u_n_uf  (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_uf_p),   .dst_clk(pkt_clk), .dst_count(p_tx_underflows));
  cdc_count #(.W(32)) u_n_lt  (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_late_p), .dst_clk(pkt_clk), .dst_count(p_tx_late));
  cdc_count #(.W(32)) u_n_eob (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_eob_p),  .dst_clk(pkt_clk), .dst_count(p_tx_eob));
  cdc_snapshot #(.W(32)) u_n_lost (.src_clk(dev_clk), .d(pz_lost), .dst_clk(pkt_clk), .q(p_orx_lost));
  cdc_count #(.W(32)) u_n_ovf (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(pz_ovf_p),  .dst_clk(pkt_clk), .dst_count(p_orx_ovf));
  cdc_count #(.W(32)) u_n_be  (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(b_err_p),   .dst_clk(pkt_clk), .dst_count(p_b_errors));
  cdc_count #(.W(32)) u_n_bex (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(x_err_p),   .dst_clk(pkt_clk), .dst_count(p_b_rx_errors));
  wire [8:0] p_b_rx_raw;
  cdc_bits  #(.W(10)) u_st_rx (.clk(pkt_clk), .d({d_b_rb_busy, x_status}), .q({p_b_rb_busy, p_b_rx_raw}));
  // Tx packets consumed (credit pacing): count in dev, react to count changes in pkt
  wire [31:0] p_cons_cnt;
  cdc_count #(.W(32)) u_n_cons (.src_clk(dev_clk), .src_rst(dev_rst_q), .src_pulse(tx_cons_p), .dst_clk(pkt_clk), .dst_count(p_cons_cnt));
  wire [8:0] p_b_status_raw;
  cdc_bits #(.W(1+1+1+1+9)) u_st_pkt (.clk(pkt_clk),
    .d({tx_en, tx_in_burst, pz_running | rb_en, pz_done, b_status}),
    .q({p_tx_running, p_tx_in_burst, p_orx_running, p_orx_done, p_b_status_raw}));
  // BURST.STATUS right after a command: hide the previous DONE until the command has reached the
  // engine and its status has come back, so "poll until DONE" never sees a stale DONE.
  reg [6:0] b_cmd_hold;
  always @(posedge pkt_clk) begin
    if (pkt_rst) b_cmd_hold <= 0;
    else if (r_b_arm_ok || r_b_readback || r_b_load || r_b_load_done) b_cmd_hold <= 7'd100;
    else if (b_cmd_hold != 0) b_cmd_hold <= b_cmd_hold - 1;
  end
  reg [6:0] b_rx_hold;
  always @(posedge pkt_clk) begin
    if (pkt_rst) b_rx_hold <= 0;
    else if (r_b_arm_rx_ok || r_b_readback_rx) b_rx_hold <= 7'd100;
    else if (b_rx_hold != 0) b_rx_hold <= b_rx_hold - 1;
  end
  assign p_b_rx_status = (b_rx_hold != 0) ? (p_b_rx_raw & ~9'h004) : p_b_rx_raw;
  assign p_b_status = (b_cmd_hold != 0) ? (p_b_status_raw & ~9'h004) : p_b_status_raw;
  cdc_bits #(.W(2)) u_up (.clk(pkt_clk), .d({pcie_up, sfp_up}), .q({p_pcie_up, p_sfp_up}));
  pcie_link_mon #(.POLL_CLKS(PCIE_POLL_CLKS)) u_plink (
    .pcie_clk(pcie_clk), .pcie_rstn(!pcie_rst), .cfg_addr(cfg_mgmt_addr), .cfg_read(cfg_mgmt_read),
    .cfg_read_data(cfg_mgmt_read_data), .cfg_done(cfg_mgmt_done), .pkt_clk(pkt_clk), .pkt_rst(pkt_rst),
    .link_up(p_pcie_up), .pcie_link(p_pcie_link), .pcie_events(p_pcie_events));

  // ================================================================ front panel (LEDs, LCD)
  // JESD-side data counted in 16-byte units in the device domain: a host-rate word to the DAC is
  // 2^INTERP JESD words; a host-rate ORx word came from 2^DECIM JESD words.
  reg  [31:0] d_tx_units = 32'd0, d_orx_units = 32'd0;
  reg  [27:0] d_hb = 28'd0;
  // (the take / valid conditions are registered first: they come from the DAC handshake, a tight path)
  reg         d_tx_take_q = 1'b0, d_orx_take_q = 1'b0;
  reg  [3:0]  d_tx_inc = 4'd1, d_orx_inc = 4'd1;
  always @(posedge dev_clk) begin
    d_hb <= d_hb + 1;
    d_tx_take_q  <= (b_play_active && up_ready) || tx_word_p;
    d_orx_take_q <= pk_valid_r && pz_running && !rb_en;
    d_tx_inc  <= 4'd1 << d_tx_interp;
    d_orx_inc <= 4'd1 << d_orx_decim;
    if (d_tx_take_q)  d_tx_units  <= d_tx_units  + d_tx_inc;
    if (d_orx_take_q) d_orx_units <= d_orx_units + d_orx_inc;
  end
  wire [31:0] p_tx_units, p_orx_units;
  cdc_snapshot #(.W(64)) u_s_units (.src_clk(dev_clk), .d({d_tx_units, d_orx_units}), .dst_clk(pkt_clk),
                                    .q({p_tx_units, p_orx_units}));
  status_panel #(.CLK_HZ(PANEL_CLK_HZ)) u_panel (
    .clk(pkt_clk), .rst(pkt_rst),
    .tx_sync_a(jesd_tx_sync), .orx_sync_a(jesd_orx_sync), .btn_clear_a(panel_btn), .dev_hb_a(d_hb[27]),
    .pcie_up(p_pcie_up), .sfp_up(p_sfp_up), .tx_units(p_tx_units), .orx_units(p_orx_units),
    .tx_underflows(p_tx_underflows), .tx_late(p_tx_late), .tx_seqerr(p_tx_seqerr),
    .orx_overflows(p_orx_ovf), .err_clear(r_panel_clr),
    .led(panel_led), .lcd(panel_lcd), .errors(p_panel_err), .tx_rate(p_panel_tx_rate), .orx_rate(p_panel_orx_rate));
  assign panel_led_fw = r_panel_ctrl[0];
  assign panel_lcd_fw = r_panel_ctrl[1];

  // ================================================================ credits + ORx/credit merge (pkt_clk)
  reg  [31:0] p_cons_seen;
  reg         p_consumed;
  always @(posedge pkt_clk) begin
    p_consumed <= 1'b0;
    if (pkt_rst) p_cons_seen <= 0;
    else if (p_cons_seen != p_cons_cnt) begin p_cons_seen <= p_cons_seen + 1; p_consumed <= 1'b1; end
  end
  wire [127:0] cr_tdata;
  wire         cr_tvalid, cr_tready, cr_tlast;
  credit_gen #(.KEEPALIVE_CYCLES(CREDIT_KEEPALIVE)) u_credit (
    .clk(pkt_clk), .rst(pkt_rst), .enable(r_tx_enable && p_xport_active == 2'd2),
    .interval(r_credit_interval), .consumed(p_consumed), .last_seq(p_tx_last_seq), .fifo_level(p_tx_level),
    .fifo_size(p_tx_size), .m_axis_tdata(cr_tdata), .m_axis_tvalid(cr_tvalid), .m_axis_tready(cr_tready),
    .m_axis_tlast(cr_tlast));

  wire [127:0] eng_tx_tdata;
  wire         eng_tx_tvalid, eng_tx_tready, eng_tx_tlast;
  axis_arb_mux #(.S_COUNT(2), .DATA_WIDTH(128), .KEEP_ENABLE(0), .USER_ENABLE(0), .LAST_ENABLE(1),
                 .ARB_TYPE_ROUND_ROBIN(0), .ARB_LSB_HIGH_PRIORITY(1)) u_merge (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata({pz_m_tdata, cr_tdata}), .s_axis_tkeep(32'hFFFFFFFF), .s_axis_tvalid({pz_m_tvalid, cr_tvalid}),
    .s_axis_tready({pz_m_tready, cr_tready}), .s_axis_tlast({pz_m_tlast, cr_tlast}), .s_axis_tid(16'd0),
    .s_axis_tdest(16'd0), .s_axis_tuser(2'd0),
    .m_axis_tdata(eng_tx_tdata), .m_axis_tkeep(), .m_axis_tvalid(eng_tx_tvalid), .m_axis_tready(eng_tx_tready),
    .m_axis_tlast(eng_tx_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());

  // ================================================================ transport selection (pkt_clk)
  wire [127:0] pcie_rx_tdata, pcie_tx_tdata, sfp_rx_tdata, sfp_tx_tdata;
  wire         pcie_rx_tvalid, pcie_rx_tready, pcie_rx_tlast, pcie_tx_tvalid, pcie_tx_tready, pcie_tx_tlast;
  wire         sfp_rx_tvalid, sfp_rx_tready, sfp_rx_tlast, sfp_tx_tvalid, sfp_tx_tready, sfp_tx_tlast;
  transport_mux u_xmux (
    .clk(pkt_clk), .rst(pkt_rst), .sel_req(r_xport_sel),
    .engines_idle(!r_tx_enable && !r_orx_enable && !p_orx_running && !p_b_status[4] && !p_b_rx_status[1:0]),
    .active(p_xport_active), .drop_pulse(),
    .eng_rx_tdata(eng_rx_tdata), .eng_rx_tvalid(eng_rx_tvalid), .eng_rx_tready(eng_rx_tready),
    .eng_rx_tlast(eng_rx_tlast),
    .eng_tx_tdata(eng_tx_tdata), .eng_tx_tvalid(eng_tx_tvalid), .eng_tx_tready(eng_tx_tready),
    .eng_tx_tlast(eng_tx_tlast),
    .pcie_rx_tdata(pcie_rx_tdata), .pcie_rx_tvalid(pcie_rx_tvalid), .pcie_rx_tready(pcie_rx_tready),
    .pcie_rx_tlast(pcie_rx_tlast),
    .pcie_tx_tdata(pcie_tx_tdata), .pcie_tx_tvalid(pcie_tx_tvalid), .pcie_tx_tready(pcie_tx_tready),
    .pcie_tx_tlast(pcie_tx_tlast),
    .sfp_rx_tdata(sfp_rx_tdata), .sfp_rx_tvalid(sfp_rx_tvalid), .sfp_rx_tready(sfp_rx_tready),
    .sfp_rx_tlast(sfp_rx_tlast),
    .sfp_tx_tdata(sfp_tx_tdata), .sfp_tx_tvalid(sfp_tx_tvalid), .sfp_tx_tready(sfp_tx_tready),
    .sfp_tx_tlast(sfp_tx_tlast));

  // ================================================================ PCIe stream clock crossing
  wire [12:0] c2h_depth;
  axis_async_fifo #(.DEPTH(4096), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0),
                    .FRAME_FIFO(0)) u_h2c (
    .s_clk(pcie_clk), .s_rst(pcie_rst), .s_axis_tdata(s_h2c_tdata), .s_axis_tkeep(16'hFFFF),
    .s_axis_tvalid(s_h2c_tvalid), .s_axis_tready(s_h2c_tready), .s_axis_tlast(s_h2c_tlast),
    .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(pkt_clk), .m_rst(pkt_rst), .m_axis_tdata(pcie_rx_tdata), .m_axis_tkeep(), .m_axis_tvalid(pcie_rx_tvalid),
    .m_axis_tready(pcie_rx_tready), .m_axis_tlast(pcie_rx_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  // ORX.CTRL.FLUSH also empties the C2H path. Packets of a stream the host stopped reading sat in this
  // FIFO (64 KB) across the flush and came out in front of the next stream or DDR3 readback (seq gap /
  // "bad packet magic" on the board). For C2H_FLUSH_CLKS after the flush the FIFO is held in reset
  // (a packet half-way to the XDMA is terminated with tlast) and everything arriving from the transport
  // mux is discarded; the packetizer's framer is reset by the same flush within ~20 clocks. A packet
  // started inside the window and still open when it ends is discarded up to its tlast.
  localparam C2H_FLUSH_CLKS = 8'd64;
  reg  [7:0] c2h_flush_cnt = 8'd0;
  reg        c2h_rst_q = 1'b1;
  reg        c2h_up_in_pkt = 1'b0, c2h_tail_drop = 1'b0;
  wire       c2h_flushing = (c2h_flush_cnt != 8'd0);
  wire       c2h_drop = c2h_flushing || c2h_tail_drop;
  wire       c2h_s_tready;
  assign pcie_tx_tready = c2h_drop ? 1'b1 : c2h_s_tready;
  always @(posedge pkt_clk) begin
    c2h_rst_q <= pkt_rst || c2h_flushing;
    if (pkt_rst) begin
      c2h_flush_cnt <= 8'd0; c2h_up_in_pkt <= 1'b0; c2h_tail_drop <= 1'b0;
    end else begin
      if (r_orx_flush) c2h_flush_cnt <= C2H_FLUSH_CLKS;
      else if (c2h_flushing) c2h_flush_cnt <= c2h_flush_cnt - 8'd1;
      // the framer reset cuts the packet it was sending (no tlast follows), so packet tracking restarts
      // in the second half of the window, after that reset; a packet of a stream restarted with the
      // flush (ORX.CTRL = ENABLE | FLUSH) that is still open at the end is discarded to its tlast
      if (c2h_flush_cnt > C2H_FLUSH_CLKS / 2) c2h_up_in_pkt <= 1'b0;
      else if (pcie_tx_tvalid && pcie_tx_tready) c2h_up_in_pkt <= !pcie_tx_tlast;
      if (c2h_flush_cnt == 8'd1)
        c2h_tail_drop <= c2h_up_in_pkt && !(pcie_tx_tvalid && pcie_tx_tlast);
      else if (c2h_tail_drop && pcie_tx_tvalid && pcie_tx_tlast)
        c2h_tail_drop <= 1'b0;
    end
  end
  // skid register: the C2H FIFO's full compare stops here instead of reaching the packet merger
  wire [127:0] c2hq_tdata;
  wire         c2hq_tvalid, c2hq_tready, c2hq_tlast;
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0), .REG_TYPE(2)) u_c2h_reg (
    .clk(pkt_clk), .rst(c2h_rst_q),
    .s_axis_tdata(pcie_tx_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(pcie_tx_tvalid && !c2h_drop), .s_axis_tready(c2h_s_tready),
    .s_axis_tlast(pcie_tx_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(c2hq_tdata), .m_axis_tkeep(), .m_axis_tvalid(c2hq_tvalid), .m_axis_tready(c2hq_tready),
    .m_axis_tlast(c2hq_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());
  axis_async_fifo #(.DEPTH(4096), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0),
                    .FRAME_FIFO(0)) u_c2h (   // s side in pkt_clk: its depth is the C2H level
    .s_clk(pkt_clk), .s_rst(c2h_rst_q), .s_axis_tdata(c2hq_tdata), .s_axis_tkeep(16'hFFFF),
    .s_axis_tvalid(c2hq_tvalid), .s_axis_tready(c2hq_tready), .s_axis_tlast(c2hq_tlast),
    .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_clk(pcie_clk), .m_rst(pcie_rst), .m_axis_tdata(m_c2h_tdata), .m_axis_tkeep(), .m_axis_tvalid(m_c2h_tvalid),
    .m_axis_tready(m_c2h_tready), .m_axis_tlast(m_c2h_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
    .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
    .s_status_depth(c2h_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
    .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
    .m_status_bad_frame(), .m_status_good_frame());
  assign m_c2h_tkeep = 16'hFFFF;
  reg  [31:0] c2h_level_q = 32'd0;   // registered (timing: into the register read mux)
  always @(posedge pkt_clk) c2h_level_q <= {15'd0, c2h_depth, 4'd0};
  assign p_c2h_level = c2h_level_q;

  // ================================================================ 10GbE UDP transport
  // CFG channel packets to / from the UDP port (cfg_chan below)
  wire [127:0] cfg_m_tdata, udp_cfg_tdata;
  wire         cfg_m_tlast, cfg_udp_tvalid, cfg_udp_tready, udp_cfg_tvalid, udp_cfg_tready, udp_cfg_tlast;
  // LINK selects which UDP port carries the CFG channel (2 SFP, 3 1GbE); the other one is drained
  wire         sel_e1g = HAS_E1G && r_c_link == 2'd3;
  wire [127:0] sfp_cfg_tdata, g1_cfg_tdata;
  wire         sfp_cfg_tvalid, sfp_cfg_tlast, sfp_cfg_tready, g1_cfg_tvalid, g1_cfg_tlast, g1_cfg_tready;
  assign udp_cfg_tdata  = sel_e1g ? g1_cfg_tdata  : sfp_cfg_tdata;
  assign udp_cfg_tvalid = sel_e1g ? g1_cfg_tvalid : sfp_cfg_tvalid;
  assign udp_cfg_tlast  = sel_e1g ? g1_cfg_tlast  : sfp_cfg_tlast;
  // skid registers between the CFG channel (cfg_chan, below) and the UDP port queues
  wire [127:0] udq_tdata, udi_tdata;
  wire         udq_tvalid, udq_tlast, udi_tvalid, udi_tready, udi_tlast;
  wire         udq_tready = sel_e1g ? g1_cfg_tready : sfp_cfg_tready;
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0), .REG_TYPE(2)) u_udp_out_reg (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata(cfg_m_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(cfg_udp_tvalid), .s_axis_tready(cfg_udp_tready),
    .s_axis_tlast(cfg_m_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(udq_tdata), .m_axis_tkeep(), .m_axis_tvalid(udq_tvalid), .m_axis_tready(udq_tready),
    .m_axis_tlast(udq_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0), .REG_TYPE(2)) u_udp_in_reg (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata(udp_cfg_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(udp_cfg_tvalid), .s_axis_tready(udp_cfg_tready),
    .s_axis_tlast(udp_cfg_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(udi_tdata), .m_axis_tkeep(), .m_axis_tvalid(udi_tvalid), .m_axis_tready(udi_tready),
    .m_axis_tlast(udi_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());
  wire [47:0] e_mac;
  wire [31:0] e_ip, e_mask, e_host_ip;
  wire [15:0] e_rx_port, e_tx_port;
  cdc_bits #(.W(48+32*3+32)) u_cfg_eth (.clk(eth_clk),
    .d({r_mac, r_ip, r_netmask, r_host_ip, r_host_rx_port, r_host_tx_port}),
    .q({e_mac, e_ip, e_mask, e_host_ip, e_rx_port, e_tx_port}));
  wire [31:0] e_c_host_ip;
  wire [15:0] e_c_host_port;
  cdc_bits #(.W(48)) u_cfg_eth2 (.clk(eth_clk), .d({r_c_host_ip, r_c_host_port}), .q({e_c_host_ip, e_c_host_port}));
  wire e_rx_p, e_tx_p, e_drop_p;
  udp_xport #(.AXI_BASE(AXI_WINDOW)) u_udp (
    .clk(eth_clk), .rst(eth_rst), .xgmii_rxd(xgmii_rxd), .xgmii_rxc(xgmii_rxc), .xgmii_txd(xgmii_txd),
    .xgmii_txc(xgmii_txc), .local_mac(e_mac), .local_ip(e_ip), .netmask(e_mask), .host_ip(e_host_ip),
    .host_rx_port(e_rx_port), .host_tx_port(e_tx_port), .cfg_host_ip(e_c_host_ip),
    .cfg_host_port(e_c_host_port),
    .s_cfg_tdata(udq_tdata), .s_cfg_tvalid(udq_tvalid && !sel_e1g), .s_cfg_tready(sfp_cfg_tready),
    .s_cfg_tlast(udq_tlast),
    .m_cfg_tdata(sfp_cfg_tdata), .m_cfg_tvalid(sfp_cfg_tvalid), .m_cfg_tready(sel_e1g || udp_cfg_tready),
    .m_cfg_tlast(sfp_cfg_tlast),
    .gmii_rx_clk(1'b0), .gmii_rxd(8'd0), .gmii_rx_dv(1'b0), .gmii_rx_er(1'b0), .mii_tx_clk(1'b0),
    .gmii_tx_clk(), .gmii_txd(), .gmii_tx_en(), .gmii_tx_er(), .gmii_speed(), .gmii_rx_err(),
    .pkt_clk(pkt_clk), .pkt_rst(pkt_rst),
    .s_axis_tdata(sfp_tx_tdata), .s_axis_tvalid(sfp_tx_tvalid), .s_axis_tready(sfp_tx_tready),
    .s_axis_tlast(sfp_tx_tlast),
    .m_axis_tdata(sfp_rx_tdata), .m_axis_tvalid(sfp_rx_tvalid), .m_axis_tready(sfp_rx_tready),
    .m_axis_tlast(sfp_rx_tlast),
    .m_axil_awaddr(m_axil_awaddr), .m_axil_awvalid(m_axil_awvalid), .m_axil_awready(m_axil_awready),
    .m_axil_wdata(m_axil_wdata), .m_axil_wstrb(m_axil_wstrb), .m_axil_wvalid(m_axil_wvalid),
    .m_axil_wready(m_axil_wready), .m_axil_bresp(m_axil_bresp), .m_axil_bvalid(m_axil_bvalid),
    .m_axil_bready(m_axil_bready), .m_axil_araddr(m_axil_araddr), .m_axil_arvalid(m_axil_arvalid),
    .m_axil_arready(m_axil_arready), .m_axil_rdata(m_axil_rdata), .m_axil_rresp(m_axil_rresp),
    .m_axil_rvalid(m_axil_rvalid), .m_axil_rready(m_axil_rready),
    .rx_pkt_pulse(e_rx_p), .tx_pkt_pulse(e_tx_p), .drop_pulse(e_drop_p));
  cdc_pulse u_e0 (.src_clk(eth_clk), .src_pulse(e_rx_p),   .dst_clk(pkt_clk), .dst_pulse(p_udp_rx));
  cdc_pulse u_e1 (.src_clk(eth_clk), .src_pulse(e_tx_p),   .dst_clk(pkt_clk), .dst_pulse(p_udp_tx));
  cdc_pulse u_e2 (.src_clk(eth_clk), .src_pulse(e_drop_p), .dst_clk(pkt_clk), .dst_pulse(p_udp_drop));

  // ================================================================ 1GbE RJ45: control + CFG over UDP
  generate if (HAS_E1G) begin : g_e1g
    // PHY reset: E1G_RST_CLKS after power-up, or while CTRL.PHY_RESET
    reg [23:0] rst_cnt = 24'd0;
    reg        phy_rst_q = 1'b1;
    always @(posedge pkt_clk) begin
      if (pkt_rst) rst_cnt <= 24'd0;
      else if (rst_cnt != E1G_RST_CLKS) rst_cnt <= rst_cnt + 1'b1;
      phy_rst_q <= pkt_rst || r_g_phy_rst || rst_cnt != E1G_RST_CLKS;
    end
    assign phy_reset_n = !phy_rst_q;
    mdio_poll #(.CLK_DIV(MDC_DIV)) u_mdio (
      .clk(pkt_clk), .rst(phy_rst_q), .cmd_go(r_g_mdio_go), .cmd_write(r_g_mdio_wr), .cmd_phy(r_g_mdio_phy),
      .cmd_reg(r_g_mdio_reg), .cmd_wdata(r_g_mdio_wdata), .busy(p_g_mdio_busy), .rdata(p_g_mdio_rdata),
      .link_up(p_g_link), .speed(p_g_speed), .full_duplex(p_g_duplex), .mdc(mdc), .mdio_o(mdio_o),
      .mdio_t(mdio_t), .mdio_i(mdio_i));

    // configuration into g1_clk
    wire [47:0] g_mac;
    wire [31:0] g_ip, g_mask, g_host_ip;
    wire [15:0] g_host_port;
    wire        g_en;
    cdc_bits #(.W(161)) u_c (.clk(g1_clk), .d({r_g_mac, r_g_ip, r_g_mask, r_c_host_ip, r_c_host_port, r_g_en}),
                             .q({g_mac, g_ip, g_mask, g_host_ip, g_host_port, g_en}));
    wire g_rst = g1_rst || !g_en;
    wire g_rx, g_tx, g_drop, g_err;
    udp_xport #(.AXI_BASE(AXI_WINDOW), .MAC_1G(1), .HAS_DATA(0), .DISC_EXT(1), .TARGET(E1G_TARGET),
                .CFG_FIFO_BYTES(4096)) u_udp1g (
      .clk(g1_clk), .rst(g_rst), .xgmii_rxd(64'h0707_0707_0707_0707), .xgmii_rxc(8'hFF), .xgmii_txd(),
      .xgmii_txc(), .gmii_rx_clk(gmii_rx_clk), .gmii_rxd(gmii_rxd), .gmii_rx_dv(gmii_rx_dv),
      .gmii_rx_er(gmii_rx_er), .mii_tx_clk(mii_tx_clk), .gmii_tx_clk(gmii_tx_clk), .gmii_txd(gmii_txd),
      .gmii_tx_en(gmii_tx_en), .gmii_tx_er(gmii_tx_er), .gmii_speed(), .gmii_rx_err(g_err),
      .local_mac(g_mac), .local_ip(g_ip), .netmask(g_mask), .host_ip(32'd0), .host_rx_port(16'd0),
      .host_tx_port(16'd0), .cfg_host_ip(g_host_ip), .cfg_host_port(g_host_port),
      .pkt_clk(pkt_clk), .pkt_rst(pkt_rst), .s_axis_tdata(128'd0), .s_axis_tvalid(1'b0), .s_axis_tready(),
      .s_axis_tlast(1'b0), .m_axis_tdata(), .m_axis_tvalid(), .m_axis_tready(1'b1), .m_axis_tlast(),
      .s_cfg_tdata(udq_tdata), .s_cfg_tvalid(udq_tvalid && sel_e1g), .s_cfg_tready(g1_cfg_tready),
      .s_cfg_tlast(udq_tlast), .m_cfg_tdata(g1_cfg_tdata), .m_cfg_tvalid(g1_cfg_tvalid),
      .m_cfg_tready(!sel_e1g || udp_cfg_tready), .m_cfg_tlast(g1_cfg_tlast),
      .m_axil_awaddr(m_axil_e1g_awaddr), .m_axil_awvalid(m_axil_e1g_awvalid),
      .m_axil_awready(m_axil_e1g_awready), .m_axil_wdata(m_axil_e1g_wdata), .m_axil_wstrb(m_axil_e1g_wstrb),
      .m_axil_wvalid(m_axil_e1g_wvalid), .m_axil_wready(m_axil_e1g_wready), .m_axil_bresp(m_axil_e1g_bresp),
      .m_axil_bvalid(m_axil_e1g_bvalid), .m_axil_bready(m_axil_e1g_bready),
      .m_axil_araddr(m_axil_e1g_araddr), .m_axil_arvalid(m_axil_e1g_arvalid),
      .m_axil_arready(m_axil_e1g_arready), .m_axil_rdata(m_axil_e1g_rdata), .m_axil_rresp(m_axil_e1g_rresp),
      .m_axil_rvalid(m_axil_e1g_rvalid), .m_axil_rready(m_axil_e1g_rready),
      .rx_pkt_pulse(g_rx), .tx_pkt_pulse(g_tx), .drop_pulse(g_drop));
    cdc_pulse u_s0 (.src_clk(g1_clk), .src_pulse(g_rx),   .dst_clk(pkt_clk), .dst_pulse(p_g_rx));
    cdc_pulse u_s1 (.src_clk(g1_clk), .src_pulse(g_tx),   .dst_clk(pkt_clk), .dst_pulse(p_g_tx));
    cdc_pulse u_s2 (.src_clk(g1_clk), .src_pulse(g_drop), .dst_clk(pkt_clk), .dst_pulse(p_g_drop));
    cdc_pulse u_s3 (.src_clk(g1_clk), .src_pulse(g_err),  .dst_clk(pkt_clk), .dst_pulse(p_g_err));
  end else begin : g_noe1g
    assign phy_reset_n = 1'b0; assign mdc = 1'b0; assign mdio_o = 1'b0; assign mdio_t = 1'b1;
    assign gmii_tx_clk = 1'b0; assign gmii_txd = 8'd0; assign gmii_tx_en = 1'b0; assign gmii_tx_er = 1'b0;
    assign p_g_link = 1'b0; assign p_g_duplex = 1'b0; assign p_g_speed = 2'd0; assign p_g_mdio_busy = 1'b0;
    assign p_g_mdio_rdata = 16'd0; assign p_g_rx = 1'b0; assign p_g_tx = 1'b0; assign p_g_drop = 1'b0;
    assign p_g_err = 1'b0; assign g1_cfg_tdata = 128'd0; assign g1_cfg_tvalid = 1'b0;
    assign g1_cfg_tlast = 1'b0; assign g1_cfg_tready = 1'b0;
    assign m_axil_e1g_awaddr = 32'd0; assign m_axil_e1g_awvalid = 1'b0; assign m_axil_e1g_wdata = 32'd0;
    assign m_axil_e1g_wstrb = 4'd0; assign m_axil_e1g_wvalid = 1'b0; assign m_axil_e1g_bready = 1'b1;
    assign m_axil_e1g_araddr = 32'd0; assign m_axil_e1g_arvalid = 1'b0; assign m_axil_e1g_rready = 1'b1;
  end endgenerate

  // ================================================================ CFG data channel
  generate if (HAS_CFG) begin : g_cfg
    // header fields of a readback, latched at ARM (a later ORX register change must not corrupt it)
    reg  [1:0] cap_mask_q = 2'b01, cap_log2_q = 2'd0;
    always @(posedge dev_clk)
      if (c_arm || c_arm_rx) begin
        cap_mask_q <= d_cap_en ? g_cap_mask : orx_mask_eff;
        cap_log2_q <= d_cap_en ? g_cap_log2 : src_txh ? d_tx_interp : d_orx_decim;
      end
    wire [63:0] p_cap_time;
    wire [1:0]  p_cap_mask_c, p_cap_log2_c;
    cdc_bits #(.W(68)) u_cap (.clk(pkt_clk), .d({b_cap_time, cap_mask_q, cap_log2_q}),
                              .q({p_cap_time, p_cap_mask_c, p_cap_log2_c}));
    // commands to the engine: the values settle before the delayed pulse arrives
    wire        eng_rb_start, eng_abort;
    wire [31:0] eng_rb_off, eng_rb_len;
    cdc_bits #(.W(65)) u_cmd (.clk(dev_clk), .d({r_c_ld_route, eng_rb_off, eng_rb_len}),
                              .q({d_c_ld_route, d_c_rb_off, d_c_rb_len}));
    wire rb_start_x, abort_x;
    cdc_pulse u_p0 (.src_clk(pkt_clk), .src_pulse(eng_rb_start), .dst_clk(dev_clk), .dst_pulse(rb_start_x));
    cdc_pulse u_p1 (.src_clk(pkt_clk), .src_pulse(eng_abort),    .dst_clk(dev_clk), .dst_pulse(abort_x));
    reg [2:0] rb_start_d = 3'd0, abort_d = 3'd0;
    always @(posedge dev_clk) begin
      rb_start_d <= {rb_start_d[1:0], rb_start_x};
      abort_d    <= {abort_d[1:0], abort_x};
    end
    assign d_c_rb_start = rb_start_d[2];
    assign d_c_abort    = abort_d[2];

    // readback words dev -> pkt; load words pkt -> dev
    wire [127:0] rbq_tdata;
    wire         rbq_tvalid, rbq_tready;
    wire [9:0]   rbq_depth;
    reg          rbq_room = 1'b0;
    always @(posedge dev_clk) rbq_room <= (rbq_depth < 10'd448) && !dev_rst_q;
    assign c_rb_room = rbq_room;
    axis_async_fifo #(.DEPTH(512), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0),
                      .FRAME_FIFO(0)) u_rbq (
      .s_clk(dev_clk), .s_rst(dev_rst_q), .s_axis_tdata(b_rb_tdata), .s_axis_tkeep(16'hFFFF),
      .s_axis_tvalid(b_rb_tvalid && b_rb_cfg), .s_axis_tready(), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
      .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
      .m_clk(pkt_clk), .m_rst(pkt_rst), .m_axis_tdata(rbq_tdata), .m_axis_tkeep(), .m_axis_tvalid(rbq_tvalid),
      .m_axis_tready(rbq_tready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
      .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
      .s_status_depth(rbq_depth), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
      .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
      .m_status_bad_frame(), .m_status_good_frame());
    wire [127:0] ldq_tdata;
    wire         ldq_tvalid, ldq_tready;
    axis_async_fifo #(.DEPTH(512), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0),
                      .FRAME_FIFO(0)) u_ldq (
      .s_clk(pkt_clk), .s_rst(pkt_rst), .s_axis_tdata(ldq_tdata), .s_axis_tkeep(16'hFFFF),
      .s_axis_tvalid(ldq_tvalid), .s_axis_tready(ldq_tready), .s_axis_tlast(1'b0), .s_axis_tid(8'd0),
      .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
      .m_clk(dev_clk), .m_rst(dev_rst_q), .m_axis_tdata(c_ld_tdata), .m_axis_tkeep(), .m_axis_tvalid(c_ld_tvalid),
      .m_axis_tready(c_ld_tready), .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
      .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
      .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
      .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
      .m_status_bad_frame(), .m_status_good_frame());
    // after an abort, drain what is left of the aborted upload (nothing more is pushed: cfg_chan stopped)
    reg       ld_flush = 1'b0;
    reg [5:0] ld_idle = 6'd0;
    always @(posedge dev_clk) begin
      if (dev_rst_q) ld_flush <= 1'b0;
      else if (d_c_abort || c_abort) begin ld_flush <= 1'b1; ld_idle <= 6'd0; end
      else if (ld_flush) begin
        ld_idle <= c_ld_tvalid ? 6'd0 : ld_idle + 6'd1;
        if (ld_idle == 6'd63) ld_flush <= 1'b0;
      end
    end
    assign c_ld_flush = ld_flush;

    // PCIe channel 1
    wire [127:0] h1_tdata;
    wire         h1_tvalid, h1_tready, h1_tlast, c1_tvalid, c1_tready;
    axis_async_fifo #(.DEPTH(512), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0),
                      .FRAME_FIFO(0)) u_h2c1 (
      .s_clk(pcie_clk), .s_rst(pcie_rst), .s_axis_tdata(s_h2c1_tdata), .s_axis_tkeep(16'hFFFF),
      .s_axis_tvalid(s_h2c1_tvalid), .s_axis_tready(s_h2c1_tready), .s_axis_tlast(s_h2c1_tlast),
      .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
      .m_clk(pkt_clk), .m_rst(pkt_rst), .m_axis_tdata(h1_tdata), .m_axis_tkeep(), .m_axis_tvalid(h1_tvalid),
      .m_axis_tready(h1_tready), .m_axis_tlast(h1_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
      .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
      .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
      .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
      .m_status_bad_frame(), .m_status_good_frame());
    axis_async_fifo #(.DEPTH(512), .DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0),
                      .FRAME_FIFO(0)) u_c2h1 (
      .s_clk(pkt_clk), .s_rst(pkt_rst), .s_axis_tdata(c1q_tdata), .s_axis_tkeep(16'hFFFF),
      .s_axis_tvalid(c1q_tvalid), .s_axis_tready(c1q_tready), .s_axis_tlast(c1q_tlast),
      .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
      .m_clk(pcie_clk), .m_rst(pcie_rst), .m_axis_tdata(m_c2h1_tdata), .m_axis_tkeep(), .m_axis_tvalid(m_c2h1_tvalid),
      .m_axis_tready(m_c2h1_tready), .m_axis_tlast(m_c2h1_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser(),
      .s_pause_req(1'b0), .s_pause_ack(), .m_pause_req(1'b0), .m_pause_ack(),
      .s_status_depth(), .s_status_depth_commit(), .s_status_overflow(), .s_status_bad_frame(),
      .s_status_good_frame(), .m_status_depth(), .m_status_depth_commit(), .m_status_overflow(),
      .m_status_bad_frame(), .m_status_good_frame());
    assign m_c2h1_tkeep = 16'hFFFF;

    // skid registers around the CFG channel (timing: no queue full flag or RAM output reaches its counters)
    wire [127:0] ldi_tdata, c1q_tdata;
    wire         ldi_tvalid, ldi_tready, c1q_tvalid, c1q_tready, c1q_tlast;
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(0), .USER_ENABLE(0), .REG_TYPE(2)) u_ldq_reg (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata(ldi_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(ldi_tvalid), .s_axis_tready(ldi_tready),
    .s_axis_tlast(1'b0), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(ldq_tdata), .m_axis_tkeep(), .m_axis_tvalid(ldq_tvalid), .m_axis_tready(ldq_tready),
    .m_axis_tlast(), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());
  axis_register #(.DATA_WIDTH(128), .KEEP_ENABLE(0), .LAST_ENABLE(1), .USER_ENABLE(0), .REG_TYPE(2)) u_c1_reg (
    .clk(pkt_clk), .rst(pkt_rst),
    .s_axis_tdata(cfg_m_tdata), .s_axis_tkeep(16'hFFFF), .s_axis_tvalid(c1_tvalid), .s_axis_tready(c1_tready),
    .s_axis_tlast(cfg_m_tlast), .s_axis_tid(8'd0), .s_axis_tdest(8'd0), .s_axis_tuser(1'b0),
    .m_axis_tdata(c1q_tdata), .m_axis_tkeep(), .m_axis_tvalid(c1q_tvalid), .m_axis_tready(c1q_tready),
    .m_axis_tlast(c1q_tlast), .m_axis_tid(), .m_axis_tdest(), .m_axis_tuser());
    cfg_chan #(.CLK_HZ(PANEL_CLK_HZ)) u_chan (
      .clk(pkt_clk), .rst(pkt_rst), .ld_route(r_c_ld_route), .pace_en(r_c_pace), .link(r_c_link),
      .rb_start(r_c_rb_start), .abort(r_c_abort), .ack_now(r_c_ack_now), .clr(r_c_clr),
      .drops_clr(r_c_drops_clr), .link_err(r_c_link_err), .rate_q(r_c_rate), .rate_q_tx(r_c_rate_tx),
      .rate_q_rx(r_c_rate_rx), .bucket_bytes(r_c_bucket), .rb_offset(r_c_rb_off), .rb_len(r_c_rb_len),
      .pkt_bytes(r_c_pkt), .ack_every(r_c_ack_every), .status(p_c_status), .ld_expect(p_c_ld_expect),
      .rb_bytes(p_c_rb_bytes), .tx_pkts(p_c_tx_pkts), .rx_pkts(p_c_rx_pkts), .drops(p_c_drops),
      .thru_bps(p_c_thru), .b_load(r_b_load), .b_abort(r_b_abort || r_b_abort_rx), .b_status(p_b_status), .b_rb_busy(p_b_rb_busy), .orx_len(r_b_orx_len),
      .cap_time(p_cap_time), .cap_mask(p_cap_mask_c), .cap_log2(p_cap_log2_c),
      .eng_rb_start(eng_rb_start), .eng_rb_offset(eng_rb_off), .eng_rb_len(eng_rb_len), .eng_abort(eng_abort),
      .pcie_up(p_pcie_up), .sfp_up(p_sfp_up),
      .e1g_up(p_g_link && r_g_en && !r_g_phy_rst),
      .s_rb_tdata(rbq_tdata), .s_rb_tvalid(rbq_tvalid), .s_rb_tready(rbq_tready),
      .m_ld_tdata(ldi_tdata), .m_ld_tvalid(ldi_tvalid), .m_ld_tready(ldi_tready),
      .m_tdata(cfg_m_tdata), .m_tlast(cfg_m_tlast), .m_pcie_tvalid(c1_tvalid), .m_udp_tvalid(cfg_udp_tvalid),
      .m_pcie_tready(c1_tready), .m_udp_tready(cfg_udp_tready),
      .s_pcie_tdata(h1_tdata), .s_pcie_tvalid(h1_tvalid), .s_pcie_tlast(h1_tlast), .s_pcie_tready(h1_tready),
      .s_udp_tdata(udi_tdata), .s_udp_tvalid(udi_tvalid), .s_udp_tlast(udi_tlast),
      .s_udp_tready(udi_tready));
  end else begin : g_nocfg
    assign d_c_ld_route = 1'b0; assign d_c_rb_start = 1'b0; assign d_c_abort = 1'b0;
    assign d_c_rb_off = 32'd0; assign d_c_rb_len = 32'd0; assign c_rb_room = 1'b0;
    assign c_ld_tdata = 128'd0; assign c_ld_tvalid = 1'b0; assign c_ld_flush = 1'b0;
    assign s_h2c1_tready = 1'b1; assign m_c2h1_tdata = 128'd0; assign m_c2h1_tkeep = 16'd0;
    assign m_c2h1_tvalid = 1'b0; assign m_c2h1_tlast = 1'b0;
    assign cfg_m_tdata = 128'd0; assign cfg_m_tlast = 1'b0; assign cfg_udp_tvalid = 1'b0;
    assign udi_tready = 1'b1;
    assign p_c_status = 7'd0; assign p_c_ld_expect = 32'd0; assign p_c_rb_bytes = 32'd0;
    assign p_c_tx_pkts = 32'd0; assign p_c_rx_pkts = 32'd0; assign p_c_drops = 32'd0; assign p_c_thru = 32'd0;
  end endgenerate
endmodule
`default_nettype wire
