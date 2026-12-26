# SPDX-License-Identifier: MIT
"""mdio_poll against a behavioural clause-22 PHY: status poll of register 17, host read and write."""
import cocotb
from cocotb.clock import Clock
from cocotb.triggers import ClockCycles, FallingEdge, RisingEdge

import tbutil


async def phy(dut, regs, log):
    while True:
        ones = 0
        while True:                                  # preamble, then start "01"
            await RisingEdge(dut.mdc)
            bit = 1 if int(dut.mdio_t.value) else int(dut.mdio_o.value)
            if bit:
                ones += 1
            elif ones >= 32:
                break
            else:
                ones = 0
        bits = []
        for _ in range(13):                          # second start bit, op, phy, reg
            await RisingEdge(dut.mdc)
            bits.append(int(dut.mdio_o.value))
        v = int("".join(map(str, bits)), 2)
        st, op, ad, rg = v >> 12, (v >> 10) & 3, (v >> 5) & 31, v & 31
        assert st == 1 and op in (1, 2), bin(v)
        if op == 2:                                  # read: master releases, PHY drives after each falling edge
            await RisingEdge(dut.mdc)
            assert int(dut.mdio_t.value) == 1
            await FallingEdge(dut.mdc)
            dut.mdio_i.value = 0
            await RisingEdge(dut.mdc)
            val = regs.get((ad, rg), 0xFFFF)
            for i in range(16):
                await FallingEdge(dut.mdc)
                dut.mdio_i.value = (val >> (15 - i)) & 1
                await RisingEdge(dut.mdc)
                assert int(dut.mdio_t.value) == 1
            await FallingEdge(dut.mdc)
            dut.mdio_i.value = 1
        else:
            w = 0
            for _ in range(18):
                await RisingEdge(dut.mdc)
                assert int(dut.mdio_t.value) == 0
                w = (w << 1) | int(dut.mdio_o.value)
            assert w >> 16 == 2, hex(w)
            regs[(ad, rg)] = w & 0xFFFF
        log.append((op, ad, rg))


@cocotb.test()
async def test_mdio(dut):
    cocotb.start_soon(Clock(dut.clk, 8, "ns").start())
    for s in ("cmd_go", "cmd_write", "cmd_phy", "cmd_reg", "cmd_wdata"):
        getattr(dut, s).value = 0
    dut.mdio_i.value = 1
    dut.rst.value = 1
    await ClockCycles(dut.clk, 10)
    dut.rst.value = 0
    regs, log = {(7, 17): 0xAC00, (7, 2): 0x0141}, []       # 1000 Mb/s, full duplex, link
    cocotb.start_soon(phy(dut, regs, log))

    async def cmd(write, ad, rg, data=0):
        dut.cmd_write.value, dut.cmd_phy.value, dut.cmd_reg.value, dut.cmd_wdata.value = write, ad, rg, data
        dut.cmd_go.value = 1
        await ClockCycles(dut.clk, 1)
        dut.cmd_go.value = 0
        await ClockCycles(dut.clk, 2)
        assert int(dut.busy.value) == 1
        while int(dut.busy.value):
            await ClockCycles(dut.clk, 10)

    await ClockCycles(dut.clk, 3000)
    assert (int(dut.link_up.value), int(dut.speed.value), int(dut.full_duplex.value)) == (1, 2, 1), log
    await cmd(0, 7, 2)
    assert int(dut.rdata.value) == 0x0141
    await cmd(1, 7, 0, 0x9140)
    assert regs[(7, 0)] == 0x9140
    regs[(7, 17)] = 0x4000                                  # 100 Mb/s, link down
    await ClockCycles(dut.clk, 6000)
    assert (int(dut.link_up.value), int(dut.speed.value)) == (0, 1)


def test_mdio_poll():
    tbutil.run("mdio_poll", [tbutil.RTL / "xport/mdio_poll.v"], "test_mdio_poll",
               parameters={"CLK_DIV": 4, "POLL_BITS": 100})
