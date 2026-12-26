# ddr_ring_fifo packer timeout (PACK_T) for slow ORx streams (2026-12-24)

Base: board-b6af10c-t13 (WNS +0.048, WHS +0.029). Branch (development branch, not published here)

## Finding (board, t13)
`board_test.py orx_stream` (ORx /8) and the libkc705 bench at /8 and /16 stall after 15 to 27 MB (read timeout, FPGA overflow counter climbs). /2 and /4 are clean. Not tied to packet size, ramp or ADC source. Not seen earlier because no T9 test ran below /4.

## Cause (reproduced in cocotb, test_slow_steady)
The packer in `ddr_ring_fifo` sent a partial beat after `PACK_T = 8` s_clk clocks without a word. At /8 a word comes every 16 clocks, so every word became its own partial beat; every partial beat ends its AXI burst, and a one-beat burst costs a full DDR round trip (write AW/W/B then read AR/R, about 300 ns). One burst per word needs about 15 M bursts/s, the ring serves about 3.4 M/s: the descriptors fill, the stage FIFO fills and the stream stalls. /4 (a word per 8 clocks) passed by one clock. Simulation with a source of one word per 16 clocks, sink always ready: stalls with 62 of 64 descriptors used, one beat per burst.

## Change
* `ddr_ring_fifo`: `PACK_T` default 8 to 511 (pk_t 10 bit). The tail of a stream still goes out after 511 clocks (2 us).
* `test_ddr_ring_fifo.py`: the three old tests keep `PACK_T = 8`; new `test_slow_steady` (periods 16, 32, 11, 24 clocks, 6000 words each, sink always ready, ring and descriptors wrap many times) runs with the shipped default (`test_ddr_ring_fifo_slow`). It fails with PACK_T 8.

## Expectation
ORx /8 and /16 stream clean like /2 and /4: one full beat per 4 words, bursts follow the 320 ns idle flush of the ring only below /16. Timing: only a 10-bit counter changes. Tx path unchanged except the tail delay.

## Simulation
test_ddr_ring_fifo (4 tests + slow), test_ddr_ring, test_orx_packetizer PZ_RING=1, test_tx_engine TX_RING=1, dp_core DP_RING=1 21/21 in 3 shards: pass.
