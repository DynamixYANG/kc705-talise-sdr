# SPDX-License-Identifier: MIT
"""ddr_ring: random-length word chunks (tails of 1..3 words), wrap-around, random AXI stalls; the words read
back must equal the words written, in order, and nothing may be lost or invented."""
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge

import tbutil

DBG = {}
RING_LOG2 = 7            # 128 beats = 8 KB: wraps often


async def axi_slave(dut, rng, mem, stall):
    dut.m_awready.value = 0; dut.m_wready.value = 0; dut.m_bvalid.value = 0
    dut.m_arready.value = 0; dut.m_rvalid.value = 0; dut.m_rlast.value = 0; dut.m_rdata.value = 0
    wq = None; wleft = 0; bwait = None
    rq = None
    base = 0
    while True:
        await FallingEdge(dut.clk)
        if int(dut.rst.value):
            wq = None; wleft = 0; bwait = None; rq = None
            dut.m_awready.value = 0; dut.m_wready.value = 0; dut.m_bvalid.value = 0
            dut.m_arready.value = 0; dut.m_rvalid.value = 0
            continue
        DBG['wq'] = wq; DBG['bwait'] = bwait
        # write address
        awv = int(dut.m_awvalid.value)
        awr = 1 if (wq is None and rng.random() > stall) else 0
        dut.m_awready.value = awr
        if awv and awr and wq is None:
            wq = [int(dut.m_awaddr.value), int(dut.m_awlen.value) + 1]
            assert wq[0] % 64 == 0 and (wq[0] // 4096) == ((wq[0] + 64 * wq[1] - 1) // 4096), "burst crosses 4K"
        # write data
        wrdy = 1 if (wq is not None and wq[1] > 0 and rng.random() > stall) else 0
        dut.m_wready.value = wrdy
        if wq is not None and wq[1] > 0 and int(dut.m_wvalid.value) and wrdy:
            mem[wq[0]] = int(dut.m_wdata.value); wq[0] += 64; wq[1] -= 1
            if wq[1] == 0:
                assert int(dut.m_wlast.value) == 1
                bwait = rng.randint(3, 30)
        dut.m_bvalid.value = 0
        if bwait is not None:
            bwait -= 1
            if bwait <= 0:
                dut.m_bvalid.value = 1; bwait = None; wq = None
        # reads
        arv = int(dut.m_arvalid.value)
        arr = 1 if (rq is None and rng.random() > stall) else 0
        dut.m_arready.value = arr
        if arv and arr and rq is None:
            rq = [int(dut.m_araddr.value), int(dut.m_arlen.value) + 1, rng.randint(5, 60)]
        dut.m_rvalid.value = 0; dut.m_rlast.value = 0
        if rq is not None:
            if rq[2] > 0:
                rq[2] -= 1
            elif rng.random() > stall / 2:
                dut.m_rvalid.value = 1
                dut.m_rdata.value = mem.get(rq[0], 0xDEAD)
                rq[0] += 64; rq[1] -= 1
                dut.m_rlast.value = 1 if rq[1] == 0 else 0
                if rq[1] == 0:
                    rq = None


async def run_case(dut, seed, stall, nchunks):
    rng = random.Random(seed)
    mem = {}
    dut.rst.value = 1
    dut.w_valid.value = 0; dut.r_ready.value = 0; dut.flush.value = 0
    dut.base.value = 0x100000
    tasks = [cocotb.start_soon(axi_slave(dut, rng, mem, stall))]
    for _ in range(5):
        await RisingEdge(dut.clk)
    dut.rst.value = 0
    ref = []
    got = []

    async def sink():
        while True:
            await FallingEdge(dut.clk)
            rdy = 1 if rng.random() > stall else 0
            dut.r_ready.value = rdy
            if int(dut.r_valid.value) and rdy:
                d = int(dut.r_data.value); nw = int(dut.r_nw.value)
                assert 1 <= nw <= 4, f"bad nw {nw}"
                for k in range(nw):
                    got.append((d >> (128 * k)) & ((1 << 128) - 1))
    tasks.append(cocotb.start_soon(sink()))

    for c in range(nchunks):
        n = rng.choice([1, 2, 3, 4, 5, 7, 63 * 4, 64 * 4, 64 * 4 + 1, 300, rng.randint(1, 700)])
        words = [rng.getrandbits(128) for _ in range(n)]
        ref += words
        i = 0
        while i < n:
            k = min(4, n - i)
            beat = 0
            for j in range(k):
                beat |= words[i + j] << (128 * j)
            dut.w_data.value = beat; dut.w_part.value = 1 if k < 4 else 0; dut.w_cnt.value = k - 1
            dut.w_valid.value = 1
            tmo = 0
            while True:
                await RisingEdge(dut.clk)
                if int(dut.w_ready.value):
                    break
                tmo += 1
                assert tmo < 5000, (f"source blocked: chunk {c} used={int(dut.used_beats.value)} ws={int(dut.ws.value)} "
                                    f"rst_s={int(dut.rst_s.value)} dq_cnt={int(dut.dq_cnt.value)} rf_cnt={int(dut.rf_cnt.value)} "
                                    f"awv={int(dut.m_awvalid.value)} awr={int(dut.m_awready.value)} dbg={DBG} wf_cnt={int(dut.wf_cnt.value)} issued={int(dut.issued.value)} inflight={int(dut.inflight_w.value)}")
            i += k
            dut.w_valid.value = 0
            if rng.random() < 0.3:
                for _ in range(rng.randint(1, 20)):
                    await RisingEdge(dut.clk)
        # idle gap (> IDLE_T) so the tail is flushed
        if rng.random() < 0.5:     # a partial beat may be followed right away by the next chunk
            for _ in range(rng.choice([150, 400])):
                await RisingEdge(dut.clk)
    for _ in range(20000):
        await RisingEdge(dut.clk)
        if len(got) >= len(ref):
            break
    for _ in range(200):
        await RisingEdge(dut.clk)
    assert len(got) == len(ref), f"got {len(got)} words, expected {len(ref)}"
    assert got == ref, "data mismatch"
    assert int(dut.used_beats.value) == 0, f"used_beats {int(dut.used_beats.value)}"
    for t in tasks:
        t.cancel()
    dut._log.info(f"seed {seed} stall {stall}: {len(ref)} words OK, {int(dut.bursts_w.value)} bursts")


@cocotb.test()
async def test_ring(dut):
    cocotb.start_soon(Clock(dut.clk, 5, units="ns").start())
    for seed, stall in ((1, 0.0), (2, 0.3), (3, 0.6)):
        await run_case(dut, seed, stall, 40)


def test_ddr_ring():
    tbutil.run("ddr_ring", [tbutil.RTL / "ring/ddr_ring.v"], "test_ddr_ring",
               parameters={"RING_LOG2": RING_LOG2})
