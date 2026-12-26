// SPDX-License-Identifier: MIT
#include "Fru.hpp"

#include <cstdio>
#include <ctime>
#include <sstream>

namespace tcfg {

bool fruChecksumOk(const uint8_t *p, size_t n)
{
    unsigned s = 0;
    for (size_t i = 0; i < n; i++) s += p[i];
    return (s & 0xFF) == 0;
}

std::string fruMinutesToDate(uint32_t minutes)
{
    // 1996-01-01 00:00:00 UTC = 820454400 s
    const time_t t = time_t(820454400) + time_t(minutes) * 60;
    struct tm tmv;
    gmtime_r(&t, &tmv);
    char b[64];
    snprintf(b, sizeof b, "%04d-%02d-%02d %02d:%02d", tmv.tm_year + 1900, tmv.tm_mon + 1, tmv.tm_mday, tmv.tm_hour,
             tmv.tm_min);
    return b;
}

static std::string bcdPlus(const uint8_t *p, size_t n)
{
    static const char map[] = "0123456789 -.???";
    std::string s;
    for (size_t i = 0; i < n; i++) {
        s += map[p[i] >> 4];
        s += map[p[i] & 15];
    }
    return s;
}

static std::string sixBit(const uint8_t *p, size_t n)
{
    std::string s;
    uint32_t acc = 0;
    int bits = 0;
    for (size_t i = 0; i < n; i++) {
        acc |= uint32_t(p[i]) << bits;
        bits += 8;
        while (bits >= 6) {
            s += char(0x20 + (acc & 0x3F));
            acc >>= 6;
            bits -= 6;
        }
    }
    return s;
}

bool fruReadTypeLen(const std::vector<uint8_t> &img, size_t &pos, size_t end, std::string &out)
{
    out.clear();
    if (pos >= end || pos >= img.size()) return false;
    const uint8_t tl = img[pos];
    if (tl == 0xC1) return false;
    const unsigned type = tl >> 6, len = tl & 0x3F;
    pos++;
    if (pos + len > img.size() || pos + len > end) {
        pos = end;
        return false;
    }
    const uint8_t *p = img.data() + pos;
    switch (type) {
    case 0: { // binary
        std::ostringstream o;
        for (unsigned i = 0; i < len; i++) {
            char b[4];
            snprintf(b, sizeof b, "%02X", p[i]);
            o << b;
        }
        out = o.str();
        break;
    }
    case 1: out = bcdPlus(p, len); break;
    case 2: out = sixBit(p, len); break;
    default: out.assign(reinterpret_cast<const char *>(p), len); break; // 8-bit ASCII/Latin-1
    }
    while (!out.empty() && (out.back() == ' ' || out.back() == '\0')) out.pop_back();
    pos += len;
    return true;
}

static std::string recName(unsigned type, const std::vector<uint8_t> &d)
{
    switch (type) {
    case 0x00: return "Power Supply Info";
    case 0x01: return "DC Output";
    case 0x02: return "DC Load";
    case 0x03: return "Mgmt Access";
    case 0x04: return "Base Compat.";
    case 0x05: return "Ext. Compat.";
    default: break;
    }
    if (type >= 0xC0) {
        char b[64];
        if (d.size() >= 3) {
            const unsigned oui = d[0] | (d[1] << 8) | (d[2] << 16);
            snprintf(b, sizeof b, "OEM · %s0x%06X", oui == 0x0012A2 ? "VITA " : "", oui);
        } else {
            snprintf(b, sizeof b, "OEM 0x%02X", type);
        }
        return b;
    }
    char b[64];
    snprintf(b, sizeof b, "type 0x%02X", type);
    return b;
}

FruInfo decodeFru(const std::vector<uint8_t> &img)
{
    FruInfo f;
    if (img.size() < 8) {
        f.errors.push_back("image shorter than the 8-byte common header");
        return f;
    }
    bool allFF = true, all00 = true;
    for (uint8_t b : img) {
        allFF &= b == 0xFF;
        all00 &= b == 0x00;
    }
    if (allFF || all00) {
        f.blank = true;
        f.errors.push_back(allFF ? "blank (all 0xFF)" : "blank (all 0x00)");
        return f;
    }
    f.headerPresent = true;
    f.version = img[0] & 0x0F;
    f.headerOk = fruChecksumOk(img.data(), 8) && f.version == 1;
    if (!f.headerOk) f.errors.push_back("common header checksum or version invalid");
    f.internalOff = img[1] * 8u;
    f.chassisOff = img[2] * 8u;
    f.boardOff = img[3] * 8u;
    f.productOff = img[4] * 8u;
    f.multiOff = img[5] * 8u;

    // Board Info area
    if (f.boardOff && f.boardOff + 2 <= img.size()) {
        const size_t len = img[f.boardOff + 1] * 8u;
        f.boardPresent = true;
        if (len < 8 || f.boardOff + len > img.size()) {
            f.errors.push_back("board area length out of range");
        } else {
            f.boardOk = fruChecksumOk(img.data() + f.boardOff, len);
            if (!f.boardOk) f.errors.push_back("board area checksum mismatch");
            const size_t end = f.boardOff + len;
            f.language = img[f.boardOff + 2];
            f.mfgMinutes = img[f.boardOff + 3] | (img[f.boardOff + 4] << 8) | (img[f.boardOff + 5] << 16);
            f.mfgDate = f.mfgMinutes ? fruMinutesToDate(f.mfgMinutes) : "unspecified";
            size_t pos = f.boardOff + 6;
            std::string *fields[] = {&f.manufacturer, &f.productName, &f.serial, &f.partNumber, &f.fruFileId};
            for (std::string *s : fields)
                if (!fruReadTypeLen(img, pos, end, *s)) break;
            std::string extra;
            int n = 0;
            while (fruReadTypeLen(img, pos, end, extra)) f.boardCustom.push_back({"Custom " + std::to_string(++n), extra});
        }
    }

    // MultiRecord area
    if (f.multiOff) {
        size_t pos = f.multiOff;
        for (int guard = 0; guard < 64 && pos + 5 <= img.size(); guard++) {
            FruMultiRecord r;
            r.offset = unsigned(pos);
            r.type = img[pos];
            r.endOfList = img[pos + 1] & 0x80;
            r.length = img[pos + 2];
            r.headerOk = fruChecksumOk(img.data() + pos, 5);
            if (pos + 5 + r.length > img.size()) {
                f.multiOk = false;
                f.errors.push_back("multirecord runs past the end of the image");
                break;
            }
            r.data.assign(img.begin() + pos + 5, img.begin() + pos + 5 + r.length);
            unsigned s = img[pos + 3];
            for (uint8_t b : r.data) s += b;
            r.dataOk = (s & 0xFF) == 0;
            r.name = recName(r.type, r.data);
            if (!r.headerOk || !r.dataOk) f.multiOk = false;
            if ((r.type == 0x01 || r.type == 0x02) && r.length >= 13) {
                auto u16 = [&](int i) { return unsigned(r.data[i] | (r.data[i + 1] << 8)); };
                FruDcRecord d;
                d.load = r.type == 0x02;
                d.outputNumber = r.data[0] & 0x0F;
                d.nomV = int16_t(u16(1)) / 100.0;
                d.minV = int16_t(u16(3)) / 100.0;
                d.maxV = int16_t(u16(5)) / 100.0;
                d.rippleMv = u16(7);
                d.minMa = u16(9);
                d.maxMa = u16(11);
                f.dc.push_back(d);
            }
            f.records.push_back(std::move(r));
            pos += 5 + f.records.back().length;
            if (f.records.back().endOfList) break;
        }
        if (!f.multiOk && f.errors.empty()) f.errors.push_back("multirecord checksum mismatch");
    }
    return f;
}

std::string toIntelHex(const std::vector<uint8_t> &img, uint32_t base)
{
    std::ostringstream o;
    char b[80];
    for (size_t i = 0; i < img.size(); i += 16) {
        const unsigned n = unsigned(std::min<size_t>(16, img.size() - i));
        const unsigned addr = unsigned(base + i) & 0xFFFF;
        unsigned sum = n + (addr >> 8) + (addr & 0xFF);
        snprintf(b, sizeof b, ":%02X%04X00", n, addr);
        o << b;
        for (unsigned k = 0; k < n; k++) {
            snprintf(b, sizeof b, "%02X", img[i + k]);
            o << b;
            sum += img[i + k];
        }
        snprintf(b, sizeof b, "%02X\n", (0x100 - (sum & 0xFF)) & 0xFF);
        o << b;
    }
    o << ":00000001FF\n";
    return o.str();
}

static std::string jesc(const std::string &s)
{
    std::string o;
    for (char c : s) {
        if (c == '"' || c == '\\') o += '\\', o += c;
        else if (uint8_t(c) < 0x20) {
            char b[8];
            snprintf(b, sizeof b, "\\u%04x", uint8_t(c));
            o += b;
        } else o += c;
    }
    return o;
}

std::string fruToJson(const FruInfo &f, const std::vector<uint8_t> &img, const std::string &device)
{
    std::ostringstream o;
    o << "{\n  \"device\": \"" << jesc(device) << "\",\n  \"size\": " << img.size() << ",\n";
    o << "  \"header_ok\": " << (f.headerOk ? "true" : "false") << ",\n";
    o << "  \"board\": {\"present\": " << (f.boardPresent ? "true" : "false") << ", \"checksum_ok\": "
      << (f.boardOk ? "true" : "false") << ", \"language\": " << f.language << ", \"mfg_minutes\": " << f.mfgMinutes
      << ", \"mfg_date\": \"" << jesc(f.mfgDate) << "\", \"manufacturer\": \"" << jesc(f.manufacturer)
      << "\", \"product\": \"" << jesc(f.productName) << "\", \"serial\": \"" << jesc(f.serial)
      << "\", \"part_number\": \"" << jesc(f.partNumber) << "\", \"fru_file_id\": \"" << jesc(f.fruFileId) << "\"},\n";
    o << "  \"multirecords\": [";
    for (size_t i = 0; i < f.records.size(); i++) {
        const auto &r = f.records[i];
        o << (i ? ", " : "") << "{\"offset\": " << r.offset << ", \"type\": " << r.type << ", \"name\": \""
          << jesc(r.name) << "\", \"length\": " << r.length << ", \"checksum_ok\": "
          << (r.headerOk && r.dataOk ? "true" : "false") << "}";
    }
    o << "],\n  \"raw_hex\": \"";
    char b[4];
    for (uint8_t x : img) {
        snprintf(b, sizeof b, "%02x", x);
        o << b;
    }
    o << "\"\n}\n";
    return o.str();
}

} // namespace tcfg
