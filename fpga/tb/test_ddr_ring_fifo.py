# SPDX-License-Identifier: MIT
"""ddr_ring_fifo: three unrelated clocks, random gaps and back-pressure, words of any count (tails through the
packer timeout), flush between runs. Output words must equal the input words in order."""
import os
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, RisingEdge, Timer

import tbutil
from test_ddr_ring import axi_slave


@cocotb.test()
async def test_fifo(dut):
    cocotb.start_soon(Clock(dut.s_clk, 4, units="ns").start())
    cocotb.start_soon(Clock(dut.ui_clk, 5, units="ns").start())
    cocotb.start_soon(Clock(dut.m_clk, 4070, units="ps").start())
    for seed, stall in ((11, 0.0), (12, 0.4)):
        rng = random.Random(seed)
        mem = {}
        # the slave expects dut.clk: alias through a tiny proxy
        class P:  # noqa
            pass
        if seed == 11:
            dut.s_rst.value = 1; dut.ui_rst.value = 1; dut.m_rst.value = 1
        dut.s_tvalid.value = 0; dut.m_tready.value = 0; dut.ui_flush_p.value = 0
        dut.base.value = 0x200000
        for _ in range(10):
            await RisingEdge(dut.ui_clk)
        dut.s_rst.value = 0; dut.ui_rst.value = 0; dut.m_rst.value = 0
        for _ in range(10):
            await RisingEdge(dut.ui_clk)
        ref, got = [], []
        tasks = [cocotb.start_soon(axi_slave(_Alias(dut), rng, mem, stall))]

        async def sink():
            while True:
                await FallingEdge(dut.m_clk)
                rdy = 1 if rng.random() > stall else 0
                dut.m_tready.value = rdy
                if int(dut.m_tvalid.value) and rdy:
                    got.append(int(dut.m_tdata.value))
        tasks.append(cocotb.start_soon(sink()))
        peak = 0
        for c in range(30):
            n = rng.choice([1, 2, 3, 5, 255, 256, 257, rng.randint(1, 900)])
            words = [rng.getrandbits(128) for _ in range(n)]
            ref += words
            for w in words:
                dut.s_tdata.value = w; dut.s_tvalid.value = 1
                while True:
                    await RisingEdge(dut.s_clk)
                    if int(dut.s_tready.value):
                        break
                peak = max(peak, int(dut.depth_words.value))
                if rng.random() < 0.02:
                    dut.s_tvalid.value = 0
                    for _ in range(rng.randint(1, 30)):
                        await RisingEdge(dut.s_clk)
            dut.s_tvalid.value = 0
            if rng.random() < 0.5:
                for _ in range(rng.choice([100, 300])):
                    await RisingEdge(dut.s_clk)
        for _ in range(30000):
            await RisingEdge(dut.s_clk)
            if len(got) >= len(ref):
                break
        for _ in range(500):
            await RisingEdge(dut.s_clk)
        assert len(got) == len(ref), f"got {len(got)} expected {len(ref)}"
        assert got == ref, "mismatch"
        dut._log.info(f"seed {seed}: {len(ref)} words OK, peak depth_words {peak}, final {int(dut.depth_words.value)}")
        for t in tasks:
            t.cancel()
        # restart through the flush path while the next stream's first words are already arriving is not
        # allowed (the real flush holds the source off); flush an idle ring here, then run the next seed
        dut.s_rst.value = 1; dut.ui_flush_p.value = 1; dut.m_rst.value = 1
        for _ in range(30):
            await RisingEdge(dut.ui_clk)
        dut.s_rst.value = 0; dut.ui_flush_p.value = 0; dut.m_rst.value = 0
        for _ in range(10):
            await RisingEdge(dut.ui_clk)


@cocotb.test()
async def test_flush_midstream(dut):
    """Flush while bursts are open: the AXI protocol must stay legal (the slave checks 4K and wlast), and the
    stream after the flush is exact."""
    cocotb.start_soon(Clock(dut.s_clk, 4, units="ns").start())
    cocotb.start_soon(Clock(dut.ui_clk, 5, units="ns").start())
    cocotb.start_soon(Clock(dut.m_clk, 4070, units="ps").start())
    rng = random.Random(77)
    mem = {}
    dut.s_rst.value = 1; dut.ui_rst.value = 1; dut.m_rst.value = 1; dut.ui_flush_p.value = 0
    dut.s_tvalid.value = 0; dut.m_tready.value = 0; dut.base.value = 0x200000
    for _ in range(10):
        await RisingEdge(dut.ui_clk)
    dut.s_rst.value = 0; dut.ui_rst.value = 0; dut.m_rst.value = 0
    cocotb.start_soon(axi_slave(_Alias(dut), rng, mem, 0.3))
    got = []
    st = {"req": False, "hold": False}

    async def sink():
        while True:
            await FallingEdge(dut.m_clk)
            if st["req"] and int(dut.uj.value) != 0:
                st["hold"] = True              # the host stops reading half-way through a beat
            rdy = 1 if (rng.random() > 0.3 and not st["hold"]) else 0
            dut.m_tready.value = rdy
            if int(dut.m_tvalid.value) and rdy:
                got.append(int(dut.m_tdata.value))
    cocotb.start_soon(sink())
    for rnd in range(6):
        n0 = rng.randint(50, 600)
        for _ in range(n0):
            dut.s_tdata.value = rng.getrandbits(128); dut.s_tvalid.value = 1
            while True:
                await RisingEdge(dut.s_clk)
                if int(dut.s_tready.value):
                    break
        dut.s_tvalid.value = 0
        for _ in range(rng.randint(0, 80)):
            await RisingEdge(dut.s_clk)
        st["req"] = True
        for _ in range(3000):
            await RisingEdge(dut.s_clk)
            if st["hold"]:
                break
        assert st["hold"], "no mid-beat stop reached"
        # as in dp_core: the flush does not reset the output side (m_rst is the pkt_clk reset)
        dut.s_rst.value = 1; dut.ui_flush_p.value = 1
        for _ in range(2000):
            await RisingEdge(dut.ui_clk)
        dut.s_rst.value = 0; dut.ui_flush_p.value = 0
        for _ in range(100):      # reset release skew between the FIFO's two sides: the source starts later
            await RisingEdge(dut.ui_clk)
        await RisingEdge(dut.s_clk)
        got.clear()
        st["req"] = False; st["hold"] = False
        ref = [rng.getrandbits(128) for _ in range(rng.randint(20, 700))]
        for w in ref:
            dut.s_tdata.value = w; dut.s_tvalid.value = 1
            while True:
                await RisingEdge(dut.s_clk)
                if int(dut.s_tready.value):
                    break
        dut.s_tvalid.value = 0
        for _ in range(20000):
            await RisingEdge(dut.s_clk)
            if len(got) >= len(ref):
                break
        for _ in range(300):
            await RisingEdge(dut.s_clk)
        if got != ref:
            b0 = mem.get(0x200000, None)
            dut._log.error(f"mem[0]low==ref0 {b0 is not None and (b0 & ((1<<128)-1)) == ref[0]}, ==ref1 {b0 is not None and ((b0>>128) & ((1<<128)-1)) == ref[1]}, bursts_w={int(dut.u_ring.bursts_w.value)} words0={[ref.index((b0>>(128*k))&((1<<128)-1)) if ((b0>>(128*k))&((1<<128)-1)) in ref else None for k in range(4)] if b0 else None} waddr={int(dut.u_ring.waddr.value)}")
            pos = [i for i in range(min(len(got), len(ref))) if got[i] != ref[i]]
            dut._log.error(f"round {rnd}: got {len(got)} expected {len(ref)} first mismatch {pos[:3]} got0_in_ref={ref.index(got[0]) if got and got[0] in ref else None} ref0_in_got={got.index(ref[0]) if ref[0] in got else None}")
        assert got == ref, f"round {rnd}: got {len(got)} expected {len(ref)}"
    dut._log.info("flush mid-stream: 6 rounds OK")


@cocotb.test()
async def test_full_rate(dut):
    """One 128-bit word every 4.07 ns in and out (245.76 MHz, 3.9 GB/s: more than one word per ui_clk): no loss, the
    stream is never held back after the start-up fill, the sink sees every word."""
    cocotb.start_soon(Clock(dut.s_clk, 4070, units="ps").start())
    cocotb.start_soon(Clock(dut.ui_clk, 5, units="ns").start())
    cocotb.start_soon(Clock(dut.m_clk, 4070, units="ps").start())
    rng = random.Random(5)
    mem = {}
    dut.s_rst.value = 1; dut.ui_rst.value = 1; dut.m_rst.value = 1; dut.ui_flush_p.value = 0
    dut.s_tvalid.value = 0; dut.m_tready.value = 1; dut.base.value = 0x200000
    for _ in range(10):
        await RisingEdge(dut.ui_clk)
    dut.s_rst.value = 0; dut.ui_rst.value = 0; dut.m_rst.value = 0
    cocotb.start_soon(axi_slave(_Alias(dut), rng, mem, 0.0))
    got = []

    async def sink():
        while True:
            await FallingEdge(dut.m_clk)
            if int(dut.m_tvalid.value):
                got.append(int(dut.m_tdata.value))
    cocotb.start_soon(sink())
    for _ in range(100):
        await RisingEdge(dut.ui_clk)
    await RisingEdge(dut.s_clk)
    n = 20000
    ref = [rng.getrandbits(128) for _ in range(n)]
    stalls = 0
    dut.s_tvalid.value = 1
    for i, w in enumerate(ref):
        dut.s_tdata.value = w
        while True:
            await RisingEdge(dut.s_clk)
            if int(dut.s_tready.value):
                break
            stalls += 1
    dut.s_tvalid.value = 0
    for _ in range(5000):
        await RisingEdge(dut.s_clk)
        if len(got) >= n:
            break
    assert got == ref, f"got {len(got)} of {n}"
    assert stalls < 50, f"source held back {stalls} clocks"
    dut._log.info(f"full rate: {n} words, source stalls {stalls}")


@cocotb.test()
async def test_descriptor_limit(dut):
    """Many tiny bursts (one partial beat each) while the sink is stopped: the writer must stop when the burst
    descriptors are used up instead of overwriting them (board: READBACK_RX of 256 KB lost its tail)."""
    cocotb.start_soon(Clock(dut.s_clk, 4, units="ns").start())
    cocotb.start_soon(Clock(dut.ui_clk, 5, units="ns").start())
    cocotb.start_soon(Clock(dut.m_clk, 4070, units="ps").start())
    rng = random.Random(31)
    mem = {}
    dut.s_rst.value = 1; dut.ui_rst.value = 1; dut.m_rst.value = 1; dut.ui_flush_p.value = 0
    dut.s_tvalid.value = 0; dut.m_tready.value = 0; dut.base.value = 0x200000
    for _ in range(10):
        await RisingEdge(dut.ui_clk)
    dut.s_rst.value = 0; dut.ui_rst.value = 0; dut.m_rst.value = 0
    cocotb.start_soon(axi_slave(_Alias(dut), rng, mem, 0.0))
    got = []
    st = {"go": False}

    async def sink():
        while True:
            await FallingEdge(dut.m_clk)
            dut.m_tready.value = 1 if st["go"] else 0
            if st["go"] and int(dut.m_tvalid.value):
                got.append(int(dut.m_tdata.value))
    cocotb.start_soon(sink())
    ref = []

    async def source():
        for _ in range(400):
            for _ in range(rng.randint(1, 3)):
                w = rng.getrandbits(128)
                ref.append(w)
                dut.s_tdata.value = w; dut.s_tvalid.value = 1
                while True:
                    await RisingEdge(dut.s_clk)
                    if int(dut.s_tready.value):
                        break
                dut.s_tvalid.value = 0
            for _ in range(40):                 # longer than the packer timeout: the group goes out as a partial beat
                await RisingEdge(dut.s_clk)
    task = cocotb.start_soon(source())
    for _ in range(30000):
        await RisingEdge(dut.s_clk)
    st["go"] = True
    await task
    for _ in range(20000):
        await RisingEdge(dut.s_clk)
        if len(got) >= len(ref):
            break
    assert got == ref, f"got {len(got)} of {len(ref)}"


@cocotb.test(skip=os.environ.get("RING_SLOW") != "1")
async def test_slow_steady(dut):
    """A slow steady source (ORx /8 and /16 on the board: about one 128-bit word per 16 or 32 device clocks), the
    sink always ready. Bursts are tiny (the reader keeps catching up with the writer), the ring and the burst
    descriptors wrap many times. Board: the stream stalled after ~20 MB. Every word must come out, in order."""
    cocotb.start_soon(Clock(dut.s_clk, 4070, units="ps").start())
    cocotb.start_soon(Clock(dut.ui_clk, 5, units="ns").start())
    cocotb.start_soon(Clock(dut.m_clk, 4070, units="ps").start())
    rng = random.Random(77)
    mem = {}
    dut.s_rst.value = 1; dut.ui_rst.value = 1; dut.m_rst.value = 1; dut.ui_flush_p.value = 0
    dut.s_tvalid.value = 0; dut.m_tready.value = 0; dut.base.value = 0x200000
    for _ in range(10):
        await RisingEdge(dut.ui_clk)
    dut.s_rst.value = 0; dut.ui_rst.value = 0; dut.m_rst.value = 0
    cocotb.start_soon(axi_slave(_Alias(dut), rng, mem, 0.1))
    got = []

    async def sink():
        while True:
            await FallingEdge(dut.m_clk)
            dut.m_tready.value = 1
            if int(dut.m_tvalid.value):
                got.append(int(dut.m_tdata.value))
    cocotb.start_soon(sink())
    ref = []
    for period in (16, 32, 11, 24):
        ref0, got0 = len(ref), len(got)
        for _ in range(6000):
            w = rng.getrandbits(128)
            ref.append(w)
            dut.s_tdata.value = w; dut.s_tvalid.value = 1
            while True:
                await RisingEdge(dut.s_clk)
                if int(dut.s_tready.value):
                    break
            dut.s_tvalid.value = 0
            for _ in range(period - 1):
                await RisingEdge(dut.s_clk)
        for _ in range(3000):
            await RisingEdge(dut.s_clk)
            if len(got) >= len(ref):
                break
        assert got == ref, f"period {period}: got {len(got)} of {len(ref)} (first mismatch at " \
            f"{next((i for i, (a, b) in enumerate(zip(got, ref)) if a != b), -1)})"
        dut._log.info(f"period {period}: {len(ref) - ref0} words OK")


class _Alias:
    """Present the DUT to axi_slave as clk/rst + m_* (the DUT's clock is ui_clk)."""
    def __init__(self, dut):
        self._d = dut
        self.clk = dut.ui_clk
        self.rst = dut.ui_rst

    def __getattr__(self, n):
        return getattr(self._d, n)


def test_ddr_ring_fifo():
    # a short packer timeout so that the tests with gaps of 40 clocks make partial beats
    os.environ.pop("RING_SLOW", None)
    tbutil.run("ddr_ring_fifo", [tbutil.RTL / "ring/ddr_ring_fifo.v", tbutil.RTL / "ring/ddr_ring.v",
                                 tbutil.RTL / "common/axis_async_fifo_rf.v", tbutil.AXIS / "axis_async_fifo.v"],
               "test_ddr_ring_fifo", parameters={"RING_LOG2": 12, "STAGE_BEATS": 64, "MARGIN": 64, "PACK_T": 8})


def test_ddr_ring_fifo_slow():
    """The shipped packer timeout (default PACK_T) with slow steady streams (ORx /8, /16, ...)."""
    os.environ["RING_SLOW"] = "1"
    os.environ["TESTCASE"] = "test_slow_steady"
    try:
        tbutil.run("ddr_ring_fifo", [tbutil.RTL / "ring/ddr_ring_fifo.v", tbutil.RTL / "ring/ddr_ring.v",
                                     tbutil.RTL / "common/axis_async_fifo_rf.v", tbutil.AXIS / "axis_async_fifo.v"],
                   "test_ddr_ring_fifo", parameters={"RING_LOG2": 12, "STAGE_BEATS": 64, "MARGIN": 64})
    finally:
        os.environ.pop("RING_SLOW", None)
        os.environ.pop("TESTCASE", None)
