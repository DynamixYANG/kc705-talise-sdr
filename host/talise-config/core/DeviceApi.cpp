// SPDX-License-Identifier: MIT
#include "DeviceApi.hpp"

#include <cstdio>

#include "kc705/kc705_rpc_ops.h"

namespace tcfg {

using namespace contract;
using kc705::RpcError;

std::string statusName(uint32_t st)
{
    switch (st) {
    case ST_LOCKED: return "LOCKED";
    case ST_DENIED: return "DENIED";
    case ST_RANGE: return "RANGE";
    default: return kc705::rpcStatusName(st);
    }
}

std::string describeError(const std::exception &e)
{
    if (auto *p = dynamic_cast<const PendingError *>(&e)) return std::string("pending ") + (p->rtl ? "RTL" : "FW") + ": " + p->what();
    if (auto *r = dynamic_cast<const RpcError *>(&e)) {
        char b[96];
        snprintf(b, sizeof b, "RPC 0x%04X: %s", r->op, statusName(r->status).c_str());
        std::string s = b;
        if (r->status == KC705_RPC_ST_HW_ERROR) {
            snprintf(b, sizeof b, " (code 0x%04X)", r->code);
            s += b;
        }
        const std::string w = r->what();
        if (!w.empty() && w.find(statusName(r->status)) == std::string::npos) s += " · " + w;
        return s;
    }
    return e.what();
}

std::vector<uint8_t> unpackBytes(const std::vector<uint32_t> &w, size_t ci)
{
    std::vector<uint8_t> out;
    if (w.size() <= ci) return out;
    const size_t n = w[ci];
    out.reserve(n);
    for (size_t i = 0; i < n; i++) {
        const size_t wi = ci + 1 + i / 4;
        if (wi >= w.size()) break;
        out.push_back(uint8_t(w[wi] >> (8 * (i % 4))));
    }
    return out;
}

const Features &DeviceApi::detect()
{
    Features f;
    auto &t = d_.transport();
    f.caps = t.read32(KC705_SYS_CAPS);
    f.contractDevice = t.read32(SYS_CONTRACT_VERSION);
    f.rtl = f.contractDevice ? t.read32(SYS_FEATURES) : 0;
    const uint32_t clk = f.contractDevice ? t.read32(SYS_PKT_CLK_HZ) : 0;
    if (clk) f.pktClkHz = clk;
    try {
        const auto r = d_.rpc().call(op::CAPS_GET);
        f.fwPreContract = false;
        f.fw = r.words.size() > 0 ? r.words[0] : 0;
        f.contractFw = r.words.size() > 1 ? r.words[1] : 0;
        f.boardFlags = r.words.size() > 4 ? r.words[4] : 0;
    } catch (const RpcError &e) {
        f.fwPreContract = true;
        f.fw = 0;
    }
    if ((f.contractDevice && major(f.contractDevice) != major(kHostContractVersion)) ||
        (f.contractFw && major(f.contractFw) != major(kHostContractVersion)))
        f.majorMismatch = true;
    f_ = f;
    return f_;
}

kc705::RpcReply DeviceApi::call(uint16_t opc, const std::vector<uint32_t> &args, double timeoutS)
{
    try {
        return d_.rpc().call(opc, args, timeoutS);
    } catch (const RpcError &e) {
        if (e.status == KC705_RPC_ST_BAD_OPCODE || e.status == KC705_RPC_ST_NOT_SUPPORTED) {
            f_.missingOps.insert(opc);
            char b[64];
            snprintf(b, sizeof b, "RPC 0x%04X %s", opc, statusName(e.status).c_str());
            throw PendingError(b, false);
        }
        throw;
    }
}

void DeviceApi::callJob(uint16_t opc, const std::vector<uint32_t> &args, double timeoutS,
                        const std::function<void(uint32_t)> &progress)
{
    const auto r = call(opc, args);
    if (r.status == KC705_RPC_ST_JOB_STARTED && !r.words.empty()) d_.rpc().waitJob(r.words[0], timeoutS, progress);
}

void DeviceApi::requireFw(uint32_t bit, const char *what)
{
    if (!f_.hasFw(bit)) throw PendingError(std::string(what) + " (fw_features bit not set)", false);
}

void DeviceApi::requireRtl(uint32_t bit, const char *what)
{
    if (!f_.hasRtl(bit)) throw PendingError(std::string(what) + " (SYS.FEATURES bit not set)", true);
}

static uint32_t w(const kc705::RpcReply &r, size_t i) { return i < r.words.size() ? r.words[i] : 0; }

ChipInfo DeviceApi::chipInfo()
{
    requireFw(FW_CHIP_INFO, "CHIP_INFO");
    const auto r = call(op::CHIP_INFO);
    return {w(r, 0), w(r, 1), w(r, 2), w(r, 3), w(r, 4)};
}
uint32_t DeviceApi::radioOn() { requireFw(FW_RADIO_ONOFF, "RADIO_ON"); return w(call(op::RADIO_ON), 0); }
uint32_t DeviceApi::radioOff() { requireFw(FW_RADIO_ONOFF, "RADIO_OFF"); return w(call(op::RADIO_OFF), 0); }

std::vector<std::string> DeviceApi::initLog(uint32_t from, uint32_t &next)
{
    requireFw(FW_INIT_LOG, "INIT_LOG");
    const auto r = call(op::INIT_LOG, {from});
    next = w(r, 0);
    std::vector<std::string> lines;
    const uint32_t n = w(r, 1);
    for (uint32_t i = 0; i < n; i++) lines.push_back(kc705::RpcClient::getStr(r.words, 2 + 8 * i));
    return lines;
}

std::vector<uint32_t> DeviceApi::stepTimesUs()
{
    requireFw(FW_INIT_LOG, "STEP_TIMES");
    const auto r = call(op::STEP_TIMES);
    std::vector<uint32_t> v;
    for (uint32_t i = 0; i < w(r, 0) && i + 1 < r.words.size(); i++) v.push_back(r.words[i + 1]);
    return v;
}

JesdCfg DeviceApi::jesdCfg()
{
    requireFw(FW_JESD_CFG, "JESD_CFG");
    const auto r = call(op::JESD_CFG);
    JesdCfg j;
    uint32_t *f[] = {&j.txL, &j.txM, &j.txF, &j.txK, &j.txS, &j.txNp, &j.orxL, &j.orxM, &j.orxF,
                     &j.orxK, &j.orxS, &j.orxNp, &j.laneRateKhz, &j.txXbar, &j.orxXbar, &j.scrambleMask, &j.sysrefMode};
    for (size_t i = 0; i < 17; i++) *f[i] = w(r, i);
    return j;
}

std::vector<uint32_t> DeviceApi::mcsStatus() { requireFw(FW_MCS_STATUS, "MCS_STATUS"); return call(op::MCS_STATUS).words; }

std::vector<uint32_t> DeviceApi::gtxDrive(uint32_t dir, uint32_t lane, uint32_t diff, uint32_t post, uint32_t pre, bool set)
{
    requireFw(FW_GTX_DRIVE, "GTX_DRIVE");
    return call(op::GTX_DRIVE, {dir, lane, diff, post, pre, set ? 1u : 0u}).words;
}

void DeviceApi::loRetune(uint32_t which, uint64_t hz, bool recal, bool autoRecal, double t,
                         const std::function<void(uint32_t)> &progress)
{
    requireFw(FW_LO_RETUNE, "LO_RETUNE");
    callJob(op::LO_RETUNE, {which, uint32_t(hz), uint32_t(hz >> 32), (recal ? 1u : 0u) | (autoRecal ? 2u : 0u)}, t, progress);
}

void DeviceApi::orxLoSrcSet(uint32_t src, double t) { requireFw(FW_ORX_LO_SRC, "ORX_LO_SRC_SET"); callJob(op::ORX_LO_SRC_SET, {src}, t); }
std::pair<uint32_t, uint64_t> DeviceApi::orxLoSrcGet()
{
    requireFw(FW_ORX_LO_SRC, "ORX_LO_SRC_GET");
    const auto r = call(op::ORX_LO_SRC_GET);
    return {w(r, 0), uint64_t(w(r, 1)) | (uint64_t(w(r, 2)) << 32)};
}
uint32_t DeviceApi::txEnable(uint32_t m) { requireFw(FW_CHAN_ENABLE, "TX_ENABLE"); return w(call(op::TX_ENABLE, {m}), 0); }
uint32_t DeviceApi::orxEnable(uint32_t e) { requireFw(FW_CHAN_ENABLE, "ORX_ENABLE"); return w(call(op::ORX_ENABLE, {e}), 0); }
ChanEnable DeviceApi::chanEnableGet()
{
    requireFw(FW_CHAN_ENABLE, "CHAN_ENABLE_GET");
    const auto r = call(op::CHAN_ENABLE_GET);
    return {w(r, 0), w(r, 1), w(r, 2)};
}
ReceiveState DeviceApi::receiveState()
{
    ReceiveState s;
    auto &t = dev().transport();
    s.multi = features().hasRtl(RTL_MULTI_RX);
    s.numRx = (t.read32(KC705_SYS_CAPS) & KC705_SYS_CAPS_NUM_RX_MASK) >> KC705_SYS_CAPS_NUM_RX_SHIFT;
    s.chanMask = t.read32(KC705_ORX_CHAN_MASK) & 3;
    s.streaming = t.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK;
    if (s.multi) {
        s.rxMode = t.read32(KC705_ORX_MODE) & 1;
        s.rateRx = t.read32(KC705_SYS_RATE_RX);
        s.rateOrx = t.read32(KC705_SYS_RATE_ORX);
    }
    return s;
}

std::string DeviceApi::setReceivePath(bool orx, bool rx)
{
    if (orx && rx) throw std::runtime_error("ORx and Rx cannot be on at the same time (TALISE_setRxTxEnable, ORX.MODE)");
    auto &t = dev().transport();
    if (t.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK) throw std::runtime_error("stop the ORx/Rx stream first");
    const bool multi = features().hasRtl(RTL_MULTI_RX);
    if (rx && !multi) throw std::runtime_error("this FPGA image has no Rx slots (FEATURES.MULTI_RX)");
    std::string note;
    // 1. turn the path that must go off off, so that there is a window with both off
    try { if (!orx) orxEnable(0); } catch (const std::exception &e) { note += std::string("ORx off: ") + e.what() + ". "; }
    try { if (!rx) rxEnable(0); } catch (...) { /* chip without Rx: nothing to turn off */ }
    // 2. host side, only while no stream runs (sampled at stream start)
    if (multi && (orx || rx)) {
        t.write32(KC705_ORX_MODE, rx ? 1u : 0u);
        t.write32(KC705_ORX_CHAN_MASK, rx ? 3u : 1u);
    }
    // 3. turn the wanted path on
    if (orx) orxEnable(1);
    if (rx) {
        try { rxEnable(3); } catch (const std::exception &e) { note += std::string("chip Rx not enabled (") + e.what() + "): host path only, use ORX.SRC <> JESD. "; }
    }
    return note;
}

std::string DeviceApi::selectOrxInput(uint32_t input, double timeoutS)
{
    auto &t = dev().transport();
    const auto cur = rpc().orxInput();
    if (cur.first == input) return "ORx" + std::to_string(input + 1) + " is already selected";
    const uint32_t ctrl = t.read32(KC705_ORX_CTRL);
    const bool running = ctrl & KC705_ORX_CTRL_ENABLE_MASK;
    if (running) t.write32(KC705_ORX_CTRL, 0); // stop; the data path is flushed by the restart below
    try {
        rpc().orxSelect(input, timeoutS);
    } catch (const std::exception &e) {
        throw std::runtime_error(std::string("ORX_SELECT failed: ") + e.what() +
                                 (running ? ". The stream was stopped and NOT restarted." : ""));
    }
    std::string note = cur.second ? "switched without re-init" : "radio was re-initialised (RF and JESD dropped)";
    if (running) {
        t.write32(KC705_ORX_CTRL, ctrl & (KC705_ORX_CTRL_ENABLE_MASK | KC705_ORX_CTRL_TIMED_MASK));
        note += "; the stream was stopped and restarted (new epoch, data before and after the switch are not continuous)";
    }
    return note;
}

std::pair<uint32_t, uint32_t> DeviceApi::txAttenMode(uint32_t m, uint32_t s, bool set)
{
    requireFw(FW_ATTEN_MODE, "TX_ATTEN_MODE");
    const auto r = call(op::TX_ATTEN_MODE, {m, s, set ? 1u : 0u});
    return {w(r, 0), w(r, 1)};
}
uint32_t DeviceApi::dacFullScale(uint32_t c, bool set) { requireFw(FW_DAC_FULL_SCALE, "DAC_FULL_SCALE"); return w(call(op::DAC_FULL_SCALE, {c, set ? 1u : 0u}), 0); }
uint32_t DeviceApi::calAbort() { requireFw(FW_CAL_ABORT, "CAL_ABORT"); return w(call(op::CAL_ABORT), 0); }
void DeviceApi::extLolReset(uint32_t c) { requireFw(FW_EXT_LOL_RESET, "EXT_LOL_RESET"); call(op::EXT_LOL_RESET, {c}); }
uint32_t DeviceApi::trackBatch(uint32_t b, bool set) { requireFw(FW_TRACK_BATCH, "TRACK_BATCH"); return w(call(op::TRACK_BATCH, {b, set ? 1u : 0u}), 0); }
void DeviceApi::dcOffsetSet(uint32_t c, uint32_t m) { requireFw(FW_DC_OFFSET, "DC_OFFSET_SET"); call(op::DC_OFFSET_SET, {c, m}); }
uint32_t DeviceApi::dcOffsetGet(uint32_t c) { requireFw(FW_DC_OFFSET, "DC_OFFSET_GET"); return w(call(op::DC_OFFSET_GET, {c}), 0); }
void DeviceApi::paProtSet(const std::vector<uint32_t> &c) { requireFw(FW_PA_MEASURE, "PA_PROT_SET"); call(op::PA_PROT_SET, c); }
std::vector<uint32_t> DeviceApi::txSamplePower() { requireFw(FW_TX_POWER, "TX_SAMPLE_POWER"); return call(op::TX_SAMPLE_POWER).words; }
std::vector<uint32_t> DeviceApi::paProtGet() { requireFw(FW_PA_MEASURE, "PA_PROT_GET"); return call(op::PA_PROT_GET).words; }
std::vector<uint32_t> DeviceApi::profileDetail(const std::string &name)
{
    std::vector<uint32_t> a;
    kc705::RpcClient::putStr(a, name);
    return call(op::PROFILE_DETAIL, a).words; // no own feature bit in the contract: per-call fallback only
}
void DeviceApi::txNco(bool en, int32_t a, int32_t b)
{
    requireFw(FW_TX_NCO, "TX_NCO");
    call(op::TX_NCO, {en ? 1u : 0u, uint32_t(a), uint32_t(b)});
}
void DeviceApi::framerTest(uint32_t p, bool en) { requireFw(FW_FRAMER_TEST, "FRAMER_TEST"); call(op::FRAMER_TEST, {p, en ? 1u : 0u}); }
uint32_t DeviceApi::txSrc(uint32_t c, uint32_t s) { requireFw(FW_TX_DDS, "TX_SRC"); return w(call(op::TX_SRC, {c, s}), 0); }
void DeviceApi::txDds(uint32_t c, uint32_t tone, uint64_t hz, int32_t mdbfs, uint32_t mdeg, bool en)
{
    requireFw(FW_TX_DDS, "TX_DDS");
    call(op::TX_DDS, {c, tone, uint32_t(hz), uint32_t(hz >> 32), uint32_t(mdbfs), mdeg, en ? 1u : 0u});
}

uint32_t DeviceApi::rxEnable(uint32_t m) { requireFw(FW_RX_API, "RX_ENABLE"); return w(call(op::RX_ENABLE, {m}), 0); }
void DeviceApi::setRxGain(uint32_t c, uint32_t i) { requireFw(FW_RX_API, "SET_RX_GAIN"); call(op::SET_RX_GAIN, {c, i}); }
std::pair<uint32_t, int32_t> DeviceApi::getRxGain(uint32_t c)
{
    requireFw(FW_RX_API, "GET_RX_GAIN");
    const auto r = call(op::GET_RX_GAIN, {c});
    return {w(r, 0), int32_t(w(r, 1))};
}
uint32_t DeviceApi::rxGainMode(uint32_t m, bool set) { requireFw(FW_RX_API, "RX_GAIN_MODE"); return w(call(op::RX_GAIN_MODE, {m, set ? 1u : 0u}), 0); }
std::vector<uint32_t> DeviceApi::agcCfg(const std::vector<uint32_t> &words, bool set)
{
    requireFw(FW_RX_API, "AGC_CFG");
    auto a = words;
    a.push_back(set ? 1u : 0u);
    return call(op::AGC_CFG, a).words;
}
int32_t DeviceApi::rxDecPowerMdbfs(uint32_t c) { requireFw(FW_RX_API, "RX_DEC_POWER"); return int32_t(w(call(op::RX_DEC_POWER, {c}), 0)); }
uint32_t DeviceApi::rxHd2(uint32_t e) { requireFw(FW_RX_API, "RX_HD2_CFG"); return w(call(op::RX_HD2_CFG, {e}), 0); }
uint32_t DeviceApi::rxDigDc(uint32_t m) { requireFw(FW_RX_API, "RX_DIG_DC"); return w(call(op::RX_DIG_DC, {m}), 0); }
uint32_t DeviceApi::framerAStatus() { requireFw(FW_RX_API, "FRAMER_A_STATUS"); return w(call(op::FRAMER_A_STATUS), 0); }

Ad9528Status DeviceApi::ad9528Status()
{
    requireFw(FW_AD9528_RPC, "AD9528_STATUS");
    const auto r = call(op::AD9528_STATUS);
    return {w(r, 0), w(r, 1), w(r, 2), w(r, 3), w(r, 4)};
}
std::vector<uint8_t> DeviceApi::ad9528RegRead(uint32_t a, uint32_t n)
{
    requireFw(FW_AD9528_RPC, "AD9528_REG_READ");
    return unpackBytes(call(op::AD9528_REG_READ, {a, n}).words);
}
uint32_t DeviceApi::ad9528Stage(uint32_t opc, const std::vector<uint32_t> &pairs)
{
    requireFw(FW_AD9528_RPC, "AD9528_STAGE");
    std::vector<uint32_t> a{opc, uint32_t(pairs.size())};
    a.insert(a.end(), pairs.begin(), pairs.end());
    return w(call(op::AD9528_STAGE, a), 0);
}
void DeviceApi::ad9528Apply(uint32_t flags, double t, const std::function<void(uint32_t)> &progress)
{
    requireFw(FW_AD9528_RPC, "AD9528_APPLY");
    callJob(op::AD9528_APPLY, {flags}, t, progress);
}
void DeviceApi::ad9528Sysref(uint32_t m, uint32_t n) { requireFw(FW_AD9528_RPC, "AD9528_SYSREF"); call(op::AD9528_SYSREF, {m, n}); }
std::vector<uint8_t> DeviceApi::spiRead(uint32_t dev, uint32_t a, uint32_t n)
{
    requireFw(FW_SPI_RAW, "SPI_READ");
    return unpackBytes(call(op::SPI_READ, {dev, a, n}).words);
}
void DeviceApi::spiWrite(uint32_t dev, uint32_t a, uint32_t v) { requireFw(FW_SPI_RAW, "SPI_WRITE"); call(op::SPI_WRITE, {dev, a, v}); }
std::vector<uint8_t> DeviceApi::i2cRead(uint32_t bus, uint32_t mux, uint32_t a7, int ptr, uint32_t rlen)
{
    requireFw(FW_I2C, "I2C_XFER");
    return unpackBytes(call(op::I2C_XFER, {bus, mux, a7, ptr >= 0 ? 1u : 0u, uint32_t(ptr < 0 ? 0 : ptr), rlen}).words);
}
std::vector<bool> DeviceApi::i2cScan(uint32_t bus, uint32_t mux)
{
    requireFw(FW_I2C, "I2C_SCAN");
    const auto r = call(op::I2C_SCAN, {bus, mux});
    std::vector<bool> v(128);
    for (int a = 0; a < 128; a++) v[a] = (w(r, a / 32) >> (a % 32)) & 1;
    return v;
}
std::vector<uint8_t> DeviceApi::eepromRead(uint32_t tgt, uint32_t off, uint32_t len)
{
    requireFw(FW_I2C, "EEPROM_READ");
    return unpackBytes(call(op::EEPROM_READ, {tgt, off, len}).words);
}
std::vector<PmbusRail> DeviceApi::pmbusRails()
{
    requireFw(FW_PMBUS, "PMBUS_RAILS");
    const auto r = call(op::PMBUS_RAILS);
    std::vector<PmbusRail> v;
    const uint32_t n = w(r, 0);
    for (uint32_t i = 0; i < n; i++) {
        const size_t b = 1 + i * 11;
        v.push_back({w(r, b), w(r, b + 1), w(r, b + 2), kc705::RpcClient::getStr(r.words, b + 3)});
    }
    return v;
}
std::vector<uint32_t> DeviceApi::telemetry() { requireFw(FW_AUXADC, "TELEMETRY"); return call(op::TELEMETRY).words; }
std::pair<uint32_t, int32_t> DeviceApi::auxadcRead(uint32_t c, uint32_t s)
{
    requireFw(FW_AUXADC, "AUXADC_READ");
    const auto r = call(op::AUXADC_READ, {c, s});
    return {w(r, 0), int32_t(w(r, 1))};
}

void DeviceApi::cfgSetRate(double bps)
{
    requireRtl(RTL_CFG_CHAN, "CFG channel");
    const uint32_t q = rateQ(bps, f_.pktClkHz);
    if (q) d_.transport().write32(cfg::RATE_Q, q); // contract: host must not write 0
}
double DeviceApi::cfgRateBps()
{
    requireRtl(RTL_CFG_CHAN, "CFG channel");
    return rateQToBps(d_.transport().read32(cfg::RATE_Q), f_.pktClkHz);
}
uint32_t DeviceApi::cfgStatus() { requireRtl(RTL_CFG_CHAN, "CFG channel"); return d_.transport().read32(cfg::STATUS); }
double DeviceApi::cfgThroughputBps() { requireRtl(RTL_CFG_CHAN, "CFG channel"); return d_.transport().read32(cfg::THRU_BPS); }
uint32_t DeviceApi::e1gStatus() { requireRtl(RTL_ETH1G, "E1G"); return d_.transport().read32(e1g::STATUS); }

} // namespace tcfg
