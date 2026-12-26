// SPDX-License-Identifier: MIT
// tcfg-board-test: headless real-board checks of the Talise Config Tool backend (DeviceApi).
// Usage: tcfg-board-test transport=pcie <phase> [phase...]
//   probe    read-only: identity, features, RPC getters, JESD/AD9528/EEPROM/Rx getters
//   restore  readback of the baseline state (TX.CTRL=0, LO 2400 MHz, Tx1 atten 0, Tx2 atten 30)
// Nothing here flashes, initialises or re-configures the radio unless a phase says so explicitly.
#include <cstdio>
#include <cstring>
#include <string>

#include "DeviceApi.hpp"
#include "kc705/Device.hpp"
#include "kc705/Burst.hpp"
#include "kc705/kc705_rpc_ops.h"
#include <cmath>
#include <complex>
#include <thread>
#include "Dsp.hpp"
#include <chrono>

using namespace tcfg;
namespace {
int g_fail = 0;
template <class F> void T(const char *name, F f)
{
    try {
        std::string s = f();
        printf("[ OK ] %-28s %s\n", name, s.c_str());
    } catch (const PendingError &e) {
        printf("[PEND] %-28s %s (%s)\n", name, e.what(), e.rtl ? "RTL" : "FW");
    } catch (const std::exception &e) {
        g_fail++;
        printf("[FAIL] %-28s %s\n", name, describeError(e).c_str());
    }
    fflush(stdout);
}
std::string hx(uint32_t v) { char b[16]; snprintf(b, sizeof b, "0x%08X", v); return b; }
std::string num(double v) { char b[32]; snprintf(b, sizeof b, "%.6g", v); return b; }
std::string bytes(const std::vector<uint8_t> &v, size_t n = 32)
{
    std::string s;
    char b[8];
    for (size_t i = 0; i < v.size() && i < n; i++) { snprintf(b, sizeof b, "%02X ", v[i]); s += b; }
    if (v.size() > n) s += "...";
    return "(" + std::to_string(v.size()) + " B) " + s;
}
} // namespace

int main(int argc, char **argv)
{
    kc705::Args args;
    std::vector<std::string> phases;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq != std::string::npos) args[a.substr(0, eq)] = a.substr(eq + 1);
        else phases.push_back(a);
    }
    if (!args.count("transport")) args["transport"] = "pcie";
    kc705::Device dev(args);
    DeviceApi api(dev);
    auto &t = dev.transport();
    auto &r = dev.rpc();
    auto has = [&](const std::string &p) { for (auto &x : phases) if (x == p) return true; return false; };

    T("detect", [&] {
        const auto &f = api.detect();
        return "caps=" + hx(f.caps) + " rtl=" + hx(f.rtl) + " fw=" + hx(f.fw) + " contract(dev=" + hx(f.contractDevice) +
               " fw=" + hx(f.contractFw) + ") preContractFw=" + std::to_string(f.fwPreContract) + " majorMismatch=" + std::to_string(f.majorMismatch);
    });
    if (has("probe") || has("restore")) {
        T("identity", [&] {
            const auto &i = dev.info();
            return "dev=" + hx(i.deviceId) + " fpga=" + i.fpgaVersionString() + " git=" + hx(i.gitHash) + " build=" + hx(i.buildTime) + " proto=" + hx(i.protoVersion) + " caps=" + hx(i.caps) + " serial=" + i.serial + " via " + i.transport;
        });
        T("SYS.RADIO_STATE/HEARTBEAT", [&] { return hx(t.read32(KC705_SYS_RADIO_STATE)) + " hb=" + hx(t.read32(KC705_SYS_FW_HEARTBEAT)) + " rate=" + std::to_string(t.read32(KC705_SYS_SAMPLE_RATE)); });
        T("TX.CTRL/STATUS/CHAN", [&] { return "ctrl=" + hx(t.read32(KC705_TX_CTRL)) + " status=" + hx(t.read32(KC705_TX_STATUS)) + " chan=" + hx(t.read32(KC705_TX_CHAN_MASK)) + " interp=" + hx(t.read32(KC705_TX_INTERP)) + " uf=" + std::to_string(t.read32(KC705_TX_UNDERFLOWS)); });
        T("ORX.CTRL/STATUS/SRC", [&] { return "ctrl=" + hx(t.read32(KC705_ORX_CTRL)) + " status=" + hx(t.read32(KC705_ORX_STATUS)) + " src=" + hx(t.read32(KC705_ORX_SRC)) + " decim=" + hx(t.read32(KC705_ORX_DECIM)) + " ovf=" + std::to_string(t.read32(KC705_ORX_OVERFLOWS)); });
        T("RPC status()", [&] { auto s = r.status(); return "step=" + std::to_string(s.step) + " ready=" + std::to_string(s.ready) + " errStep=" + std::to_string(s.errStep) + " errCode=" + hx(s.errCode) + " loLocked=" + hx(s.loLockedMask) + " jesd=" + hx(s.jesdFlags) + " temp=" + num(s.tempMdegc / 1000.0) + " C"; });
        T("RPC version()", [&] { auto v = r.version(); std::string s; for (auto x : v) s += hx(x) + " "; return s; });
        T("LO0 (Tx) / LO1 (ORx?)", [&] { return std::to_string(r.getLo(0)) + " Hz / " + std::to_string(r.getLo(1)) + " Hz"; });
        T("Tx atten ch0/ch1 (mdB)", [&] { return std::to_string(r.getTxAtten(0)) + " / " + std::to_string(r.getTxAtten(1)); });
        T("ORx gain ch0", [&] { auto g = r.getOrxGain(0); return "index=" + std::to_string(g.first) + " " + std::to_string(g.second) + " mdB"; });
        T("ORx input", [&] { auto o = r.orxInput(); return "input=" + std::to_string(o.first) + " switchWithoutReinit=" + std::to_string(o.second); });
        T("track cal mask", [&] { return hx(r.trackCalGet()); });
        T("GET_RANGES", [&] { auto g = r.ranges(); return "txAtten " + std::to_string(g.txAttenMinMdb) + ".." + std::to_string(g.txAttenMaxMdb) + " step " + std::to_string(g.txAttenStepMdb) + " | orxIdx " + std::to_string(g.orxIndexMin) + ".." + std::to_string(g.orxIndexMax) + " | LO " + std::to_string(g.loMinHz) + ".." + std::to_string(g.loMaxHz); });
        T("profile / use case", [&] { auto p = r.profileInfo(); auto u = r.useCaseInfo(); return "profile=" + p.name + " useCase=" + u.name; });
        T("temperature (mdegC)", [&] { return std::to_string(r.temperatureMdegc()); });
    }
    if (has("probe")) {
        T("CHIP_INFO", [&] { auto c = api.chipInfo(); return "product=" + hx(c.productId) + " rev=" + hx(c.deviceRev) + " api=" + hx(c.apiVersion) + " arm=" + hx(c.armVersion) + " flags=" + hx(c.flags); });
        T("CHAN_ENABLE_GET", [&] { auto c = api.chanEnableGet(); return "rx=" + hx(c.rx) + " tx=" + hx(c.tx) + " orx=" + hx(c.orx); });
        T("JESD_CFG", [&] { auto j = api.jesdCfg(); return "tx L" + std::to_string(j.txL) + " M" + std::to_string(j.txM) + " F" + std::to_string(j.txF) + " K" + std::to_string(j.txK) + " | orx L" + std::to_string(j.orxL) + " M" + std::to_string(j.orxM) + " F" + std::to_string(j.orxF) + " K" + std::to_string(j.orxK) + " lane " + std::to_string(j.laneRateKhz) + " kHz"; });
        T("MCS_STATUS", [&] { std::string s; for (auto x : api.mcsStatus()) s += hx(x) + " "; return s; });
        T("AD9528_STATUS", [&] { auto a = api.ad9528Status(); return "r508=" + hx(a.reg508) + " r509=" + hx(a.reg509) + " flags=" + hx(a.flags) + " vcxo=" + std::to_string(a.vcxoHz) + " vco=" + std::to_string(a.vcoHz) + " pll1=" + std::to_string(a.pll1Ld()) + " pll2=" + std::to_string(a.pll2Ld()); });
        T("AD9528_REG_READ 0x100+16", [&] { return bytes(api.ad9528RegRead(0x100, 16)); });
        T("SPI_READ Talise 0x0..4", [&] { return bytes(api.spiRead(0, 0, 4)); });
        T("I2C_SCAN bus0", [&] { auto v = api.i2cScan(0, 0); std::string s; for (int a = 0; a < 128; a++) if (v[a]) s += hx(a) + " "; return s; });
        T("EEPROM_READ tgt0 0..64", [&] { return bytes(api.eepromRead(0, 0, 64), 64); });
        T("PMBUS_RAILS", [&] { auto v = api.pmbusRails(); return std::to_string(v.size()) + " rails"; });
        T("TELEMETRY", [&] { return std::to_string(api.telemetry().size()) + " words"; });
        T("Rx getRxGain(0)", [&] { auto g = api.getRxGain(0); return "index=" + std::to_string(g.first) + " " + std::to_string(g.second) + " mdB"; });
        T("Rx rxGainMode get", [&] { return std::to_string(api.rxGainMode(0, false)); });
        T("Rx rxDecPower(0)", [&] { return std::to_string(api.rxDecPowerMdbfs(0)) + " mdBFS"; });
        T("Rx framerAStatus", [&] { return hx(api.framerAStatus()); });
        T("DAC full scale get", [&] { return std::to_string(api.dacFullScale(0, false)); });
        T("PA prot get", [&] { std::string s; for (auto x : api.paProtGet()) s += hx(x) + " "; return s; });
        T("PANEL.ERRORS", [&] { return hx(t.read32(KC705_PANEL_ERRORS)); });
        T("BURST.STATUS/DDR_SIZE", [&] { return hx(t.read32(KC705_BURST_STATUS)) + " ddr=" + std::to_string(t.read32(KC705_BURST_DDR_SIZE)); });
    }
    if (has("restore")) {
        T("restore check", [&] {
            const bool ok = t.read32(KC705_TX_CTRL) == 0 && r.getLo(0) == 2400000000ull && r.getTxAtten(0) == 0 && r.getTxAtten(1) == 30000;
            if (!ok) g_fail++;
            return std::string(ok ? "BASELINE OK" : "BASELINE MISMATCH");
        });
    }
    for (auto &p : phases) { // dump:0xBASE:N  read-only register dump
        if (p.rfind("dump:", 0) != 0) continue;
        unsigned base = 0, n = 0;
        sscanf(p.c_str(), "dump:%x:%u", &base, &n);
        for (unsigned i = 0; i < n; i++) printf("  [%08X] = %08X\n", base + 4 * i, t.read32(base + 4 * i));
    }
    if (has("rawops")) { // contract getters sent raw (bypassing feature detection) to see what the real firmware answers
        struct Op { const char *n; uint16_t op; std::vector<uint32_t> a; };
        const Op ops[] = {{"CAPS_GET", contract::op::CAPS_GET, {}}, {"CHIP_INFO", contract::op::CHIP_INFO, {}},
                          {"CHAN_ENABLE_GET", contract::op::CHAN_ENABLE_GET, {}}, {"JESD_CFG", contract::op::JESD_CFG, {}},
                          {"MCS_STATUS", contract::op::MCS_STATUS, {}}, {"ORX_LO_SRC_GET", contract::op::ORX_LO_SRC_GET, {}},
                          {"AD9528_STATUS", contract::op::AD9528_STATUS, {}}, {"AD9528_REG_READ", contract::op::AD9528_REG_READ, {0x100, 1}},
                          {"SPI_READ", contract::op::SPI_READ, {0, 0, 1}}, {"I2C_SCAN", contract::op::I2C_SCAN, {0, 0}},
                          {"EEPROM_READ", contract::op::EEPROM_READ, {0, 0, 16}}, {"PMBUS_RAILS", contract::op::PMBUS_RAILS, {}},
                          {"TELEMETRY", contract::op::TELEMETRY, {}}, {"GET_RX_GAIN", contract::op::GET_RX_GAIN, {0}},
                          {"RX_DEC_POWER", contract::op::RX_DEC_POWER, {0}}, {"FRAMER_A_STATUS", contract::op::FRAMER_A_STATUS, {}},
                          {"DAC_FULL_SCALE", contract::op::DAC_FULL_SCALE, {0, 0}}, {"PA_PROT_GET", contract::op::PA_PROT_GET, {}},
                          {"PROFILE_DETAIL", contract::op::PROFILE_DETAIL, {}}, {"INIT_LOG", contract::op::INIT_LOG, {0}}};
        for (const auto &o : ops) {
            try {
                auto rep = r.call(o.op, o.a);
                std::string w;
                for (size_t i = 0; i < rep.words.size() && i < 8; i++) w += hx(rep.words[i]) + " ";
                printf("[ OK ] raw %-18s 0x%04X status=%u words: %s\n", o.n, o.op, rep.status, w.c_str());
            } catch (const kc705::RpcError &e) {
                printf("[ -- ] raw %-18s 0x%04X -> %s (status %u)\n", o.n, o.op, kc705::rpcStatusName(e.status).c_str(), e.status);
            } catch (const std::exception &e) { g_fail++; printf("[FAIL] raw %-18s %s\n", o.n, e.what()); }
            fflush(stdout);
        }
    }
    if (has("cal")) { // existing (legacy) readouts the Calibration / JESD pages use
        auto dumpOp = [&](const char *n, uint16_t op, std::vector<uint32_t> a = {}) {
            T(n, [&] {
                auto rep = r.call(op, a);
                std::string w;
                for (size_t i = 0; i < rep.words.size() && i < 16; i++) w += hx(rep.words[i]) + " ";
                return "(" + std::to_string(rep.words.size()) + " w) " + w;
            });
        };
        dumpOp("CAL_STATUS", KC705_OP_CAL_STATUS);
        dumpOp("CAL_INIT_MASK_GET", KC705_OP_CAL_INIT_MASK_GET);
        dumpOp("TRACK_CAL_GET", KC705_OP_TRACK_CAL_GET);
        dumpOp("TRACK_CAL_STATUS(bit2)", KC705_OP_TRACK_CAL_STATUS, {4});
        dumpOp("JESD_STATUS", KC705_OP_JESD_STATUS);
        dumpOp("CLK_STATUS", KC705_OP_CLK_STATUS);
        dumpOp("LO_LOCKED", KC705_OP_LO_LOCKED);
        dumpOp("TEMPERATURE", KC705_OP_TEMPERATURE);
        T("USE_CASE_LIST", [&] { std::string s; for (auto &x : r.useCaseList()) s += x + " "; return s; });
        T("PROFILE_LIST", [&] { std::string s; for (auto &x : r.profileList()) s += x + " "; return s; });
    }
    if (has("bist")) { // BIST L0: every block's ID register
        struct B { const char *n; uint32_t addr, exp; };
        const B bl[] = {{"SYS", KC705_SYS_BLOCK_ID, KC705_SYS_BLOCK_ID_VALUE}, {"XPORT", KC705_XPORT_BLOCK_ID, KC705_XPORT_BLOCK_ID_VALUE},
                        {"TIME", KC705_TIME_BLOCK_ID, KC705_TIME_BLOCK_ID_VALUE}, {"TX", KC705_TX_BLOCK_ID, KC705_TX_BLOCK_ID_VALUE},
                        {"ORX", KC705_ORX_BLOCK_ID, KC705_ORX_BLOCK_ID_VALUE}, {"BURST", KC705_BURST_BLOCK_ID, KC705_BURST_BLOCK_ID_VALUE}};
        for (const auto &b : bl) T((std::string("L0 block ID ") + b.n).c_str(), [&] {
            const uint32_t v = t.read32(b.addr);
            if (v != b.exp) throw std::runtime_error("got " + hx(v) + " expected " + hx(b.exp));
            return hx(v) + " == expected";
        });
    }
    if (has("burst-abort")) { // one plain abort of an idle-but-ARMED burst engine (what the GUI Abort button does)
        T("BURST status before", [&] { return hx(t.read32(KC705_BURST_STATUS)); });
        T("BurstManager::abort()", [&] { kc705::BurstManager(t).abort(); return std::string("sent"); });
        std::this_thread::sleep_for(std::chrono::milliseconds(500));
        T("BURST status after", [&] { return hx(t.read32(KC705_BURST_STATUS)) + " ctrl=" + hx(t.read32(KC705_BURST_CTRL)); });
    }
    if (has("mutate")) { // small, reversible writes (Tx stays disabled; attenuation is only ever raised; LO moved 10 MHz and back)
        auto lock = [&] { return r.status().loLockedMask; };
        T("Tx2 atten 30.0 -> 30.5", [&] { r.setTxAtten(1, 30500); return std::to_string(r.getTxAtten(1)); });
        T("Tx2 atten -> 30.0", [&] { r.setTxAtten(1, 30000); return std::to_string(r.getTxAtten(1)); });
        T("Tx1 atten 0 -> 1.0 dB", [&] { r.setTxAtten(0, 1000); return std::to_string(r.getTxAtten(0)); });
        T("Tx1 atten -> 0", [&] { r.setTxAtten(0, 0); return std::to_string(r.getTxAtten(0)); });
        T("ORx gain idx 255 -> 250", [&] { r.setOrxGainIndex(0, 250); auto g = r.getOrxGain(0); return std::to_string(g.first) + " / " + std::to_string(g.second) + " mdB"; });
        T("ORx gain idx -> 255", [&] { r.setOrxGainIndex(0, 255); auto g = r.getOrxGain(0); return std::to_string(g.first) + " / " + std::to_string(g.second) + " mdB"; });
        T("LO 2400 -> 2410 MHz", [&] { r.setLo(0, 2410000000ull); std::this_thread::sleep_for(std::chrono::milliseconds(300)); return std::to_string(r.getLo(0)) + " lock=" + hx(lock()); });
        T("LO -> 2400 MHz", [&] { r.setLo(0, 2400000000ull); std::this_thread::sleep_for(std::chrono::milliseconds(300)); return std::to_string(r.getLo(0)) + " lock=" + hx(lock()); });
    }
    if (has("capture")) { // two single burst captures (capture only, NO Tx playback), sequential, DDR3 ownership assumed free
        kc705::BurstManager bm(t);
        auto grab = [&](size_t n, std::vector<std::complex<int16_t>> &out) {
            kc705::BurstArm a;
            a.play = false; a.capture = true; a.immediate = true; a.captureTimes = n; a.captureChans = {0};
            bm.arm(a);
            if (!bm.waitDone(5.0)) throw std::runtime_error("capture timeout, BURST.STATUS=" + hx(t.read32(KC705_BURST_STATUS)));
            out.assign(n, {});
            void *b[1] = {out.data()};
            uint64_t first = 0;
            const auto t0 = std::chrono::steady_clock::now();
            const size_t got = bm.readback(kc705::HostFormat::CS16, b, n, first, 10.0);
            const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            out.resize(got);
            printf("       readback %zu samples in %.1f ms (%.1f MS/s)\n", got, dt * 1e3, got / dt / 1e6);
        };
        T("L1 ORX.SRC=ramp capture", [&] {
            const uint32_t old = t.read32(KC705_ORX_SRC);
            std::vector<std::complex<int16_t>> v;
            std::string err;
            t.write32(KC705_ORX_SRC, 1);
            try { grab(4096, v); } catch (const std::exception &e) { err = e.what(); }
            t.write32(KC705_ORX_SRC, old);
            if (!err.empty()) throw std::runtime_error(err);
            size_t steps = 0;
            for (size_t i = 1; i < v.size(); i++) { const int d = int16_t(v[i].real() - v[i - 1].real()); if (d == 1 || d == -1) steps++; }
            if (!(v.size() > 1 && steps + 8 >= v.size() - 1)) throw std::runtime_error("ramp not continuous: " + std::to_string(steps) + "/" + std::to_string(v.size()) + " steps; first " + std::to_string(v[0].real()) + "," + std::to_string(v[1].real()));
            return std::to_string(v.size()) + " samples, " + std::to_string(steps) + " unit steps; ORX.SRC restored to " + hx(t.read32(KC705_ORX_SRC));
        });
        T("ORx capture 16384 (JESD src)", [&] {
            std::vector<std::complex<int16_t>> v;
            grab(16384, v);
            std::vector<tcfg::cf> x(v.size());
            double pw = 0; int16_t mx = 0;
            for (size_t i = 0; i < v.size(); i++) { x[i] = {v[i].real() / 32768.f, v[i].imag() / 32768.f}; pw += std::norm(x[i]); mx = std::max<int16_t>(mx, std::max(std::abs(v[i].real()), std::abs(v[i].imag()))); }
            auto sp = tcfg::welchDbfs(x.data(), x.size(), 4096, tcfg::Window::BlackmanHarris, 0.5, 0);
            auto pk = tcfg::findPeaks(sp, 3);
            const double fs = double(t.read32(KC705_SYS_SAMPLE_RATE));
            std::string s = "mean power " + num(10 * std::log10(pw / v.size() + 1e-30)) + " dBFS, max |x| " + std::to_string(mx) + " | peaks:";
            for (auto &p : pk) s += " " + num((double(p.bin) / sp.size() - 0.5) * fs / 1e6) + " MHz @ " + num(p.db) + " dBFS;";
            return s;
        });
        T("BURST status after", [&] { return hx(t.read32(KC705_BURST_STATUS)) + " ORX.OVF=" + std::to_string(t.read32(KC705_ORX_OVERFLOWS)); });
    }
    printf("failures: %d\n", g_fail);
    return g_fail ? 1 : 0;
}
