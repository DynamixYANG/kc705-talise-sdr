// SPDX-License-Identifier: MIT
#include "Dsp.hpp"

#include <algorithm>
#include <cmath>
#include <cstring>
#include <fstream>
#include <regex>
#include <sstream>

namespace tcfg {

const char *windowName(Window w)
{
    switch (w) {
    case Window::Rect: return "Rectangular";
    case Window::Hann: return "Hann";
    case Window::BlackmanHarris: return "Blackman-Harris";
    case Window::FlatTop: return "Flat Top";
    }
    return "?";
}

std::vector<float> makeWindow(Window w, size_t n)
{
    std::vector<float> v(n, 1.0f);
    const double k = n > 1 ? 2 * M_PI / double(n - 1) : 0;
    for (size_t i = 0; i < n; i++) {
        const double x = k * double(i);
        switch (w) {
        case Window::Rect: break;
        case Window::Hann: v[i] = float(0.5 - 0.5 * cos(x)); break;
        case Window::BlackmanHarris:
            v[i] = float(0.35875 - 0.48829 * cos(x) + 0.14128 * cos(2 * x) - 0.01168 * cos(3 * x));
            break;
        case Window::FlatTop:
            v[i] = float(0.21557895 - 0.41663158 * cos(x) + 0.277263158 * cos(2 * x) - 0.083578947 * cos(3 * x) +
                         0.006947368 * cos(4 * x));
            break;
        }
    }
    return v;
}

double windowEnbwBins(const std::vector<float> &w)
{
    double s = 0, s2 = 0;
    for (float x : w) {
        s += x;
        s2 += double(x) * x;
    }
    return s > 0 ? double(w.size()) * s2 / (s * s) : 0;
}

void fftInPlace(std::vector<std::complex<double>> &a)
{
    const size_t n = a.size();
    for (size_t i = 1, j = 0; i < n; i++) {
        size_t bit = n >> 1;
        for (; j & bit; bit >>= 1) j ^= bit;
        j ^= bit;
        if (i < j) std::swap(a[i], a[j]);
    }
    for (size_t len = 2; len <= n; len <<= 1) {
        const double ang = -2 * M_PI / double(len);
        const std::complex<double> wl(cos(ang), sin(ang));
        for (size_t i = 0; i < n; i += len) {
            std::complex<double> w(1);
            for (size_t j = 0; j < len / 2; j++) {
                const auto u = a[i + j], v = a[i + j + len / 2] * w;
                a[i + j] = u + v;
                a[i + j + len / 2] = u - v;
                w *= wl;
            }
        }
    }
}

std::vector<float> welchDbfs(const cf *x, size_t n, size_t N, Window wt, double overlap, size_t maxFrames)
{
    std::vector<float> out(N, -200.0f);
    if (N < 2 || (N & (N - 1)) || n < N) return out;
    const auto w = makeWindow(wt, N);
    double ws = 0;
    for (float v : w) ws += v;
    const size_t hop = std::max<size_t>(1, size_t(double(N) * (1.0 - std::clamp(overlap, 0.0, 0.95))));
    std::vector<double> acc(N, 0.0);
    std::vector<std::complex<double>> buf(N);
    size_t frames = 0;
    for (size_t off = 0; off + N <= n; off += hop) {
        for (size_t i = 0; i < N; i++) buf[i] = std::complex<double>(x[off + i].real(), x[off + i].imag()) * double(w[i]);
        fftInPlace(buf);
        for (size_t i = 0; i < N; i++) acc[i] += std::norm(buf[i]);
        if (++frames == maxFrames) break;
    }
    const double norm = 1.0 / (double(frames) * ws * ws);
    for (size_t i = 0; i < N; i++) {
        const size_t s = (i + N / 2) % N;
        out[i] = float(10 * log10(std::max(acc[s] * norm, 1e-20)));
    }
    return out;
}

std::vector<float> powerEnvelopeDbfs(const cf *x, size_t n, size_t points)
{
    std::vector<float> v;
    if (!n || !points) return v;
    points = std::min(points, n);
    v.reserve(points);
    for (size_t p = 0; p < points; p++) {
        const size_t a = p * n / points, b = (p + 1) * n / points;
        double s = 0;
        for (size_t i = a; i < b; i++) s += std::norm(x[i]);
        v.push_back(float(10 * log10(std::max(s / double(std::max<size_t>(1, b - a)), 1e-20))));
    }
    return v;
}

Ccdf computeCcdf(const cf *x, size_t n)
{
    Ccdf c;
    if (!n) return c;
    std::vector<float> p(n);
    double sum = 0, peak = 0;
    for (size_t i = 0; i < n; i++) {
        p[i] = std::norm(x[i]);
        sum += p[i];
        peak = std::max(peak, double(p[i]));
    }
    const double avg = sum / double(n);
    c.avgDbfs = 10 * log10(std::max(avg, 1e-20));
    c.peakDbfs = 10 * log10(std::max(peak, 1e-20));
    std::sort(p.begin(), p.end());
    auto paprAt = [&](double prob) {
        const size_t idx = std::min(n - 1, size_t(double(n) * (1.0 - prob)));
        return 10 * log10(std::max(double(p[idx]), 1e-20) / std::max(avg, 1e-20));
    };
    c.papr01 = paprAt(1e-3);
    c.papr001 = paprAt(1e-4);
    for (int k = 0; k <= 120; k++) {
        const double db = k * 0.1;
        const float thr = float(avg * pow(10.0, db / 10));
        const size_t above = size_t(p.end() - std::upper_bound(p.begin(), p.end(), thr));
        const double pr = double(above) / double(n);
        if (pr <= 0) break;
        c.papr.push_back(float(db));
        c.prob.push_back(float(pr));
    }
    const size_t B = 64, nb = n / B;
    if (nb) {
        std::vector<double> bp(nb, 0);
        double mx = 0;
        for (size_t b = 0; b < nb; b++) {
            for (size_t i = 0; i < B; i++) bp[b] += std::norm(x[b * B + i]);
            mx = std::max(mx, bp[b]);
        }
        size_t on = 0;
        for (double v : bp) on += v >= mx * 0.01;
        c.dutyOn = double(on) / double(nb);
    }
    return c;
}

bool loadWaveFile(const std::string &path, FileFmt fmt, unsigned chans, unsigned ch, std::vector<cf> &out,
                  size_t maxSamples, std::string *err)
{
    out.clear();
    std::ifstream f(path, std::ios::binary);
    if (!f) {
        if (err) *err = "cannot open " + path;
        return false;
    }
    if (!chans || ch >= chans) {
        if (err) *err = "bad channel selection";
        return false;
    }
    const unsigned bps = fileBytes(fmt), frame = bps * chans;
    f.seekg(0, std::ios::end);
    const size_t bytes = size_t(f.tellg());
    f.seekg(0);
    size_t n = bytes / frame;
    if (maxSamples && n > maxSamples) n = maxSamples;
    out.resize(n);
    std::vector<uint8_t> buf(size_t(frame) * 4096);
    size_t done = 0;
    while (done < n) {
        const size_t k = std::min<size_t>(4096, n - done);
        f.read(reinterpret_cast<char *>(buf.data()), std::streamsize(k * frame));
        if (size_t(f.gcount()) < k * frame) {
            out.resize(done);
            break;
        }
        for (size_t i = 0; i < k; i++) {
            const uint8_t *p = buf.data() + i * frame + ch * bps;
            if (fmt == FileFmt::CF32) {
                float re, im;
                memcpy(&re, p, 4);
                memcpy(&im, p + 4, 4);
                out[done + i] = cf(re, im);
            } else if (fmt == FileFmt::SC16) {
                int16_t re, im;
                memcpy(&re, p, 2);
                memcpy(&im, p + 2, 2);
                out[done + i] = cf(re / 32768.0f, im / 32768.0f);
            } else { // sc12: 24 bits, I in bits 0..11, Q in 12..23, little endian
                const uint32_t w = p[0] | (p[1] << 8) | (p[2] << 16);
                const int32_t re = int32_t(w << 20) >> 20, im = int32_t((w >> 12) << 20) >> 20;
                out[done + i] = cf(re / 2048.0f, im / 2048.0f);
            }
        }
        done += k;
    }
    return true;
}

double sidecarRate(const std::string &path)
{
    std::ifstream f(path + ".json");
    if (!f) {
        const auto dot = path.find_last_of('.');
        if (dot != std::string::npos) f.open(path.substr(0, dot) + ".json");
        if (!f) return 0;
    }
    std::stringstream ss;
    ss << f.rdbuf();
    std::smatch m;
    const std::string s = ss.str();
    if (std::regex_search(s, m, std::regex("\"(sample_rate|samp_rate|rate)\"\\s*:\\s*([0-9.eE+-]+)")))
        return atof(m[2].str().c_str());
    return 0;
}

std::vector<Peak> findPeaks(const std::vector<float> &db, size_t count, size_t guard)
{
    std::vector<Peak> all;
    for (size_t i = 1; i + 1 < db.size(); i++)
        if (db[i] >= db[i - 1] && db[i] >= db[i + 1]) all.push_back({i, db[i]});
    std::sort(all.begin(), all.end(), [](const Peak &a, const Peak &b) { return a.db > b.db; });
    std::vector<Peak> out;
    for (const auto &p : all) {
        bool near = false;
        for (const auto &q : out) near |= (p.bin > q.bin ? p.bin - q.bin : q.bin - p.bin) <= guard;
        if (!near) out.push_back(p);
        if (out.size() == count) break;
    }
    return out;
}

} // namespace tcfg
