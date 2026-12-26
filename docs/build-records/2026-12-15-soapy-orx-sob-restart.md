# 2026-12-15 Soapy host: restart the ORx stream when its SOB packet is lost

Branch (development branch, not published here) (from (development branch, not published here) 87d062f). Host code only (libkc705 + Soapy module), no RTL/FW change.

## Change
- `RxLink::lostSob()`; `XdmaRxLink` returns 0 from `recv` and reports it after 64 packets without a SOB.
- `RxStream::fetch` then flushes the ORx engine, reopens the link and re-enables it (max 5 times per read); `StreamStats::restarts` counts it.
- `RxStream::start` split into `start` + `begin`.

## Why
On the bench (PCIe, v1.6, 61.44 MSPS), about 1 stream start in 5 returned no samples at all. Debug counters on the failing links: `synced=0, staleDropped~45000` (all packets of 1.5 s dropped as "before SOB"). Cause: stopping a stream interrupts the prefetch thread's blocking read(); the XDMA transfer it queued can still complete and swallow the first (SOB) packet of the next stream.

## Expected / result
Before: 12 starts, 4 with no data. After: 80 consecutive starts, 0 without data. ctest 71/71 pass.
