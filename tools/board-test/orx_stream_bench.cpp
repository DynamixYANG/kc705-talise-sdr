// SPDX-License-Identifier: MIT
// orx_stream_bench: ORx stream through libkc705 (zero-copy RxStream) on the board: throughput, sequence errors, FPGA
// overflows, for a given ORX.DECIM and dma_read_kib (unset = automatic, 0 = one packet per read).
// usage: orx_stream_bench <decim_log2> <secs> [dma_read_kib]
#include <chrono>
#include <cstdio>
#include <cstdlib>
#include <string>

#include "kc705/Device.hpp"
#include "kc705/Stream.hpp"
#include "kc705/kc705_regmap.h"

using namespace kc705;

int main(int argc, char **argv)
{
    if (argc < 3) {
        std::fprintf(stderr, "usage: %s decim_log2 secs [dma_read_kib]\n", argv[0]);
        return 2;
    }
    Args args{{"transport", "pcie"}, {"dev", "/dev/xdma0"}};
    if (argc > 3) args["dma_read_kib"] = argv[3];
    Device dev(args);
    Transport &t = dev.transport();
    t.write32(KC705_ORX_SRC, 0);
    t.write32(KC705_ORX_DECIM, uint32_t(std::atoi(argv[1])));
    t.write32(KC705_ORX_CTRL, KC705_ORX_CTRL_FLUSH_MASK);
    const uint32_t ovf0 = t.read32(KC705_ORX_OVF_TOTAL);
    RxStream rx(t, {0}, HostFormat::CS16, KC705_FORMAT_SC16, 65504);
    rx.start();
    const double secs = std::atof(argv[2]);
    const auto t0 = std::chrono::steady_clock::now();
    uint64_t samples = 0;
    int bad = 0;
    uint64_t overflows = 0;
    for (;;) {
        const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
        if (dt >= secs) break;
        const void *p = nullptr;
        int flags = 0;
        uint64_t ticks = 0;
        int n = rx.acquire(p, flags, ticks, 200000);
        if (n > 0) {
            samples += uint64_t(n);
            rx.release();
        } else if (n == kOverflow) {
            overflows++; // reported once per gap; keep reading
        } else if (n != kTimeout) {
            std::fprintf(stderr, "acquire returned %d\n", n);
            bad++;
            break;
        }
    }
    const double dt = std::chrono::duration<double>(std::chrono::steady_clock::now() - t0).count();
    std::fprintf(stderr, "XPORT.SEL %u ORX.CTRL %u PKT_BYTES %u SRC %u DECIM %u stale %llu\n", t.read32(KC705_XPORT_SEL), t.read32(KC705_ORX_CTRL), t.read32(KC705_ORX_PKT_BYTES), t.read32(KC705_ORX_SRC), t.read32(KC705_ORX_DECIM), (unsigned long long)rx.stats().stalePackets);
    rx.stop();
    const auto &s = rx.stats();
    std::printf("decim %s read_kib %s: %.1f MB/s, %.2f MS/s, packets %llu, seq errors %llu, bad packets %llu, FPGA overflows %u, gaps reported %llu, errors %d\n",
                argv[1], argc > 3 ? argv[3] : "auto", samples * 4.0 / dt / 1e6, samples / dt / 1e6, (unsigned long long)s.packets,
                (unsigned long long)s.seqErrors, (unsigned long long)s.badPackets, t.read32(KC705_ORX_OVF_TOTAL) - ovf0, (unsigned long long)overflows, bad);
    t.write32(KC705_ORX_CTRL, 0);
    return 0;
}
