# 2026-12-24 READBACK_RX tail stall: read credit margin + debug registers

Base: aaf0ea1 (t13b, PACK_T 511).

## Problem (board, t13 and t13b)
READBACK_RX of >= ~32 K words while Tx DDR playback runs loses the last 8 words (2 beats, 128 B): the final packet never
completes. State at the stall: BURST.STATUS_RX DONE = 0 (the readback source is still waiting for words), ORX holds 504
words of the last packet. ABORT_RX releases it. So 2 beats vanished on the way from DDR to the packetizer.

## Hypothesis
`burst_engine` read credit: `rd_room_u = (FIFO_BYTES - rq_depth_u) / 64`. The async FIFO depth does not count beats in
its output pipeline / output FIFO and the 512->128 adapter (several beats). When the FIFO is truly full (sink stalled
by ring_hold under DDR contention) the credit overstates the room and `u_rq` (s_axis_tready unused) drops beats.
Sim with an exact depth model did not reproduce it (new test `readback_slow_sink_full_fifo` passes with and without the
margin), so this is a hypothesis, not a proven cause.

## Change
- `burst_engine`: RD_MARGIN = 24 beats held back from the read credit; sticky `rq_ovf_seen` from u_rq overflow.
- Debug registers SYS.DBG_RB0..3 (0x4C..0x58, RX lane): rb_left, FIFO depths dev/ui, DMA outstanding / beats left,
  flags (overflow, room, rq valid, rd busy, state, packetizer ring_hold / has_room / hdr_ok, pz running / done).

## Expectation
- t9_concurrent / READBACK_RX with Tx 64-word loop: no stall (stall table was 6/6 on t13b).
- If it still stalls: read DBG_RB0..3 in the stalled state. DBG_RB3[0] = 1 would confirm the overflow; otherwise rb_left,
  room flags show where the source waits.
- Timing must stay all positive (setup and hold, all clocks). Debug words are asynchronous snapshots into the regs
  clock (static signals; no new timing group needed).
- Regression: dp_core 21/21 in 3 shards (DP_RING=1), test_burst_engine, test_kc705_regs pass.
