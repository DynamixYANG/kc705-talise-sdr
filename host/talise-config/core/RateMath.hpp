// SPDX-License-Identifier: MIT
// Display math for the status bar and capture panels (rates in MSPS / MS/s, never MB/s: t57u answer 5).
#pragma once

#include <cstdint>
#include <string>

namespace tcfg {

// Bytes/s of sc16 / sc12 traffic -> complex samples/s (sc16: /4, sc12: /3)
double bytesToSps(double bytesPerSec, unsigned bytesPerSample = 4);
// Device rate / 2^log2
double pathRate(double deviceRate, unsigned log2);
// "491.52" (MSPS, trailing zeros trimmed, at most 3 decimals)
std::string fmtMsps(double sps);
// Status bar rate segment: "491.52 / 122.88 MSPS · TX 491.5 / ORX 122.9 MS/s"
std::string rateSegment(double deviceRate, double hostRate, double txBytesPerSec, double orxBytesPerSec,
                        unsigned bytesPerSample = 4);
// Burst readback throughput in MS/s for a capture of n samples x chans read in seconds
double readbackMsps(uint64_t samples, unsigned chans, double seconds);
// Estimated transfer time of bytes at a link payload rate (bytes/s)
double transferSeconds(uint64_t bytes, double bytesPerSec);
// Link payload rates (bytes/s) used for estimates when nothing is measured
constexpr double kEth1gPayloadBps = 110e6; // design.md §3.13
// LO in Hz <-> "2400.000000" MHz text with Hz resolution; parse returns false on bad text (no range check)
std::string hzToMhzText(uint64_t hz);
bool mhzTextToHz(const std::string &text, uint64_t &hz);
// Tx attenuation mdB <-> dB text (no clamping)
std::string mdbToDb(int64_t mdb);

} // namespace tcfg
