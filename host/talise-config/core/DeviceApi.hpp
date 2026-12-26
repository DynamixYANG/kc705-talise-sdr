// SPDX-License-Identifier: MIT
// Typed host backend for the Talise Config Tool: existing kc705-cfgd RPCs (via kc705::RpcClient) plus every
// new RPC / register of interface_contract.md v1.0, with the contract's feature detection (§0). A call to a
// feature that is absent throws PendingError; the GUI shows "pending FW / RTL" instead of an error.
#pragma once

#include <cstdint>
#include <functional>
#include <set>
#include <string>
#include <vector>

#include "Contract.hpp"
#include "kc705/Device.hpp"

namespace tcfg {

// Thrown when a feature is not present (bit 0, or the RPC answered BAD_OPCODE / NOT_SUPPORTED).
class PendingError : public kc705::Error {
public:
    PendingError(const std::string &what, bool rtl) : kc705::Error(what), rtl(rtl) {}
    bool rtl; // true: needs RTL, false: needs firmware
};

std::string statusName(uint32_t st); // includes the contract additions LOCKED / DENIED / RANGE
// Human readable error for the GUI: "RPC 0x0091 SET_RX_GAIN: HW_ERROR (Talise 0x0003)"
std::string describeError(const std::exception &e);

struct Features {
    uint32_t caps = 0, rtl = 0, fw = 0;
    uint32_t contractDevice = 0;  // SYS.CONTRACT_VERSION (0 = pre-contract image)
    uint32_t contractFw = 0;      // CAPS_GET word 1 (0 = pre-contract firmware)
    bool fwPreContract = true;
    uint32_t pktClkHz = contract::kDefaultPktClkHz;
    uint32_t boardFlags = 0;
    bool majorMismatch = false;
    std::set<uint16_t> missingOps; // per-call fallback (§0.2 step 5)
    bool hasRtl(uint32_t bit) const { return (rtl & bit) == bit && !majorMismatch; }
    bool hasFw(uint32_t bit) const { return (fw & bit) == bit && !majorMismatch; }
    bool hasCap(uint32_t bit) const { return (caps & bit) == bit; }
    bool opMissing(uint16_t op) const { return missingOps.count(op) != 0; }
};

struct ChipInfo {
    uint32_t productId = 0, deviceRev = 0, apiVersion = 0, armVersion = 0, flags = 0;
};
struct JesdCfg {
    uint32_t txL = 0, txM = 0, txF = 0, txK = 0, txS = 0, txNp = 0;
    uint32_t orxL = 0, orxM = 0, orxF = 0, orxK = 0, orxS = 0, orxNp = 0;
    uint32_t laneRateKhz = 0, txXbar = 0, orxXbar = 0, scrambleMask = 0, sysrefMode = 0;
};
struct Ad9528Status {
    uint32_t reg508 = 0, reg509 = 0, flags = 0, vcxoHz = 0, vcoHz = 0;
    bool pll1Ld() const { return flags & (1u << 16); }
    bool pll2Ld() const { return flags & (1u << 17); }
    bool refaOk() const { return flags & (1u << 18); }
    bool refbOk() const { return flags & (1u << 19); }
    bool vcxoOk() const { return flags & (1u << 20); }
    bool vcoCalBusy() const { return flags & (1u << 21); }
};
struct PmbusRail {
    uint32_t id = 0, addr = 0, page = 0;
    std::string name;
};
// Receive side of a MULTI_RX image (T22): ORX.MODE, slot mask, JESD rates
struct ReceiveState {
    bool multi = false;      // FEATURES.MULTI_RX
    unsigned numRx = 0;      // SYS.CAPS.NUM_RX
    bool rxMode = false;     // ORX.MODE = 1 (Rx1/Rx2 slots); 0 = ORx
    uint32_t chanMask = 1;   // ORX.CHAN_MASK
    uint32_t rateRx = 0, rateOrx = 0; // SYS.RATE_RX / RATE_ORX in Hz, 0 = not set
    bool streaming = false;  // ORX.CTRL.ENABLE
};

struct ChanEnable {
    uint32_t rx = 0, tx = 0, orx = 0;
};

// Unpack "count, bytes packed 4/word LSB first" replies
std::vector<uint8_t> unpackBytes(const std::vector<uint32_t> &w, size_t countIdx = 0);

class DeviceApi {
public:
    explicit DeviceApi(kc705::Device &d) : d_(d) {}
    kc705::Device &dev() { return d_; }
    kc705::RpcClient &rpc() { return d_.rpc(); }
    const Features &features() const { return f_; }

    // §0.2 detection sequence; safe on pre-contract images (unmapped regs read 0, unknown op = BAD_OPCODE)
    const Features &detect();

    // Raw call of a contract RPC: BAD_OPCODE / NOT_SUPPORTED -> mark missing + PendingError(fw)
    kc705::RpcReply call(uint16_t op, const std::vector<uint32_t> &args = {}, double timeoutS = 2.0);
    void callJob(uint16_t op, const std::vector<uint32_t> &args, double timeoutS,
                 const std::function<void(uint32_t)> &progress = {});
    // Feature gates: throw PendingError when absent
    void requireFw(uint32_t bit, const char *what);
    void requireRtl(uint32_t bit, const char *what);

    // §2.2
    ChipInfo chipInfo();
    uint32_t radioOn();
    uint32_t radioOff();
    std::vector<std::string> initLog(uint32_t from, uint32_t &next);
    std::vector<uint32_t> stepTimesUs();
    // §2.3
    JesdCfg jesdCfg();
    std::vector<uint32_t> mcsStatus();
    std::vector<uint32_t> gtxDrive(uint32_t dir, uint32_t lane, uint32_t diff, uint32_t post, uint32_t pre, bool set);
    void loRetune(uint32_t which, uint64_t hz, bool recal, bool autoRecal, double timeoutS = 60,
                  const std::function<void(uint32_t)> &progress = {});
    void orxLoSrcSet(uint32_t src, double timeoutS = 60);
    std::pair<uint32_t, uint64_t> orxLoSrcGet();
    uint32_t txEnable(uint32_t mask);
    uint32_t orxEnable(uint32_t en);
    ChanEnable chanEnableGet();
    ReceiveState receiveState();
    // Switch the receive path: at most one of orx / rx on. Both off is allowed (Tx tracking cals can then run, UG-1295 p96/p98).
    // Stops nothing: throws when a stream is running. Returns a note when the chip refused Rx (ADRV9008-2 has no Rx: the host path
    // still switches, data comes from ORX.SRC <> 0 only).
    std::string setReceivePath(bool orx, bool rx);
    // ORx input (ORx1 / ORx2) switch with the stream guard: a running ORx/Rx stream is stopped first and restarted
    // from the same ORX.CTRL value afterwards. If the switch fails the stream stays stopped and the error is thrown
    // with that stated. `liveSwitch` is false when the profile re-runs INIT (RF and JESD drop).
    // Returns a note ("" when nothing special happened).
    std::string selectOrxInput(uint32_t input, double timeoutS = 180.0);
    std::pair<uint32_t, uint32_t> txAttenMode(uint32_t mode, uint32_t stepMdb, bool set);
    uint32_t dacFullScale(uint32_t code, bool set);
    uint32_t calAbort();
    void extLolReset(uint32_t chan);
    uint32_t trackBatch(uint32_t batch, bool set);
    void dcOffsetSet(uint32_t chan, uint32_t mshift);
    uint32_t dcOffsetGet(uint32_t chan);
    void paProtSet(const std::vector<uint32_t> &cfg5);
    std::vector<uint32_t> paProtGet();
    // Tx digital sample power (TALISE_getTxSamplePower): {measure_enabled, tx1, tx2}, linear, 32768 = 0 dBFS
    std::vector<uint32_t> txSamplePower();
    std::vector<uint32_t> profileDetail(const std::string &name = "");
    void txNco(bool enable, int32_t tx1Khz, int32_t tx2Khz);
    void framerTest(uint32_t pattern, bool enable);
    uint32_t txSrc(uint32_t chan, uint32_t sel);
    void txDds(uint32_t chan, uint32_t tone, uint64_t freqHz, int32_t scaleMdbfs, uint32_t phaseMdeg, bool enable);
    // §2.4 Rx group (calls are attempted on ADRV9008-2, errors come back from the API)
    uint32_t rxEnable(uint32_t mask);
    void setRxGain(uint32_t chan, uint32_t index);
    std::pair<uint32_t, int32_t> getRxGain(uint32_t chan);
    uint32_t rxGainMode(uint32_t mode, bool set);
    std::vector<uint32_t> agcCfg(const std::vector<uint32_t> &words, bool set);
    int32_t rxDecPowerMdbfs(uint32_t chan);
    uint32_t rxHd2(uint32_t en);
    uint32_t rxDigDc(uint32_t mask);
    uint32_t framerAStatus();
    // §2.5
    Ad9528Status ad9528Status();
    std::vector<uint8_t> ad9528RegRead(uint32_t addr, uint32_t count);
    uint32_t ad9528Stage(uint32_t opc, const std::vector<uint32_t> &pairs);
    void ad9528Apply(uint32_t flags, double timeoutS = 180, const std::function<void(uint32_t)> &progress = {});
    void ad9528Sysref(uint32_t mode, uint32_t n);
    std::vector<uint8_t> spiRead(uint32_t dev, uint32_t addr, uint32_t count);
    void spiWrite(uint32_t dev, uint32_t addr, uint32_t value);
    std::vector<uint8_t> i2cRead(uint32_t bus, uint32_t mux, uint32_t addr7, int pointer, uint32_t rlen);
    std::vector<bool> i2cScan(uint32_t bus, uint32_t mux);
    std::vector<uint8_t> eepromRead(uint32_t target, uint32_t offset, uint32_t len);
    std::vector<PmbusRail> pmbusRails();
    std::vector<uint32_t> telemetry();
    std::pair<uint32_t, int32_t> auxadcRead(uint32_t chan, uint32_t samples);

    // §1.3 CFG channel helpers (only when RTL_CFG_CHAN)
    void cfgSetRate(double bitsPerSec);
    double cfgRateBps();
    uint32_t cfgStatus();
    double cfgThroughputBps();
    // §1.4
    uint32_t e1gStatus();

private:
    kc705::Device &d_;
    Features f_;
};

} // namespace tcfg
