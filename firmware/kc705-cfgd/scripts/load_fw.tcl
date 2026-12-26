# SPDX-License-Identifier: MIT
# XSCT on the KC705 host: xsct load_fw.tcl /path/to/kc705_cfgd.elf
if {[llength $argv] != 1 || ![file isfile [lindex $argv 0]]} {
    error "Usage: xsct load_fw.tcl /path/to/kc705_cfgd.elf"
}
set elf [file normalize [lindex $argv 0]]
connect
targets -set -filter {name =~ "*MicroBlaze*"}
stop
dow $elf
con
