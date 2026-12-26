# SPDX-License-Identifier: MIT
"""cdc_shadow (T12): coherent configuration shadow + command events, 250 MHz -> 245.76 MHz.

The source writes a value whose two halves must always match (coherence) and fires an event right after;
the destination must never see a torn value, must see every event once (events spaced by more than one
refresh), and must already hold the value written before each event when the event pulse arrives."""
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import ClockCycles, RisingEdge, Timer

from tbutil import RTL, run

W = 64
NE = 2


def coh(k):
    return ((k & 0xFFFFFFFF) << 32) | (~k & 0xFFFFFFFF)


@cocotb.test()
async def test_coherent_ordered(dut):
    cocotb.start_soon(Clock(dut.src_clk, 4, "ns").start())
    cocotb.start_soon(Clock(dut.dst_clk, 4070, "ps").start())
    dut.d.value = coh(0)
    dut.ev.value = 0
    await ClockCycles(dut.src_clk, 40)
    seen = {0: 0, 1: 0}
    errors = []
    last_written = [0]

    async def mon():
        while True:
            await RisingEdge(dut.dst_clk)
            q = int(dut.q.value)
            hi, lo = q >> 32, q & 0xFFFFFFFF
            if hi != (~lo & 0xFFFFFFFF):
                errors.append(f"torn {q:016x}")
            e = int(dut.ev_q.value)
            for b in range(NE):
                if e >> b & 1:
                    seen[b] += 1
                    if hi < last_written[0]:
                        errors.append(f"event {b} before its setting: q={hi} wrote={last_written[0]}")
    cocotb.start_soon(mon())
    rng = random.Random(3)
    n = 60
    for k in range(1, n + 1):
        dut.d.value = coh(k)
        await RisingEdge(dut.src_clk)
        last_written[0] = k
        b = k & 1
        dut.ev.value = 1 << b
        await RisingEdge(dut.src_clk)
        dut.ev.value = 0
        await ClockCycles(dut.src_clk, rng.randint(25, 60))
    await ClockCycles(dut.src_clk, 100)
    assert not errors, errors[:5]
    assert seen[0] == n // 2 and seen[1] == n // 2, seen
    assert int(dut.q.value) >> 32 == n


@cocotb.test()
async def test_fast_changes_settle(dut):
    """Back-to-back writes: intermediate values may be skipped, but the last one always arrives."""
    cocotb.start_soon(Clock(dut.src_clk, 4, "ns").start())
    cocotb.start_soon(Clock(dut.dst_clk, 4070, "ps").start())
    dut.ev.value = 0
    for k in range(200):
        dut.d.value = coh(k * 7)
        await RisingEdge(dut.src_clk)
    await Timer(200, "ns")
    assert int(dut.q.value) == coh(199 * 7)


def test_cdc_shadow():
    run("cdc_shadow", [RTL / "common/cdc.v"], "test_cdc_shadow", parameters={"W": W, "NE": NE})
