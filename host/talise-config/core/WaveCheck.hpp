// SPDX-License-Identifier: MIT
// DDR3 waveform pre-load checks for the Tx Injection tab (design.md §3.3a "加载前校验").
// No clamping: the check only reports; the GUI disables Load while a check fails.
#pragma once

#include <cstddef>
#include <cstdint>
#include <string>

namespace tcfg {

enum class WireFmt { SC16 = 0, SC12 = 1 };
enum class FileFmt { CF32, SC16, SC12 };

// Bytes per complex sample per channel on the wire (sc16 = 4, sc12 = 3)
unsigned wireBytes(WireFmt f);
// Bytes per complex sample per channel in a file (cf32 = 8, sc16 = 4, sc12 = 3)
unsigned fileBytes(FileFmt f);
// Burst length quantum (KC705_BURST_LEN_ALIGN = 64 B)
uint64_t padTo(uint64_t bytes, uint64_t align = 64);

struct WaveCheckInput {
    uint64_t fileBytes = 0;     // file size (bytes)
    FileFmt fileFmt = FileFmt::CF32;
    unsigned fileChans = 1;     // interleaved channels in the file
    double fileRate = 0;        // S/s, 0 = unknown
    double txPathRate = 0;      // S/s = device rate / 2^TX.INTERP
    WireFmt wire = WireFmt::SC16;
    uint64_t ddrSize = 0;       // BURST.DDR_SIZE; Tx region = ddrSize / 2. 0 = unknown
};

struct WaveCheckResult {
    uint64_t samplesPerChan = 0;
    uint64_t wireBytes = 0;     // samples * chans * wire bytes, before padding
    uint64_t paddedBytes = 0;   // padded to the burst quantum
    uint64_t txRegion = 0;      // 0 = unknown
    double durationS = 0;
    double usedPct = 0;
    bool rateKnown = false, rateOk = false, sizeKnown = false, sizeOk = false, fileShapeOk = true;
    std::string rateMsg, sizeMsg, shapeMsg;
    bool loadAllowed() const { return fileShapeOk && rateOk && (!sizeKnown || sizeOk); }
};

// Rates match when they agree within 1 ppm (both > 0).
bool ratesMatch(double a, double b);
WaveCheckResult checkWaveform(const WaveCheckInput &in);

} // namespace tcfg
