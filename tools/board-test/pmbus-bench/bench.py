#!/usr/bin/env python3
# SPDX-License-Identifier: MIT
"""Load the bench ELF over JTAG and poll `bench` until all settings ran: bench.py <elf> <bench addr> <log>."""
import subprocess, sys, textwrap
elf, addr, log = sys.argv[1], int(sys.argv[2], 16), sys.argv[3]
W, R = 11, 55  # header words, words per result
tcl = textwrap.dedent(f"""
    connect
    targets -set -filter {{name =~ "MicroBlaze*#0"}}
    stop
    rst -processor
    dow {elf}
    con
    while 1 {{
        after 5000
        if {{[catch {{set w [mrd -value {addr:#x} {W + 16 * R}]}} m]}} {{ puts "LOST $m"; exit 1 }}
        puts "W $w"; flush stdout
        if {{[lindex $w 0] == 0x504D4231 && [lindex $w 1] >= [lindex $w 2]}} break
    }}
    disconnect
""")
open(log + ".tcl", "w").write(tcl)
NAMES = ["PAGE", "MODE", "VOUT", "IOUT", "TEMP", "STATUS"]
KINDS = ["nack", "timeout", "pec", "value", "extra"]
p = subprocess.Popen(["xsct", log + ".tcl"], stdout=subprocess.PIPE, text=True)
printed, out = 0, open(log, "a")
def say(s):
    print(s, flush=True); out.write(s + "\n"); out.flush()
def show(w, i):
    r = w[W + i * R: W + (i + 1) * R]
    errs = {f"{NAMES[c]}.{KINDS[k]}": r[5 + c * 5 + k] for c in range(6) for k in range(5) if r[5 + c * 5 + k]}
    s = r[39:39 + 2 * r[38]]
    say(f"cfg{i:2d} SCL {r[0]:3d} kHz gap {r[1]:4d} us: {r[2]:5d} trans, {sum(errs.values()):4d} errors in "
        f"{r[3] / 1e6:.0f} s, 2-byte read {r[4]} us, by addr {r[35:38]} {errs} samples " +
        " ".join(f"{s[j]:08x}/{s[j+1]:08x}" for j in range(0, len(s), 2)))
last = None
for line in p.stdout:
    if line.startswith("LOST"):
        say(line.strip())
        if last: show(last, last[1])
    if not line.startswith("W "):
        continue
    w = [int(x) & 0xFFFFFFFF for x in line.split()[1:]]
    if w[0] != 0x504D4231:
        continue
    if last is None:
        say(f"default timing (clocks) {w[3:11]}")
    last = w
    while printed < min(w[1], w[2]):
        show(w, printed); printed += 1
say(f"end, xsct exit {p.wait()}")
