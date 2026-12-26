# SPDX-License-Identifier: MIT
"""cfg_chan: BURST_RB framing and pacing, BURST_LOAD go-back-N, CFG_ACK, abort, refusals, on both links."""
import random
import struct

import cocotb
from cocotb.clock import Clock
from cocotb.triggers import RisingEdge, ClockCycles

import tbutil

MAGIC = 0xC705_0002
CAP_T = 0x1_0000_1000
ORX_LEN = 64 * 1024


def word(k):
    return (0xABCD << 96) | (k << 32) | k


class Env:
    def __init__(self, dut, seed=1, ready=1.0):
        self.dut = dut
        self.rng = random.Random(seed)
        self.ready = ready
        self.pkts = {"pcie": [], "udp": []}
        self.rbq = []
        self.ld = []
        self.clk = 0
        self.first_beat = []          # clock of each packet's first beat

    async def run(self):
        d = self.dut
        cur = {"pcie": [], "udp": []}
        while True:
            d.s_rb_tvalid.value = 1 if self.rbq else 0
            d.s_rb_tdata.value = self.rbq[0] if self.rbq else 0
            for k in ("pcie", "udp"):
                getattr(d, f"m_{k}_tready").value = 1 if self.rng.random() < self.ready else 0
            d.m_ld_tready.value = 1 if self.rng.random() < self.ready else 0
            await RisingEdge(d.clk)
            self.clk += 1
            if self.rbq and int(d.s_rb_tvalid.value) and int(d.s_rb_tready.value):
                self.rbq.pop(0)
            for k in ("pcie", "udp"):
                if int(getattr(d, f"m_{k}_tvalid").value) and int(getattr(d, f"m_{k}_tready").value):
                    if not cur[k]:
                        self.first_beat.append(self.clk)
                    cur[k].append(int(d.m_tdata.value))
                    if int(d.m_tlast.value):
                        self.pkts[k].append(cur[k])
                        cur[k] = []
            if int(d.m_ld_tvalid.value) and int(d.m_ld_tready.value):
                self.ld.append(int(d.m_ld_tdata.value))


def hdr(p):
    w = [(p[0] >> (32 * i)) & 0xFFFFFFFF for i in range(4)] + [(p[1] >> (32 * i)) & 0xFFFFFFFF for i in range(4)]
    assert w[0] == MAGIC, hex(w[0])
    return dict(type=w[1] & 0xF, mask=(w[1] >> 4) & 0xF, fmt=(w[1] >> 8) & 0xF, sob=(w[1] >> 16) & 1,
                eob=(w[1] >> 17) & 1, has_time=(w[1] >> 18) & 1, seq=w[2], length=w[3], ts=w[4] | (w[5] << 32),
                w6=w[6], w7=w[7])


async def pulse(dut, *names):
    for n in names:
        getattr(dut, n).value = 1
    await RisingEdge(dut.clk)
    for n in names:
        getattr(dut, n).value = 0


async def setup(dut, **kw):
    cocotb.start_soon(Clock(dut.clk, 4, unit="ns").start())
    for n in ("ld_route", "rb_start", "abort", "ack_now", "clr", "drops_clr", "link_err", "rb_offset", "rb_len",
              "rate_q_tx", "rate_q_rx", "b_load", "b_abort", "b_status", "b_rb_busy", "s_pcie_tvalid", "s_pcie_tlast",
              "s_pcie_tdata", "s_udp_tvalid", "s_udp_tlast", "s_udp_tdata", "s_rb_tvalid", "s_rb_tdata"):
        getattr(dut, n).value = 0
    dut.link.value = 1
    dut.pace_en.value = 0
    dut.rate_q.value = 0x0080_0000
    dut.bucket_bytes.value = 4096
    dut.pkt_bytes.value = 1440
    dut.ack_every.value = 2
    dut.orx_len.value = ORX_LEN
    dut.cap_time.value = CAP_T
    dut.cap_mask.value = 0b01
    dut.cap_log2.value = 1
    dut.pcie_up.value = 1
    dut.sfp_up.value = 1
    dut.e1g_up.value = 0
    env = Env(dut, **kw)
    dut.rst.value = 1
    await ClockCycles(dut.clk, 5)
    dut.rst.value = 0
    cocotb.start_soon(env.run())
    await ClockCycles(dut.clk, 5)
    return env


async def engine(dut, env):
    """The burst engine: supplies the requested slice after each eng_rb_start."""
    while True:
        await RisingEdge(dut.clk)
        if int(dut.eng_rb_start.value):
            off, n = int(dut.eng_rb_offset.value), int(dut.eng_rb_len.value)
            env.rbq.extend(word(k) for k in range(off // 16, (off + n) // 16))


def status(dut):
    v = int(dut.status.value)
    return {n: (v >> i) & 1 for i, n in enumerate(["busy", "rb_done", "ld_active", "cfg_err", "link_up", "seq_err",
                                                    "ddr_busy"])}


async def wait_idle(dut, limit=400000):
    await ClockCycles(dut.clk, 5)
    for _ in range(limit):
        await RisingEdge(dut.clk)
        if not status(dut)["busy"]:
            return
    raise AssertionError("still busy")


@cocotb.test()
async def readback_both_links(dut):
    env = await setup(dut, ready=0.7)
    cocotb.start_soon(engine(dut, env))
    for link, name, off, n, pkt in ((1, "pcie", 0, 0, 4096), (2, "udp", 4096, 7168, 1440)):
        dut.link.value = link
        dut.rb_offset.value = off
        dut.rb_len.value = n
        dut.pkt_bytes.value = pkt
        env.pkts[name] = []
        await ClockCycles(dut.clk, 3)
        await pulse(dut, "rb_start")
        await wait_idle(dut)
        total = n or ORX_LEN - off
        got, pos = [], off
        for i, p in enumerate(env.pkts[name]):
            h = hdr(p)
            assert (h["type"], h["mask"], h["fmt"], h["has_time"]) == (4, 1, 0, 1), h
            assert (h["seq"], h["w7"], h["sob"]) == (i, pos, i == 0), h
            assert h["eob"] == (i == len(env.pkts[name]) - 1), h
            assert h["length"] == min(pkt, total - (pos - off)) == 16 * (len(p) - 2), h
            assert h["ts"] == CAP_T + (pos // 16) * 8, h           # one channel, /2: 4 samples x 2 ticks
            got += p[2:]
            pos += h["length"]
        assert got == [word(k) for k in range(off // 16, (off + total) // 16)]
        assert status(dut)["rb_done"] == 1 and int(dut.rb_bytes.value) == total
    assert int(dut.tx_pkts.value) == 16 + len(env.pkts["udp"])


@cocotb.test()
async def pacing_rate(dut):
    """Long-term egress rate = RATE_Q bytes per clock (counting header + payload), burst <= bucket + 1 packet."""
    for rate in (0.5, 2.0):
        env = await setup(dut) if rate == 0.5 else env
        if rate == 0.5:
            cocotb.start_soon(engine(dut, env))
        dut.pace_en.value = 1
        dut.rate_q.value = int(rate * 2 ** 24)
        dut.bucket_bytes.value = 4096
        dut.pkt_bytes.value = 1024
        await ClockCycles(dut.clk, 20000)                          # bucket full
        env.pkts["pcie"], env.first_beat = [], []
        dut.rb_len.value = 40 * 1024
        await pulse(dut, "rb_start")
        await wait_idle(dut)
        assert len(env.pkts["pcie"]) == 40
        t = env.first_beat
        measured = 30 * (1024 + 32) / (t[-1] - t[-31])
        assert abs(measured - rate) < 0.01 * rate, (rate, measured)
        burst = sum(1 for x in t if x - t[0] < 100)
        assert burst <= 4096 // 1056 + 2, burst


@cocotb.test()
async def refusals_and_abort(dut):
    env = await setup(dut)
    cocotb.start_soon(engine(dut, env))

    async def refused(**kw):
        for k, v in kw.items():
            getattr(dut, k).value = v
        await ClockCycles(dut.clk, 3)
        await pulse(dut, "rb_start")
        await ClockCycles(dut.clk, 10)
        s = status(dut)
        assert s["cfg_err"] and not s["busy"], (kw, s)
        await pulse(dut, "clr")
        await ClockCycles(dut.clk, 2)
        assert not status(dut)["cfg_err"]
        for k in kw:
            getattr(dut, k).value = {"link": 1}.get(k, 0)

    await refused(link=0)
    await refused(rb_offset=32)
    await refused(rb_offset=ORX_LEN)
    await refused(rb_offset=ORX_LEN - 64, rb_len=128)
    await refused(b_rb_busy=1)                                   # a capture is armed / running
    env.ready = 0.3
    dut.rb_len.value = 0
    await pulse(dut, "rb_start")
    await ClockCycles(dut.clk, 700)                              # mid-packet
    env.pkts["pcie"] = []
    await pulse(dut, "abort")
    env.rbq.clear()
    await wait_idle(dut)
    env.ready = 1.0
    assert not status(dut)["rb_done"]
    assert all(hdr(p)["length"] == 16 * (len(p) - 2) for p in env.pkts["pcie"]), "packets stay whole"
    env.pkts["pcie"] = []
    dut.rb_len.value = 4096
    await pulse(dut, "rb_start")                                 # and it works again
    await wait_idle(dut)
    assert [w for p in env.pkts["pcie"] for w in p[2:]] == [word(k) for k in range(256)]


def load_pkt(seq, off, words, ptype=5):
    w1 = ptype | (1 << 4)
    h0 = MAGIC | (w1 << 32) | (seq << 64) | ((16 * len(words)) << 96)
    h1 = off << 96
    return [h0, h1] + words


async def send(dut, prefix, pkt):
    for i, b in enumerate(pkt):
        getattr(dut, f"s_{prefix}_tdata").value = b
        getattr(dut, f"s_{prefix}_tvalid").value = 1
        getattr(dut, f"s_{prefix}_tlast").value = int(i == len(pkt) - 1)
        while True:
            await RisingEdge(dut.clk)
            if int(getattr(dut, f"s_{prefix}_tready").value):
                break
    getattr(dut, f"s_{prefix}_tvalid").value = 0


@cocotb.test()
async def load_go_back_n(dut):
    for link, name in ((1, "pcie"), (2, "udp")):
        env = await setup(dut, ready=0.6) if link == 1 else env
        dut.link.value = link
        dut.ld_route.value = 1
        env.pkts[name], env.ld = [], []
        await ClockCycles(dut.clk, 3)
        await pulse(dut, "b_load")
        dut.b_status.value = 0b10000                             # engine LOADING
        data = [word(1000 + k) for k in range(8 * 40)]
        pk = [data[i:i + 40] for i in range(0, len(data), 40)]
        drops0 = int(dut.drops.value)
        for i in (0, 1, 2, 4, 5, 3, 4, 5, 6, 7):                 # packet 3 lost once, resent from there
            await send(dut, name, load_pkt(i, 640 * i, pk[i]))
        await send(dut, name, load_pkt(9, 640 * 8, pk[0], ptype=1))     # not a BURST_LOAD
        await ClockCycles(dut.clk, 200)
        assert env.ld == data
        assert int(dut.ld_expect.value) == 16 * len(data)
        assert int(dut.drops.value) - drops0 == 3 and status(dut)["seq_err"] == 1
        acks = [hdr(p) for p in env.pkts[name]]
        assert [a["type"] for a in acks] == [6] * 4, acks        # every 2 accepted packets
        assert acks[-1]["w6"] == 16 * len(data) and acks[-1]["seq"] == 7 and acks[-1]["w7"] == 1, acks[-1]
        env.pkts[name] = []
        dut.b_status.value = 0                                   # LOAD_DONE: engine finished
        await wait_idle(dut)
        a = hdr(env.pkts[name][-1])
        assert a["w7"] & 2 and a["w6"] == 16 * len(data), a
        await send(dut, name, load_pkt(10, 16 * len(data), pk[0]))       # no load active
        await ClockCycles(dut.clk, 20)
        assert env.ld == data and int(dut.drops.value) - drops0 == 4
        dut.ld_route.value = 0


def test_cfg_chan():
    tbutil.run("cfg_chan", [tbutil.RTL / f for f in ("cfg/cfg_chan.v", "cfg/token_bucket.v")], "test_cfg_chan")
