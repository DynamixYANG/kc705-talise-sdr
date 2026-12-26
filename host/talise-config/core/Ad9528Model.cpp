// SPDX-License-Identifier: MIT
#include "Ad9528Model.hpp"

#include <cstdio>

namespace tcfg {

Ad9528Cfg Ad9528Cfg::firmwareDefault()
{
    Ad9528Cfg c;
    c.sysrefMode = 3; // generator stopped after the Tx link comes up (ad9528_sysref_stop, radio_talise.c:196)
    for (auto &o : c.out) {
        o.use = "";
        o.enabled = false;
    }
    c.out[1] = {"FPGA REF_CLK", true, Ad9528Src::VCO, 5, 0, 0, Ad9528Drv::LVDS};
    c.out[3] = {"FPGA SYSREF", true, Ad9528Src::SYSREF_VCO, 1, 0, 0, Ad9528Drv::LVDS};
    c.out[12] = {"ADRV9008 SYSREF", true, Ad9528Src::SYSREF_VCO, 1, 0, 0, Ad9528Drv::LVDS};
    c.out[13] = {"ADRV9008 DEV_CLK", true, Ad9528Src::VCO, 5, 0, 0, Ad9528Drv::LVDS};
    return c;
}

static void flag(Ad9528Plan &p, const char *node, const std::string &msg)
{
    p.nodeViolations.push_back(node);
    p.violations.push_back(msg);
}

Ad9528Plan planAd9528(const Ad9528Cfg &c)
{
    Ad9528Plan p;
    char b[160];
    if (c.refaEn && c.refaHz > 0 && c.refaDiv) p.pfd1Hz = c.refaHz / c.refaDiv;
    const double pll2In = c.vcxoHz * (c.pll2Doubler ? 2 : 1);
    p.pfd2Hz = c.r1 ? pll2In / c.r1 : 0;
    p.vcoHz = p.pfd2Hz * double(c.m1) * double(c.n2);
    p.chanSrcHz = c.m1 ? p.vcoHz / c.m1 : 0;
    // SYSREF source in the VCO domain = VCO / (2 * N2) (ad9528.h:13-15: 61.44 MHz = 3686.4 / 60)
    p.sysrefSrcHz = c.n2 ? p.chanSrcHz / (2.0 * c.n2) : 0;
    p.sysrefHz = c.sysrefK ? p.sysrefSrcHz / c.sysrefK : 0;
    for (int i = 0; i < 14; i++) {
        const auto &o = c.out[i];
        if (!o.enabled || !o.div) continue;
        double src = 0;
        switch (o.src) {
        case Ad9528Src::VCO: src = p.chanSrcHz; break;
        case Ad9528Src::VCXO: src = c.vcxoHz; break;
        case Ad9528Src::SYSREF_VCO:
        case Ad9528Src::SYSREF_VCXO: src = p.sysrefHz * o.div; break; // SYSREF outputs pass the SYSREF rate
        }
        p.outHz[i] = src / o.div;
        if (p.outHz[i] > 1.25e9) {
            snprintf(b, sizeof b, "OUT%d %.3f MHz > 1250 MHz output limit", i, p.outHz[i] / 1e6);
            char n[8];
            snprintf(n, sizeof n, "OUT%d", i);
            flag(p, n, b), p.nodeViolations.back() = n;
        }
    }
    // Datasheet limits (AD9528 Rev. D): VCO 3450-4025 MHz, PFD2 <= 275 MHz, PFD1 <= 110 MHz, M1 in {3,4,5}
    if (p.vcoHz < 3450e6 || p.vcoHz > 4025e6) {
        snprintf(b, sizeof b, "VCO %.1f MHz outside 3450-4025 MHz", p.vcoHz / 1e6);
        flag(p, "VCO", b);
    }
    if (p.pfd2Hz > 275e6) {
        snprintf(b, sizeof b, "PFD2 %.2f MHz > 275 MHz", p.pfd2Hz / 1e6);
        flag(p, "PFD2", b);
    }
    if (p.pfd1Hz > 110e6) {
        snprintf(b, sizeof b, "PFD1 %.2f MHz > 110 MHz", p.pfd1Hz / 1e6);
        flag(p, "PFD1", b);
    }
    if (c.m1 < 3 || c.m1 > 5) flag(p, "M1", "M1 must be 3, 4 or 5");
    if (c.n2 < 1 || c.n2 > 256) flag(p, "N2", "N2 outside 1-256");
    for (int i = 0; i < 14; i++)
        if (c.out[i].enabled && (c.out[i].div < 1 || c.out[i].div > 256)) {
            snprintf(b, sizeof b, "OUT%d divider outside 1-256", i);
            char n[8];
            snprintf(n, sizeof n, "OUT%d", i);
            flag(p, n, b);
        }
    return p;
}

} // namespace tcfg
