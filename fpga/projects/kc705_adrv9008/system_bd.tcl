## Portions derived from ADI HDL (hdl_2023_r2, projects/adrv9009 and projects/common/kc705):
## Copyright (C) 2014-2023 Analog Devices, Inc. All rights reserved.
## SPDX short identifier: ADIBSD (text: fpga/licenses/LICENSE_ADIBSD). Modified for this project.
## Changes by DynamixYANG, 2026, under the same terms.
###############################################################################
## KC705 + ADRV9008 SDR block design.
##
##   ADI KC705 base (MicroBlaze, MIG DDR3, UART, IIC, SPI, GPIO)
## + ADRV9008 JESD204B Tx/ORx links (adrv9008_bd.tcl)
## + data-path core (dp_core = rtl/bd/kc705_dp_bd.v): stream engines, DDR3 burst, registers
## + XDMA PCIe Gen2 x8 AXI-Stream (1 H2C + 1 C2H) with an AXI-Lite BAR
## + 10G Ethernet PCS/PMA (10GBASE-R) on the SFP+ cage, UDP stack inside dp_core
##
## Host register window (docs/regmap/regmap.yaml): 128 KB at 0x7C00_0000, seen identically by the
## MicroBlaze, the PCIe BAR (XDMA AXI-Lite master, BAR offset 0 -> 0x7C00_0000) and the UDP
## control port (dp_core m_axil, AXI_WINDOW = 0x7C00_0000).
###############################################################################

set FPGA_DIR [file normalize [file join [file dirname [info script]] ../..]]

# ---------------------------------------------------------------- sources of the data-path core
# (module references need their RTL in the project before the cell is created)
source $FPGA_DIR/projects/kc705_adrv9008/dp_core_files.tcl
add_files -norecurse -fileset sources_1 [dp_core_files $FPGA_DIR]
set_property include_dirs [list $FPGA_DIR/rtl/common] [current_fileset]
update_compile_order -fileset sources_1

# ---------------------------------------------------------------- KC705 base
source $ad_hdl_dir/projects/common/kc705/kc705_system_bd.tcl
source $ad_hdl_dir/projects/scripts/adi_pd.tcl

# The base design's EthernetLite (MicroBlaze, 10/100 MII) is removed: the firmware never used it and the
# same PHY is now the 1GbE transport of dp_core (GMII).
delete_bd_objs [get_bd_intf_nets -of_objects [get_bd_intf_ports mdio]] [get_bd_intf_nets -of_objects [get_bd_intf_ports mii]]
delete_bd_objs [get_bd_intf_ports mdio] [get_bd_intf_ports mii]
delete_bd_objs [get_bd_cells axi_ethernet]
ad_connect sys_concat_intc/In1 GND

# ---------------------------------------------------------------- packet clock (T13/O6: the 200 MHz MIG ui_clk itself;
# the clk_wiz only makes the 125 MHz 1GbE clock now)
ad_ip_instance clk_wiz pkt_clkgen [list \
  PRIM_IN_FREQ 200.000 \
  PRIM_SOURCE No_buffer \
  CLKOUT1_REQUESTED_OUT_FREQ 250.000 \
  CLKOUT2_USED true \
  CLKOUT2_REQUESTED_OUT_FREQ 125.000 \
  USE_LOCKED true \
  USE_RESET true \
  RESET_TYPE ACTIVE_HIGH \
]
ad_connect sys_200m_clk pkt_clkgen/clk_in1
ad_connect sys_200m_reset pkt_clkgen/reset
ad_ip_instance proc_sys_reset pkt_rstgen
ad_connect sys_200m_clk pkt_rstgen/slowest_sync_clk
ad_connect pkt_clkgen/locked pkt_rstgen/dcm_locked
ad_connect sys_cpu_resetn pkt_rstgen/ext_reset_in

# ---------------------------------------------------------------- data-path core
set git_hash 0
if {[info exists ::env(KC705_GIT_HASH)]} { set git_hash [expr 0x$::env(KC705_GIT_HASH)] }
# CFG data channel (second XDMA channel pair + UDP 49707). KC705_CFG=0 builds without it.
set has_cfg 1
if {[info exists ::env(KC705_CFG)]} { set has_cfg [expr {$::env(KC705_CFG) != 0}] }
# 1GbE RJ45 (register access + CFG channel over UDP, static address). KC705_E1G=0 builds without it.
set has_e1g 1
if {[info exists ::env(KC705_E1G)]} { set has_e1g [expr {$::env(KC705_E1G) != 0}] }
# SYS.FEATURES (contract §1.1): 15 MULTI_RX (ORX.MODE, RATE_RX/ORX), 14 DBG_JESD_METERS (T27), 12 BURST_RX_LANE (T7), 0 BURST_FIX, 5 PMBUS, 6 MON, 10 PCIE_LINK, 11 TX_SRC_SEL, and with the CFG channel
# 1 CFG_CHAN, 2 CFG_PCIE, 3 CFG_SFP, 7 RB_OFFSET, 9 CFG_RATE_SPLIT, and with the 1GbE port 4 ETH1G. Override from the environment to keep
# a bit clear until it is verified on the board, e.g. KC705_FEATURES=0x000006AE (no BURST_FIX, no MON).
# T9: payload FIFOs as DDR3 rings (ORx 2^21 x 64 B = 128 MiB, Tx 2^20 = 64 MiB). KC705_RING=0 builds the BRAM FIFOs.
set ring 1
if {[info exists ::env(KC705_RING)]} { set ring [expr {$::env(KC705_RING) != 0}] }
set features [expr {0x0001DC61 | ($ring ? 0x00002000 : 0) | ($has_cfg ? 0x0000028E : 0) | ($has_e1g ? 0x00000010 : 0)}]
if {[info exists ::env(KC705_FEATURES)]} { set features $::env(KC705_FEATURES) }
create_bd_cell -type module -reference kc705_dp_bd dp_core
set_property -dict [list \
  CONFIG.FPGA_VERSION 0x00020000 \
  CONFIG.FEATURES   [format 0x%08X $features] \
  CONFIG.CAPS       0x000512DF \
  CONFIG.HAS_CFG    $has_cfg \
  CONFIG.HAS_E1G    $has_e1g \
  CONFIG.ORX_RING_LOG2 [expr {$ring ? 21 : 0}] \
  CONFIG.TX_RING_LOG2  [expr {$ring ? 20 : 0}] \
  CONFIG.GIT_HASH   [format 0x%08X $git_hash] \
  CONFIG.BUILD_TIME [format 0x%08X [clock seconds]] \
] [get_bd_cells dp_core]

ad_connect sys_200m_clk dp_core/pkt_clk
ad_connect pkt_rstgen/peripheral_reset dp_core/pkt_rst
ad_connect sys_200m_clk dp_core/ui_clk
ad_connect sys_200m_reset dp_core/ui_rst
ad_connect axi_ddr_cntrl/init_calib_complete dp_core/calib_done

create_bd_port -dir I pps_ext
create_bd_port -dir O -from 3 -to 0 tdd_pins
ad_connect pps_ext dp_core/pps_ext

# 1GbE GMII / MDIO pins
ad_ip_instance proc_sys_reset g1_rstgen
ad_connect pkt_clkgen/clk_out2 g1_rstgen/slowest_sync_clk
ad_connect pkt_clkgen/locked g1_rstgen/dcm_locked
ad_connect sys_cpu_resetn g1_rstgen/ext_reset_in
ad_connect pkt_clkgen/clk_out2 dp_core/g1_clk
ad_connect g1_rstgen/peripheral_reset dp_core/g1_rst
foreach {port dir hi pin} {
  phy_rx_clk I 0 gmii_rx_clk   phy_rxd I 7 gmii_rxd    phy_rx_dv I 0 gmii_rx_dv  phy_rx_er I 0 gmii_rx_er
  phy_tx_clk I 0 mii_tx_clk    phy_gtx_clk O 0 gmii_tx_clk  phy_txd O 7 gmii_txd  phy_tx_en O 0 gmii_tx_en
  phy_tx_er O 0 gmii_tx_er     phy_rst_n O 0 phy_reset_n    phy_mdc O 0 mdc       phy_mdio_o O 0 mdio_o
  phy_mdio_t O 0 mdio_t        phy_mdio_i I 0 mdio_i
} {
  if {$hi} { create_bd_port -dir $dir -from $hi -to 0 $port } else { create_bd_port -dir $dir $port }
  connect_bd_net [get_bd_ports $port] [get_bd_pins dp_core/$pin]
}
ad_connect tdd_pins dp_core/tdd_pins

# KC705 front panel (dp_core status_panel): LEDs and LCD are driven by the FPGA logic; system_top hands
# them back to the MicroBlaze GPIOs when PANEL.CTRL says so. The LCD GPIO therefore leaves the block
# design as separate i/o/t ports instead of the base design's tri-state interface.
create_bd_port -dir I jesd_tx_sync
create_bd_port -dir I jesd_orx_sync
create_bd_port -dir I panel_btn
create_bd_port -dir I -from 7 -to 0 ad_gpio
create_bd_port -dir O -from 7 -to 0 panel_led
create_bd_port -dir O -from 6 -to 0 panel_lcd
create_bd_port -dir O panel_led_fw
create_bd_port -dir O panel_lcd_fw
foreach p {jesd_tx_sync jesd_orx_sync panel_btn ad_gpio panel_led panel_lcd panel_led_fw panel_lcd_fw} {
  ad_connect $p dp_core/$p
}
delete_bd_objs [get_bd_intf_nets -of_objects [get_bd_intf_ports gpio_lcd]] [get_bd_intf_ports gpio_lcd]
create_bd_port -dir I -from 6 -to 0 gpio_lcd_i
create_bd_port -dir O -from 6 -to 0 gpio_lcd_o
create_bd_port -dir O -from 6 -to 0 gpio_lcd_t
ad_connect gpio_lcd_i axi_gpio_lcd/gpio_io_i
ad_connect gpio_lcd_o axi_gpio_lcd/gpio_io_o
ad_connect gpio_lcd_t axi_gpio_lcd/gpio_io_t

# DDR3 burst engine: one more master on the MIG interconnect (same DDR map as the MicroBlaze,
# 0x8000_0000; the core adds DDR_BASE = 0x8400_0000 so the first 64 MB stay with the firmware)
ad_mem_hp0_interconnect sys_200m_clk dp_core/m_axi

ad_cpu_interrupt ps-12 mb-12 dp_core/mbox_irq

# ---------------------------------------------------------------- ADRV9008 JESD links
source $FPGA_DIR/projects/kc705_adrv9008/adrv9008_bd.tcl

# ---------------------------------------------------------------- PCIe (XDMA, Gen2 x8, AXI-Stream)
create_bd_port -dir I pcie_ref_clk        ;# IBUFDS_GTE2 output in system_top
create_bd_port -dir I -type rst pcie_perst_n
set_property CONFIG.POLARITY ACTIVE_LOW [get_bd_ports pcie_perst_n]
create_bd_intf_port -mode Master -vlnv xilinx.com:interface:pcie_7x_mgt_rtl:1.0 pcie_mgt

ad_ip_instance xdma axi_xdma [list \
  mode_selection Advanced \
  xlnx_ref_board KC705 \
  pl_link_cap_max_link_width X8 \
  pl_link_cap_max_link_speed 5.0_GT/s \
  ref_clk_freq 100_MHz \
  axi_data_width 128_bit \
  axisten_freq 250 \
  xdma_axi_intf_mm AXI_Stream \
  xdma_rnum_chnl [expr {$has_cfg ? 2 : 1}] \
  xdma_wnum_chnl [expr {$has_cfg ? 2 : 1}] \
  axilite_master_en true \
  axilite_master_size 128 \
  axilite_master_scale Kilobytes \
  pciebar2axibar_axil_master 0x7C000000 \
  pf0_device_id 7038 \
]
ad_connect pcie_ref_clk axi_xdma/sys_clk
ad_connect pcie_perst_n axi_xdma/sys_rst_n
ad_connect pcie_mgt axi_xdma/pcie_mgt
ad_connect axi_xdma/usr_irq_req GND

ad_connect axi_xdma/axi_aclk dp_core/pcie_clk
ad_connect axi_xdma/axi_aresetn dp_core/pcie_rstn
ad_connect axi_xdma/user_lnk_up dp_core/pcie_up
# configuration management port (read only): dp_core polls the negotiated link speed and width
ad_connect dp_core/cfg_mgmt_addr        axi_xdma/cfg_mgmt_addr
ad_connect dp_core/cfg_mgmt_read        axi_xdma/cfg_mgmt_read
ad_connect axi_xdma/cfg_mgmt_read_data  dp_core/cfg_mgmt_read_data
ad_connect axi_xdma/cfg_mgmt_read_write_done dp_core/cfg_mgmt_done
ad_connect dp_core/cfg_mgmt_write       axi_xdma/cfg_mgmt_write
ad_connect dp_core/cfg_mgmt_write_data  axi_xdma/cfg_mgmt_write_data
ad_connect dp_core/cfg_mgmt_byte_enable axi_xdma/cfg_mgmt_byte_enable
ad_connect dp_core/cfg_mgmt_type1       axi_xdma/cfg_mgmt_type1_cfg_reg_access
ad_connect axi_xdma/M_AXIS_H2C_0 dp_core/s_h2c
ad_connect dp_core/m_c2h axi_xdma/S_AXIS_C2H_0
if {$has_cfg} {
  ad_connect axi_xdma/M_AXIS_H2C_1 dp_core/s_h2c1
  ad_connect dp_core/m_c2h1 axi_xdma/S_AXIS_C2H_1
}

# ---------------------------------------------------------------- SFP+ 10GBASE-R
create_bd_port -dir I sfp_refclk_p        ;# 156.25 MHz (Si5324 on KC705, programmed by firmware)
create_bd_port -dir I sfp_refclk_n
create_bd_port -dir O sfp_txp
create_bd_port -dir O sfp_txn
create_bd_port -dir I sfp_rxp
create_bd_port -dir I sfp_rxn
create_bd_port -dir I sfp_los
create_bd_port -dir O sfp_tx_disable

ad_ip_instance ten_gig_eth_pcs_pma sfp_pcs [list \
  base_kr BASE-R \
  SupportLevel 1 \
  MDIO_Management false \
]
ad_connect sfp_refclk_p sfp_pcs/refclk_p
ad_connect sfp_refclk_n sfp_pcs/refclk_n
ad_connect sfp_txp sfp_pcs/txp
ad_connect sfp_txn sfp_pcs/txn
ad_connect sfp_rxp sfp_pcs/rxp
ad_connect sfp_rxn sfp_pcs/rxn
ad_connect sys_cpu_clk sfp_pcs/dclk
ad_connect sys_cpu_reset sfp_pcs/reset
ad_connect sfp_pcs/sim_speedup_control GND
ad_connect sfp_pcs/tx_fault GND
ad_connect sfp_pcs/tx_disable sfp_tx_disable
ad_ip_instance util_vector_logic sfp_sig_det [list C_OPERATION not C_SIZE 1]
ad_connect sfp_los sfp_sig_det/Op1
ad_connect sfp_sig_det/Res sfp_pcs/signal_detect
ad_ip_instance xlconstant sfp_cfg_vec [list CONST_WIDTH 536 CONST_VAL 0]
ad_connect sfp_cfg_vec/dout sfp_pcs/configuration_vector
ad_ip_instance xlconstant sfp_pmd_type [list CONST_WIDTH 3 CONST_VAL 5]   ;# 10GBASE-SR
ad_connect sfp_pmd_type/dout sfp_pcs/pma_pmd_type
connect_bd_intf_net [get_bd_intf_pins sfp_pcs/core_gt_drp_interface] [get_bd_intf_pins sfp_pcs/user_gt_drp_interface]
ad_connect sfp_pcs/drp_req sfp_pcs/drp_gnt

ad_connect eth_clk sfp_pcs/coreclk_out
ad_ip_instance proc_sys_reset eth_rstgen
ad_connect eth_clk eth_rstgen/slowest_sync_clk
ad_connect sfp_pcs/resetdone_out eth_rstgen/dcm_locked
ad_connect sys_cpu_resetn eth_rstgen/ext_reset_in
ad_connect eth_clk dp_core/eth_clk
ad_connect eth_rstgen/peripheral_reset dp_core/eth_rst
ad_connect sfp_pcs/xgmii_txd dp_core/xgmii_txd
ad_connect sfp_pcs/xgmii_txc dp_core/xgmii_txc
ad_connect sfp_pcs/xgmii_rxd dp_core/xgmii_rxd
ad_connect sfp_pcs/xgmii_rxc dp_core/xgmii_rxc
ad_connect sfp_pcs/core_status dp_core/pcs_core_status

# ---------------------------------------------------------------- host register window
# Three masters (MicroBlaze, PCIe BAR, UDP control) -> the data-path registers and the ADI JESD cores.
ad_ip_instance smartconnect axi_host_ic [list NUM_SI 4 NUM_MI 7 NUM_CLKS 5]
ad_connect sys_cpu_clk axi_host_ic/aclk
ad_connect sys_200m_clk axi_host_ic/aclk1
ad_connect axi_xdma/axi_aclk axi_host_ic/aclk2
ad_connect eth_clk axi_host_ic/aclk3
ad_connect pkt_clkgen/clk_out2 axi_host_ic/aclk4
ad_connect sys_cpu_resetn axi_host_ic/aresetn

# S00: MicroBlaze, through one more port of the ADI CPU interconnect
global sys_cpu_interconnect_index use_smartconnect
set host_mi $sys_cpu_interconnect_index
set_property CONFIG.NUM_MI [expr $host_mi + 1] [get_bd_cells axi_cpu_interconnect]
if {$use_smartconnect == 0} {
  ad_connect sys_cpu_clk axi_cpu_interconnect/M[format %02d $host_mi]_ACLK
  ad_connect sys_cpu_resetn axi_cpu_interconnect/M[format %02d $host_mi]_ARESETN
}
ad_connect axi_cpu_interconnect/M[format %02d $host_mi]_AXI axi_host_ic/S00_AXI
incr sys_cpu_interconnect_index
# MON storage write port: MicroBlaze only (hosts read MON through dp_core/s_axil, their writes are ignored)
set fw_mi $sys_cpu_interconnect_index
set_property CONFIG.NUM_MI [expr $fw_mi + 1] [get_bd_cells axi_cpu_interconnect]
if {$use_smartconnect == 0} {
  ad_connect sys_cpu_clk axi_cpu_interconnect/M[format %02d $fw_mi]_ACLK
  ad_connect sys_cpu_resetn axi_cpu_interconnect/M[format %02d $fw_mi]_ARESETN
}
ad_connect axi_cpu_interconnect/M[format %02d $fw_mi]_AXI dp_core/s_fw_axil
ad_connect sys_cpu_clk dp_core/fw_clk
ad_connect sys_cpu_resetn dp_core/fw_rstn
incr sys_cpu_interconnect_index
# S01: PCIe BAR, S02: UDP control port
ad_connect axi_xdma/M_AXI_LITE axi_host_ic/S01_AXI
ad_connect dp_core/m_axil axi_host_ic/S02_AXI
# S03: 1GbE control port
ad_connect dp_core/m_axil_e1g axi_host_ic/S03_AXI

# slaves: {cell offset range}, offsets from docs/regmap/regmap.yaml (ADI block at +0x10000).
# Each ADI core decodes its full AXI address width (axi_jesd204 14 bits, TPL 13 bits), so its window
# must be that size and aligned to it; a 4 KB window at 0x12000 made the JESD cores read back 0.
set host_window_base 0x7C000000
set host_slaves [list \
  dp_core                 0x00000 0x10000 \
  axi_adrv9008_tx_xcvr      0x10000 0x1000 \
  axi_adrv9008_orx_xcvr     0x11000 0x1000 \
  tx_adrv9008_tpl_core      0x12000 0x2000 \
  axi_adrv9008_tx_jesd      0x14000 0x4000 \
  axi_adrv9008_orx_jesd     0x18000 0x4000 \
  rx_adrv9008_orx_tpl_core  0x1C000 0x2000 \
]
set mi 0
foreach {cell off rng} $host_slaves {
  if {$cell eq "dp_core"} {
    ad_connect axi_host_ic/M[format %02d $mi]_AXI dp_core/s_axil
  } else {
    ad_connect axi_host_ic/M[format %02d $mi]_AXI $cell/s_axi
    ad_connect sys_cpu_clk $cell/s_axi_aclk
    ad_connect sys_cpu_resetn $cell/s_axi_aresetn
  }
  incr mi
}

proc host_slave_segs {cell} {
  set segs {}
  foreach s [get_bd_addr_segs -quiet] {
    if {[string match "/${cell}/*" $s] && ![string match "*/SEG_*" $s] && ![string match "*s_fw_axil*" $s]} { lappend segs $s }
  }
  return $segs
}
foreach space [list [get_bd_addr_spaces sys_mb/Data] \
                    [get_bd_addr_spaces axi_xdma/M_AXI_LITE] \
                    [get_bd_addr_spaces dp_core/m_axil] \
                    [get_bd_addr_spaces dp_core/m_axil_e1g]] {
  foreach {cell off rng} $host_slaves {
    foreach seg [host_slave_segs $cell] {
      assign_bd_address -target_address_space $space -offset [expr $host_window_base + $off] -range $rng $seg
    }
  }
}

# MON firmware port: MicroBlaze data space only, 4 KB at 0x7C02_0000 (just above the 128 KB host window)
foreach seg [get_bd_addr_segs -quiet /dp_core/s_fw_axil/*] {
  assign_bd_address -target_address_space [get_bd_addr_spaces sys_mb/Data] -offset 0x7C020000 -range 0x1000 $seg
}

# ---------------------------------------------------------------- telemetry hardware on the MicroBlaze bus
# XADC: on-die temperature and supplies, continuous sequence (the MIG does not use the XADC here).
ad_ip_instance xadc_wiz axi_xadc [list \
  INTERFACE_SELECTION Enable_AXI \
  XADC_STARUP_SELECTION channel_sequencer \
  SEQUENCER_MODE Continuous \
  CHANNEL_ENABLE_TEMPERATURE true \
  CHANNEL_ENABLE_VCCINT true \
  CHANNEL_ENABLE_VCCAUX true \
  CHANNEL_ENABLE_VBRAM true \
  CHANNEL_ENABLE_CALIBRATION true \
]
ad_cpu_interconnect 0x44B00000 axi_xadc
# PMBus to the UCD9248 power controllers (bank 32, 1.5 V); polled by the firmware, ALERT on GPIO bit 17
create_bd_intf_port -mode Master -vlnv xilinx.com:interface:iic_rtl:1.0 iic_pmbus
# glitch filter (in 100 MHz clocks): the bus is open drain through a level translator
ad_ip_instance axi_iic axi_iic_pmbus [list IIC_FREQ_KHZ 100 C_SCL_INERTIAL_DELAY 30 C_SDA_INERTIAL_DELAY 30]
ad_connect iic_pmbus axi_iic_pmbus/iic
ad_cpu_interconnect 0x41610000 axi_iic_pmbus

# ---------------------------------------------------------------- system id
ad_ip_parameter axi_sysid_0 CONFIG.ROM_ADDR_BITS 9
ad_ip_parameter rom_sys_0 CONFIG.PATH_TO_FILE "$mem_init_sys_file_path/mem_init_sys.txt"
ad_ip_parameter rom_sys_0 CONFIG.ROM_ADDR_BITS 9
sysid_gen_sys_init_file "TX:M=4 L=4 S=1 ORX:M=2 L=2 S=1 XDMA=GEN2X8 SFP=10GBASE-R"
