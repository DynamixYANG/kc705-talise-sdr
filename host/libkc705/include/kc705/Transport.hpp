// SPDX-License-Identifier: MIT
// Transport abstraction: register access + packet links, hiding PCIe (XDMA), UDP (10GbE) and the mock device.
#pragma once

#include <cstddef>
#include <cstdint>
#include <map>
#include <memory>
#include <stdexcept>
#include <string>
#include <vector>

namespace kc705 {

using Args = std::map<std::string, std::string>;

std::string argOr(const Args &a, const std::string &key, const std::string &def);
long long argInt(const Args &a, const std::string &key, long long def);
double argDouble(const Args &a, const std::string &key, double def);

class Error : public std::runtime_error {
public:
    using std::runtime_error::runtime_error;
};

struct StreamConfig {
    uint8_t chanMask = 0x1;
    uint8_t format = 0;       // KC705_FORMAT_SC16 / SC12
    uint32_t payloadBytes = 0; // ORx payload per packet; 0 = transport default
    bool finite = false;       // a stream of a set length (NUM_SAMPS != 0): its tail must not wait behind a large read
};

// One packet per recv(): header + payload, as defined in docs/protocol.md.
class RxLink {
public:
    virtual ~RxLink() = default;
    // Returns packet size in bytes, 0 on timeout. Throws on fatal errors.
    virtual size_t recv(uint8_t *buf, size_t cap, long timeoutUs) = 0;
    // Largest packet this link can deliver.
    virtual size_t maxPacket() const = 0;
    // Called right after ORX.CTRL.ENABLE was written (links that read ahead may hold their reads until then).
    virtual void streamEnabled() {}
    // Called first when the stream is stopped: issue no further reads. The read in flight completes by itself
    // (data is still flowing); interrupting it leaves the XDMA C2H engine mid-transfer and the next start stalls.
    virtual void streamStopping() {}
};

class TxLink {
public:
    virtual ~TxLink() = default;
    // Sends one packet; returns false on timeout (no flow-control credit / back-pressure).
    virtual bool send(const uint8_t *pkt, size_t n, long timeoutUs) = 0;
    // Largest payload (bytes, aligned) per packet.
    virtual size_t maxPayload() const = 0;
};

class Transport {
public:
    virtual ~Transport() = default;
    virtual std::string kind() const = 0;   // "pcie", "sfp", "mock"
    virtual uint32_t transportId() const = 0; // KC705_TRANSPORT_* value written to XPORT.SEL
    virtual std::string address() const = 0; // device path or IP, for display / args

    virtual uint32_t read32(uint32_t addr) = 0;
    virtual void write32(uint32_t addr, uint32_t value) = 0;
    virtual void readBlock(uint32_t addr, uint32_t *out, size_t words);
    virtual void writeBlock(uint32_t addr, const uint32_t *in, size_t words);

    // Opening a link programs whatever transport-specific registers it needs (e.g. XPORT.HOST_* for UDP).
    virtual std::unique_ptr<RxLink> openRx(const StreamConfig &cfg) = 0;
    virtual std::unique_ptr<TxLink> openTx(const StreamConfig &cfg) = 0;

    // Read `bytes` of the DDR3 ORx region (from BURST.ORX_BASE) over the config data channel, if this transport
    // and image have one. Returns false when there is none (the caller then reads back on the ORx stream).
    // `ticks` gets the timestamp of the first packet.
    virtual bool cfgReadback(uint8_t *out, size_t bytes, uint64_t &ticks) { (void)out, (void)bytes, (void)ticks; return false; }
};

// Factories. Args keys:
//   pcie: dev=/dev/xdma0 (prefix of the XDMA character devices), bar_size, dma_payload,
//         rx_bufs (ORx packets read ahead by a thread, default 32; 0 = read in recv()),
//         tx_inflight (Tx writes queued on the H2C engine at once, default 16; 0 = blocking write()),
//         tx_rt_prio / tx_cpu (SCHED_FIFO priority / CPU pin for the thread calling send(); off by default)
//   sfp:  addr=192.168.10.2, ctrl_port, data_port, timeout_ms, retries
//   mock: see sim/MockTransport.cpp
std::unique_ptr<Transport> makePcieTransport(const Args &args);
std::unique_ptr<Transport> makeUdpTransport(const Args &args);
std::unique_ptr<Transport> makeMockTransport(const Args &args);
// transport=pcie|sfp|mock|auto (auto: first PCIe device, else addr= over UDP).
std::unique_ptr<Transport> makeTransport(const Args &args);

// Discovery: each result has transport, addr/dev and serial filled in.
std::vector<Args> discoverPcie(const Args &hint);
std::vector<Args> discoverUdp(const Args &hint);

// 64-bit register pair helpers (LO then HI, see regmap conventions)
uint64_t read64(Transport &t, uint32_t loAddr);
void write64(Transport &t, uint32_t loAddr, uint64_t value);

} // namespace kc705
