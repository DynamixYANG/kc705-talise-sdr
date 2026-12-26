# SPDX-License-Identifier: MIT
"""DDR3 burst engine against a cocotbext-axi RAM model: upload, triggered play + capture alignment, readback."""
import os
import random

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ClockCycles
from cocotbext.axi import AxiBus, AxiRam

import kc705model as m
import tbutil


class Env:
    def __init__(self, dut):
        self.dut = dut
        self.t = 0
        self.play = []         # (time, word) of non-zero play words taken by the DAC
        self.errors = 0

    async def run(self):
        d = self.dut
        while True:
            d.time_now.value = self.t
            d.play_time.value = self.t
            # ORx samples: every cycle, data = f(time), arriving ORX_LAG ticks after their time (as through
            # the JESD Rx path; the capture start is set by the first play take, at its DAC time)
            d.s_cap_data.value = m.orx_word(max(self.t - ORX_LAG, 0), [0, 1])
            d.s_cap_valid.value = 1
            d.s_cap_time.value = max(self.t - ORX_LAG, 0)
            await RisingEdge(d.clk)
            if d.play_active.value.is_resolvable and int(d.play_active.value) and int(d.m_play_tready.value):
                self.play.append((self.t, int(d.m_play_tdata.value)))
            if d.err_pulse.value.is_resolvable:
                self.errors += int(d.err_pulse.value)
            self.t += 2


ORX_LAG = 64


async def _mon(dut):
    while True:
        await RisingEdge(dut.ui_clk)
        if not dut.rd_start_u.value.is_resolvable or not dut.m_axi_arvalid.value.is_resolvable:
            continue
        if int(dut.rd_start_u.value):
            print("RDSTART base", hex(int(dut.rd_base_u.value)), "len", int(dut.rd_len_u.value), "rep", int(dut.rd_rep_u.value))
        if int(dut.m_axi_arvalid.value) and int(dut.m_axi_arready.value):
            print("AR", hex(int(dut.m_axi_araddr.value)), int(dut.m_axi_arlen.value))


async def pulse(dut, name):
    getattr(dut, name).value = 1
    await RisingEdge(dut.clk)
    getattr(dut, name).value = 0


async def setup(dut):
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    cocotb.start_soon(Clock(dut.ui_clk, 5, unit="ns").start())
    for s in ("arm", "abort", "load", "load_done", "readback", "s_load_tvalid", "s_cap_valid", "cfg_rb_start",
              "cfg_abort", "cfg_load_sel", "cfg_rb_offset", "cfg_rb_len"):
        getattr(dut, s).value = 0
    dut.mode.value = 0
    for s in ("tx_base", "tx_len", "tx_repeat", "orx_base", "orx_len", "trig_time"):
        getattr(dut, s).value = 0
    dut.m_play_tready.value = 1
    dut.m_rb_room.value = 1
    dut.calib_done.value = 1
    dut.rst.value = 1
    dut.ui_rst.value = 1
    ram = AxiRam(AxiBus.from_prefix(dut, "m_axi"), dut.ui_clk, dut.ui_rst, size=2 ** 20)
    env = Env(dut)
    cocotb.start_soon(env.run())
    import os
    if os.environ.get("DBG"):
        cocotb.start_soon(_mon(dut))
    await ClockCycles(dut.clk, 10)
    dut.rst.value = 0
    dut.ui_rst.value = 0
    await ClockCycles(dut.clk, 10)
    return env, ram


async def upload(dut, words):
    await pulse(dut, "load")
    for _ in range(200):                      # LOAD starts once the DMA is quiet (R1)
        await RisingEdge(dut.clk)
        if int(dut.load_mode.value):
            break
    assert int(dut.load_mode.value) == 1
    i = 0
    while i < len(words):
        dut.s_load_tdata.value = words[i]
        dut.s_load_tvalid.value = 1
        await RisingEdge(dut.clk)
        if int(dut.s_load_tready.value):
            i += 1
    dut.s_load_tvalid.value = 0
    await pulse(dut, "load_done")
    for _ in range(2000):
        await RisingEdge(dut.clk)
        if int(dut.status.value) & 0x14 == 0x04:      # done, not loading
            return
    raise AssertionError("load did not finish")


@cocotb.test()
async def load_play_capture_readback(dut):
    env, ram = await setup(dut)
    rng = random.Random(7)
    wave = [rng.getrandbits(128) | 1 for _ in range(98)]        # 1568 bytes -> padded to 1600
    dut.tx_base.value = 0x0
    await upload(dut, wave)
    assert int(dut.loaded_bytes.value) == 1568
    got = ram.read(0, 1600)
    assert m.bytes_to_words(got) == wave + [0] * 2

    # play 1024 bytes x 3 and capture 2048 bytes, same trigger
    dut.tx_len.value = 1024
    dut.tx_repeat.value = 3
    dut.orx_base.value = 0x10000
    dut.orx_len.value = 2048
    trig = env.t + 4000
    dut.trig_time.value = trig
    dut.mode.value = 0b011
    await pulse(dut, "arm")
    for _ in range(5000):
        await RisingEdge(dut.clk)
        if int(dut.status.value) & 0x04:
            break
    assert int(dut.status.value) & 0x04, "burst did not finish"
    assert env.errors == 0
    # playback: starts exactly at the trigger, contiguous, 3 x first 64 words
    assert env.play[0][0] == trig, (env.play[0][0], trig)
    assert [w for _, w in env.play] == wave[:64] * 3
    assert all(b[0] - a[0] == 2 for a, b in zip(env.play, env.play[1:]))
    # capture: the first word in DDR3 is the ORx word of the trigger time
    cap = m.bytes_to_words(ram.read(0x10000, 2048))
    assert cap == [m.orx_word(trig + 2 * k, [0, 1]) for k in range(128)]
    assert int(dut.cap_time.value) == trig

    # readback the capture region
    rb = []
    await pulse(dut, "readback")
    for _ in range(3000):
        await RisingEdge(dut.clk)
        if int(dut.m_rb_tvalid.value):
            rb.append(int(dut.m_rb_tdata.value))
        if int(dut.status.value) & 0x04 and not int(dut.rb_active.value):
            break
    if rb != cap:
        print("RB", len(rb), "cap", len(cap), "rb0 in wave", [wave.index(x) if x in wave else (-2 if x in cap and cap.index(x) >= 0 else -1) for x in rb],
              "cap idx", [cap.index(x) if x in cap else -1 for x in rb[-10:]])
    assert rb == cap


@cocotb.test()
async def loop_until_abort(dut):
    env, ram = await setup(dut)
    wave = [k + 1 for k in range(16)]
    ram.write(0x2000, m.words_to_bytes(wave))
    dut.tx_base.value = 0x2000
    dut.tx_len.value = 256
    dut.tx_repeat.value = 0
    dut.mode.value = 0b101          # play, immediate
    await pulse(dut, "arm")
    await ClockCycles(dut.clk, 3000)
    await pulse(dut, "abort")
    await ClockCycles(dut.clk, 50)
    vals = [w for _, w in env.play]
    assert len(vals) > 16 * 50
    assert vals == (wave * (len(vals) // 16 + 1))[:len(vals)]
    assert env.errors == 0
    assert int(dut.play_active.value) == 0


async def _feed_load(dut, words):
    """Upload driver that gives up when the engine leaves LOAD (an ABORT during the upload)."""
    for _ in range(200):
        await RisingEdge(dut.clk)
        if int(dut.load_mode.value):
            break
    i = 0
    while i < len(words) and int(dut.load_mode.value):
        dut.s_load_tdata.value = words[i]
        dut.s_load_tvalid.value = 1
        await RisingEdge(dut.clk)
        if int(dut.s_load_tready.value):
            i += 1
    dut.s_load_tvalid.value = 0
    if i == len(words) and int(dut.load_mode.value):
        await pulse(dut, "load_done")


async def _st_watch(dut, stats):
    """Longest stay in B_ABORT (state 7), in clocks."""
    n = 0
    while True:
        await RisingEdge(dut.clk)
        if dut.st.value.is_resolvable and int(dut.st.value) == 7:
            n += 1
            stats["max_abort"] = max(stats["max_abort"], n)
        else:
            n = 0


@cocotb.test()
async def random_command_fuzz(dut):
    """(c) random ARM / ABORT / READBACK / LOAD sequences (BURST_FUZZ_N, default 300): never hangs, every
    ABORT finishes well inside the timeout, and afterwards an upload + readback returns exactly new data."""
    import os
    env, ram = await setup(dut)
    rng = random.Random(int(os.environ.get("BURST_FUZZ_SEED", "5")))
    nops = int(os.environ.get("BURST_FUZZ_N", "300"))
    stats = {"max_abort": 0, "ops": {}}
    cocotb.start_soon(_st_watch(dut, stats))
    feeder = None
    for k in range(nops):
        op = rng.choice(["arm", "arm", "abort", "abort", "readback", "load", "wait"])
        stats["ops"][op] = stats["ops"].get(op, 0) + 1
        dut.m_rb_room.value = 1 if rng.random() < 0.8 else 0
        if op == "arm":
            dut.mode.value = 0b100 | rng.choice([1, 2, 3])
            dut.tx_base.value = 0x1000 * rng.randint(0, 3)
            dut.tx_len.value = 64 * rng.randint(1, 32)
            dut.tx_repeat.value = rng.randint(0, 3)
            dut.orx_base.value = 0x20000 + 0x1000 * rng.randint(0, 3)
            dut.orx_len.value = 64 * rng.randint(1, 64)
            await pulse(dut, "arm")
        elif op == "readback":
            dut.orx_base.value = 0x20000 + 0x1000 * rng.randint(0, 3)
            dut.orx_len.value = 64 * rng.randint(1, 64)
            await pulse(dut, "readback")
        elif op == "load":
            dut.tx_base.value = 0x1000 * rng.randint(0, 3)
            await pulse(dut, "load")
            feeder = cocotb.start_soon(_feed_load(dut, [rng.getrandbits(128) for _ in range(rng.randint(1, 200))]))
        elif op == "abort":
            await pulse(dut, "abort")
        await ClockCycles(dut.clk, rng.choice([0, 1, 3, 10, 50, 200, 800]))
    # end: abort whatever runs, then the engine must reach idle and work normally
    await pulse(dut, "abort")
    if feeder is not None:
        feeder.cancel()
    dut.s_load_tvalid.value = 0
    dut.m_rb_room.value = 1
    for _ in range(20000):
        await RisingEdge(dut.clk)
        if int(dut.st.value) == 0:
            break
    assert int(dut.st.value) == 0, "engine stuck in state %d" % int(dut.st.value)
    assert stats["max_abort"] < 4000, stats
    wave = [rng.getrandbits(128) | 1 for _ in range(64)]
    dut.tx_base.value = 0x30000
    await upload(dut, wave)
    dut.orx_base.value = 0x30000
    dut.orx_len.value = 1024
    rb = []
    await pulse(dut, "readback")
    for _ in range(5000):
        await RisingEdge(dut.clk)
        if int(dut.m_rb_tvalid.value):
            rb.append(int(dut.m_rb_tdata.value))
        if int(dut.status.value) & 0x04 and not int(dut.rb_active.value):
            break
    dut._log.info("fuzz: %d ops %s, longest ABORT cleanup %d clocks", nops, stats["ops"], stats["max_abort"])
    assert rb == wave


@cocotb.test()
async def readback_slow_sink_full_fifo(dut):
    """T13 board bug: a readback larger than the read FIFO with a sink that stops for a long time fills the FIFO
    completely. The read credit must keep back the beats the FIFO depth does not count, or beats are dropped and
    the readback never completes."""
    env, ram = await setup(dut)
    n = 8192                                   # words (128 KB, FIFO is 32 KB)
    words = [(0xA5 << 120) | i for i in range(n)]
    data = b"".join(w.to_bytes(16, "little") for w in words)
    ram.write(0x20000, data)
    dut.orx_base.value = 0x20000
    dut.orx_len.value = n * 16
    rb = []
    dut.m_rb_room.value = 0
    await pulse(dut, "readback")
    await ClockCycles(dut.clk, 3000)           # FIFO fills up completely
    dut.m_rb_room.value = 1
    for _ in range(40000):
        await RisingEdge(dut.clk)
        if int(dut.m_rb_tvalid.value):
            rb.append(int(dut.m_rb_tdata.value))
        if int(dut.status.value) & 0x04 and not int(dut.rb_active.value):
            break
    assert rb == words, "got %d of %d words" % (len(rb), n)


def _pauses(rng, p):
    while True:
        yield rng.random() < p


@cocotb.test()
async def abort_during_load(dut):
    """R-5 write engine: ABORT at any point of an upload (streaming, LOAD_DONE padding, final drain) with a slow,
    back-pressuring write path. Each time the engine returns to idle, no write burst is left waiting for its B
    response, and the next upload lands in DDR3 bit-exact."""
    env, ram = await setup(dut)
    rng = random.Random(int(os.environ.get("BURST_WR_SEED", "9")))
    ram.write_if.aw_channel.set_pause_generator(_pauses(random.Random(1), 0.7))
    ram.write_if.w_channel.set_pause_generator(_pauses(random.Random(2), 0.6))
    ram.write_if.b_channel.set_pause_generator(_pauses(random.Random(3), 0.9))
    trials = int(os.environ.get("BURST_WR_N", "60"))
    states = set()
    for k in range(trials):
        n = rng.choice([1, 3, 4, 5, 63, 64, 65, 200, 700])
        dut.tx_base.value = 0x8000 * rng.randint(0, 3) + 64 * rng.randint(0, 80)
        await pulse(dut, "load")
        feeder = cocotb.start_soon(_feed_load(dut, [rng.getrandbits(128) for _ in range(n)]))
        # offsets spread over the whole upload, including the padding and drain after LOAD_DONE
        await ClockCycles(dut.clk, rng.randint(1, 60) if k % 3 == 0 else rng.randint(1, 3 * n + 200))
        states.add(int(dut.st.value))
        await pulse(dut, "abort")
        await feeder
        dut.s_load_tvalid.value = 0
        for _ in range(20000):
            await RisingEdge(dut.clk)
            if int(dut.st.value) == 0:
                break
        assert int(dut.st.value) == 0, (k, int(dut.st.value))
        assert int(dut.err_l.value) == 0, (k, "ABORT ran into its timeout")
        assert int(dut.u_dma.w_bursts_out.value) == 0, (k, int(dut.u_dma.w_bursts_out.value))
        assert int(dut.u_dma.w_active.value) == 0 and int(dut.u_dma.wo_v.value) == 0, k
        base = 0x40000 + 64 * rng.randint(0, 200)
        wave = [rng.getrandbits(128) | 1 for _ in range(rng.choice([1, 2, 7, 64, 300]))]
        padded = (len(wave) * 16 + 63) & ~63
        ram.write(base - 64, bytes(64) + b"\xa5" * (padded + 64))
        dut.tx_base.value = base
        await upload(dut, wave)
        assert int(dut.loaded_bytes.value) == len(wave) * 16, k
        assert m.bytes_to_words(ram.read(base, padded)) == wave + [0] * (padded // 16 - len(wave)), (k, n)
        assert ram.read(base - 64, 64) == bytes(64) and ram.read(base + padded, 64) == b"\xa5" * 64, (k, "overrun")
    dut._log.info("abort_during_load: %d trials, ABORT issued in states %s", trials, sorted(states))
    assert {1, 0} <= states or {1, 5} <= states, states


async def _collect_rb(dut, clocks):
    rb, cfg = [], set()
    for _ in range(clocks):
        await RisingEdge(dut.clk)
        if int(dut.m_rb_tvalid.value):
            rb.append(int(dut.m_rb_tdata.value))
            cfg.add(int(dut.rb_cfg.value))
    return rb, cfg


@cocotb.test()
async def cfg_partial_readback_and_abort(dut):
    """The CFG channel reads back any 64-byte aligned slice of the ORx region; a CFG abort stops only CFG
    work (it leaves playback alone)."""
    env, ram = await setup(dut)
    words = [(k << 32) | 0x5A5A for k in range(1024)]
    ram.write(0x10000, m.words_to_bytes(words))
    ram.write(0x2000, m.words_to_bytes(list(range(1, 17))))
    dut.orx_base.value = 0x10000
    dut.orx_len.value = 16384
    dut.cfg_rb_offset.value = 4096 + 64
    dut.cfg_rb_len.value = 1024
    await pulse(dut, "cfg_rb_start")
    rb, flag = await _collect_rb(dut, 1500)
    assert rb == words[260:324] and flag == {1}, (len(rb), flag)
    # the legacy readback still returns the whole region and is not marked as CFG
    await pulse(dut, "readback")
    rb, flag = await _collect_rb(dut, 4000)
    assert rb == words and flag == {0}, (len(rb), flag)
    # CFG abort in the middle of a CFG readback
    dut.cfg_rb_offset.value = 0
    dut.cfg_rb_len.value = 16384
    await pulse(dut, "cfg_rb_start")
    rb, _ = await _collect_rb(dut, 300)
    assert 0 < len(rb) < 1024
    await pulse(dut, "cfg_abort")
    await ClockCycles(dut.clk, 3000)                     # the 32 KB read FIFO drains one word per clock
    assert int(dut.st.value) == 0 and int(dut.rb_active.value) == 0
    # CFG abort during looped playback: ignored
    dut.tx_base.value = 0x2000
    dut.tx_len.value = 256
    dut.tx_repeat.value = 0
    dut.mode.value = 0b101
    await pulse(dut, "arm")
    await ClockCycles(dut.clk, 1000)
    await pulse(dut, "cfg_abort")
    await ClockCycles(dut.clk, 200)
    assert int(dut.play_active.value) == 1
    await pulse(dut, "abort")
    await ClockCycles(dut.clk, 3000)
    assert int(dut.st.value) == 0


def test_burst_engine():
    tbutil.run("burst_engine",
               [tbutil.RTL / "burst/burst_engine.v", tbutil.RTL / "burst/burst_dma.v", tbutil.RTL / "common/cdc.v",
                tbutil.AXIS / "axis_async_fifo_adapter.v", tbutil.AXIS / "axis_async_fifo.v",
                tbutil.AXIS / "axis_adapter.v", tbutil.RTL / "common/axis_async_fifo_rf.v",
                tbutil.RTL / "common/axis_async_fifo_adapter_rf.v"],
               "test_burst_engine", parameters={"AW": 20})
