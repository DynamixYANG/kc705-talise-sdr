# SPDX-License-Identifier: MIT
"""cocotb bench for iq_split: per-channel Tx source merge (TX.SRC_SEL)."""
import os
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import FallingEdge, Timer

from tbutil import RTL, run


def word(tag, n):
    """128-bit 1-channel word: four 32-bit samples {Q,I}, unique per (tag, n)."""
    return sum((((tag << 24) | (n << 4) | k) & 0xFFFFFFFF) << (32 * k) for k in range(4))


def merge(w0, w1):
    """Expected pair of 2-channel words for channel words w0 (ch0), w1 (ch1)."""
    s = lambda w, k: (w >> (32 * k)) & 0xFFFFFFFF
    a = (s(w1, 1) << 96) | (s(w0, 1) << 64) | (s(w1, 0) << 32) | s(w0, 0)
    b = (s(w1, 3) << 96) | (s(w0, 3) << 64) | (s(w1, 2) << 32) | s(w0, 2)
    return a, b


async def drive(dut, sel, take_prob, play_active=True, host_valid_prob=1.0, cycles=400, seed=1):
    rng = random.Random(seed)
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    dut.sel.value = sel
    dut.play_active.value = int(play_active)
    dut.take.value = 0
    dut.host_valid.value = 0
    dut.play_word.value = 0
    dut.host_word.value = 0
    dut.rst.value = 1
    for _ in range(3):
        await FallingEdge(dut.clk)
    dut.rst.value = 0
    first = True
    pn = hn = 0                 # next playback / host word index
    pairs = []                  # (w0, w1) loaded
    out = []                    # words taken downstream
    for _ in range(cycles):
        if not first:
            await FallingEdge(dut.clk)
        first = False
        hv = 1 if rng.random() < host_valid_prob else 0
        dut.play_word.value = word(1, pn)
        dut.host_word.value = word(2, hn)
        dut.host_valid.value = hv
        tk = 1 if rng.random() < take_prob else 0
        dut.take.value = tk
        await Timer(1, unit="ns")
        pt, ht = int(dut.play_take.value), int(dut.host_take.value)
        w = int(dut.word.value)
        primed = int(dut.primed.value)
        if tk and primed:
            out.append(w)
        # the module takes a playback word when play_take; a host word when host_take and valid
        if pt:
            pn += 1
        if ht and hv:
            hn += 1
    return out, pn, hn


@cocotb.test()
async def test_both_ddr_copy(dut):
    if os.environ.get("TOP") != "iq_split":
        return
    out, pn, hn = await drive(dut, 0b11, 1.0)
    assert hn == 0 and pn > 10
    for k in range(0, len(out) - 1, 2):
        a, b = merge(word(1, k // 2), word(1, k // 2))
        assert out[k] == a and out[k + 1] == b, f"pair {k // 2}"


@cocotb.test()
async def test_mixed(dut):
    if os.environ.get("TOP") != "iq_split":
        return
    for sel in (0b01, 0b10):
        out, pn, hn = await drive(dut, sel, 0.6, seed=sel)
        assert pn > 5 and hn > 5
        ok = 0
        for k in range(0, len(out) - 1, 2):
            n = k // 2
            ddr, host = word(1, n), word(2, n)
            exp = merge(ddr, host) if sel == 0b01 else merge(host, ddr)
            assert (out[k], out[k + 1]) == exp, f"sel {sel} pair {n}"
            ok += 1
        assert ok > 5


@cocotb.test()
async def test_no_data_gives_zero(dut):
    if os.environ.get("TOP") != "iq_split":
        return
    # playback not running: the DDR channel is zero, the host channel carries data
    out, pn, hn = await drive(dut, 0b01, 1.0, play_active=False)
    assert pn == 0
    for k in range(0, len(out) - 1, 2):
        a, b = merge(0, word(2, k // 2))
        assert (out[k], out[k + 1]) == (a, b)


def test_iq_split():
    os.environ["TOP"] = "iq_split"
    run("iq_split", [RTL / "dp/iq_split.v"], "test_iq_split")
