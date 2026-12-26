// SPDX-License-Identifier: MIT
// PCIe backend over the AMD XDMA character-device driver (dma_ip_drivers/XDMA/linux-kernel).
//   <dev>_user      AXI-Lite BAR, mmap'd for register access
//   <dev>_c2h_0     ORx packets, one packet per read() (FPGA asserts TLAST at packet end), read ahead by a
//                   prefetch thread (PrefetchRx.hpp; args rx_bufs=N, default 32, rx_bufs=0 = no thread;
//                   rx_rt_prio=1..99 SCHED_FIFO when permitted, default 50, 0 = normal; rx_cpu=N pins it)
// Works with the driver in interrupt mode (MSI) or with `insmod xdma.ko poll_mode=1`.
//   <dev>_h2c_0     Tx packets, one packet per write, up to tx_inflight=N (default 16) queued on the H2C
//                   engine via kernel AIO (AioWriter.hpp); tx_inflight=0 = one blocking write() at a time;
//                   tx_rt_prio / tx_cpu: SCHED_FIFO / pinning for the thread that sends (off by default)
#include <fcntl.h>
#include <glob.h>
#include <poll.h>
#include <sys/mman.h>
#include <sys/stat.h>
#include <unistd.h>

#include <pthread.h>
#include <signal.h>

#include <cerrno>
#include <thread>
#include <chrono>
#include <cstdio>
#include <cstring>
#include <atomic>
#include <memory>
#include <mutex>

#include "AioWriter.hpp"
#include "PacketFramer.hpp"
#include "PrefetchRx.hpp"

#include "kc705/Transport.hpp"
#include "kc705/kc705_packet.h"
#include "kc705/kc705_regmap.h"

namespace kc705 {

namespace {

constexpr uint32_t kMaxC2hPacket = 65536;   // XDMA C2H descriptor size
constexpr size_t kDefaultBar = 0x20000; // covers 0x0000_0000..0x0001_FFFF (blocks + ADI window)

std::string sysErr(const std::string &what, const std::string &path)
{
    return what + " " + path + ": " + std::strerror(errno);
}

// Signal used to break the prefetch thread out of a blocking XDMA read when a stream closes (the driver
// waits interruptibly). Installed once, without SA_RESTART, and only if the application has not set a
// handler for it.
int wakeSignal()
{
    static int sig = [] {
        int s = SIGRTMIN + 3;
        struct sigaction old {};
        if (::sigaction(s, nullptr, &old) == 0 && old.sa_handler == SIG_DFL) {
            struct sigaction sa {};
            sa.sa_handler = [](int) {};
            sigemptyset(&sa.sa_mask);
            sa.sa_flags = 0;
            ::sigaction(s, &sa, nullptr);
            return s;
        }
        return 0;
    }();
    return sig;
}

class XdmaRxLink : public RxLink {
public:
    // bigRead > 0 (a fast continuous stream whose packets are exactly one 64 KB C2H descriptor): the reader holds its
    // reads until streamEnabled(), takes one descriptor per read until 8 reads in a row came back as one whole packet
    // (in step with the descriptors; leftovers of an earlier stream are consumed on the way), then reads bigRead bytes
    // per call. The XDMA C2H engine runs one read at a time and a 64 KB read tops out near the link rate (about
    // 975 MB/s, FPGA overflows within seconds); 256 KiB and larger reads in step lose nothing. Once in large-read mode
    // it stays there even when a read returns short: a descriptor-sized read after an unaligned one loses data.
    XdmaRxLink(const std::string &path, size_t maxPkt, size_t nbufs, PrefetchSched sched, size_t bigRead = 0)
        : path_(path), max_(maxPkt), big_(maxPkt == kMaxC2hPacket ? bigRead / kMaxC2hPacket * kMaxC2hPacket : 0),
          framer_(maxPkt), chunk_(std::max<size_t>(maxPkt, big_) + 4096)
    {
        if (big_ < 4 * kMaxC2hPacket) big_ = 0;
        if (big_) nbufs = std::max<size_t>(4, std::min<size_t>(nbufs, (64u << 20) / big_));
        fd_ = ::open(path.c_str(), O_RDONLY);
        if (fd_ < 0) throw Error(sysErr("open", path));
        drainLeftovers();
        if (nbufs > 0) {
            int sig = wakeSignal();
            pre_ = std::make_unique<PrefetchRx>(
                [this](uint8_t *b, size_t cap) -> ssize_t {
                    // a blocking read per packet; the driver's own timeout (or a signal) returns early
                    if (halt_.load() || (big_ && !enabled_.load())) {
                        std::this_thread::sleep_for(std::chrono::milliseconds(1));
                        return 0;
                    }
                    const size_t want = big_ ? (good_ >= 8 ? std::min(cap, big_) : size_t(kMaxC2hPacket)) : std::min(cap, max_);
                    ssize_t n = ::read(fd_, b, want);
                    // data left by the previous stream (header-only fragment): not part of this stream
                    // (whole packets of the old stream may come first, then the fragment: keep checking until the first SOB packet)
                    if (!started_ && n > 0) {
                        if (staleStartRead(b, long(n))) {
                            staleStartReads_++;
                            return 0;
                        }
                        if (startsWithSob(b, long(n)) || ++startReads_ >= 64) started_ = true;
                    }
                    // in step: 8 single-descriptor reads in a row that returned one whole packet. Once there, stay with large
                    // reads even when one returns short (the data is then contiguous; a descriptor-sized read after an
                    // unaligned one would lose the rest of that descriptor)
                    if (big_ && n > 0 && good_ < 8) {
                        const bool whole = size_t(n) == kMaxC2hPacket && (kc705_get32(b) >> 16) == KC705_PKT_MAGIC;
                        good_ = whole ? good_ + 1 : 0;
                    }
                    if (n >= 0) return n;
                    if (errno == EAGAIN || errno == ETIMEDOUT || errno == EINTR || errno == ERESTART) return 0;
                    return -ssize_t(errno);
                },
                big_ ? big_ : maxPkt, nbufs,
                [sig](std::thread &t) {
                    if (sig) ::pthread_kill(t.native_handle(), sig);
                },
                false,   // reads are a byte stream: framed below
                sched);
            pre_->waitStarted();
            auto st = pre_->stats();
            static bool told = false;
            if (sched.rtPriority > 0 && !st.realtime && !told) {
                told = true;
                std::fprintf(stderr, "kc705: ORx receive thread runs without real-time priority (SCHED_FIFO needs "
                                     "CAP_SYS_NICE or an rtprio limit, e.g. in /etc/security/limits.d)\n");
            }
            if (sched.cpu >= 0 && !st.pinned)
                std::fprintf(stderr, "kc705: could not pin the ORx receive thread to CPU %d\n", sched.cpu);
        }
    }
    ~XdmaRxLink() override
    {
        pre_.reset();
        ::close(fd_);
    }
    // The C2H path still holds data of the previous stream when a new link is opened (stale packets of the old stream, then the
    // 32-byte fragment, and the first packet of the new stream can be cut by it: t15 board test 2026-12-26, seq 0 missing).
    // The stream is not enabled yet: read and discard until the channel is quiet for 50 ms (at most 2 s).
    void drainLeftovers()
    {
        std::vector<uint8_t> tmp(kMaxC2hPacket);
        const auto end = std::chrono::steady_clock::now() + std::chrono::seconds(2);
        while (std::chrono::steady_clock::now() < end) {
            pollfd p{fd_, POLLIN, 0};
            if (::poll(&p, 1, 50) <= 0 || !(p.revents & POLLIN)) break;
            ssize_t n = ::read(fd_, tmp.data(), tmp.size());
            if (n <= 0) break;
            drainedBytes_ += uint64_t(n);
        }
    }
    size_t recv(uint8_t *buf, size_t cap, long timeoutUs) override
    {
        if (pre_) {
            // Reads need not line up with packets: frame the byte stream. Until the first packet that
            // starts a stream (SOB), drop what is there: data left in the C2H path by an earlier stream.
            auto t0 = std::chrono::steady_clock::now();
            for (;;) {
                size_t n;
                while ((n = framer_.pop(buf, cap)) > 0) {
                    if (!synced_) {
                        if (!(kc705_get32(buf + 4) & KC705_PKT_FLAG_SOB)) {
                            staleDropped_++;
                            continue;
                        }
                        synced_ = true;
                    }
                    return n;
                }
                long left = timeoutUs;
                if (timeoutUs >= 0) {
                    long used = long(std::chrono::duration_cast<std::chrono::microseconds>(
                                         std::chrono::steady_clock::now() - t0).count());
                    left = timeoutUs - used;
                    if (left <= 0) return 0;
                }
                size_t got;
                try {
                    got = pre_->recv(chunk_.data(), chunk_.size(), left);
                } catch (const std::runtime_error &e) {
                    throw Error(std::string(e.what()) + " (" + path_ + ")");
                }
                if (got == 0) return 0;
                framer_.push(chunk_.data(), got);
            }
        }
        // The XDMA C2H read blocks until TLAST or until the driver's own timeout (module param, default 10 s).
        // poll() is supported by newer driver versions; when it is not, the read simply blocks.
        pollfd p{fd_, POLLIN, 0};
        int pr = ::poll(&p, 1, int(timeoutUs / 1000));
        if (pr == 0) return 0;
        ssize_t n = ::read(fd_, buf, cap);
        if (n < 0) {
            if (errno == EAGAIN || errno == ETIMEDOUT || errno == EINTR) return 0;
            throw Error(sysErr("read", path_));
        }
        return size_t(n);
    }
    size_t maxPacket() const override { return max_; }
    void streamEnabled() override { enabled_ = true; }
    void streamStopping() override { halt_ = true; }

private:
    std::string path_;
    size_t max_;
    std::atomic<bool> halt_{false};     // streamStopping(): no new reads
    size_t big_ = 0;                    // large read size, 0 = one packet per read
    std::atomic<bool> enabled_{false};  // ORX.CTRL.ENABLE was written (large-read mode holds its reads until then)
    int good_ = 0;                      // reader thread only: consecutive whole-packet reads
    bool started_ = false;              // reader thread only: the first SOB packet has come (or 64 reads without one)
    int startReads_ = 0;
    std::atomic<uint64_t> staleStartReads_{0};
    uint64_t drainedBytes_ = 0;
    int fd_;
    PacketFramer framer_;
    std::vector<uint8_t> chunk_;
    bool synced_ = false;
    uint64_t staleDropped_ = 0;
    std::unique_ptr<PrefetchRx> pre_;   // last: its thread reads into fd_ and stops first
};

class XdmaTxLink : public TxLink {
public:
    // inflight > 0: up to that many writes queued on the H2C engine at once (AioWriter); 0, or a driver /
    // kernel without AIO: one blocking write() per packet.
    // sched: applied to the thread that calls send(), on its first call (tx_rt_prio / tx_cpu; default off).
    XdmaTxLink(const std::string &path, size_t maxPayload, size_t inflight, PrefetchSched sched = {})
        : path_(path), maxPayload_(maxPayload), sched_(sched)
    {
        fd_ = ::open(path.c_str(), O_WRONLY);
        if (fd_ < 0) throw Error(sysErr("open", path));
        if (inflight > 0) {
            aio_ = std::make_unique<AioWriter>(fd_, KC705_PKT_HDR_BYTES + maxPayload, inflight);
            if (!aio_->ok()) aio_.reset();
        }
    }
    ~XdmaTxLink() override
    {
        aio_.reset(); // waits (up to 2 s) for queued writes before the fd goes away
        ::close(fd_);
    }
    bool send(const uint8_t *pkt, size_t n, long timeoutUs) override
    {
        if (!schedDone_) {
            schedDone_ = true;
            if (sched_.rtPriority > 0 || sched_.cpu >= 0) {
                bool rt = false, pin = false;
                applyThreadSched(sched_, &rt, &pin);
                if (sched_.rtPriority > 0 && !rt)
                    std::fprintf(stderr, "kc705: Tx sending thread runs without real-time priority (SCHED_FIFO "
                                         "needs CAP_SYS_NICE or an rtprio limit)\n");
                if (sched_.cpu >= 0 && !pin)
                    std::fprintf(stderr, "kc705: could not pin the Tx sending thread to CPU %d\n", sched_.cpu);
            }
        }
        if (aio_) {
            bool unsupported = false;
            try {
                if (aio_->send(pkt, n, timeoutUs, &unsupported)) return true;
            } catch (const std::exception &e) {
                throw Error(path_ + ": " + e.what());
            }
            if (!unsupported) return false; // all writes still in flight: back-pressure
            aio_.reset();                    // first submit refused: plain write() from now on
        }
        // PCIe back-pressure: write() blocks until the H2C engine has taken the packet.
        ssize_t r = ::write(fd_, pkt, n);
        if (r < 0) {
            if (errno == ETIMEDOUT || errno == EAGAIN) return false;
            throw Error(sysErr("write", path_));
        }
        if (size_t(r) != n) throw Error("short write to " + path_);
        return true;
    }
    size_t maxPayload() const override { return maxPayload_; }
    bool async() const { return aio_ != nullptr; }

private:
    std::string path_;
    size_t maxPayload_;
    int fd_;
    std::unique_ptr<AioWriter> aio_;
    PrefetchSched sched_;
    bool schedDone_ = false;
};

class PcieTransport : public Transport {
public:
    explicit PcieTransport(const Args &args) : dev_(argOr(args, "dev", "/dev/xdma0"))
    {
        const std::string user = dev_ + "_user";
        fd_ = ::open(user.c_str(), O_RDWR | O_SYNC);
        if (fd_ < 0) throw Error(sysErr("open", user) + " (is the xdma module loaded and the FPGA programmed?)");
        size_ = size_t(argInt(args, "bar_size", kDefaultBar));
        struct stat st {};
        if (::fstat(fd_, &st) == 0 && S_ISREG(st.st_mode) && size_t(st.st_size) < size_) size_ = size_t(st.st_size);
        void *p = ::mmap(nullptr, size_, PROT_READ | PROT_WRITE, MAP_SHARED, fd_, 0);
        if (p == MAP_FAILED) {
            ::close(fd_);
            throw Error(sysErr("mmap", user));
        }
        bar_ = static_cast<volatile uint32_t *>(p);
        rxPayload_ = uint32_t(argInt(args, "dma_payload", 65504));
        rxBufs_ = size_t(argInt(args, "rx_bufs", 32));
        rxReadKib_ = int(argInt(args, "dma_read_kib", -1));
        rxSched_.rtPriority = int(argInt(args, "rx_rt_prio", 50));
        rxSched_.cpu = int(argInt(args, "rx_cpu", -1));
        txInflight_ = size_t(argInt(args, "tx_inflight", 16));
        txSched_.rtPriority = int(argInt(args, "tx_rt_prio", 0));
        txSched_.cpu = int(argInt(args, "tx_cpu", -1));
    }
    ~PcieTransport() override
    {
        ::munmap(const_cast<uint32_t *>(bar_), size_);
        ::close(fd_);
    }

    std::string kind() const override { return "pcie"; }
    uint32_t transportId() const override { return KC705_TRANSPORT_PCIE; }
    std::string address() const override { return dev_; }

    uint32_t read32(uint32_t addr) override
    {
        check(addr);
        return bar_[addr / 4];
    }
    void write32(uint32_t addr, uint32_t value) override
    {
        check(addr);
        bar_[addr / 4] = value;
    }

    std::unique_ptr<RxLink> openRx(const StreamConfig &cfg) override
    {
        uint32_t align = kc705_payload_align(cfg.format);
        uint32_t payload = cfg.payloadBytes ? cfg.payloadBytes : rxPayload_;
        // header + payload within one 64 KB C2H descriptor (a longer packet comes back split and padded)
        payload = std::min<uint32_t>(payload, kMaxC2hPacket - KC705_PKT_HDR_BYTES);
        payload = std::max(align, payload / align * align);
        write32(KC705_ORX_PKT_BYTES, payload);
        // Large reads for a fast continuous stream. dma_read_kib: 0 = never, N = that many KiB, unset = chosen from the
        // stream rate (about 4 ms of data, 256 KiB to 4 MiB; from 1.5 GB/s up (the link limit, 64 KiB reads keep up with /2 = 983 MB/s), and not for a finite stream, whose tail
        // would wait behind the read). On the t15 image the first large read of a stream comes back short and the driver
        // drops the rest of the packet it ended in (one packet lost at every start, board test 2026-12-26), so large
        // reads are used only where the descriptor-sized reads cannot keep up (about 975 MB/s): /2 and /1.
        size_t bigRead = 0;
        if (rxReadKib_ > 0) {
            bigRead = size_t(rxReadKib_) * 1024;
        } else if (rxReadKib_ < 0 && !cfg.finite) {
            const uint32_t chans = uint32_t(__builtin_popcount(cfg.chanMask));
            const double bps = double(read32(KC705_SYS_SAMPLE_RATE)) / double(1u << (read32(KC705_ORX_DECIM) & 3)) *
                               (cfg.format == KC705_FORMAT_SC12 ? 3.0 : 4.0) * chans;
            if (bps >= 1.5e9) bigRead = size_t(std::min(4.0 * 1048576, std::max(262144.0, bps * 0.004)));
        }
        return std::make_unique<XdmaRxLink>(dev_ + "_c2h_0", KC705_PKT_HDR_BYTES + payload, rxBufs_, rxSched_, bigRead);
    }
    bool cfgReadback(uint8_t *out, size_t bytes, uint64_t &ticks) override
    {
        const uint32_t need = KC705_SYS_FEATURES_CFG_CHAN_MASK | KC705_SYS_FEATURES_CFG_PCIE_MASK;
        if ((read32(KC705_SYS_FEATURES) & need) != need || bytes % 64) return false;
        const std::string path = dev_ + "_c2h_1";
        const int fd = ::open(path.c_str(), O_RDONLY);
        if (fd < 0) return false;
        struct Closer {
            int fd;
            ~Closer() { ::close(fd); }
        } closer{fd};
        constexpr uint32_t kPkt = 32768;
        std::vector<uint8_t> pkt(KC705_PKT_HDR_BYTES + kPkt);
        // one packet per read: C2H is a byte stream, a read that asks for more than is coming times out
        auto readPkt = [&](size_t payload) {
            const size_t want = KC705_PKT_HDR_BYTES + payload;
            for (size_t have = 0; have < want;) {
                ssize_t n = ::read(fd, pkt.data() + have, want - have);
                if (n <= 0) throw Error(sysErr("config channel read", path));
                have += size_t(n);
            }
        };
        auto idle = [&](int ms) {
            for (int i = 0; i < ms; i++) {
                if (!(read32(KC705_CFG_STATUS) & KC705_CFG_STATUS_BUSY_MASK)) return true;
                std::this_thread::sleep_for(std::chrono::milliseconds(1));
            }
            return false;
        };
        if (!idle(200)) { // left over from an interrupted transfer: abort, and drain the queued packet
            write32(KC705_CFG_CMD, KC705_CFG_CMD_ABORT_MASK);
            if (!idle(50)) readPkt(kPkt);
            if (!idle(200)) throw Error("config channel stays busy (another transfer?)");
        }
        write32(KC705_CFG_CMD, KC705_CFG_CMD_CLR_MASK);
        write32(KC705_CFG_CTRL, (1u << KC705_CFG_CTRL_LINK_SHIFT) | KC705_CFG_CTRL_PACE_EN_MASK);
        write32(KC705_CFG_RATE_Q, KC705_CFG_RATE_Q_RESET); // 1 Gbit/s (contract: leaves the stream its bandwidth)
        write32(KC705_CFG_PKT_BYTES, kPkt);
        write32(KC705_CFG_RB_OFFSET, 0);
        write32(KC705_CFG_RB_LEN, uint32_t(bytes));
        write32(KC705_CFG_CMD, KC705_CFG_CMD_RB_START_MASK);
        size_t got = 0;
        for (uint32_t seq = 0; got < bytes; seq++) {
            const size_t n = std::min<size_t>(kPkt, bytes - got);
            if (read32(KC705_CFG_STATUS) & KC705_CFG_STATUS_CFG_ERR_MASK) throw Error("config channel refused the readback");
            readPkt(n);
            kc705_pkt_hdr_t h{};
            if (kc705_pkt_decode(pkt.data(), uint32_t(KC705_PKT_HDR_BYTES + n), &h) != 0 || h.length != n || h.seq != seq ||
                kc705_get32(pkt.data() + 28) != got) {
                write32(KC705_CFG_CMD, KC705_CFG_CMD_ABORT_MASK);
                throw Error("config channel readback: unexpected packet");
            }
            if (seq == 0) ticks = h.timestamp;
            std::memcpy(out + got, pkt.data() + KC705_PKT_HDR_BYTES, n);
            got += n;
        }
        return true;
    }
    std::unique_ptr<TxLink> openTx(const StreamConfig &cfg) override
    {
        uint32_t align = kc705_payload_align(cfg.format);
        return std::make_unique<XdmaTxLink>(dev_ + "_h2c_0", rxPayload_ / align * align, txInflight_, txSched_);
    }

private:
    void check(uint32_t addr) const
    {
        if (addr % 4 || addr + 4 > size_) {
            char buf[80];
            std::snprintf(buf, sizeof(buf), "register address 0x%08x outside the mapped BAR", addr);
            throw Error(buf);
        }
    }

    std::string dev_;
    int fd_ = -1;
    size_t size_ = 0;
    volatile uint32_t *bar_ = nullptr;
    uint32_t rxPayload_;
    size_t rxBufs_;
    int rxReadKib_ = -1; // see openRx
    PrefetchSched rxSched_;
    size_t txInflight_;
    PrefetchSched txSched_;
};

} // namespace

std::unique_ptr<Transport> makePcieTransport(const Args &args) { return std::make_unique<PcieTransport>(args); }

std::vector<Args> discoverPcie(const Args &hint)
{
    std::vector<Args> out;
    const std::string pattern = argOr(hint, "dev_glob", "/dev/xdma*_user");
    glob_t g{};
    if (::glob(pattern.c_str(), 0, nullptr, &g) != 0) return out;
    for (size_t i = 0; i < g.gl_pathc; i++) {
        std::string user = g.gl_pathv[i];
        std::string dev = user.substr(0, user.size() - 5);
        if (hint.count("dev") && hint.at("dev") != dev) continue;
        try {
            Args a;
            a["dev"] = dev;
            auto t = makePcieTransport(a);
            if (t->read32(KC705_SYS_DEVICE_ID) != KC705_DEVICE_ID) continue;
            uint64_t dna = uint64_t(t->read32(KC705_SYS_DNA_LO)) | (uint64_t(t->read32(KC705_SYS_DNA_HI)) << 32);
            char ser[32];
            std::snprintf(ser, sizeof(ser), "%014llx", (unsigned long long)dna);
            a["transport"] = "pcie";
            a["serial"] = ser;
            a["label"] = "KC705 ADRV9008 [pcie " + dev + "]";
            out.push_back(a);
        } catch (...) {
            // not ours or not accessible
        }
    }
    ::globfree(&g);
    return out;
}

} // namespace kc705
