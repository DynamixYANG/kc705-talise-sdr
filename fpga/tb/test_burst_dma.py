# SPDX-License-Identifier: MIT
"""burst_dma read engine (R1): stop at any cycle offset, restart after stop or while active, and the
r_outstanding invariant, against a random-latency AXI read slave. DW = 64 so beat data = beat index."""
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, FallingEdge

import tbutil

BB = 8                     # bytes per beat (DW = 64)


class ReadSlave:
    """AR accepted with random ready; each burst returns after 0..max_lat clocks, R beats with gaps.
    Beat data = byte address / BB. Also checks r_outstanding == beats issued - beats returned."""

    def __init__(self, dut, rng, max_lat=64):
        self.dut, self.rng, self.max_lat = dut, rng, max_lat
        self.q = []            # [ready_cycle, addr, beats_left]
        self.issued = 0        # beats of ARs issued (arvalid rising) so far
        self.returned = 0
        self.cyc = 0
        self.inv_err = []
        self.out = []          # (cycle, word) from m_axis
        self.ar_pending = False

    async def run(self):
        # everything happens at the falling edge: DUT outputs are stable, and what is set here is what
        # the next rising edge samples (rready is always 1)
        d = self.dut
        d.m_axi_arready.value = 0
        d.m_axi_rvalid.value = 0
        d.m_axi_rlast.value = 0
        d.m_axi_rdata.value = 0
        d.m_axi_rid.value = 0
        d.m_axi_rresp.value = 0
        while True:
            await FallingEdge(d.clk)
            self.cyc += 1
            if int(d.rst.value):
                d.m_axi_arready.value = 0
                d.m_axi_rvalid.value = 0
                continue
            arv = int(d.m_axi_arvalid.value)
            if arv and not self.ar_pending:
                self.issued += int(d.m_axi_arlen.value) + 1
            # invariant (d): the DMA's credit counter equals what the bus really owes it
            if int(d.r_outstanding.value) != self.issued - self.returned and len(self.inv_err) < 5:
                self.inv_err.append((self.cyc, int(d.r_outstanding.value), self.issued - self.returned))
            if int(d.m_axis_tvalid.value):
                self.out.append((self.cyc, int(d.m_axis_tdata.value)))
            arready = 1 if self.rng.random() < 0.6 else 0
            d.m_axi_arready.value = arready
            if arv and arready:
                self.q.append([self.cyc + self.rng.randint(0, self.max_lat), int(d.m_axi_araddr.value),
                               int(d.m_axi_arlen.value) + 1])
                self.ar_pending = False
            else:
                self.ar_pending = bool(arv)
            rv = 0
            if self.q and self.q[0][0] <= self.cyc and self.rng.random() < 0.8:
                rv = 1
                b = self.q[0]
                d.m_axi_rdata.value = b[1] // BB
                d.m_axi_rlast.value = 1 if b[2] == 1 else 0
                b[1] += BB
                b[2] -= 1
                self.returned += 1
                if b[2] == 0:
                    self.q.pop(0)
            d.m_axi_rvalid.value = rv


async def room_driver(dut, rng):
    while True:
        dut.rd_room.value = rng.choice([0, 8, 64, 200, 1024, 1024])
        for _ in range(rng.randint(1, 40)):
            await RisingEdge(dut.clk)


async def setup(dut, seed):
    rng = random.Random(seed)
    cocotb.start_soon(Clock(dut.clk, 5, unit="ns").start())
    for n in ("rd_start", "rd_stop", "wr_start", "wr_flush", "s_axis_tvalid", "m_axi_awready", "m_axi_wready",
              "m_axi_bvalid"):
        getattr(dut, n).value = 0
    dut.s_axis_avail.value = 0
    dut.s_axis_tdata.value = 0
    dut.wr_base.value = 0
    dut.m_axi_bid.value = 0
    dut.m_axi_bresp.value = 0
    dut.rd_base.value = 0
    dut.rd_len.value = 0
    dut.rd_repeat.value = 0
    dut.rd_room.value = 1024
    dut.rst.value = 1
    slave = ReadSlave(dut, rng)
    cocotb.start_soon(slave.run())
    for _ in range(5):
        await RisingEdge(dut.clk)
    dut.rst.value = 0
    cocotb.start_soon(room_driver(dut, rng))
    return rng, slave


async def cmd(dut, slave, start=None, stop=False):
    """One-clock command; returns the cycle number of the clock edge that samples it."""
    if start is not None:
        base, length, rep = start
        dut.rd_base.value = base
        dut.rd_len.value = length
        dut.rd_repeat.value = rep
        dut.rd_start.value = 1
    if stop:
        dut.rd_stop.value = 1
    await RisingEdge(dut.clk)
    c = slave.cyc
    dut.rd_start.value = 0
    dut.rd_stop.value = 0
    return c


async def wait_idle(dut, limit=5000):
    for _ in range(limit):
        await RisingEdge(dut.clk)
        if not int(dut.rd_active.value):
            return
    raise AssertionError("read engine did not go idle")


def expect(base, length):
    return [base // BB + k for k in range(length // BB)]


async def collect_after(dut, slave, t0, n, limit=20000):
    for _ in range(limit):
        got = [w for c, w in slave.out if c > t0]
        if len(got) >= n and not int(dut.rd_active.value):
            return got
        await RisingEdge(dut.clk)
    return [w for c, w in slave.out if c > t0]


@cocotb.test()
async def stop_every_offset(dut):
    """(a) stop at every cycle offset 0..149 of an endless read, then a clean read from a new base."""
    rng, slave = await setup(dut, 11)
    for off in range(150):
        await cmd(dut, slave, start=(0x10000, 4096, 0))
        for _ in range(off):
            await RisingEdge(dut.clk)
        await cmd(dut, slave, stop=True)
        await wait_idle(dut)
        assert int(dut.r_outstanding.value) == 0, off
        base = 0x40000 + 0x1000 * (off % 7) + 64 * rng.randint(0, 40)
        n = rng.choice([64, 512, 2048, 4160])
        t0 = await cmd(dut, slave, start=(base, n, 1))
        got = await collect_after(dut, slave, t0 + 1, n // BB)
        if got != expect(base, n):
            print("FAILDBG off", off, "t0", t0, "inv", slave.inv_err, "out", [(c, w) for c, w in slave.out if c > t0 - 30][:12])
        assert got == expect(base, n), (off, n, len(got), got[:4], got[-4:], expect(base, n)[:4], str(slave.inv_err))
    assert slave.inv_err == [], slave.inv_err


@cocotb.test()
async def restart_after_stop(dut):
    """(b) restart 0..200 clocks after a stop (without waiting): the new base's data comes first."""
    rng, slave = await setup(dut, 23)
    for trial in range(120):
        await cmd(dut, slave, start=(0x8000, 8192, 0))
        for _ in range(rng.randint(0, 120)):
            await RisingEdge(dut.clk)
        await cmd(dut, slave, stop=True)
        gap = trial if trial <= 100 else rng.randint(0, 200)
        for _ in range(gap):
            await RisingEdge(dut.clk)
        base = 0x80000 + 64 * rng.randint(0, 100)
        n = rng.choice([64, 640, 4096])
        t0 = await cmd(dut, slave, start=(base, n, 1))
        got = await collect_after(dut, slave, t0 + 1, n // BB)
        assert got == expect(base, n), (trial, gap, len(got), got[:4], expect(base, n)[:4])
    assert slave.inv_err == [], slave.inv_err


@cocotb.test()
async def restart_while_active(dut):
    """rd_start with no stop while a read is running: deferred, old beats dropped, new data only."""
    rng, slave = await setup(dut, 37)
    for trial in range(80):
        await cmd(dut, slave, start=(0x8000, 8192, 0))
        for _ in range(rng.randint(0, 150)):
            await RisingEdge(dut.clk)
        base = 0xC0000 + 64 * rng.randint(0, 100)
        n = rng.choice([64, 1024, 4096])
        rep = rng.choice([1, 2])
        t0 = await cmd(dut, slave, start=(base, n, rep))
        got = await collect_after(dut, slave, t0 + 1, rep * n // BB)
        assert got == expect(base, n) * rep, (trial, len(got), got[:4], expect(base, n)[:4])
    assert slave.inv_err == [], slave.inv_err


def test_burst_dma():
    tbutil.run("burst_dma", [tbutil.RTL / "burst/burst_dma.v"], "test_burst_dma",
               parameters={"AW": 24, "DW": 64})
