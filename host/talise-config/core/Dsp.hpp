// SPDX-License-Identifier: MIT
// Small DSP helpers for the capture and Tx Injection plots: FFT, windows, Welch PSD, power envelope, CCDF.
#pragma once

#include <complex>
#include <cstddef>
#include <cstdint>
#include <string>
#include <vector>

#include "WaveCheck.hpp"

namespace tcfg {

using cf = std::complex<float>;

enum class Window { Rect, Hann, BlackmanHarris, FlatTop };
const char *windowName(Window w);
std::vector<float> makeWindow(Window w, size_t n);
double windowEnbwBins(const std::vector<float> &w);

void fftInPlace(std::vector<std::complex<double>> &x); // n must be a power of two

// Power spectrum in dBFS (full scale |x| = 1.0), fft-shifted (DC in the middle), Welch average of the frames
// that fit in x with the given overlap fraction (0..0.95); maxFrames 0 = all.
std::vector<float> welchDbfs(const cf *x, size_t n, size_t fftSize, Window w, double overlap = 0.5, size_t maxFrames = 0);

// Power envelope: mean |x|^2 in dBFS per block, 'points' blocks over the whole record
std::vector<float> powerEnvelopeDbfs(const cf *x, size_t n, size_t points);

struct Ccdf {
    std::vector<float> papr;  // dB above average
    std::vector<float> prob;  // probability (0..1) that instantaneous power exceeds papr
    double avgDbfs = -200, peakDbfs = -200, papr01 = 0, papr001 = 0, dutyOn = 0;
};
// dutyOn = fraction of 64-sample blocks within 20 dB of the strongest block (TDD on-time estimate)
Ccdf computeCcdf(const cf *x, size_t n);

// Load a complex file (cf32 / sc16 / sc12, interleaved chans), return channel ch normalised to +-1.0.
// maxSamples = 0: whole file.
bool loadWaveFile(const std::string &path, FileFmt fmt, unsigned chans, unsigned ch, std::vector<cf> &out,
                  size_t maxSamples = 0, std::string *err = nullptr);
// Sidecar <file>.json "sample_rate" (S/s); 0 if absent
double sidecarRate(const std::string &path);

struct Peak {
    size_t bin = 0;
    float db = -200;
};
std::vector<Peak> findPeaks(const std::vector<float> &db, size_t count, size_t guardBins = 4);

} // namespace tcfg
