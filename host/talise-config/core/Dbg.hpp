// SPDX-License-Identifier: MIT
// DBG block (0xB000, SYS.CAPS.DBG): power meters, loopbacks A / B, capture taps. Qt-free, works on any
// kc705::Transport (also the mock model). Register meaning: docs/regmap/regmap.yaml, bist-debug-plan §6.1.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "kc705/Transport.hpp"

namespace tcfg::dbg {

// Meter numbers. Images up to T9 r8: 1 = ORX_HOST, 4 = TX_HOST. Images with the time-shared engine (T27, only JESD ports):
// 1 = RX1_JESD, 4 = RX2_JESD, both tied off (never get a window) until a second receiver exists.
enum Meter : unsigned { ORX_JESD = 0, ORX_HOST = 1, RX1_JESD = 1, TX1_JESD = 2, TX2_JESD = 3, TX_HOST = 4, RX2_JESD = 4, kMeters = 5 };
const char *meterName(unsigned m);

struct MeterReading {
    bool valid = false;           // at least one window finished (PM_SEQ != 0)
    uint64_t pwr = 0;             // mean I^2 + Q^2 per sample
    uint32_t peak = 0, clips = 0, seq = 0;
    int32_t dcI = 0, dcQ = 0;     // mean I / Q in LSB
    double avgDbfs = -300, peakDbfs = -300;  // -300: no signal
};

// Full-scale complex sine (|x| = 32768) has mean I^2 + Q^2 = 2^30 = 0 dBFS
double powerToDbfs(uint64_t pwr);
double peakToDbfs(uint32_t peak);
// Reading PWR_LO latches the rest of the set, so it is read first
MeterReading readMeter(kc705::Transport &t, unsigned m);
// PM_CTRL.RUN and window size (reset value: RUN, 2^16 words)
void meterSetup(kc705::Transport &t, unsigned log2n, bool run);
uint32_t meterWindowWords(kc705::Transport &t);

// Loopbacks. Mode A: ORx JESD -> Tx DAC (device rate); mode B: ORx after DECIM -> TX.INTERP input.
// Both drive the Tx output (they radiate). Mode C is ORX.SRC = 4, mode D is ORX.SRC = 2 (not DBG registers).
struct LoopbackCfg {
    unsigned mode = 1;        // 1 = A, 2 = B
    unsigned txMap = 3;       // mode A: bit0 Tx1, bit1 Tx2
    double gain = 0.25;       // linear, 0..~1 (Q1.15)
    unsigned delay = 0;       // mode A extra delay, 0..255
    unsigned timeoutS = 10;   // PPS seconds, 0 = no limit
};
struct LoopbackStatus {
    uint32_t ctrl = 0, lat = 0;
    bool armed = false, active = false, expired = false, underrun = false;
    unsigned mode = 0;
};
uint32_t gainToQ15(double g);
void loopbackArm(kc705::Transport &t, const LoopbackCfg &c);
void loopbackOff(kc705::Transport &t);
LoopbackStatus loopbackStatus(kc705::Transport &t);

// Capture taps (DBG.CAP_CTRL), latched at BURST.CTRL.ARM; the normal ORx capture needs EN = 0
struct TapCfg {
    unsigned a = 0;
    int b = -1;               // -1: single capture
    unsigned txCh = 0;
};
struct TapStatus {
    bool cfgErr = false;
    unsigned rateLog2 = 0, chanMask = 0;
    uint32_t lat = 0;
};
extern const char *const kTapNames[7];
bool tapIsDeviceRate(unsigned tap, bool loopbackB = false);
void tapEnable(kc705::Transport &t, const TapCfg &c);
void tapDisable(kc705::Transport &t);
TapStatus tapStatus(kc705::Transport &t);

// Two-tap comparison (B against A): complex gain at the best integer lag
struct DualCompare {
    bool ok = false;
    double gainDb = 0, phaseDeg = 0;
    int delay = 0;            // samples; B lags A when positive
    double corr = 0;          // |normalised correlation| at the best lag, 1 = identical shape
};
DualCompare compareTaps(const std::complex<float> *a, const std::complex<float> *b, size_t n, int maxLag = 64);

// Ramp check (tap 6: I = t, Q = ~t): fraction of steps that are +stride in I
struct RampCheck {
    size_t samples = 0, bad = 0;
    bool ok = false;
};
RampCheck checkRamp(const std::vector<std::complex<int16_t>> &x, unsigned stride);

} // namespace tcfg::dbg
