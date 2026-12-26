// SPDX-License-Identifier: MIT
#include "Dbg.hpp"

#include <algorithm>
#include <cmath>

#include "kc705/kc705_regmap.h"

namespace tcfg::dbg {

const char *const kTapNames[7] = {"ORX_JESD", "ORX_SRC", "ORX_HOST", "TX_JESD", "TX_HOST", "TX_LB_SRC", "RAMP"};

const char *meterName(unsigned m)
{
    static const char *n[] = {"ORX_JESD", "ORX_HOST/RX1_JESD", "TX1_JESD", "TX2_JESD", "TX_HOST/RX2_JESD"};
    return m < kMeters ? n[m] : "?";
}

double powerToDbfs(uint64_t pwr) { return pwr ? 10.0 * std::log10(double(pwr) / 1073741824.0) : -300.0; }
double peakToDbfs(uint32_t peak) { return peak ? 20.0 * std::log10(double(peak) / 32768.0) : -300.0; }

MeterReading readMeter(kc705::Transport &t, unsigned m)
{
    MeterReading r;
    if (m >= kMeters) return r;
    const uint32_t b = KC705_DBG_PM_PWR_LO + m * KC705_DBG_PM_PWR_LO_STRIDE;
    const uint32_t lo = t.read32(b);   // latches the set
    const uint32_t hi = t.read32(b + 4);
    r.pwr = (uint64_t(hi) << 32) | lo;
    r.peak = t.read32(b + 8);
    r.clips = t.read32(b + 12);
    r.dcI = int32_t(t.read32(b + 16));
    r.dcQ = int32_t(t.read32(b + 20));
    r.seq = t.read32(b + 24);
    r.valid = r.seq != 0;
    if (r.valid) {
        r.avgDbfs = powerToDbfs(r.pwr);
        r.peakDbfs = peakToDbfs(r.peak);
    }
    return r;
}

void meterSetup(kc705::Transport &t, unsigned log2n, bool run)
{
    t.write32(KC705_DBG_PM_CTRL, std::min(24u, std::max(10u, log2n)) | (run ? KC705_DBG_PM_CTRL_RUN_MASK : 0u));
}
uint32_t meterWindowWords(kc705::Transport &t)
{
    return 1u << std::min(24u, std::max(10u, t.read32(KC705_DBG_PM_CTRL) & 31));
}

uint32_t gainToQ15(double g)
{
    const double c = std::min(0.999969, std::max(0.0, g));
    return uint32_t(std::lround(c * 32768.0)) & 0xFFFF;
}

void loopbackArm(kc705::Transport &t, const LoopbackCfg &c)
{
    // mute first, set everything, then arm: nothing reaches the DAC with a half written setup
    t.write32(KC705_DBG_LB_CTRL, 0);
    t.write32(KC705_DBG_LB_GAIN, gainToQ15(c.gain));
    t.write32(KC705_DBG_LB_DELAY, c.delay & 0xFF);
    t.write32(KC705_DBG_LB_TIMEOUT, c.timeoutS & 0xFFFF);
    const uint32_t src = c.mode == 2 ? 2u : 1u;
    const uint32_t map = c.mode == 1 ? ((c.txMap & 3u) << KC705_DBG_LB_CTRL_TX_MAP_SHIFT) : 0u;
    t.write32(KC705_DBG_LB_CTRL, src | map);                                   // select, not armed
    t.write32(KC705_DBG_LB_CTRL, src | map | KC705_DBG_LB_CTRL_ARM_MASK);      // arm
}

void loopbackOff(kc705::Transport &t)
{
    t.write32(KC705_DBG_LB_CTRL, 0);
    t.write32(KC705_DBG_LB_GAIN, 0);
}

LoopbackStatus loopbackStatus(kc705::Transport &t)
{
    LoopbackStatus s;
    s.ctrl = t.read32(KC705_DBG_LB_CTRL);
    const uint32_t st = t.read32(KC705_DBG_LB_STATUS);
    s.lat = t.read32(KC705_DBG_LB_LAT);
    s.mode = s.ctrl & 3;
    s.armed = s.ctrl & KC705_DBG_LB_CTRL_ARM_MASK;
    s.active = st & KC705_DBG_LB_STATUS_ACTIVE_MASK;
    s.expired = st & KC705_DBG_LB_STATUS_EXPIRED_MASK;
    s.underrun = st & KC705_DBG_LB_STATUS_UNDERRUN_MASK;
    return s;
}

bool tapIsDeviceRate(unsigned tap, bool loopbackB)
{
    return tap == 0 || tap == 1 || tap == 3 || tap == 6 || (tap == 5 && !loopbackB);
}

void tapEnable(kc705::Transport &t, const TapCfg &c)
{
    uint32_t v = KC705_DBG_CAP_CTRL_EN_MASK | ((c.a & 15u) << KC705_DBG_CAP_CTRL_TAP_A_SHIFT) | ((c.txCh & 1u) << KC705_DBG_CAP_CTRL_TX_CH_SHIFT);
    if (c.b >= 0) v |= KC705_DBG_CAP_CTRL_DUAL_MASK | ((unsigned(c.b) & 15u) << KC705_DBG_CAP_CTRL_TAP_B_SHIFT);
    t.write32(KC705_DBG_CAP_CTRL, v);
}
void tapDisable(kc705::Transport &t) { t.write32(KC705_DBG_CAP_CTRL, 0); }

TapStatus tapStatus(kc705::Transport &t)
{
    TapStatus s;
    const uint32_t v = t.read32(KC705_DBG_CAP_STATUS);
    s.cfgErr = v & KC705_DBG_CAP_STATUS_CFG_ERR_MASK;
    s.rateLog2 = (v & KC705_DBG_CAP_STATUS_RATE_LOG2_MASK) >> KC705_DBG_CAP_STATUS_RATE_LOG2_SHIFT;
    s.chanMask = (v & KC705_DBG_CAP_STATUS_CHAN_MASK_MASK) >> KC705_DBG_CAP_STATUS_CHAN_MASK_SHIFT;
    s.lat = t.read32(KC705_DBG_CAP_LAT);
    return s;
}

DualCompare compareTaps(const std::complex<float> *a, const std::complex<float> *b, size_t n, int maxLag)
{
    DualCompare r;
    if (n < 64) return r;
    maxLag = std::min<int>(maxLag, int(n / 4));
    double ea = 0, eb = 0;
    for (size_t i = 0; i < n; i++) {
        ea += std::norm(std::complex<double>(a[i]));
        eb += std::norm(std::complex<double>(b[i]));
    }
    if (ea <= 0 || eb <= 0) return r;
    double best = -1;
    std::complex<double> bestC;
    int bestLag = 0;
    for (int lag = -maxLag; lag <= maxLag; lag++) {
        std::complex<double> c = 0;
        const size_t i0 = lag < 0 ? size_t(-lag) : 0;
        const size_t i1 = lag > 0 ? n - size_t(lag) : n;
        for (size_t i = i0; i < i1; i++) c += std::complex<double>(b[i + size_t(lag)]) * std::conj(std::complex<double>(a[i]));
        if (std::abs(c) > best) {
            best = std::abs(c);
            bestC = c;
            bestLag = lag;
        }
    }
    // gain of B over A at that lag: sum(B conj(A)) / sum |A|^2
    const std::complex<double> g = bestC / ea;
    r.ok = true;
    r.delay = bestLag;
    r.gainDb = 20.0 * std::log10(std::max(1e-12, std::abs(g)));
    r.phaseDeg = std::arg(g) * 180.0 / M_PI;
    r.corr = best / std::sqrt(ea * eb);
    return r;
}

RampCheck checkRamp(const std::vector<std::complex<int16_t>> &x, unsigned stride)
{
    RampCheck r;
    r.samples = x.size();
    for (size_t i = 1; i < x.size(); i++) {
        const uint16_t d = uint16_t(uint16_t(x[i].real()) - uint16_t(x[i - 1].real()));
        const uint16_t dq = uint16_t(uint16_t(x[i - 1].imag()) - uint16_t(x[i].imag()));   // Q = ~t falls by the same step
        if (d != uint16_t(stride) || dq != uint16_t(stride)) r.bad++;
    }
    r.ok = r.samples > 8 && r.bad == 0;
    return r;
}

} // namespace tcfg::dbg
