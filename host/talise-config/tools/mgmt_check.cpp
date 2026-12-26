// SPDX-License-Identifier: MIT
// tcfg-mgmt-check: the board-management and advanced radio RPCs on the real board, through DeviceApi (the GUI's path).
// Reads only: EEPROM, I2C scan, SPI, AD9528 registers, chip / JESD / LO information. No setting is changed.
#include <cstdio>
#include <functional>
#include <string>

#include "DeviceApi.hpp"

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
    auto run = [&](const char *name, const std::function<void()> &f) {
        std::printf("%-14s ", name);
        try {
            f();
            std::printf("\n");
        } catch (const std::exception &e) {
            std::printf("FAIL %s\n", e.what());
            fail++;
        }
    };
    auto hex = [](const std::vector<uint8_t> &v, size_t max = 32) {
        for (size_t i = 0; i < v.size() && i < max; i++) std::printf("%02x", v[i]);
        std::printf(" (%zu bytes)", v.size());
    };
    try {
        kc705::Device dev(args);
        tcfg::DeviceApi api(dev);
        const auto &f = api.detect();
        std::printf("fw_features 0x%08x\n", f.fw);
        run("chip_info", [&] { const auto c = api.chipInfo(); (void)c; std::printf("OK"); });
        for (uint32_t mux = 0; mux < 8; mux++) {
            run(("i2c_scan ch" + std::to_string(mux)).c_str(), [&] {
                const auto m = api.i2cScan(0, mux);
                for (unsigned a = 0; a < m.size(); a++)
                    if (m[a]) std::printf("0x%02x ", a);
            });
        }
        static const char *const names[] = {"eeprom FMC_HPC", "eeprom FMC_LPC", "eeprom KC705"};
        for (uint32_t t = 0; t < 3; t++)
            run(names[t], [&] {
                const uint32_t n = t == 2 ? 1024 : 256;
                const auto a = api.eepromRead(t, 0, n), b = api.eepromRead(t, 0, n);
                if (a.size() != n || a != b) throw std::runtime_error("two reads differ or short");
                hex(a);
            });
        run("spi ad9528", [&] { hex(api.spiRead(1, 0x3, 4)); });
        run("spi adrv9008", [&] { hex(api.spiRead(0, 0x3, 4)); });
        run("ad9528_status", [&] { api.ad9528Status(); std::printf("OK"); });
        run("ad9528_regs", [&] { hex(api.ad9528RegRead(0x100, 16)); });
        run("jesd_cfg", [&] { api.jesdCfg(); std::printf("OK"); });
        run("init_log", [&] { uint32_t next = 0; const auto l = api.initLog(0, next); std::printf("%zu lines, next %u", l.size(), next); });
        run("step_times", [&] { std::printf("%zu steps", api.stepTimesUs().size()); });
        run("chan_enable", [&] { api.chanEnableGet(); std::printf("OK"); });
        run("orx_lo_src", [&] { const auto p = api.orxLoSrcGet(); std::printf("src %u, %llu Hz", p.first, (unsigned long long)p.second); });
        run("mcs_status", [&] { std::printf("%zu words", api.mcsStatus().size()); });
        run("profile_det", [&] { std::printf("%zu words", api.profileDetail().size()); });
        run("dc_offset", [&] { std::printf("mshift %u", api.dcOffsetGet(0)); });
        run("dac_fs", [&] { std::printf("staged %u", api.dacFullScale(0, false)); });
        run("atten_mode", [&] { std::printf("mode %u", api.txAttenMode(0, 50, false).first); });
        run("auxadc", [&] { for (uint32_t c = 0; c < 4; c++) std::printf("%d mV ", api.auxadcRead(c, 16).second); });
    } catch (const std::exception &e) {
        std::printf("FAIL %s\n", e.what());
        return 1;
    }
    std::printf("%d failed\n", fail);
    return fail != 0;
}
