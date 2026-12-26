# SPDX-License-Identifier: MIT
"""dna_reader against a DNA_PORT model: MSB first, controls stable around the DNA_PORT clock edge."""
import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ClockCycles, Edge, Timer
from cocotb.utils import get_sim_time

import tbutil

VALUE = 0x155_1234_5678_9ABC | (1 << 56)


@cocotb.test()
async def reads_57_bits(dut):
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    dut.dna_dout.value = 0
    moved = []

    async def watch(sig):
        while True:
            await sig.value_change
            moved.append(get_sim_time("ns"))

    async def port():
        sr = 0
        while True:
            await RisingEdge(dut.dna_clk)
            t = get_sim_time("ns")
            assert all(t - m >= 16 for m in moved), "READ/SHIFT changed too close to the clock edge"
            if int(dut.dna_read.value):
                sr = VALUE
            elif int(dut.dna_shift.value):
                sr = (sr << 1) & ((1 << 57) - 1)
            await Timer(5, "ns")
            dut.dna_dout.value = sr >> 56

    await Timer(1, "ns")
    cocotb.start_soon(watch(dut.dna_read))
    cocotb.start_soon(watch(dut.dna_shift))
    cocotb.start_soon(port())
    await ClockCycles(dut.clk, 16 * 70)
    assert int(dut.dna.value) == VALUE, hex(int(dut.dna.value))
    assert int(dut.dna_shift.value) == 0
    await ClockCycles(dut.clk, 16 * 8)
    assert int(dut.dna.value) == VALUE


def test_dna_reader():
    tbutil.run("dna_reader", [tbutil.RTL / "common/dna_reader.v"], "test_dna_reader")
