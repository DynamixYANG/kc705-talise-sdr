// SPDX-License-Identifier: MIT
// tcfg-dbg-check: DBG meters, tap capture and loopbacks on the real board, through the GUI's code path (core/Dbg).
// Needs the radio up (never runs INIT). Drives a -20 dBFS Tx1 tone, loopbacks A / B / C / D at low gain and always
// restores TX_SRC, DDS, TX.CHAN_MASK, ORX.SRC and DBG.LB_CTRL / CAP_CTRL. Tx must be cabled to ORx through attenuation.
#include <chrono>
#include <cmath>
#include <cstdio>
#include <string>
#include <thread>

#include "Dbg.hpp"
#include "DeviceApi.hpp"
#include "kc705/Burst.hpp"

using namespace tcfg;

static void sleepMs(int ms) { std::this_thread::sleep_for(std::chrono::milliseconds(ms)); }

static void meters(kc705::Transport &t, const char *tag)
{
    sleepMs(700);
    std::printf("%-26s", tag);
    for (unsigned m = 0; m < dbg::kMeters; m++) {
        const auto r = dbg::readMeter(t, m);
        if (!r.valid) std::printf(" %s n/a", dbg::meterName(m));
        else if (r.avgDbfs < -150) std::printf(" %s silent", dbg::meterName(m));
        else std::printf(" %s %.1f/%.1fpk", dbg::meterName(m), r.avgDbfs, r.peakDbfs);
    }
    std::printf("\n");
}

static double capturePower(kc705::Device &dev, const dbg::TapCfg &cfg, size_t n, std::complex<float> *keep = nullptr, std::vector<std::complex<int16_t>> *outs = nullptr)
{
    auto &t = dev.transport();
    dbg::tapEnable(t, cfg);
    std::vector<std::complex<int16_t>> b0(n), b1(n);
    size_t got = 0;
    std::string err;
    try {
        kc705::BurstManager bm(t);
        kc705::BurstArm a;
        a.play = false; a.capture = true; a.immediate = true; a.captureTimes = n;
        a.captureChans = cfg.b >= 0 ? std::vector<size_t>{0, 1} : std::vector<size_t>{0};
        bm.arm(a);
        if (!bm.waitDone(5.0)) throw std::runtime_error("capture timeout");
        void *p[2] = {b0.data(), b1.data()};
        uint64_t first = 0;
        got = bm.readback(kc705::HostFormat::CS16, p, n, first, 10.0);
    } catch (const std::exception &e) { err = e.what(); }
    dbg::tapDisable(t);
    if (!err.empty()) throw std::runtime_error(err);
    double p = 0;
    for (size_t i = 0; i < got; i++) p += double(b0[i].real()) * b0[i].real() + double(b0[i].imag()) * b0[i].imag();
    if (outs) { b0.resize(got); b1.resize(got); outs[0] = b0; outs[1] = b1; }
    (void)keep;
    return got ? dbg::powerToDbfs(uint64_t(p / double(got))) : -300;
}

// Tx tone through the DMA / burst path (the DBG Tx meters sit after TX.INTERP, before the TPL, so the TPL's own DDS is not seen)
static void playTone(kc705::Device &dev, bool on)
{
    kc705::BurstManager bm(dev.transport());
    if (!on) { bm.abort(); return; }
    const size_t n = 4096;   // 1 MHz at ~491.52 MS/s is not an integer number of cycles: use 64 cycles per record
    std::vector<std::complex<float>> x(n);
    for (size_t i = 0; i < n; i++) x[i] = std::polar(0.1f, float(2 * M_PI * 64.0 * double(i) / double(n)));
    const void *b[1] = {x.data()};
    bm.load({0}, kc705::HostFormat::CF32, b, n);
    kc705::BurstArm a;
    a.play = true; a.capture = false; a.immediate = true; a.repeat = 0; a.captureTimes = 0;
    bm.arm(a);
}

int main(int argc, char **argv)
{
    kc705::Args args;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq != std::string::npos) args[a.substr(0, eq)] = a.substr(eq + 1);
    }
    if (!args.count("transport")) args["transport"] = "pcie";
    kc705::Device dev(args);
    DeviceApi api(dev);
    const auto &f = api.detect();
    auto &t = dev.transport();
    std::printf("caps 0x%08x DBG %d, ready %d\n", f.caps, f.hasCap(contract::CAPS_DBG), int(dev.rpc().status().ready));
    if (!f.hasCap(contract::CAPS_DBG) || !dev.rpc().status().ready) return 2;
    const uint32_t origOrxMask = t.read32(KC705_ORX_CHAN_MASK), origDecim = t.read32(KC705_ORX_DECIM);
    const uint32_t oldSrc = t.read32(KC705_ORX_SRC), oldMask = t.read32(KC705_TX_CHAN_MASK);
    int fail = 0;
    auto check = [&](const char *n, bool ok, const std::string &why = "") {
        std::printf("  [%s] %s %s\n", ok ? "PASS" : "FAIL", n, why.c_str());
        if (!ok) fail++;
    };
    auto cleanup = [&] {
        try {
            try { playTone(dev, false); } catch (...) {}
            dbg::loopbackOff(t);
            dbg::tapDisable(t);
            t.write32(KC705_ORX_SRC, oldSrc);
            t.write32(KC705_TX_CHAN_MASK, oldMask);
            t.write32(KC705_ORX_CHAN_MASK, origOrxMask);
            t.write32(KC705_ORX_DECIM, origDecim);
            api.txDds(0, 0, 0, 0, 0, false);
            api.txDds(0, 1, 0, 0, 0, false);
            api.txSrc(0, contract::TX_SRC_DMA);
        } catch (...) {}
    };
    try {
        // SYS.FEATURES bit 14 (T27): the meters see JESD ports only; meters 1 / 4 are Rx1 / Rx2 JESD and never get a window
        const bool jesdOnly = (t.read32(KC705_SYS_FEATURES) >> 14) & 1;
        dbg::meterSetup(t, 16, true);
        std::printf("block id 0x%08x\n", t.read32(KC705_DBG_BLOCK_ID));
        meters(t, "idle");
        // Tx1 tone -20 dBFS at 1 MHz
        api.txSrc(0, contract::TX_SRC_DMA);
        playTone(dev, true);
        meters(t, "Tx1 burst tone -20 dBFS");
        const auto tx = dbg::readMeter(t, dbg::TX1_JESD), orx = dbg::readMeter(t, dbg::ORX_JESD);
        check("Tx1 and host meters read the -20 dBFS tone (+-1)", tx.valid && std::abs(tx.avgDbfs - -20.0) < 1.0 && (jesdOnly || std::abs(dbg::readMeter(t, dbg::TX_HOST).avgDbfs - -20.0) < 1.0), std::to_string(tx.avgDbfs));
        playTone(dev, false);   // the burst engine is needed for the captures
        check("ORx meter valid", orx.valid, std::to_string(orx.avgDbfs));
        const double cp = capturePower(dev, {0, -1, 0}, 16384);
        const auto m2 = dbg::readMeter(t, dbg::ORX_JESD);
        check("meter vs tap-0 capture within 1.5 dB", std::abs(cp - m2.avgDbfs) < 1.5, "capture " + std::to_string(cp) + " meter " + std::to_string(m2.avgDbfs));
        std::vector<std::complex<int16_t>> d[2];
        capturePower(dev, {0, 1, 0}, 8192, nullptr, d);
        std::vector<std::complex<float>> x(d[0].size()), y(d[1].size());
        for (size_t i = 0; i < x.size(); i++) x[i] = {float(d[0][i].real()), float(d[0][i].imag())};
        for (size_t i = 0; i < y.size(); i++) y[i] = {float(d[1][i].real()), float(d[1][i].imag())};
        const auto cmp = dbg::compareTaps(x.data(), y.data(), std::min(x.size(), y.size()), 16);
        std::printf("  tap1/tap0: gain %.2f dB phase %.1f delay %d corr %.3f\n", cmp.gainDb, cmp.phaseDeg, cmp.delay, cmp.corr);
        check("tap1 equals tap0 (ORX.SRC = 0)", cmp.ok && std::abs(cmp.gainDb) < 0.5 && cmp.delay == 0);
        std::vector<std::complex<int16_t>> r[2];
        capturePower(dev, {6, -1, 0}, 4096, nullptr, r);
        const auto rc = dbg::checkRamp(r[0], 1u << dbg::tapStatus(t).rateLog2);
        check("tap 6 ramp steps", rc.ok, std::to_string(rc.bad) + " bad of " + std::to_string(rc.samples));
        // loopback A, low gain, 5 s limit
        dbg::LoopbackCfg c;
        c.mode = 1; c.gain = 0.1; c.timeoutS = 5; c.txMap = 3;
        playTone(dev, false);
        dbg::loopbackArm(t, c);
        sleepMs(300);
        auto st = dbg::loopbackStatus(t);
        meters(t, "loopback A gain 0.1");
        std::printf("  LB ctrl 0x%x lat %u active %d expired %d\n", st.ctrl, st.lat, st.active, st.expired);
        st = dbg::loopbackStatus(t);
        check("loopback A active", st.armed && st.active);
        dbg::loopbackOff(t);
        st = dbg::loopbackStatus(t);
        check("loopback A off", !st.armed && !st.active);
        // loopback B needs TX.INTERP == ORX.DECIM and one Tx channel
        if ((t.read32(KC705_TX_INTERP) & 3) == (t.read32(KC705_ORX_DECIM) & 3)) {
            t.write32(KC705_TX_CHAN_MASK, 1);
            c.mode = 2;
            dbg::loopbackArm(t, c);
            sleepMs(300);
            st = dbg::loopbackStatus(t);
            meters(t, "loopback B gain 0.1");
            std::printf("  LB ctrl 0x%x active %d underrun %d\n", st.ctrl, st.active, st.underrun);
            check("loopback B active, no underrun", st.armed && st.active && !st.underrun);
            // observation: does the ORx stream engine have to run for B to reach TX_JESD?
            const uint32_t oldCtrl = t.read32(KC705_ORX_CTRL);
            t.write32(KC705_ORX_CTRL, oldCtrl | 1);
            meters(t, "B with ORX.CTRL.ENABLE");
            t.write32(KC705_ORX_CTRL, 2); t.write32(KC705_ORX_CTRL, oldCtrl);
            dbg::loopbackOff(t);
            t.write32(KC705_TX_CHAN_MASK, oldMask);
        }
        // timeout: arm with 2 s, expect EXPIRED
        c.mode = 1; c.timeoutS = 2;
        dbg::loopbackArm(t, c);
        sleepMs(3500);
        st = dbg::loopbackStatus(t);
        std::printf("  after 3.5 s: armed %d active %d expired %d\n", st.armed, st.active, st.expired);
        check("timeout mutes the loopback (EXPIRED, not active)", st.expired && !st.active);
        dbg::loopbackOff(t);
        // D and C
        playTone(dev, true);
        t.write32(KC705_ORX_SRC, 2);
        meters(t, "loopback D (ORX.SRC=2)");
        const auto hd = dbg::readMeter(t, dbg::ORX_HOST);
        check("D: ORx host meter sees the Tx tone (-20 dBFS +-2)", jesdOnly || (hd.valid && std::abs(hd.avgDbfs - -20.0) < 2.0), std::to_string(hd.avgDbfs));
        t.write32(KC705_ORX_SRC, 0);
        // C: Tx host words straight into the ORx packetizer (ORX.SRC = 4), ORX.CHAN_MASK = TX.CHAN_MASK, ORX.DECIM = TX.INTERP
        {
            const uint32_t oldOrxMask = t.read32(KC705_ORX_CHAN_MASK), oldDecim = t.read32(KC705_ORX_DECIM);
            t.write32(KC705_ORX_CHAN_MASK, t.read32(KC705_TX_CHAN_MASK) & 1);
            t.write32(KC705_ORX_DECIM, t.read32(KC705_TX_INTERP));
            t.write32(KC705_ORX_SRC, 4);
            meters(t, "loopback C (ORX.SRC=4)");
            const auto hc = dbg::readMeter(t, dbg::ORX_HOST);
            check("C: ORx host meter sees the Tx host tone (-20 dBFS +-2)", jesdOnly || (hc.valid && std::abs(hc.avgDbfs - -20.0) < 2.0), std::to_string(hc.avgDbfs));
            t.write32(KC705_ORX_SRC, 0);
            t.write32(KC705_ORX_CHAN_MASK, oldOrxMask);
            t.write32(KC705_ORX_DECIM, oldDecim);
        }
    } catch (const std::exception &e) {
        std::printf("EXCEPTION %s\n", e.what());
        fail++;
    }
    cleanup();
    meters(t, "after cleanup");
    std::printf("%s (%d failed)\n", fail ? "FAILED" : "ALL PASSED", fail);
    return fail ? 1 : 0;
}
