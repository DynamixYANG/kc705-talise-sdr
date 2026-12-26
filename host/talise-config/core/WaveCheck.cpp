// SPDX-License-Identifier: MIT
#include "WaveCheck.hpp"

#include <cmath>
#include <cstdio>

namespace tcfg {

unsigned wireBytes(WireFmt f) { return f == WireFmt::SC12 ? 3 : 4; }
unsigned fileBytes(FileFmt f) { return f == FileFmt::CF32 ? 8 : f == FileFmt::SC16 ? 4 : 3; }
uint64_t padTo(uint64_t b, uint64_t a) { return a ? (b + a - 1) / a * a : b; }
bool ratesMatch(double a, double b) { return a > 0 && b > 0 && std::fabs(a - b) <= 1e-6 * std::max(a, b); }

static std::string mib(uint64_t b)
{
    char s[48];
    if (b >= (1ull << 30)) snprintf(s, sizeof s, "%.2f GiB", b / double(1ull << 30));
    else snprintf(s, sizeof s, "%.1f MiB", b / double(1ull << 20));
    return s;
}

WaveCheckResult checkWaveform(const WaveCheckInput &in)
{
    WaveCheckResult r;
    const unsigned fb = fileBytes(in.fileFmt) * (in.fileChans ? in.fileChans : 1);
    if (in.fileChans == 0 || in.fileBytes % fb != 0) {
        r.fileShapeOk = false;
        r.shapeMsg = "File size is not a whole number of samples for this format / channel count";
    }
    r.samplesPerChan = in.fileBytes / fb;
    r.wireBytes = r.samplesPerChan * (in.fileChans ? in.fileChans : 1) * wireBytes(in.wire);
    r.paddedBytes = padTo(r.wireBytes);
    r.rateKnown = in.fileRate > 0 && in.txPathRate > 0;
    r.rateOk = ratesMatch(in.fileRate, in.txPathRate);
    char b[256];
    if (!r.rateKnown) {
        r.rateMsg = "File sample rate unknown: enter it (or add a sidecar .json)";
    } else if (!r.rateOk) {
        snprintf(b, sizeof b, "Rate mismatch: file %.6g MSPS != Tx path %.6g MSPS · resample file to %.6g MSPS (external), then reload",
                 in.fileRate / 1e6, in.txPathRate / 1e6, in.txPathRate / 1e6);
        r.rateMsg = b;
    }
    if (in.fileRate > 0) r.durationS = double(r.samplesPerChan) / in.fileRate;
    if (in.ddrSize) {
        r.sizeKnown = true;
        r.txRegion = in.ddrSize / 2;
        r.usedPct = 100.0 * double(r.paddedBytes) / double(r.txRegion);
        r.sizeOk = r.paddedBytes <= r.txRegion;
        if (!r.sizeOk)
            r.sizeMsg = "Size exceeds Tx region: " + mib(r.paddedBytes) + " > " + mib(r.txRegion) +
                        " · shorten file, use sc12, or single channel";
    } else {
        r.sizeMsg = "BURST.DDR_SIZE reads 0: capacity TBD, rate check only";
    }
    return r;
}

} // namespace tcfg
