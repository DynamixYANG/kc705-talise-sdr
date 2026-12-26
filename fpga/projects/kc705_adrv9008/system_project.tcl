## Portions derived from ADI HDL (hdl_2023_r2, projects/adrv9009 and projects/common/kc705):
## Copyright (C) 2014-2023 Analog Devices, Inc. All rights reserved.
## SPDX short identifier: ADIBSD (text: fpga/licenses/LICENSE_ADIBSD). Modified for this project.
## Changes by DynamixYANG, 2026, under the same terms.
## KC705 + ADRV9008 project, built on the ADI HDL framework (hdl_2023_r2, Vivado 2023.2).
## Run through the Makefile in this folder (make), which builds the ADI IP libraries first.

# multi-threaded synthesis / implementation (Vivado caps at 8 per process)
set_param general.maxThreads 8

set FPGA_DIR [file normalize [file join [file dirname [info script]] ../..]]
source $FPGA_DIR/ext/adi-hdl/scripts/adi_env.tcl
source $ad_hdl_dir/projects/scripts/adi_project_xilinx.tcl
source $ad_hdl_dir/projects/scripts/adi_board.tcl

adi_project adrv9008_kc705

adi_project_files adrv9008_kc705 [list \
  "system_top.v" \
  "fmc_constr.xdc" \
  "system_constr.xdc" \
  "$ad_hdl_dir/library/common/ad_iobuf.v" \
  "$ad_hdl_dir/projects/common/kc705/kc705_system_constr.xdc" ]

# Implementation: timing-driven placement plus physical optimisation after placement and after routing
# (the remaining sub-0.1 ns paths are inside the XDMA, 10G PCS and ADI TPL IP).
set_property strategy Performance_ExplorePostRoutePhysOpt [get_runs impl_1]
# Slice ~90 % full: net-delay-driven placement and the aggressive phys-opt / route directives close about
# 0.2 ns more than the strategy's own choices on this design.
set_property STEPS.PLACE_DESIGN.ARGS.DIRECTIVE ExtraNetDelay_high [get_runs impl_1]
set_property STEPS.PHYS_OPT_DESIGN.ARGS.DIRECTIVE AggressiveExplore [get_runs impl_1]
set_property STEPS.ROUTE_DESIGN.ARGS.DIRECTIVE AggressiveExplore [get_runs impl_1]
set_property STEPS.POST_ROUTE_PHYS_OPT_DESIGN.ARGS.DIRECTIVE AggressiveExplore [get_runs impl_1]
# The XDMA's PCIE_2_1 -> MIM BRAM paths (userclk1, 500 MHz, no logic, sites LOC'ed by the IP) are
# within tens of ps either way after routing: re-route any that miss, delay-driven, as the last step.
set_property STEPS.POST_ROUTE_PHYS_OPT_DESIGN.TCL.POST [file normalize $FPGA_DIR/scripts/post_route_pcie.tcl] [get_runs impl_1]

adi_project_run adrv9008_kc705
