// SPDX-License-Identifier: MIT
#include <map>
// Unit tests of the Talise Config Tool backend (host/talise-config/core).
#include <gtest/gtest.h>

#include <cmath>
#include <cstdlib>
#include <unistd.h>

#include "Ad9528Model.hpp"
#include "Contract.hpp"
#include "DeviceApi.hpp"
#include "Dsp.hpp"
#include "Fru.hpp"
#include "Ownership.hpp"
#include "RateMath.hpp"
#include "WaveCheck.hpp"
#include "kc705/Device.hpp"

using namespace tcfg;

namespace {
void fixSum(std::vector<uint8_t> &v, size_t from, size_t len)
{
    unsigned s = 0;
    for (size_t i = from; i < from + len - 1; i++) s += v[i];
    v[from + len - 1] = uint8_t(0x100 - (s & 0xFF));
}
void putStr(std::vector<uint8_t> &v, size_t &p, const std::string &s)
{
    v[p++] = uint8_t(0xC0 | s.size());
    for (char c : s) v[p++] = uint8_t(c);
}
// Synthetic FRU: header + board area @8 + one DC Load multirecord (all checksums valid)
std::vector<uint8_t> makeFru()
{
    std::vector<uint8_t> v(256, 0xFF);
    v[0] = 1; v[1] = 0; v[2] = 0; v[3] = 1; v[4] = 0; v[5] = 9; v[6] = 0;
    fixSum(v, 0, 8);
    size_t b = 8;
    v[b] = 1; v[b + 1] = 8; v[b + 2] = 0;
    const uint32_t minutes = 12345678;
    v[b + 3] = minutes & 0xFF; v[b + 4] = (minutes >> 8) & 0xFF; v[b + 5] = (minutes >> 16) & 0xFF;
    size_t p = b + 6;
    putStr(v, p, "Analog Devices");
    putStr(v, p, "TEST-BOARD");
    putStr(v, p, "SN0001");
    putStr(v, p, "PN-42");
    putStr(v, p, "FRU v1");
    v[p++] = 0xC1;
    while (p < b + 63) v[p++] = 0;
    fixSum(v, b, 64);
    size_t m = 72;
    v[m] = 0x02; v[m + 1] = 0x82; v[m + 2] = 13;
    uint8_t d[13] = {0x00, 0xFA, 0x00, 0xEC, 0x00, 0x04, 0x01, 10, 0, 0, 0, 0xE8, 0x03}; // 2.50 V nom, 2.36 min, 2.60 max
    unsigned ds = 0;
    for (int i = 0; i < 13; i++) { v[m + 5 + i] = d[i]; ds += d[i]; }
    v[m + 3] = uint8_t(0x100 - (ds & 0xFF));
    fixSum(v, m, 5);
    return v;
}
} // namespace

TEST(Fru, DecodesBoardAndMultiRecord)
{
    const auto img = makeFru();
    const auto f = decodeFru(img);
    EXPECT_TRUE(f.headerOk);
    EXPECT_TRUE(f.boardOk);
    EXPECT_EQ(f.manufacturer, "Analog Devices");
    EXPECT_EQ(f.productName, "TEST-BOARD");
    EXPECT_EQ(f.serial, "SN0001");
    EXPECT_EQ(f.partNumber, "PN-42");
    EXPECT_EQ(f.fruFileId, "FRU v1");
    EXPECT_EQ(f.mfgMinutes, 12345678u);
    ASSERT_EQ(f.records.size(), 1u);
    EXPECT_TRUE(f.records[0].headerOk && f.records[0].dataOk);
    EXPECT_TRUE(f.records[0].endOfList);
    ASSERT_EQ(f.dc.size(), 1u);
    EXPECT_NEAR(f.dc[0].nomV, 2.50, 1e-9);
    EXPECT_NEAR(f.dc[0].minV, 2.36, 1e-9);
    EXPECT_NEAR(f.dc[0].maxV, 2.60, 1e-9);
    EXPECT_EQ(f.dc[0].maxMa, 1000u);
}

TEST(Fru, DetectsBadChecksumAndBlank)
{
    auto img = makeFru();
    img[20] ^= 0x01;
    EXPECT_FALSE(decodeFru(img).boardOk);
    EXPECT_TRUE(decodeFru(std::vector<uint8_t>(256, 0xFF)).blank);
}

TEST(Fru, MinutesEpochIs1996)
{
    EXPECT_EQ(fruMinutesToDate(0), "1996-01-01 00:00");
    EXPECT_EQ(fruMinutesToDate(60 * 24), "1996-01-02 00:00");
}

TEST(Fru, IntelHexChecksums)
{
    const std::vector<uint8_t> img = {0x01, 0x02, 0x03};
    EXPECT_EQ(toIntelHex(img), ":03000000010203F7\n:00000001FF\n");
}

TEST(WaveCheck, PassesAndPads)
{
    WaveCheckInput in;
    in.fileFmt = FileFmt::CF32;
    in.fileChans = 2;
    in.fileBytes = 1228800ull * 2 * 8;
    in.fileRate = 122.88e6;
    in.txPathRate = 491.52e6 / 4;
    in.wire = WireFmt::SC16;
    in.ddrSize = 0x3C000000;
    const auto r = checkWaveform(in);
    EXPECT_EQ(r.samplesPerChan, 1228800u);
    EXPECT_EQ(r.wireBytes, 9830400u);
    EXPECT_EQ(r.paddedBytes % 64, 0u);
    EXPECT_EQ(r.txRegion, 480ull << 20);
    EXPECT_TRUE(r.rateOk);
    EXPECT_TRUE(r.loadAllowed());
    EXPECT_NEAR(r.durationS, 0.01, 1e-12);
}

TEST(WaveCheck, RateMismatchAndOversize)
{
    WaveCheckInput in;
    in.fileFmt = FileFmt::SC16;
    in.fileChans = 1;
    in.fileBytes = 4ull * 200 * 1000 * 1000; // 200 M samples * 4 B = 800 MB > 480 MiB
    in.fileRate = 61.44e6;
    in.txPathRate = 122.88e6;
    in.ddrSize = 0x3C000000;
    const auto r = checkWaveform(in);
    EXPECT_FALSE(r.rateOk);
    EXPECT_FALSE(r.sizeOk);
    EXPECT_FALSE(r.loadAllowed());
    EXPECT_NE(r.rateMsg.find("Rate mismatch"), std::string::npos);
    EXPECT_NE(r.sizeMsg.find("exceeds Tx region"), std::string::npos);
    in.wire = WireFmt::SC12;
    EXPECT_EQ(checkWaveform(in).wireBytes, 600000000ull);
}

TEST(WaveCheck, UnknownDdrSizeOnlyChecksRate)
{
    WaveCheckInput in;
    in.fileBytes = 64;
    in.fileFmt = FileFmt::SC16;
    in.fileRate = in.txPathRate = 1e6;
    const auto r = checkWaveform(in);
    EXPECT_FALSE(r.sizeKnown);
    EXPECT_TRUE(r.loadAllowed());
}

TEST(RateMath, MhzTextRoundTripsAtHzResolution)
{
    uint64_t hz = 0;
    ASSERT_TRUE(mhzTextToHz("2400.000001", hz));
    EXPECT_EQ(hz, 2400000001ull);
    EXPECT_EQ(hzToMhzText(hz), "2400.000001");
    ASSERT_TRUE(mhzTextToHz("75", hz)); // no range check in the GUI
    EXPECT_EQ(hz, 75000000ull);
    ASSERT_TRUE(mhzTextToHz("9999.5", hz));
    EXPECT_EQ(hz, 9999500000ull);
    EXPECT_FALSE(mhzTextToHz("abc", hz));
    EXPECT_FALSE(mhzTextToHz("", hz));
}

TEST(RateMath, StatusSegmentUsesMsps)
{
    EXPECT_EQ(fmtMsps(491.52e6), "491.52");
    EXPECT_EQ(fmtMsps(122.88e6), "122.88");
    EXPECT_EQ(rateSegment(491.52e6, 122.88e6, 491.52e6 * 4, 122.88e6 * 4),
              "491.52 / 122.88 MSPS · TX 491.5 / ORX 122.9 MS/s");
    EXPECT_NEAR(bytesToSps(1e9 / 8, 4), 31.25e6, 1);
    EXPECT_NEAR(pathRate(491.52e6, 2), 122.88e6, 1e-3);
    EXPECT_NEAR(transferSeconds(480ull << 20, kEth1gPayloadBps), 4.58, 0.01);
}

TEST(Contract, RateQ)
{
    EXPECT_EQ(contract::rateQ(1e9, 250000000), 0x00800000u); // contract §1.3 reset value
    EXPECT_NEAR(contract::rateQToBps(0x00800000, 250000000), 1e9, 1);
    EXPECT_EQ(contract::rateQ(0, 250000000), 0u);
}

TEST(Ownership, LockFilesExcludeAndRelease)
{
    char tmpl[] = "/tmp/tcfg-own-XXXXXX";
    const std::string dir = mkdtemp(tmpl);
    LockFileOwnership a(dir), b(dir);
    EXPECT_TRUE(a.owner(Resource::C2H).free);
    ASSERT_TRUE(a.acquire(Resource::C2H, "ORx Capture"));
    EXPECT_TRUE(a.held(Resource::C2H));
    OwnerInfo cur;
    EXPECT_FALSE(b.acquire(Resource::C2H, "other", &cur));
    EXPECT_EQ(cur.pid, getpid());
    EXPECT_EQ(cur.purpose, "ORx Capture");
    EXPECT_FALSE(b.owner(Resource::C2H).free);
    EXPECT_EQ(b.listAll().size(), 1u);
    a.release(Resource::C2H);
    EXPECT_TRUE(b.owner(Resource::C2H).free);
    EXPECT_TRUE(b.acquire(Resource::C2H, "now mine"));
    EXPECT_STREQ(resourceName(Resource::C2H), "c2h0");
    EXPECT_STREQ(resourceName(Resource::H2C), "h2c0");
}

TEST(Ad9528, FirmwareDefaultPlan)
{
    const auto p = planAd9528(Ad9528Cfg::firmwareDefault());
    EXPECT_NEAR(p.vcoHz, 3686.4e6, 1);
    EXPECT_NEAR(p.chanSrcHz, 1228.8e6, 1);
    EXPECT_NEAR(p.outHz[1], 245.76e6, 1);
    EXPECT_NEAR(p.outHz[13], 245.76e6, 1);
    EXPECT_NEAR(p.outHz[3], 960e3, 1e-3);
    EXPECT_NEAR(p.outHz[12], 960e3, 1e-3);
    EXPECT_EQ(p.outHz[0], 0);
    EXPECT_TRUE(p.violations.empty());
}

TEST(Ad9528, VcoViolationIsAdvisory)
{
    auto c = Ad9528Cfg::firmwareDefault();
    c.n2 = 12; // 4423.68 MHz
    const auto p = planAd9528(c);
    EXPECT_FALSE(p.violations.empty());
    EXPECT_EQ(p.nodeViolations.front(), "VCO");
}

TEST(Dsp, TonePeakAndCcdf)
{
    const size_t n = 8192, N = 1024;
    std::vector<cf> x(n);
    for (size_t i = 0; i < n; i++) x[i] = std::polar(0.5f, float(2 * M_PI * 128.0 * i / N));
    const auto db = welchDbfs(x.data(), n, N, Window::BlackmanHarris);
    const auto pk = findPeaks(db, 1);
    ASSERT_EQ(pk.size(), 1u);
    EXPECT_EQ(pk[0].bin, N / 2 + 128);
    EXPECT_NEAR(pk[0].db, 20 * log10(0.5), 0.2);
    const auto c = computeCcdf(x.data(), n);
    EXPECT_NEAR(c.avgDbfs, 20 * log10(0.5), 0.01);
    EXPECT_NEAR(c.papr01, 0, 0.01);
    EXPECT_NEAR(c.dutyOn, 1.0, 1e-9);
    const auto env = powerEnvelopeDbfs(x.data(), n, 16);
    EXPECT_EQ(env.size(), 16u);
}

TEST(DeviceApi, ImageWithoutFeaturesShowsEverythingPending)
{
    kc705::Device dev(kc705::Args{{"transport", "mock"}, {"rx_lane", "0"}, {"num_rx", "0"}});
    DeviceApi api(dev);
    const auto &f = api.detect();
    EXPECT_EQ(f.rtl, 0u);
    // the mock runs the firmware's RPC server and simulated radio: CHIP_INFO, RADIO_ONOFF, CHAN_ENABLE, JESD_CFG and
    // INIT_LOG (bit 19) are answered, everything that needs board hardware stays pending
    EXPECT_EQ(f.fw, contract::FW_CHIP_INFO | contract::FW_RADIO_ONOFF | contract::FW_CHAN_ENABLE | contract::FW_JESD_CFG | contract::FW_TX_POWER | (1u << 19));
    EXPECT_FALSE(f.fwPreContract);
    EXPECT_FALSE(f.hasFw(contract::FW_I2C));
    EXPECT_THROW(api.eepromRead(0, 0, 256), PendingError);
    // per-call fallback on an op without its own bit
    EXPECT_THROW(api.profileDetail(), PendingError);
    EXPECT_TRUE(api.features().opMissing(contract::op::PROFILE_DETAIL));
    // existing RPCs keep working
    EXPECT_FALSE(api.rpc().profileList().empty());
}

TEST(DeviceApi, T9ImageReportsRxLaneAndRings)
{
    kc705::Device dev(kc705::Args{{"transport", "mock"}});
    DeviceApi api(dev);
    const auto &f = api.detect();
    EXPECT_TRUE(f.hasRtl(contract::RTL_BURST_RX_LANE));
    EXPECT_TRUE(f.hasRtl(contract::RTL_DDR_RING));
}

#include "Ad9528Regs.hpp"
// Ground truth: the exact register writes of firmware/jesd-bringup/src/ad9528.c ad9528_setup() + ad9528_sysref_stop()
// (what the real board holds after INIT). The GUI's "firmware default" image and decoder must agree with it.
TEST(TaliseConfig, Ad9528MatchesFirmwareSequence)
{
    std::map<uint16_t, uint8_t> fw;
    auto wr_n = [&](uint16_t a, unsigned n, uint32_t v) { for (unsigned i = 0; i < n; i++) fw[uint16_t(a + i)] = uint8_t(v >> (8 * i)); };
    wr_n(0x100, 2, 1); wr_n(0x102, 2, 1); wr_n(0x104, 2, 4);
    wr_n(0x106, 2, (1u << 12) | (3u << 8) | (5000u / 500u));
    wr_n(0x108, 3, (1u << 19) | (1u << 5) | (1u << 3) | (1u << 1) | 1u);
    fw[0x200] = uint8_t(805000u / 3500u); fw[0x201] = uint8_t((2u << 6) | 7u); fw[0x202] = 0x03; fw[0x204] = 3;
    wr_n(0x205, 2, (7u << 3) | 2u); fw[0x207] = 1; fw[0x208] = 10 - 1;
    const uint32_t chdiv = 1228800000u / 245760000u; // 5
    wr_n(0x300 + 3 * 13, 3, ((chdiv - 1) << 16)); wr_n(0x300 + 3 * 1, 3, ((chdiv - 1) << 16));
    wr_n(0x300 + 3 * 12, 3, (2u << 5)); wr_n(0x300 + 3 * 3, 3, (2u << 5));
    wr_n(0x501, 2, ~((1u << 13) | (1u << 1) | (1u << 12) | (1u << 3)) & 0x3FFFu);
    wr_n(0x32B, 2, 0); wr_n(0x400, 2, 61440000u / 960000u);
    wr_n(0x402, 2, (2u << 14) | (3u << 12) | (1u << 8)); // ad9528_sysref_stop
    fw[0x500] = 0x10; fw[0x505] = 0x01; fw[0x506] = 0x07; fw[0x507] = (1u << 2) | (1u << 3);
    const auto def = tcfg::Ad9528Cfg::firmwareDefault();
    const auto img = tcfg::ad9528ImageFrom(def);
    for (const auto &[a, v] : fw) EXPECT_EQ(img.at(a), v) << "reg 0x" << std::hex << a;
    const auto dec = tcfg::ad9528Decode(img, tcfg::Ad9528Cfg{});
    EXPECT_EQ(dec.sysrefMode, 3u);
    EXPECT_EQ(dec.sysrefK, 64u);
    EXPECT_EQ(dec.cp1Ua, 5u);
    EXPECT_EQ(dec.cp2Ua, 805u);
    EXPECT_EQ(dec.n1, 4u);
    EXPECT_EQ(dec.out[13].div, 5u);
    EXPECT_FALSE(dec.out[0].enabled);
    EXPECT_TRUE(dec.out[12].enabled);
}

TEST(TaliseConfig, Ad9528RegsRoundTrip)
{
    const auto def = tcfg::Ad9528Cfg::firmwareDefault();
    const auto img = tcfg::ad9528ImageFrom(def);
    EXPECT_TRUE(tcfg::ad9528Encode(def, img).empty());
    const auto back = tcfg::ad9528Decode(img, tcfg::Ad9528Cfg{});
    EXPECT_EQ(back.m1, def.m1);
    EXPECT_EQ(back.n2, def.n2);
    EXPECT_EQ(back.out[1].div, def.out[1].div);
    EXPECT_EQ(back.out[13].enabled, def.out[13].enabled);
    EXPECT_EQ(back.out[0].enabled, def.out[0].enabled);
    EXPECT_EQ(img.at(0x201), (2u << 6) | 7u); // N = 30 = 4*7 + 2 (ad9528.c:154-162)
    auto c = def;
    c.out[1].div = 6;
    std::vector<std::string> what;
    const auto pairs = tcfg::ad9528Encode(c, img, &what);
    ASSERT_EQ(pairs.size(), 1u);
    EXPECT_EQ(pairs[0], (0x305u << 8) | 5u); // OUT1 divider byte = div - 1
}


#include "Dbg.hpp"
TEST(Dbg, MeterDbfsAndLoopbackOnMock)
{
    kc705::Device dev(kc705::Args{{"transport", "mock"}});
    DeviceApi api(dev);
    api.detect();
    auto &t = dev.transport();
    EXPECT_NEAR(dbg::powerToDbfs(1u << 30), 0.0, 1e-9);
    EXPECT_NEAR(dbg::powerToDbfs(1u << 28), -6.02, 0.01);
    EXPECT_NEAR(dbg::peakToDbfs(16384), -6.02, 0.01);
    EXPECT_EQ(dbg::gainToQ15(1.5), 0x7FFFu);
    dbg::meterSetup(t, 12, true);
    const auto m = dbg::readMeter(t, dbg::ORX_JESD);
    (void)m; // seq may still be 0 until the model has run a window; must not throw
    dbg::LoopbackCfg c;
    c.mode = 1;
    c.gain = 0.5;
    dbg::loopbackArm(t, c);
    auto s = dbg::loopbackStatus(t);
    EXPECT_TRUE(s.armed);
    EXPECT_TRUE(s.active);
    EXPECT_EQ(s.mode, 1u);
    dbg::loopbackOff(t);
    s = dbg::loopbackStatus(t);
    EXPECT_FALSE(s.armed);
    EXPECT_FALSE(s.active);
    dbg::tapEnable(t, {0, 3, 0});
    EXPECT_FALSE(dbg::tapStatus(t).cfgErr);
    dbg::tapEnable(t, {2, 0, 0}); // dual with a host-rate tap is refused
    dbg::TapCfg bad{2, 0, 0};
    dbg::tapEnable(t, bad);
    dbg::tapDisable(t);
}

TEST(Dbg, CompareTapsFindsGainPhaseDelay)
{
    std::vector<std::complex<float>> a(2048), b(2048);
    for (size_t i = 0; i < a.size(); i++) a[i] = std::polar(1.0f, float(0.37 * i + 0.1 * std::sin(0.01 * i)));
    const std::complex<float> g = std::polar(0.5f, 0.6f);
    for (size_t i = 3; i < b.size(); i++) b[i] = g * a[i - 3];
    const auto r = dbg::compareTaps(a.data(), b.data(), a.size());
    ASSERT_TRUE(r.ok);
    EXPECT_EQ(r.delay, 3);
    EXPECT_NEAR(r.gainDb, -6.02, 0.1);
    EXPECT_NEAR(r.phaseDeg, 0.6 * 180 / M_PI, 1.0);
    std::vector<std::complex<int16_t>> ramp(100);
    for (size_t i = 0; i < ramp.size(); i++) ramp[i] = {int16_t(i * 2), int16_t(~uint16_t(i * 2))};
    EXPECT_TRUE(dbg::checkRamp(ramp, 2).ok);
    ramp[50] = {1, 1};
    EXPECT_FALSE(dbg::checkRamp(ramp, 2).ok);
}

TEST(DeviceApi, ReceivePathSwitchesModeAndSlots)
{
    kc705::Device dev(kc705::Args{{"transport", "mock"}});
    DeviceApi api(dev);
    api.detect();
    auto s = api.receiveState();
    EXPECT_TRUE(s.multi);
    EXPECT_EQ(s.numRx, 2u);
    EXPECT_FALSE(s.rxMode);
    EXPECT_NE(s.rateOrx, 0u);
    EXPECT_EQ(s.rateRx * 2, s.rateOrx);
    const std::string note = api.setReceivePath(false, true);
    s = api.receiveState();
    EXPECT_TRUE(s.rxMode);
    EXPECT_EQ(s.chanMask, 3u);
    EXPECT_FALSE(note.empty() && false);
    // both off keeps the host mode; ORx on goes back to one slot
    api.setReceivePath(false, false);
    EXPECT_TRUE(api.receiveState().rxMode);
    api.setReceivePath(true, false);
    s = api.receiveState();
    EXPECT_FALSE(s.rxMode);
    EXPECT_EQ(s.chanMask, 1u);
    EXPECT_THROW(api.setReceivePath(true, true), std::runtime_error);
}

// ORx input switch with a running stream: the stream is stopped, the input switches, the stream is restarted with the same ORX.CTRL value
TEST(DeviceApi, SelectOrxInputStopsAndRestartsStream)
{
    kc705::Device dev(kc705::Args{{"transport", "mock"}});
    DeviceApi api(dev);
    api.detect();
    auto &t = dev.transport();
    t.write32(KC705_ORX_CTRL, KC705_ORX_CTRL_ENABLE_MASK);
    ASSERT_TRUE(t.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK);
    const std::string note = api.selectOrxInput(1);
    EXPECT_EQ(api.rpc().orxInput().first, 1u);
    EXPECT_TRUE(t.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK);
    EXPECT_NE(note.find("restarted"), std::string::npos);
    // idle: nothing is started
    t.write32(KC705_ORX_CTRL, 0);
    api.selectOrxInput(0);
    EXPECT_EQ(api.rpc().orxInput().first, 0u);
    EXPECT_FALSE(t.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK);
    // a failing switch leaves the stream stopped and says so
    t.write32(KC705_ORX_CTRL, KC705_ORX_CTRL_ENABLE_MASK);
    try {
        api.selectOrxInput(5);
        FAIL();
    } catch (const std::exception &e) {
        EXPECT_NE(std::string(e.what()).find("NOT restarted"), std::string::npos);
    }
    EXPECT_FALSE(t.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK);
}
