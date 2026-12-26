# SPDX-License-Identifier: MIT
"""pm_scan (T27): one time-shared pm_meter engine for N taps.

Each tap carries a constant complex value; every tap's result must match what a dedicated pm_meter
would report (mean power, peak, clips, mean I/Q), idle taps are skipped and keep their last result,
the per-tap window counter advances once per round, RUN = 0 holds everything."""
import os

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import ClockCycles, RisingEdge

from tbutil import RTL, run

N = 5
NS4 = int(os.environ.get("PM_NS4", "18"))
VALS = [(1000, -2000), (300, 400), (-1500, 0), (7, -7), (32767, -32768)]


def word(i, q, ns):
    s = ((q & 0xFFFF) << 16) | (i & 0xFFFF)
    return sum(s << (32 * k) for k in range(ns))


def res_fields(v):
    return dict(pwr=v & (2**64 - 1), peak=(v >> 64) & 0xFFFF, clips=(v >> 80) & 0xFFFFFFFF,
                mi=(v >> 112) & 0xFFFF, mq=(v >> 128) & 0xFFFF, seq=(v >> 144) & 0xFFFFFFFF)


def s16(v):
    return v - 0x10000 if v & 0x8000 else v


async def setup(dut, log2n=6, clip=0x7FFF):
    cocotb.start_soon(Clock(dut.clk, 4, "ns").start())
    samples = 0
    for n, (i, q) in enumerate(VALS):
        samples |= word(i, q, 4 if NS4 >> n & 1 else 2) << (128 * n)
    dut.samples.value = samples
    dut.valid.value = (1 << N) - 1
    dut.run.value = 1
    dut.log2n.value = log2n
    dut.clip.value = clip
    dut.rst.value = 1
    await ClockCycles(dut.clk, 10)
    dut.rst.value = 0


def tap(dut, n):
    return res_fields(int(dut.res.value) >> (176 * n) & (2**176 - 1))


@cocotb.test()
async def test_all_taps(dut):
    await setup(dut)
    await ClockCycles(dut.clk, 3 * N * (64 + 40))
    for n, (i, q) in enumerate(VALS):
        r = tap(dut, n)
        assert r["seq"] >= 2, (n, r)
        assert r["pwr"] == i * i + q * q, (n, r)
        assert r["peak"] == min(max(abs(i), abs(q)), 0xFFFF), (n, r)
        assert s16(r["mi"]) == i and s16(r["mq"]) == q, (n, r)
        assert r["clips"] == (4 * 64 if (NS4 >> n & 1) else 2 * 64) * (max(abs(i), abs(q)) >= 0x7FFF), (n, r)


@cocotb.test()
async def test_idle_tap_skipped(dut):
    await setup(dut)
    await ClockCycles(dut.clk, 2 * N * (64 + 40))
    before = tap(dut, 1)
    dut.valid.value = ((1 << N) - 1) & ~0b10          # tap 1 stops
    s0 = tap(dut, 0)["seq"]
    await ClockCycles(dut.clk, 4 * (4 * (64 + 40) + 100))
    assert tap(dut, 0)["seq"] >= s0 + 3                # the scan keeps going
    after = tap(dut, 1)
    assert after["seq"] <= before["seq"] + 1 and after["pwr"] == before["pwr"]


@cocotb.test()
async def test_run_holds(dut):
    await setup(dut)
    await ClockCycles(dut.clk, 2 * N * (64 + 40))
    dut.run.value = 0
    await ClockCycles(dut.clk, 20)
    snap = int(dut.res.value)
    await ClockCycles(dut.clk, 2000)
    assert int(dut.res.value) == snap
    dut.run.value = 1
    await ClockCycles(dut.clk, 2 * N * (64 + 40))
    assert int(dut.res.value) != snap


@cocotb.test()
async def test_long_window(dut):
    await setup(dut, log2n=10)
    await ClockCycles(dut.clk, 2 * N * (1024 + 40))
    for n, (i, q) in enumerate(VALS):
        r = tap(dut, n)
        assert r["seq"] >= 1 and r["pwr"] == i * i + q * q, (n, r)


@cocotb.test()
async def test_clip_count(dut):
    await setup(dut, clip=1000)
    await ClockCycles(dut.clk, 2 * N * (64 + 40))
    for n, (i, q) in enumerate(VALS):
        ns = 4 if NS4 >> n & 1 else 2
        assert tap(dut, n)["clips"] == (ns * 64 if max(abs(i), abs(q)) >= 1000 else 0), n


def test_pm_scan():
    run("pm_scan", [RTL / "dbg/pm_meter.v", RTL / "dbg/pm_scan.v"], "test_pm_scan", parameters={"NS4_MASK": 0b10010})


def test_pm_scan_ns2():
    """All taps 2 samples per word (the dbg_core layout): 2-sample engine."""
    os.environ["PM_NS4"] = "0"
    try:
        run("pm_scan", [RTL / "dbg/pm_meter.v", RTL / "dbg/pm_scan.v"], "test_pm_scan", parameters={"NS4_MASK": 0})
    finally:
        del os.environ["PM_NS4"]
