// SPDX-License-Identifier: MIT
// IPMI Platform Management FRU Information Storage Definition v1.0 decoder (read-only).
// Used by the EEPROM tab. Decodes the Common Header, Board Info area and the MultiRecord area
// (VITA 57.1 DC Load / DC Output records). Never writes.
#pragma once

#include <cstdint>
#include <string>
#include <vector>

namespace tcfg {

struct FruField {
    std::string name, value;
};

struct FruDcRecord {
    bool load = true;            // true: DC Load (0x02), false: DC Output (0x01)
    unsigned outputNumber = 0;
    double nomV = 0, minV = 0, maxV = 0;
    unsigned rippleMv = 0;
    unsigned minMa = 0, maxMa = 0;
};

struct FruMultiRecord {
    unsigned offset = 0, type = 0, length = 0;
    bool endOfList = false, headerOk = false, dataOk = false;
    std::string name;            // "DC Load", "DC Output", "OEM · VITA 0x0012A2", ...
    std::vector<uint8_t> data;
};

struct FruInfo {
    bool headerPresent = false, headerOk = false;
    unsigned version = 0;
    unsigned internalOff = 0, chassisOff = 0, boardOff = 0, productOff = 0, multiOff = 0; // bytes, 0 = absent
    bool boardPresent = false, boardOk = false;
    unsigned language = 0;
    uint32_t mfgMinutes = 0;     // minutes since 1996-01-01 00:00 UTC
    std::string mfgDate;         // "YYYY-MM-DD hh:mm"
    std::string manufacturer, productName, serial, partNumber, fruFileId;
    std::vector<FruField> boardCustom;
    std::vector<FruMultiRecord> records;
    std::vector<FruDcRecord> dc;
    bool multiOk = true;
    std::vector<std::string> errors;
    bool blank = false;          // all 0xFF / all 0x00
};

// 8-bit zero checksum (sum of bytes == 0 mod 256)
bool fruChecksumOk(const uint8_t *p, size_t n);
// Minutes since 1996-01-01 00:00 -> "YYYY-MM-DD hh:mm"
std::string fruMinutesToDate(uint32_t minutes);
// Decode a type/length byte string; returns the string and advances *pos. Returns false at C1 (end marker).
bool fruReadTypeLen(const std::vector<uint8_t> &img, size_t &pos, size_t end, std::string &out);
FruInfo decodeFru(const std::vector<uint8_t> &img);

// Export helpers (host-side files only; the EEPROM itself is never written)
std::string toIntelHex(const std::vector<uint8_t> &img, uint32_t base = 0);
std::string fruToJson(const FruInfo &f, const std::vector<uint8_t> &img, const std::string &device);

} // namespace tcfg
