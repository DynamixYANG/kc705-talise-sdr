// SPDX-License-Identifier: MIT
// Talise Config Tool host <-> FPGA / firmware interface contract v1.0
// (interface_contract.md, written alongside fpga_fw_handoff.md on branch (development branch, not published here)).
// Every value here is a proposal until the bitstream / firmware reports it in its feature bits (§0).
#pragma once

#include <cstdint>

namespace tcfg::contract {

constexpr uint32_t kHostContractVersion = 0x00020000; // 2.0: data packet header v2 (T19); no compatibility with 1.x images
constexpr unsigned major(uint32_t v) { return v >> 16; }

// §1.1 SYS additions
constexpr uint32_t SYS_FEATURES = 0x0034;
constexpr uint32_t SYS_CONTRACT_VERSION = 0x0038;
constexpr uint32_t SYS_FW_FEATURES = 0x003C;
constexpr uint32_t SYS_PKT_CLK_HZ = 0x0040;
constexpr uint32_t CAPS_DBG = 1u << 7, CAPS_XADC = 1u << 16;

// SYS.FEATURES (RTL)
enum RtlFeature : uint32_t {
    RTL_BURST_FIX = 1u << 0,
    RTL_CFG_CHAN = 1u << 1,
    RTL_CFG_PCIE = 1u << 2,
    RTL_CFG_SFP = 1u << 3,
    RTL_ETH1G = 1u << 4,
    RTL_PMBUS = 1u << 5,
    RTL_MON = 1u << 6,
    RTL_RB_OFFSET = 1u << 7,
    RTL_ETH1G_DHCP = 1u << 8, // contract 1.1
    RTL_TX_SRC_SEL = 1u << 11, // TX.SRC_SEL: per-channel Tx source (DDR module / host stream)
    RTL_BURST_RX_LANE = 1u << 12, // second DDR3 lane: ARM_RX / READBACK_RX / ABORT_RX, capture while the Tx lane plays
    RTL_MULTI_RX = 1u << 15,        // ORX.MODE, SYS.RATE_RX / RATE_ORX, two-slot decimation (T17 / T22)
    RTL_DBG_JESD_METERS = 1u << 14, // DBG power meters at the JESD ports only, time-shared (T27)
    RTL_HDR_V2 = 1u << 16,          // data packet header v2 (T19): source, stream_id, stride, epoch, lost
    RTL_DDR_RING = 1u << 13,      // Tx and ORx payload buffers are DDR3 rings (TX.FIFO_SIZE 64 MiB, ORx ring 128 MiB)
    RTL_PM_SCAN = 1u << 14,       // time-shared power meters, JESD ports only (T27); meters 1 / 4 are Rx1 / Rx2 (tied off)
};

// CAPS_GET fw_features
enum FwFeature : uint32_t {
    FW_CHIP_INFO = 1u << 0,
    FW_RADIO_ONOFF = 1u << 1,
    FW_CHAN_ENABLE = 1u << 2,
    FW_ORX_LO_SRC = 1u << 3,
    FW_LO_RETUNE = 1u << 4,
    FW_TX_NCO = 1u << 5,
    FW_TX_DDS = 1u << 6,
    FW_TALISE_ADV = 1u << 7,
    FW_CAL_ABORT = 1u << 8,
    FW_JESD_CFG = 1u << 9,
    FW_JESD_PRBS = 1u << 10,
    FW_FRAMER_TEST = 1u << 11,
    FW_AUXADC = 1u << 12,
    FW_SPI_RAW = 1u << 13,
    FW_AD9528_RPC = 1u << 14,
    FW_I2C = 1u << 15,
    FW_PMBUS = 1u << 16,
    FW_XADC = 1u << 17,
    FW_RX_API = 1u << 18,
    FW_INIT_LOG = 1u << 19,
    FW_CFG_HELPERS = 1u << 20,
    FW_MCS_STATUS = 1u << 21,
    FW_GTX_DRIVE = 1u << 22,
    FW_DC_OFFSET = 1u << 23,
    FW_TRACK_BATCH = 1u << 24,
    FW_EXT_LOL_RESET = 1u << 25,
    FW_DAC_FULL_SCALE = 1u << 26,
    FW_PA_MEASURE = 1u << 27,
    FW_ATTEN_MODE = 1u << 28,
    FW_EYESCAN = 1u << 29,
    FW_TX_POWER = 1u << 30,
};

// §2.1 new status codes
constexpr uint32_t ST_LOCKED = 0x17, ST_DENIED = 0x18, ST_RANGE = 0x19;

// §2 opcodes
// M1 TX_SRC selectors for the ADI Tx transport layer.
constexpr uint32_t TX_SRC_DDS = 0, TX_SRC_DMA = 2;

namespace op {
constexpr uint16_t CAPS_GET = 0x0006, CHIP_INFO = 0x0007, RADIO_ON = 0x0008, RADIO_OFF = 0x0009, INIT_LOG = 0x000A,
                   STEP_TIMES = 0x000B;
constexpr uint16_t JESD_CFG = 0x0015, MCS_STATUS = 0x0016, GTX_DRIVE = 0x0017, XCVR_EYE_RESULT = 0x0018;
constexpr uint16_t LO_RETUNE = 0x0023, ORX_LO_SRC_SET = 0x0024, ORX_LO_SRC_GET = 0x0025;
constexpr uint16_t TX_ENABLE = 0x003B, ORX_ENABLE = 0x003C, CHAN_ENABLE_GET = 0x003D, TX_ATTEN_MODE = 0x003E,
                   DAC_FULL_SCALE = 0x003F;
constexpr uint16_t CAL_ABORT = 0x0048, EXT_LOL_RESET = 0x0049, TRACK_BATCH = 0x004A, DC_OFFSET_SET = 0x004B,
                   DC_OFFSET_GET = 0x004C, PA_PROT_SET = 0x004D, PA_PROT_GET = 0x004E;
constexpr uint16_t PROFILE_DETAIL = 0x0054;
constexpr uint16_t TX_NCO = 0x0085, FRAMER_TEST = 0x0086, TX_SRC = 0x00B0, TX_DDS = 0x00B1, TX_SAMPLE_POWER = 0x00B2;
constexpr uint16_t RX_ENABLE = 0x0090, SET_RX_GAIN = 0x0091, GET_RX_GAIN = 0x0092, RX_GAIN_MODE = 0x0093,
                   AGC_CFG = 0x0094, RX_DEC_POWER = 0x0095, RX_HD2_CFG = 0x0096, RX_DIG_DC = 0x0097,
                   FRAMER_A_STATUS = 0x0098;
constexpr uint16_t AD9528_STATUS = 0x0072, AD9528_REG_READ = 0x0073, AD9528_STAGE = 0x0074, AD9528_APPLY = 0x0075,
                   AD9528_SYSREF = 0x0076, AD9528_STAGED_GET = 0x0077;
constexpr uint16_t SPI_READ = 0x00A0, SPI_WRITE = 0x00A1, I2C_XFER = 0x00A2, I2C_SCAN = 0x00A3, EEPROM_READ = 0x00A4,
                   PMBUS_READ = 0x00A5, PMBUS_RAILS = 0x00A6;
constexpr uint16_t TELEMETRY = 0x0080, MON_CFG = 0x0081, AUXADC_READ = 0x0082;
} // namespace op

// §1.3 CFG block
namespace cfg {
constexpr uint32_t BASE = 0xC000;
constexpr uint32_t BLOCK_ID = BASE + 0x00, CTRL = BASE + 0x04, CMD = BASE + 0x08, STATUS = BASE + 0x0C,
                   RATE_Q = BASE + 0x10, BUCKET_BYTES = BASE + 0x14, RB_OFFSET = BASE + 0x18, RB_LEN = BASE + 0x1C,
                   PKT_BYTES = BASE + 0x20, HOST_IP = BASE + 0x24, HOST_PORT = BASE + 0x28, LD_EXPECT = BASE + 0x2C,
                   LD_ACK_EVERY = BASE + 0x30, RB_BYTES = BASE + 0x34, TX_PKTS = BASE + 0x38, RX_PKTS = BASE + 0x3C,
                   DROPS = BASE + 0x40, OWNER = BASE + 0x44, THRU_BPS = BASE + 0x48;
constexpr uint32_t BLOCK_ID_VALUE = 0x43460001;
constexpr uint32_t CTRL_RB_ROUTE = 1u << 0, CTRL_LD_ROUTE = 1u << 1, CTRL_PACE_EN = 1u << 2, CTRL_LINK_SHIFT = 4;
constexpr uint32_t CMD_RB_START = 1u << 0, CMD_ABORT = 1u << 1, CMD_LD_ACK_NOW = 1u << 2, CMD_CLR = 1u << 3;
constexpr uint32_t ST_BUSY = 1u << 0, ST_RB_DONE = 1u << 1, ST_LD_ACTIVE = 1u << 2, ST_CFG_ERR = 1u << 3,
                   ST_LINK_UP = 1u << 4, ST_LD_SEQ_ERR = 1u << 5, ST_DDR_BUSY = 1u << 6;
enum Link : uint32_t { LINK_NONE = 0, LINK_PCIE = 1, LINK_SFP = 2, LINK_1G = 3 };
} // namespace cfg

// §1.4 E1G block
namespace e1g {
constexpr uint32_t BASE = 0xD000;
constexpr uint32_t CTRL = BASE + 0x04, STATUS = BASE + 0x08, IP_ADDR = BASE + 0x18, RX_PKTS = BASE + 0x40,
                   TX_PKTS = BASE + 0x44, DROPS = BASE + 0x48, RX_ERRS = BASE + 0x4C;
constexpr uint32_t ST_LINK_UP = 1u << 0;
// contract 1.1 (§1.4, §1.4.1): DHCP first, static fallback 192.168.50.254/24
constexpr uint32_t IP_CFG = BASE + 0x0C, NETMASK = BASE + 0x1C, GATEWAY = BASE + 0x20, FALLBACK_IP = BASE + 0x2C,
                   FALLBACK_MASK = BASE + 0x30, DHCP_TIMEOUT_MS = BASE + 0x34, DHCP_SERVER_IP = BASE + 0x38, LEASE_S = BASE + 0x3C;
constexpr uint32_t CTRL_EN = 1u << 0, CTRL_DHCP_EN = 1u << 3, CTRL_DHCP_RENEW = 1u << 5;
constexpr uint32_t kFallbackIpDefault = 0xC0A832FE; // 192.168.50.254
constexpr uint32_t kFallbackMaskDefault = 0xFFFFFF00;
inline const char *ipStateName(uint32_t ipCfg)
{
    switch (ipCfg & 7) {
    case 0: return "link down";
    case 1: return "DHCP acquiring";
    case 2: return "DHCP bound";
    case 4: return "static fallback";
    case 5: return "static";
    default: return "reserved";
    }
}
} // namespace e1g

// §1.5 MON block
namespace mon {
constexpr uint32_t BASE = 0xA000;
constexpr uint32_t VALID = BASE + 0x08, AD9528_STAT = BASE + 0xA0, AD9528_POLL_MS = BASE + 0xA4, AD9528_ERR = BASE + 0xA8,
                   PMBUS_SEQ = BASE + 0xC0, PMBUS_VALID = BASE + 0xC4;
constexpr uint32_t railVout(unsigned r) { return BASE + 0x100 + 0x10 * r; }
constexpr uint32_t railIout(unsigned r) { return BASE + 0x104 + 0x10 * r; }
constexpr uint32_t railTemp(unsigned r) { return BASE + 0x108 + 0x10 * r; }
} // namespace mon

constexpr uint16_t UDP_CFG_PORT = 49707;
constexpr uint32_t kDefaultPktClkHz = 250000000;

// CFG.RATE_Q = round(bits_per_s / 8 / pkt_clk_hz * 2^24) (§1.3)
uint32_t rateQ(double bitsPerSec, uint32_t pktClkHz);
double rateQToBps(uint32_t q, uint32_t pktClkHz);

} // namespace tcfg::contract
