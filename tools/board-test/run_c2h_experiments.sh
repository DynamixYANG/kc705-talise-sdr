#!/bin/bash
# SPDX-License-Identifier: MIT
# t15 stream-start experiments (needs the board powered, image t15 6d79d02 + FW 4c898af, no other process on /dev/xdma0_c2h_0).
# Usage: tools/board-test/run_c2h_experiments.sh <bench dir with orx_stream_bench> | tee c2h_experiments.log
set -u
BIN=${1:?dir with orx_stream_bench}
cd "$(dirname "$0")"
gcc -O2 -Wall -o /tmp/c2h_probe c2h_probe.c -lpthread || exit 1
echo "== (a) libkc705 bench after the fragment fix: expect 0 seq errors, overflows 0 at /8 and /4"
for d in 3 2; do for i in 1 2 3; do "$BIN/orx_stream_bench" $d 5 2>&1 | tail -1; done; done
echo "== (a2) dma_read_kib 0 (one packet per read): expect packets > 0, 0 seq errors"
"$BIN/orx_stream_bench" 3 5 0 2>&1 | tail -1
echo "== (b) 64 KiB-only at /4 and /2 (blocking reads): does /2 keep up?"
for d in 2 1; do /tmp/c2h_probe read64 $d 5; done
echo "== (c1) one big read issued BEFORE ORX.CTRL.ENABLE (1 MiB, 256 KiB) at /2"
for k in 1024 256; do for i in 1 2 3; do /tmp/c2h_probe bigpre 1 5 $k; done; done
echo "== (c2) AIO queue of 64 KiB reads (depth 8, 16) at /2 and /4"
for dep in 8 16; do for d in 1 2; do /tmp/c2h_probe aio $d 5 $dep; done; done
echo "== state"; python3 -m kc705ctl --pcie /dev/xdma0 reg read ORX.CTRL | tail -1
