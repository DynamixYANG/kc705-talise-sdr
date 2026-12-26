// SPDX-License-Identifier: MIT
// Device session: one worker thread owns kc705::Device + tcfg::DeviceApi; every hardware call runs there so long
// RPC jobs never block the UI. Also polls a status snapshot for the fixed status bar.
#pragma once

#include <QObject>
#include <QString>
#include <QThread>

#include <atomic>
#include <functional>
#include <memory>

#include <array>

#include "DeviceApi.hpp"
#include "Dbg.hpp"
#include "Ownership.hpp"

struct Snapshot {
    bool valid = false;
    kc705::RadioStatus st;
    double deviceRate = 0;
    unsigned txLog2 = 0, orxLog2 = 0;
    uint32_t txFormat = 0, orxFormat = 0;
    double txBps = 0, orxBps = 0; // PANEL.TX_RATE / ORX_RATE (bytes/s)
    uint32_t panelErrors = 0, underflows = 0, overflows = 0;
    uint64_t rfLo = 0, auxLo = 0;
    uint64_t activeOrxLo = 0;
    bool loValid = false;
    uint32_t clkLocked = 0;
    QString profile, useCase;
    std::vector<uint32_t> jesd; // fpga_tx_state, fpga_rx_state, deframer, framer, lane_mask
    uint32_t heartbeat = 0;
    uint32_t burstStatus = 0, burstTxLen = 0; // BURST.STATUS / TX_LEN
    tcfg::OwnerInfo c2h, h2c, ddr3, cfg;
    uint32_t e1gStatus = 0;
    bool ad9528Valid = false;
    tcfg::Ad9528Status ad9528;
    bool metersValid = false;  // DBG power meters (SYS.CAPS.DBG)
    std::array<tcfg::dbg::MeterReading, tcfg::dbg::kMeters> meters;
};
Q_DECLARE_METATYPE(Snapshot)
Q_DECLARE_METATYPE(tcfg::Features)

class Session : public QObject {
    Q_OBJECT
public:
    using Task = std::function<void(tcfg::DeviceApi &)>;
    Session();
    ~Session() override;

    void open(const QString &args);
    void close();
    bool isOpen() const { return open_; }
    bool busy() const { return busy_ > 0; }
    QString transportKind() const { return kind_; }
    QString args() const { return args_; }
    tcfg::IOwnership &ownership() { return *own_; }
    const tcfg::Features &features() const { return features_; } // GUI-thread copy

    // Run fn on the worker. done (GUI thread) receives "" on success or the error text.
    void post(const QString &what, Task fn, std::function<void(const QString &err)> done = {});
    void postIfIdle(const QString &what, Task fn);
    void poll(); // queue a snapshot refresh

signals:
    void opened(QString description);
    void closed();
    void error(QString what, QString message);
    void log(QString message);
    void busyChanged(bool busy);
    void activity(QString text);
    void featuresChanged(tcfg::Features f);
    void snapshot(Snapshot s);

private:
    void finishTask(const QString &what, const QString &err, const std::function<void(const QString &)> &done);
    void publishFeatures();
    QThread thread_;
    QObject *ctx_;
    std::unique_ptr<kc705::Device> dev_;
    std::unique_ptr<tcfg::DeviceApi> api_;
    std::unique_ptr<tcfg::IOwnership> own_;
    std::atomic<bool> open_{false};
    std::atomic<int> busy_{0};
    std::atomic<bool> polling_{false};
    QString kind_, args_;
    tcfg::Features features_;
    int pollCount_ = 0;
    QString cachedProfile_, cachedUseCase_;
};
