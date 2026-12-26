# SPDX-License-Identifier: MIT
# Implementation variants from the post-synthesis checkpoint (same steps as the project's impl_1 run; only the
# place directive differs). Usage: vivado -mode batch -source impl_variant.tcl -tclargs <synth.dcp> <place directive> <hook.tcl>
set synth [lindex $argv 0]; set pd [lindex $argv 1]; set hook [lindex $argv 2]
set_param general.maxThreads 4
open_checkpoint $synth
opt_design -directive Explore
place_design -directive $pd
phys_opt_design -directive AggressiveExplore
route_design -directive AggressiveExplore -tns_cleanup
write_checkpoint -force system_top_routed.dcp
phys_opt_design -directive AggressiveExplore
source $hook
write_checkpoint -force system_top_postroute_physopt.dcp
report_timing_summary -file timing_summary.rpt -max_paths 5
report_timing_summary -no_header -no_detailed_paths
catch { write_mem_info -force -no_partial_mmi system_top.mmi }
write_bitstream -force system_top.bit
