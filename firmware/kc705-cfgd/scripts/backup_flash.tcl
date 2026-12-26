# SPDX-License-Identifier: MIT
###############################################################################
## Read the whole KC705 BPI flash into a file before reprogramming it.
##   vivado -mode batch -source scripts/backup_flash.tcl -tclargs <out.bin> [cfgmem_part]
## Loads the indirect programming core into the FPGA (the running design and its PCIe link stop).
## Restore: write_cfgmem is not needed, program the .bin back with PROGRAM.FILES at address 0.
###############################################################################
set out  [file normalize [lindex $argv 0]]
set part [expr {[llength $argv] > 1 ? [lindex $argv 1] : "28f00ap30t-bpi-x16"}]
open_hw_manager
connect_hw_server
open_hw_target
set dev [lindex [get_hw_devices xc7k325t*] 0]
current_hw_device $dev
refresh_hw_device -update_hw_probes false $dev
create_hw_cfgmem -hw_device $dev [lindex [get_cfgmem_parts $part] 0]
set m [get_property PROGRAM.HW_CFGMEM $dev]
set_property PROGRAM.BPI_RS_PINS {none} $m
set_property PROGRAM.UNUSED_PIN_TERMINATION {pull-none} $m
create_hw_bitstream -hw_device $dev [get_property PROGRAM.HW_CFGMEM_BITFILE $dev]
program_hw_devices $dev
refresh_hw_device $dev
readback_hw_cfgmem -hw_cfgmem $m -all -format BIN -file $out -force
puts "DONE: $out ([file size $out] bytes)"
