// SPDX-License-Identifier: MIT
// Block-design wrapper of kc705_dp_core (Vivado module reference).
// Adds the interface/clock attributes IP integrator needs, the device DNA reader, and the
// XDMA tkeep pins. Simulation uses kc705_dp_core directly.
`timescale 1ns/1ps
`default_nettype none
module kc705_dp_bd #(
  parameter [31:0] FPGA_VERSION = 32'h00_01_0000,
  parameter [31:0] GIT_HASH     = 32'h0000_0000,
  parameter [31:0] BUILD_TIME   = 32'h0000_0000,
  parameter [31:0] AXI_WINDOW   = 32'h7C00_0000,
  parameter [31:0] DDR_BASE     = 32'h8400_0000,     // burst regions start here on the MicroBlaze DDR map
  parameter [31:0] FEATURES     = 32'h0000_0000,     // SYS.FEATURES: set a bit only once that feature is verified
  parameter [31:0] CAPS         = 32'h0000_12DF,     // SYS.CAPS; bit 16 (XADC) is added by the block design
  parameter        HAS_CFG      = 1,                 // CFG data channel: XDMA channel 1 and UDP 49707
  parameter        ORX_RING_LOG2 = 0,                // T9: DDR3 ring for the ORx payload (0 = BRAM FIFO)
  parameter        TX_RING_LOG2  = 0,                // T9: DDR3 ring for the Tx payload (0 = BRAM FIFO)
  parameter        HAS_E1G      = 1                   // 1GbE RJ45 port (GMII, board jumpers J29/J30 1-2, J64 open)
) (
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 pkt_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF s_axil, ASSOCIATED_RESET pkt_rst, FREQ_HZ 200000000" *)
  input  wire         pkt_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 pkt_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         pkt_rst,
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 dev_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_RESET dev_rst" *)
  input  wire         dev_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 dev_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         dev_rst,
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 eth_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF m_axil, ASSOCIATED_RESET eth_rst, FREQ_HZ 156250000" *)
  input  wire         eth_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 eth_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         eth_rst,
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 pcie_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF s_h2c:m_c2h:s_h2c1:m_c2h1, ASSOCIATED_RESET pcie_rstn" *)
  input  wire         pcie_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 pcie_rstn RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_LOW" *)
  input  wire         pcie_rstn,             // XDMA axi_aresetn
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 ui_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF m_axi, ASSOCIATED_RESET ui_rst, FREQ_HZ 200000000" *)
  input  wire         ui_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 ui_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         ui_rst,

  input  wire [15:0]  s_axil_awaddr,
  input  wire [2:0]   s_axil_awprot,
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
  input  wire [2:0]   s_axil_arprot,
  input  wire         s_axil_arvalid,
  output wire         s_axil_arready,
  output wire [31:0]  s_axil_rdata,
  output wire [1:0]   s_axil_rresp,
  output wire         s_axil_rvalid,
  input  wire         s_axil_rready,
  // MON firmware port (MicroBlaze only, sys_cpu clock): MON storage write / read, 4 KB window
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 fw_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF s_fw_axil, ASSOCIATED_RESET fw_rstn, FREQ_HZ 100000000" *)
  input  wire         fw_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 fw_rstn RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_LOW" *)
  input  wire         fw_rstn,
  input  wire [11:0]  s_fw_axil_awaddr,
  input  wire [2:0]   s_fw_axil_awprot,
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
  input  wire [2:0]   s_fw_axil_arprot,
  input  wire         s_fw_axil_arvalid,
  output wire         s_fw_axil_arready,
  output wire [31:0]  s_fw_axil_rdata,
  output wire [1:0]   s_fw_axil_rresp,
  output wire         s_fw_axil_rvalid,
  input  wire         s_fw_axil_rready,
  (* X_INTERFACE_INFO = "xilinx.com:signal:interrupt:1.0 mbox_irq INTERRUPT" *)
  (* X_INTERFACE_PARAMETER = "SENSITIVITY EDGE_RISING" *)
  output wire         mbox_irq,

  output wire [31:0]  m_axil_awaddr,
  output wire [2:0]   m_axil_awprot,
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
  output wire [2:0]   m_axil_arprot,
  output wire         m_axil_arvalid,
  input  wire         m_axil_arready,
  input  wire [31:0]  m_axil_rdata,
  input  wire [1:0]   m_axil_rresp,
  input  wire         m_axil_rvalid,
  output wire         m_axil_rready,

  input  wire [63:0]  xgmii_rxd,
  input  wire [7:0]   xgmii_rxc,
  output wire [63:0]  xgmii_txd,
  output wire [7:0]   xgmii_txc,
  input  wire [7:0]   pcs_core_status,       // 10G PCS/PMA core_status, [0] = PCS block lock

  // 1GbE RJ45 (MDIO as separate in / out / tri-state: the IOBUF is in system_top)
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 g1_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "ASSOCIATED_BUSIF m_axil_e1g, ASSOCIATED_RESET g1_rst, FREQ_HZ 125000000" *)
  input  wire         g1_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:reset:1.0 g1_rst RST" *)
  (* X_INTERFACE_PARAMETER = "POLARITY ACTIVE_HIGH" *)
  input  wire         g1_rst,
  input  wire         gmii_rx_clk,
  input  wire [7:0]   gmii_rxd,
  input  wire         gmii_rx_dv,
  input  wire         gmii_rx_er,
  input  wire         mii_tx_clk,
  (* X_INTERFACE_INFO = "xilinx.com:signal:clock:1.0 gmii_tx_clk CLK" *)
  (* X_INTERFACE_PARAMETER = "FREQ_HZ 125000000" *)
  output wire         gmii_tx_clk,
  output wire [7:0]   gmii_txd,
  output wire         gmii_tx_en,
  output wire         gmii_tx_er,
  output wire         phy_reset_n,
  output wire         mdc,
  output wire         mdio_o,
  output wire         mdio_t,
  input  wire         mdio_i,
  output wire [31:0]  m_axil_e1g_awaddr,
  output wire [2:0]   m_axil_e1g_awprot,
  output wire         m_axil_e1g_awvalid,
  input  wire         m_axil_e1g_awready,
  output wire [31:0]  m_axil_e1g_wdata,
  output wire [3:0]   m_axil_e1g_wstrb,
  output wire         m_axil_e1g_wvalid,
  input  wire         m_axil_e1g_wready,
  input  wire [1:0]   m_axil_e1g_bresp,
  input  wire         m_axil_e1g_bvalid,
  output wire         m_axil_e1g_bready,
  output wire [31:0]  m_axil_e1g_araddr,
  output wire [2:0]   m_axil_e1g_arprot,
  output wire         m_axil_e1g_arvalid,
  input  wire         m_axil_e1g_arready,
  input  wire [31:0]  m_axil_e1g_rdata,
  input  wire [1:0]   m_axil_e1g_rresp,
  input  wire         m_axil_e1g_rvalid,
  output wire         m_axil_e1g_rready,

  input  wire         pcie_up,
  input  wire [127:0] s_h2c1_tdata,          // XDMA channel 1: CFG data channel
  input  wire [15:0]  s_h2c1_tkeep,
  input  wire         s_h2c1_tvalid,
  output wire         s_h2c1_tready,
  input  wire         s_h2c1_tlast,
  output wire [127:0] m_c2h1_tdata,
  output wire [15:0]  m_c2h1_tkeep,
  output wire         m_c2h1_tvalid,
  input  wire         m_c2h1_tready,
  output wire         m_c2h1_tlast,
  // XDMA configuration management port: read only, the write side is tied off
  output wire [18:0]  cfg_mgmt_addr,
  output wire         cfg_mgmt_read,
  input  wire [31:0]  cfg_mgmt_read_data,
  input  wire         cfg_mgmt_done,
  output wire         cfg_mgmt_write,
  output wire [31:0]  cfg_mgmt_write_data,
  output wire [3:0]   cfg_mgmt_byte_enable,
  output wire         cfg_mgmt_type1,
  input  wire [127:0] s_h2c_tdata,
  input  wire [15:0]  s_h2c_tkeep,
  input  wire         s_h2c_tvalid,
  output wire         s_h2c_tready,
  input  wire         s_h2c_tlast,
  output wire [127:0] m_c2h_tdata,
  output wire [15:0]  m_c2h_tkeep,
  output wire         m_c2h_tvalid,
  input  wire         m_c2h_tready,
  output wire         m_c2h_tlast,

  input  wire [31:0]  adc_data_0, adc_data_1, adc_data_2, adc_data_3,
  output wire [31:0]  dac_data_0, dac_data_1, dac_data_2, dac_data_3,

  input  wire         pps_ext,
  output wire [3:0]   tdd_pins,
  // KC705 front panel (see rtl/panel/status_panel.v)
  input  wire         jesd_tx_sync,
  input  wire         jesd_orx_sync,
  input  wire         panel_btn,
  input  wire [7:0]   ad_gpio,            // ADRV9008 GPIO_7..0 (DBG GPIO monitor)
  output wire [7:0]   panel_led,
  output wire [6:0]   panel_lcd,
  output wire         panel_led_fw,
  output wire         panel_lcd_fw,

  input  wire         calib_done,
  output wire [3:0]   m_axi_awid,   output wire [31:0] m_axi_awaddr, output wire [7:0] m_axi_awlen,
  output wire [2:0]   m_axi_awsize, output wire [1:0] m_axi_awburst, output wire m_axi_awlock,
  output wire [3:0]   m_axi_awcache, output wire [2:0] m_axi_awprot, output wire m_axi_awvalid,
  input  wire         m_axi_awready,
  output wire [511:0] m_axi_wdata,  output wire [63:0] m_axi_wstrb, output wire m_axi_wlast,
  output wire         m_axi_wvalid, input  wire m_axi_wready,
  input  wire [3:0]   m_axi_bid,    input  wire [1:0] m_axi_bresp, input wire m_axi_bvalid,
  output wire         m_axi_bready,
  output wire [3:0]   m_axi_arid,   output wire [31:0] m_axi_araddr, output wire [7:0] m_axi_arlen,
  output wire [2:0]   m_axi_arsize, output wire [1:0] m_axi_arburst, output wire m_axi_arlock,
  output wire [3:0]   m_axi_arcache, output wire [2:0] m_axi_arprot, output wire m_axi_arvalid,
  input  wire         m_axi_arready,
  input  wire [3:0]   m_axi_rid,    input  wire [511:0] m_axi_rdata, input wire [1:0] m_axi_rresp,
  input  wire         m_axi_rlast,  input  wire m_axi_rvalid, output wire m_axi_rready
);
  assign m_axil_awprot = 3'd0;
  assign m_axil_arprot = 3'd0;
  assign m_axil_e1g_awprot = 3'd0;
  assign m_axil_e1g_arprot = 3'd0;
  assign cfg_mgmt_write = 1'b0;
  assign cfg_mgmt_write_data = 32'd0;
  assign cfg_mgmt_byte_enable = 4'hF;
  assign cfg_mgmt_type1 = 1'b0;

  // ---- device DNA (57 bits), read once after configuration
  wire        dna_clk, dna_read, dna_shift, dna_dout;
  wire [56:0] dna;
  dna_reader u_dnard (.clk(pkt_clk), .dna_clk(dna_clk), .dna_read(dna_read), .dna_shift(dna_shift),
                      .dna_dout(dna_dout), .dna(dna));
  DNA_PORT #(.SIM_DNA_VALUE(57'h0)) u_dna (.DOUT(dna_dout), .CLK(dna_clk), .DIN(1'b0), .READ(dna_read),
                                           .SHIFT(dna_shift));

  kc705_dp_core #(
    .FPGA_VERSION(FPGA_VERSION), .GIT_HASH(GIT_HASH), .BUILD_TIME(BUILD_TIME), .AXI_WINDOW(AXI_WINDOW),
    .DDR_AW(32), .DDR_BASE(DDR_BASE), .FEATURES(FEATURES), .CAPS(CAPS), .HAS_CFG(HAS_CFG),
    .HAS_E1G(HAS_E1G), .E1G_TARGET("XILINX"), .ORX_RING_LOG2(ORX_RING_LOG2), .TX_RING_LOG2(TX_RING_LOG2)
  ) u_core (
    .pkt_clk(pkt_clk), .pkt_rst(pkt_rst), .dev_clk(dev_clk), .dev_rst(dev_rst), .eth_clk(eth_clk),
    .eth_rst(eth_rst), .pcie_clk(pcie_clk), .pcie_rst(!pcie_rstn), .ui_clk(ui_clk), .ui_rst(ui_rst),
    .s_axil_awaddr(s_axil_awaddr), .s_axil_awvalid(s_axil_awvalid), .s_axil_awready(s_axil_awready),
    .s_axil_wdata(s_axil_wdata), .s_axil_wstrb(s_axil_wstrb), .s_axil_wvalid(s_axil_wvalid),
    .s_axil_wready(s_axil_wready), .s_axil_bresp(s_axil_bresp), .s_axil_bvalid(s_axil_bvalid),
    .s_axil_bready(s_axil_bready), .s_axil_araddr(s_axil_araddr), .s_axil_arvalid(s_axil_arvalid),
    .s_axil_arready(s_axil_arready), .s_axil_rdata(s_axil_rdata), .s_axil_rresp(s_axil_rresp),
    .s_axil_rvalid(s_axil_rvalid), .s_axil_rready(s_axil_rready), .mbox_irq(mbox_irq),
    .fw_clk(fw_clk), .fw_rst(!fw_rstn),
    .s_fw_axil_awaddr(s_fw_axil_awaddr), .s_fw_axil_awvalid(s_fw_axil_awvalid), .s_fw_axil_awready(s_fw_axil_awready),
    .s_fw_axil_wdata(s_fw_axil_wdata), .s_fw_axil_wstrb(s_fw_axil_wstrb), .s_fw_axil_wvalid(s_fw_axil_wvalid),
    .s_fw_axil_wready(s_fw_axil_wready), .s_fw_axil_bresp(s_fw_axil_bresp), .s_fw_axil_bvalid(s_fw_axil_bvalid),
    .s_fw_axil_bready(s_fw_axil_bready), .s_fw_axil_araddr(s_fw_axil_araddr), .s_fw_axil_arvalid(s_fw_axil_arvalid),
    .s_fw_axil_arready(s_fw_axil_arready), .s_fw_axil_rdata(s_fw_axil_rdata), .s_fw_axil_rresp(s_fw_axil_rresp),
    .s_fw_axil_rvalid(s_fw_axil_rvalid), .s_fw_axil_rready(s_fw_axil_rready),
    .m_axil_awaddr(m_axil_awaddr), .m_axil_awvalid(m_axil_awvalid), .m_axil_awready(m_axil_awready),
    .m_axil_wdata(m_axil_wdata), .m_axil_wstrb(m_axil_wstrb), .m_axil_wvalid(m_axil_wvalid),
    .m_axil_wready(m_axil_wready), .m_axil_bresp(m_axil_bresp), .m_axil_bvalid(m_axil_bvalid),
    .m_axil_bready(m_axil_bready), .m_axil_araddr(m_axil_araddr), .m_axil_arvalid(m_axil_arvalid),
    .m_axil_arready(m_axil_arready), .m_axil_rdata(m_axil_rdata), .m_axil_rresp(m_axil_rresp),
    .m_axil_rvalid(m_axil_rvalid), .m_axil_rready(m_axil_rready),
    .xgmii_rxd(xgmii_rxd), .xgmii_rxc(xgmii_rxc), .xgmii_txd(xgmii_txd), .xgmii_txc(xgmii_txc),
    .sfp_up(pcs_core_status[0]),
    .s_h2c1_tdata(s_h2c1_tdata), .s_h2c1_tvalid(s_h2c1_tvalid), .s_h2c1_tready(s_h2c1_tready),
    .s_h2c1_tlast(s_h2c1_tlast), .m_c2h1_tdata(m_c2h1_tdata), .m_c2h1_tkeep(m_c2h1_tkeep),
    .m_c2h1_tvalid(m_c2h1_tvalid), .m_c2h1_tready(m_c2h1_tready), .m_c2h1_tlast(m_c2h1_tlast),
    .g1_clk(g1_clk), .g1_rst(g1_rst), .gmii_rx_clk(gmii_rx_clk), .gmii_rxd(gmii_rxd), .gmii_rx_dv(gmii_rx_dv), .gmii_rx_er(gmii_rx_er), .mii_tx_clk(mii_tx_clk), .gmii_tx_clk(gmii_tx_clk), .gmii_txd(gmii_txd), .gmii_tx_en(gmii_tx_en), .gmii_tx_er(gmii_tx_er), .phy_reset_n(phy_reset_n), .mdc(mdc), .mdio_o(mdio_o), .mdio_t(mdio_t), .mdio_i(mdio_i),
    .m_axil_e1g_awaddr(m_axil_e1g_awaddr), .m_axil_e1g_awvalid(m_axil_e1g_awvalid), .m_axil_e1g_awready(m_axil_e1g_awready), .m_axil_e1g_wdata(m_axil_e1g_wdata), .m_axil_e1g_wstrb(m_axil_e1g_wstrb), .m_axil_e1g_wvalid(m_axil_e1g_wvalid), .m_axil_e1g_wready(m_axil_e1g_wready), .m_axil_e1g_bresp(m_axil_e1g_bresp), .m_axil_e1g_bvalid(m_axil_e1g_bvalid), .m_axil_e1g_bready(m_axil_e1g_bready), .m_axil_e1g_araddr(m_axil_e1g_araddr), .m_axil_e1g_arvalid(m_axil_e1g_arvalid), .m_axil_e1g_arready(m_axil_e1g_arready), .m_axil_e1g_rdata(m_axil_e1g_rdata), .m_axil_e1g_rresp(m_axil_e1g_rresp), .m_axil_e1g_rvalid(m_axil_e1g_rvalid), .m_axil_e1g_rready(m_axil_e1g_rready),
    .pcie_up(pcie_up), .cfg_mgmt_addr(cfg_mgmt_addr), .cfg_mgmt_read(cfg_mgmt_read),
    .cfg_mgmt_read_data(cfg_mgmt_read_data), .cfg_mgmt_done(cfg_mgmt_done), .s_h2c_tdata(s_h2c_tdata), .s_h2c_tvalid(s_h2c_tvalid), .s_h2c_tready(s_h2c_tready),
    .s_h2c_tlast(s_h2c_tlast), .m_c2h_tdata(m_c2h_tdata), .m_c2h_tkeep(m_c2h_tkeep),
    .m_c2h_tvalid(m_c2h_tvalid), .m_c2h_tready(m_c2h_tready), .m_c2h_tlast(m_c2h_tlast),
    .adc_data_0(adc_data_0), .adc_data_1(adc_data_1), .adc_data_2(adc_data_2), .adc_data_3(adc_data_3),
    .dac_data_0(dac_data_0), .dac_data_1(dac_data_1), .dac_data_2(dac_data_2), .dac_data_3(dac_data_3),
    .dna(dna), .pps_ext(pps_ext), .tdd_pins(tdd_pins), .time_now_dev(),
    .jesd_tx_sync(jesd_tx_sync), .jesd_orx_sync(jesd_orx_sync), .panel_btn(panel_btn), .ad_gpio(ad_gpio),
    .panel_led(panel_led), .panel_lcd(panel_lcd), .panel_led_fw(panel_led_fw), .panel_lcd_fw(panel_lcd_fw),
    .calib_done(calib_done),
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
endmodule
`default_nettype wire
