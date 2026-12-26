// SPDX-License-Identifier: MIT
#include "kc705/Burst.hpp"

#include <algorithm>
#include <chrono>
#include <thread>

#include "kc705/Stream.hpp"

namespace kc705 {

// DDR3 burst lengths must be multiples of 64 bytes (FPGA burst engine) and of the wire alignment.
static size_t burstQuantum(uint8_t wf, size_t nChans)
{
    size_t q = 1;
    while (wireBytes(wf, nChans, q) % 64) q++;
    return q;
}

size_t BurstManager::load(const std::vector<size_t> &chans, HostFormat hf, const void *const *buffs, size_t nTimes, uint8_t wf)
{
    const uint32_t ddr = t_.read32(KC705_BURST_DDR_SIZE);
    const size_t q = burstQuantum(wf, chans.size());
    const size_t padded = (nTimes + q - 1) / q * q;
    const size_t bytes = wireBytes(wf, chans.size(), padded);
    if (ddr && bytes > ddr / 2) throw Error("waveform larger than the Tx region of DDR3");

    t_.write32(KC705_BURST_CTRL, KC705_BURST_CTRL_LOAD_MASK);
    TxStream tx(t_, chans, hf, wf);
    tx.setRawMode(true);
    tx.start();
    size_t done = 0;
    std::vector<const void *> p(chans.size());
    while (done < nTimes) {
        for (size_t c = 0; c < chans.size(); c++)
            p[c] = static_cast<const uint8_t *>(buffs[c]) + done * hostBytesPerSample(hf);
        int r = tx.write(p.data(), nTimes - done, 0, 0, 1000000);
        if (r <= 0) throw Error("burst load: Tx link stalled");
        done += size_t(r);
    }
    if (padded > nTimes) { // zero-pad to the burst quantum
        std::vector<uint8_t> zeros((padded - nTimes) * hostBytesPerSample(hf), 0);
        std::vector<const void *> z(chans.size(), zeros.data());
        if (tx.write(z.data(), padded - nTimes, 0, 0, 1000000) != int(padded - nTimes)) throw Error("burst load: Tx link stalled");
    }
    if (tx.flush(1000000, false) < 0) throw Error("burst load: flush failed");
    // control and data travel separately (UDP): wait until the last packet has been accepted
    const uint32_t lastSeq = uint32_t(tx.stats().packets - 1);
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::seconds(2);
    while (t_.read32(KC705_TX_LAST_SEQ) != lastSeq) {
        if (std::chrono::steady_clock::now() > deadline) throw Error("burst load: FPGA did not receive all packets");
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
    tx.stop();
    t_.write32(KC705_BURST_CTRL, KC705_BURST_CTRL_LOAD_DONE_MASK);
    const uint32_t loaded = t_.read32(KC705_BURST_LOADED_BYTES);
    if (loaded < bytes) throw Error("burst load: FPGA stored " + std::to_string(loaded) + " of " + std::to_string(bytes) + " bytes");
    t_.write32(KC705_BURST_TX_BASE, 0);
    t_.write32(KC705_BURST_TX_LEN, uint32_t(bytes));
    return bytes;
}

void BurstManager::setupCapture(const BurstArm &cfg)
{
    uint8_t mask = 0;
    for (size_t c : cfg.captureChans) mask |= uint8_t(1u << c);
    const size_t q = burstQuantum(cfg.captureFormat, cfg.captureChans.size());
    capTimes_ = (cfg.captureTimes + q - 1) / q * q;
    const size_t bytes = wireBytes(cfg.captureFormat, cfg.captureChans.size(), capTimes_);
    const uint32_t ddr = t_.read32(KC705_BURST_DDR_SIZE);
    if (ddr && bytes > ddr / 2) throw Error("capture larger than the ORx region of DDR3");
    capChans_ = cfg.captureChans;
    capFmt_ = cfg.captureFormat;
    t_.write32(KC705_ORX_CHAN_MASK, mask);
    t_.write32(KC705_ORX_FORMAT, cfg.captureFormat);
    t_.write32(KC705_BURST_ORX_BASE, ddr / 2);
    t_.write32(KC705_BURST_ORX_LEN, uint32_t(bytes));
}

void BurstManager::arm(const BurstArm &cfg)
{
    uint32_t mode = (cfg.play ? KC705_BURST_MODE_PLAY_MASK : 0) | (cfg.capture ? KC705_BURST_MODE_CAPTURE_MASK : 0) |
                    (cfg.immediate ? KC705_BURST_MODE_IMMEDIATE_MASK : 0);
    if (cfg.capture) setupCapture(cfg);
    t_.write32(KC705_BURST_TX_REPEAT, cfg.repeat);
    write64(t_, KC705_BURST_TRIG_TIME_LO, cfg.trigTicks);
    t_.write32(KC705_BURST_MODE, mode);
    t_.write32(KC705_BURST_CTRL, KC705_BURST_CTRL_ARM_MASK);
}

bool BurstManager::hasRxLane() { return t_.read32(KC705_SYS_FEATURES) & KC705_SYS_FEATURES_BURST_RX_LANE_MASK; }

void BurstManager::armRx(const BurstArm &cfg)
{
    if (!hasRxLane()) throw Error("this FPGA image has no RX lane (SYS.FEATURES.BURST_RX_LANE)");
    if (cfg.captureTimes == 0 || cfg.captureChans.empty()) throw Error("RX lane capture needs samples and channels");
    setupCapture(cfg);
    // the lane takes ORX_BASE / ORX_LEN / TRIG_TIME and MODE.IMMEDIATE, nothing else from MODE; the Tx lane may be playing
    write64(t_, KC705_BURST_TRIG_TIME_LO, cfg.trigTicks);
    t_.write32(KC705_BURST_MODE, cfg.immediate ? KC705_BURST_MODE_IMMEDIATE_MASK : 0);
    t_.write32(KC705_BURST_CTRL, KC705_BURST_CTRL_ARM_RX_MASK);
}

void BurstManager::abortRx() { t_.write32(KC705_BURST_CTRL, KC705_BURST_CTRL_ABORT_RX_MASK); }

uint32_t BurstManager::statusRx() { return t_.read32(KC705_BURST_STATUS_RX); }

bool BurstManager::waitDoneRx(double timeoutS)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeoutS);
    for (;;) {
        uint32_t s = statusRx();
        if (s & KC705_BURST_STATUS_RX_ERROR_MASK) throw Error("RX lane capture overrun (BURST.ERR_COUNT_RX)");
        if (s & KC705_BURST_STATUS_RX_DONE_MASK) return true;
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

void BurstManager::abort() { t_.write32(KC705_BURST_CTRL, KC705_BURST_CTRL_ABORT_MASK); }

uint32_t BurstManager::status() { return t_.read32(KC705_BURST_STATUS); }

bool BurstManager::waitDone(double timeoutS)
{
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeoutS);
    for (;;) {
        uint32_t s = status();
        if (s & KC705_BURST_STATUS_ERROR_MASK) throw Error("burst engine error (DDR3 under/overrun)");
        if (s & KC705_BURST_STATUS_DONE_MASK) return true;
        if (std::chrono::steady_clock::now() > deadline) return false;
        std::this_thread::sleep_for(std::chrono::milliseconds(1));
    }
}

size_t BurstManager::readback(HostFormat hf, void *const *buffs, size_t maxTimes, uint64_t &firstTicks, double timeoutS, bool rxLane)
{
    if (capChans_.empty()) throw Error("no capture armed");
    { // separate, rate-limited config channel when there is one: does not touch the ORx stream
        std::vector<uint8_t> raw(wireBytes(capFmt_, capChans_.size(), capTimes_));
        if (t_.cfgReadback(raw.data(), raw.size(), firstTicks)) {
            const size_t n = std::min(maxTimes, capTimes_);
            unpack(raw.data(), capFmt_, capChans_.size(), 0, n, hf, buffs, 0);
            return n;
        }
    }
    // stop any ORx stream and empty the ORx / C2H path first: the readback borrows the ORx engine and
    // only starts while ORX.CTRL.ENABLE is low
    t_.write32(KC705_ORX_CTRL, KC705_ORX_CTRL_FLUSH_MASK);
    t_.write32(KC705_BURST_CTRL, rxLane ? KC705_BURST_CTRL_READBACK_RX_MASK : KC705_BURST_CTRL_READBACK_MASK);
    RxStream rx(t_, capChans_, hf, capFmt_, 65536);
    rx.start();
    size_t got = 0;
    bool first = true;
    std::vector<void *> p(capChans_.size());
    const auto deadline = std::chrono::steady_clock::now() + std::chrono::duration<double>(timeoutS);
    while (got < maxTimes) {
        for (size_t c = 0; c < capChans_.size(); c++)
            p[c] = static_cast<uint8_t *>(buffs[c]) + got * hostBytesPerSample(hf);
        int flags = 0;
        uint64_t ticks = 0;
        int r = rx.read(p.data(), maxTimes - got, flags, ticks, 100000);
        if (r == kTimeout) {
            if (std::chrono::steady_clock::now() > deadline) throw Error("burst readback timed out");
            continue;
        }
        if (r < 0) throw Error("burst readback failed (code " + std::to_string(r) + ")");
        if (first) firstTicks = ticks;
        first = false;
        got += size_t(r);
        if (flags & kFlagEndBurst) break;
    }
    rx.stop();
    return std::min(got, capTimes_);
}

} // namespace kc705
