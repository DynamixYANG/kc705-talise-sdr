// SPDX-License-Identifier: MIT
// tcfg-capture-check: DDR3 capture + readback through libkc705 on the real board, internal ramp source.
// Usage: tcfg-capture-check [transport=pcie ...]. Changes ORX.SRC / DECIM and restores them; touches no radio setting.
#include <chrono>
#include <cstdio>
#include <string>
#include <vector>

#include "kc705/Burst.hpp"
#include "kc705/Device.hpp"

int main(int argc, char **argv)
{
    kc705::Args args;
    for (int i = 1; i < argc; i++) {
        const std::string a = argv[i];
        const auto eq = a.find('=');
        if (eq != std::string::npos) args[a.substr(0, eq)] = a.substr(eq + 1);
    }
    if (!args.count("transport")) args["transport"] = "pcie";
    int fail = 0;
    try {
        kc705::Device dev(args);
        auto &t = dev.transport();
        if (t.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK) throw kc705::Error("ORx stream is running");
        const uint32_t src = t.read32(KC705_ORX_SRC), decim = t.read32(KC705_ORX_DECIM);
        t.write32(KC705_ORX_SRC, 1);
        t.write32(KC705_ORX_DECIM, 0);
        for (size_t n : {size_t(16), size_t(1000), size_t(65536), size_t(100000), size_t(1) << 22}) {
            kc705::BurstManager bm(t);
            kc705::BurstArm a;
            a.play = false;
            a.capture = true;
            a.immediate = true;
            a.captureTimes = n;
            a.captureChans = {0};
            bm.arm(a);
            if (!bm.waitDone(5.0)) throw kc705::Error("capture timeout");
            std::vector<int16_t> x(2 * n);
            void *buffs[1] = {x.data()};
            uint64_t ticks = 0;
            const auto t0 = std::chrono::steady_clock::now();
            const size_t got = bm.readback(kc705::HostFormat::CS16, buffs, n, ticks, 30.0);
            const double s = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
            size_t breaks = 0;
            for (size_t k = 1; k < got; k++) breaks += uint16_t(x[2 * k]) != uint16_t(x[2 * k - 2] + 1);
            const bool ok = got == n && breaks == 0;
            fail += !ok;
            std::printf("%s n=%zu got=%zu ramp breaks=%zu %.1f ms\n", ok ? "PASS" : "FAIL", n, got, breaks, 1e3 * s);
        }
        t.write32(KC705_ORX_SRC, src);
        t.write32(KC705_ORX_DECIM, decim);
    } catch (const std::exception &e) {
        std::printf("FAIL %s\n", e.what());
        return 1;
    }
    return fail != 0;
}
