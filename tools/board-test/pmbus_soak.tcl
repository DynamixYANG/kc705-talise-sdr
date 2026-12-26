# SPDX-License-Identifier: MIT
# JTAG-load a firmware ELF (no flash write) and watch the PMBus telemetry: xsct pmbus_soak.tcl <elf> <log> [minutes]
set elf [lindex $argv 0]
set log [open [lindex $argv 1] a]
set minutes [expr {[llength $argv] > 2 ? [lindex $argv 2] : 35}]
proc say {s} { global log; set l "[clock format [clock seconds] -format %T] $s"; puts $log $l; flush $log; puts $l; flush stdout }
connect
targets -set -filter {name =~ "MicroBlaze*#0"}
stop
rst -processor
dow $elf
con
say "loaded $elf"
set t0 [clock seconds]
set last ""
set n 0
while {[clock seconds] - $t0 < 60 * $minutes} {
    after 2000
    if {[catch {
        set h [mrd -value 0x7C00A0C0 4]
        set r [mrd -value 0x7C00A100 44]
    } m]} { say "LOST after [expr {[clock seconds] - $t0}] s: $m"; exit 1 }
    set e [lindex $h 2]
    if {$e != $last} { say "pmbus words(0xA0C0..) $h"; set last $e }
    if {[incr n] % 30 == 1} { say "t=[expr {[clock seconds] - $t0}] words $h rails $r" }
}
say "PASS: ran [expr {[clock seconds] - $t0}] s, words [mrd -value 0x7C00A0C0 4]"
disconnect
