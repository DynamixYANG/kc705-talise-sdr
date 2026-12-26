// SPDX-License-Identifier: MIT
#include "Ad9528Regs.hpp"

#include <cstdio>

namespace tcfg {
namespace {

struct Reg {
    uint16_t addr;
    unsigned bytes;
    const char *name;
};
const Reg REFA_DIV{0x100, 2, "PLL1 REFA div"}, REFB_DIV{0x102, 2, "PLL1 REFB div"}, N1_DIV{0x104, 2, "PLL1 N1"},
    CP1{0x106, 2, "PLL1 CP"}, PLL1_CTRL{0x108, 3, "PLL1 ctrl"}, CP2{0x200, 1, "PLL2 CP"}, FB_AB{0x201, 1, "PLL2 feedback A/B"},
    PLL2_CTRL{0x202, 1, "PLL2 ctrl"}, M1_DIV{0x204, 1, "PLL2 M1"}, R1_DIV{0x207, 1, "PLL2 R1"}, N2_DIV{0x208, 1, "PLL2 N2"},
    SYSREF_K{0x400, 2, "SYSREF K"}, SYSREF_CTRL{0x402, 2, "SYSREF ctrl"}, CH_PD{0x501, 2, "channel PD"};
Reg chanReg(unsigned ch) { return {uint16_t(0x300 + 3 * ch), 3, "OUT"}; }

bool has(const Ad9528Image &img, const Reg &r)
{
    for (unsigned i = 0; i < r.bytes; i++)
        if (!img.count(uint16_t(r.addr + i))) return false;
    return true;
}
uint32_t get(const Ad9528Image &img, const Reg &r)
{
    uint32_t v = 0;
    for (unsigned i = 0; i < r.bytes; i++) {
        auto it = img.find(uint16_t(r.addr + i));
        if (it != img.end()) v |= uint32_t(it->second) << (8 * i);
    }
    return v;
}
void put(Ad9528Image &img, const Reg &r, uint32_t v)
{
    for (unsigned i = 0; i < r.bytes; i++) img[uint16_t(r.addr + i)] = uint8_t(v >> (8 * i));
}
uint32_t setField(uint32_t v, unsigned shift, unsigned width, uint32_t f)
{
    const uint32_t m = ((1u << width) - 1u) << shift;
    return (v & ~m) | ((f << shift) & m);
}
uint32_t field(uint32_t v, unsigned shift, unsigned width) { return (v >> shift) & ((1u << width) - 1u); }

constexpr uint32_t REFA_RCV_EN = 1u << 3, REFB_RCV_EN = 1u << 4, REFA_DIFF = 1u << 5, DOUBLER = 1u << 5;

} // namespace

const std::vector<Ad9528Range> &ad9528ReadRanges()
{
    static const std::vector<Ad9528Range> r{{0x000, 0x10}, {0x100, 0x0B}, {0x200, 0x09}, {0x300, 0x30}, {0x400, 0x04}, {0x500, 0x0A}};
    return r;
}

Ad9528Cfg ad9528Decode(const Ad9528Image &img, const Ad9528Cfg &base)
{
    Ad9528Cfg c = base;
    if (has(img, REFA_DIV)) c.refaDiv = field(get(img, REFA_DIV), 0, 10);
    if (has(img, REFB_DIV)) c.refbDiv = field(get(img, REFB_DIV), 0, 10);
    if (has(img, N1_DIV)) c.n1 = field(get(img, N1_DIV), 0, 10);
    if (has(img, CP1)) c.cp1Ua = field(get(img, CP1), 0, 7) * 500 / 1000;
    if (has(img, PLL1_CTRL)) {
        const uint32_t v = get(img, PLL1_CTRL);
        c.refaEn = v & REFA_RCV_EN;
        c.refbEn = v & REFB_RCV_EN;
    }
    if (has(img, CP2)) c.cp2Ua = get(img, CP2) * 3500 / 1000;
    if (has(img, PLL2_CTRL)) c.pll2Doubler = get(img, PLL2_CTRL) & DOUBLER;
    if (has(img, M1_DIV)) c.m1 = field(get(img, M1_DIV), 0, 3);
    if (has(img, R1_DIV)) c.r1 = field(get(img, R1_DIV), 0, 5);
    if (has(img, N2_DIV)) c.n2 = field(get(img, N2_DIV), 0, 8) + 1;
    if (has(img, SYSREF_K)) c.sysrefK = get(img, SYSREF_K);
    if (has(img, SYSREF_CTRL)) {
        c.sysrefMode = field(get(img, SYSREF_CTRL), 12, 2); // no-OS pattern: 0 N-shot, 1 continuous, 2 PRBS, 3 stop
    }
    const bool pd = has(img, CH_PD);
    const uint32_t pdm = pd ? get(img, CH_PD) : 0;
    for (unsigned ch = 0; ch < 14; ch++) {
        const Reg r = chanReg(ch);
        if (!has(img, r)) continue;
        const uint32_t v = get(img, r);
        auto &o = c.out[ch];
        o.src = Ad9528Src(field(v, 5, 3) & 3);
        o.coarsePh = field(v, 8, 6);
        o.drv = Ad9528Drv(field(v, 14, 2) > 2 ? 0 : field(v, 14, 2));
        o.div = field(v, 16, 8) + 1;
        o.fineDelay = field(v, 0, 5);
        if (pd) o.enabled = !((pdm >> ch) & 1);
    }
    return c;
}

std::vector<uint32_t> ad9528Encode(const Ad9528Cfg &c, const Ad9528Image &img, std::vector<std::string> *what)
{
    Ad9528Image n = img;
    auto upd = [&](const Reg &r, uint32_t v) { put(n, r, v); };
    upd(REFA_DIV, setField(get(img, REFA_DIV), 0, 10, c.refaDiv));
    upd(REFB_DIV, setField(get(img, REFB_DIV), 0, 10, c.refbDiv));
    upd(N1_DIV, setField(get(img, N1_DIV), 0, 10, c.n1));
    upd(CP1, setField(get(img, CP1), 0, 7, c.cp1Ua * 1000 / 500));
    uint32_t p1 = get(img, PLL1_CTRL);
    p1 = c.refaEn ? (p1 | REFA_RCV_EN) : (p1 & ~(REFA_RCV_EN | REFA_DIFF));
    p1 = c.refbEn ? (p1 | REFB_RCV_EN) : (p1 & ~REFB_RCV_EN);
    upd(PLL1_CTRL, p1);
    upd(CP2, c.cp2Ua * 1000 / 3500);
    // Feedback N = M1 * N2 = 4 * B + A (no-OS AD9528_PLL2_FB_NDIV), e.g. 30 = 4*7 + 2 (ad9528.c:154-162)
    const unsigned fb = c.m1 * c.n2;
    upd(FB_AB, ((fb % 4) & 0x3) << 6 | ((fb / 4) & 0x3F));
    uint32_t p2 = get(img, PLL2_CTRL);
    upd(PLL2_CTRL, c.pll2Doubler ? (p2 | DOUBLER) : (p2 & ~DOUBLER));
    upd(M1_DIV, setField(get(img, M1_DIV), 0, 3, c.m1));
    upd(R1_DIV, setField(get(img, R1_DIV), 0, 5, c.r1));
    upd(N2_DIV, (c.n2 - 1) & 0xFF);
    upd(SYSREF_K, c.sysrefK & 0xFFFF);
    upd(SYSREF_CTRL, setField(get(img, SYSREF_CTRL), 12, 2, c.sysrefMode & 3u));
    uint32_t pd = get(img, CH_PD);
    for (unsigned ch = 0; ch < 14; ch++) {
        const auto &o = c.out[ch];
        const Reg r = chanReg(ch);
        uint32_t v = get(img, r);
        v = setField(v, 5, 3, uint32_t(o.src));
        v = setField(v, 8, 6, o.coarsePh);
        v = setField(v, 14, 2, uint32_t(o.drv));
        v = setField(v, 16, 8, (o.div - 1) & 0xFF);
        v = setField(v, 0, 5, o.fineDelay);
        upd(r, v);
        pd = o.enabled ? (pd & ~(1u << ch)) : (pd | (1u << ch));
    }
    upd(CH_PD, pd & 0x3FFF);
    std::vector<uint32_t> pairs;
    for (const auto &[a, b] : n) {
        auto it = img.find(a);
        if (it != img.end() && it->second == b) continue;
        pairs.push_back(uint32_t(a) << 8 | b);
        if (what) {
            char buf[96];
            std::snprintf(buf, sizeof buf, "0x%03X: 0x%02X -> 0x%02X", a, it == img.end() ? 0u : unsigned(it->second), unsigned(b));
            what->push_back(buf);
        }
    }
    return pairs;
}

// The register image the firmware leaves after the CLOCKS step: ad9528_setup() (firmware/jesd-bringup/src/ad9528.c:129-205)
// followed by ad9528_sysref_stop() (ad9528.c:262-268, radio_talise.c:234 and the SYSREF_CONT_OFF after the Tx link).
// Fields the planner models are encoded from c; the rest are the constants the firmware writes.
Ad9528Image ad9528ImageFrom(const Ad9528Cfg &c)
{
    Ad9528Image z;
    for (const auto &r : ad9528ReadRanges())
        for (unsigned i = 0; i < r.count; i++) z[uint16_t(r.addr + i)] = 0;
    put(z, CP1, (1u << 12) | (3u << 8));                                           // ad9528.c:144 (CP current set by encode)
    put(z, PLL1_CTRL, (1u << 19) | REFA_DIFF | REFA_RCV_EN | (1u << 1) | 1u);   // ad9528.c:145-150 = 0x8002B
    put(z, PLL2_CTRL, 0x03);                                                       // ad9528.c:157 charge pump normal
    put(z, Reg{0x205, 2, "PLL2 loop filter"}, (7u << 3) | 2u);                    // ad9528.c:161 RPOLE2 900R / RZERO 1850R / CPOLE1 16pF
    put(z, Reg{0x500, 1, "PD_EN"}, 0x10);                                          // ad9528.c:184
    put(z, SYSREF_CTRL, (2u << 14) | (1u << 8));                                   // internal source + REQ (stop pattern set by encode)
    put(z, Reg{0x505, 1, "STAT_MON0"}, 0x01);                                      // ad9528.c:194
    put(z, Reg{0x506, 1, "STAT_MON1"}, 0x07);
    put(z, Reg{0x507, 1, "STAT_PIN_EN"}, (1u << 2) | (1u << 3));
    Ad9528Image img = z;
    for (const auto p : ad9528Encode(c, z)) img[uint16_t(p >> 8)] = uint8_t(p);
    return img;
}

} // namespace tcfg
