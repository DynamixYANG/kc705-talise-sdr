// SPDX-License-Identifier: MIT
#include "RateMath.hpp"

#include <cmath>
#include <cstdio>
#include <cstdlib>

namespace tcfg {

double bytesToSps(double b, unsigned bps) { return bps ? b / bps : 0; }
double pathRate(double r, unsigned l) { return r / double(1u << (l & 7)); }

std::string fmtMsps(double sps)
{
    char b[32];
    snprintf(b, sizeof b, "%.3f", sps / 1e6);
    std::string s = b;
    while (!s.empty() && s.back() == '0') s.pop_back();
    if (!s.empty() && s.back() == '.') s.pop_back();
    return s;
}

std::string rateSegment(double dev, double host, double txB, double orxB, unsigned bps)
{
    char b[160];
    snprintf(b, sizeof b, "%s / %s MSPS · TX %.1f / ORX %.1f MS/s", fmtMsps(dev).c_str(), fmtMsps(host).c_str(),
             bytesToSps(txB, bps) / 1e6, bytesToSps(orxB, bps) / 1e6);
    return b;
}

double readbackMsps(uint64_t n, unsigned chans, double s) { return s > 0 ? double(n) * chans / s / 1e6 : 0; }
double transferSeconds(uint64_t bytes, double bps) { return bps > 0 ? double(bytes) / bps : 0; }

std::string hzToMhzText(uint64_t hz)
{
    char b[40];
    snprintf(b, sizeof b, "%llu.%06llu", (unsigned long long)(hz / 1000000), (unsigned long long)(hz % 1000000));
    return b;
}

bool mhzTextToHz(const std::string &t, uint64_t &hz)
{
    // exact decimal parse, Hz resolution (6 decimals); extra digits are rounded
    size_t i = 0;
    while (i < t.size() && t[i] == ' ') i++;
    unsigned long long ip = 0;
    bool any = false;
    while (i < t.size() && t[i] >= '0' && t[i] <= '9') {
        ip = ip * 10 + unsigned(t[i++] - '0');
        any = true;
    }
    unsigned long long frac = 0;
    int digits = 0;
    bool roundUp = false;
    if (i < t.size() && t[i] == '.') {
        i++;
        while (i < t.size() && t[i] >= '0' && t[i] <= '9') {
            if (digits < 6) {
                frac = frac * 10 + unsigned(t[i] - '0');
                digits++;
            } else if (digits == 6) {
                roundUp = t[i] >= '5';
                digits++;
            }
            i++;
            any = true;
        }
    }
    while (i < t.size() && t[i] == ' ') i++;
    if (!any || i != t.size()) return false;
    int d = digits > 6 ? 6 : digits;
    for (; d < 6; d++) frac *= 10;
    hz = ip * 1000000ull + frac + (roundUp ? 1 : 0);
    return true;
}

std::string mdbToDb(int64_t mdb)
{
    char b[32];
    snprintf(b, sizeof b, "%.2f", mdb / 1000.0);
    return b;
}

} // namespace tcfg
