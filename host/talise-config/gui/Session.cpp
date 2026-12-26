// SPDX-License-Identifier: MIT
#include "Session.hpp"

#include <QMetaObject>
#include <QStringList>

#include "kc705/Transport.hpp"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"

Session::Session() : ctx_(new QObject), own_(tcfg::makeOwnership())
{
    qRegisterMetaType<Snapshot>("Snapshot");
    qRegisterMetaType<tcfg::Features>("tcfg::Features");
    ctx_->moveToThread(&thread_);
    connect(&thread_, &QThread::finished, ctx_, &QObject::deleteLater);
    thread_.setObjectName("talise-device");
    thread_.start();
}

Session::~Session()
{
    QMetaObject::invokeMethod(ctx_, [this] {
        api_.reset();
        dev_.reset();
    }, Qt::BlockingQueuedConnection);
    thread_.quit();
    thread_.wait();
}

static kc705::Args parseArgs(const QString &s)
{
    kc705::Args a;
    for (const QString &kv : s.split(',', Qt::SkipEmptyParts)) {
        const int eq = kv.indexOf('=');
        if (eq < 0) a[kv.trimmed().toStdString()] = "";
        else a[kv.left(eq).trimmed().toStdString()] = kv.mid(eq + 1).trimmed().toStdString();
    }
    return a;
}

void Session::publishFeatures()
{
    const tcfg::Features f = api_ ? api_->features() : tcfg::Features{};
    QMetaObject::invokeMethod(this, [this, f] {
        features_ = f;
        emit featuresChanged(f);
    });
}

void Session::open(const QString &args)
{
    args_ = args;
    if (busy_++ == 0) emit busyChanged(true);
    emit activity("connecting");
    QMetaObject::invokeMethod(ctx_, [this, args] {
        try {
            api_.reset();
            dev_.reset();
            open_ = false;
            auto a = parseArgs(args);
            // 1GbE (contract §1.4): link=1gbe is GUI-only; addr=dhcp means "find the board by UDP discovery, else
            // use the fallback static IP" (DHCP first, fallback 192.168.50.254)
            a.erase("link");
            if (a.count("addr") && a["addr"] == "dhcp") {
                const std::string fb = a.count("fallback") ? a["fallback"] : std::string("192.168.50.254");
                a.erase("fallback");
                std::string found;
                try {
                    kc705::Args hint{{"transport", "sfp"}};
                    for (const auto &d : kc705::discoverUdp(hint))
                        if (d.count("addr")) { found = d.at("addr"); break; }
                } catch (...) {}
                a["addr"] = found.empty() ? fb : found;
                QMetaObject::invokeMethod(this, [this, found, fb] {
                    emit log(found.empty() ? QString("1GbE: no DHCP board found by discovery, using fallback %1").arg(QString::fromStdString(fb))
                                           : QString("1GbE: discovered %1").arg(QString::fromStdString(found)));
                });
            }
            dev_ = std::make_unique<kc705::Device>(a);
            api_ = std::make_unique<tcfg::DeviceApi>(*dev_);
            api_->detect();
            open_ = true;
            const auto &i = dev_->info();
            kind_ = QString::fromStdString(i.transport);
            publishFeatures();
            emit opened(QString("%1 %2 · FPGA %3 · serial %4")
                            .arg(QString::fromStdString(i.transport), QString::fromStdString(i.address),
                                 QString::fromStdString(i.fpgaVersionString()), QString::fromStdString(i.serial)));
        } catch (const std::exception &e) {
            api_.reset();
            dev_.reset();
            emit error("connect", QString::fromStdString(tcfg::describeError(e)));
        }
        QMetaObject::invokeMethod(this, [this] {
            if (--busy_ == 0) emit busyChanged(false);
            emit activity("idle");
        });
    });
}

void Session::close()
{
    QMetaObject::invokeMethod(ctx_, [this] {
        api_.reset();
        dev_.reset();
        open_ = false;
        emit closed();
    });
}

void Session::finishTask(const QString &what, const QString &err, const std::function<void(const QString &)> &done)
{
    QMetaObject::invokeMethod(this, [this, what, err, done] {
        if (done) done(err);
        if (!err.isEmpty()) emit error(what, err);
        if (--busy_ == 0) {
            emit busyChanged(false);
            emit activity("idle");
        }
    });
}

void Session::post(const QString &what, Task fn, std::function<void(const QString &)> done)
{
    if (busy_++ == 0) emit busyChanged(true);
    emit activity(what);
    QMetaObject::invokeMethod(ctx_, [this, what, fn = std::move(fn), done = std::move(done)] {
        QString err;
        if (!api_) err = "not connected";
        else {
            const size_t missingBefore = api_->features().missingOps.size();
            try {
                fn(*api_);
            } catch (const std::exception &e) {
                err = QString::fromStdString(tcfg::describeError(e));
            }
            if (api_->features().missingOps.size() != missingBefore) publishFeatures();
        }
        finishTask(what, err, done);
    });
}

void Session::postIfIdle(const QString &what, Task fn)
{
    int expected = 0;
    if (!busy_.compare_exchange_strong(expected, 1)) return;
    QMetaObject::invokeMethod(ctx_, [this, what, fn = std::move(fn)] {
        if (api_) {
            try {
                fn(*api_);
            } catch (const std::exception &e) {
                emit error(what, QString::fromStdString(tcfg::describeError(e)));
            }
        }
        busy_--;
    });
}

void Session::poll()
{
    if (!open_ || polling_.exchange(true)) return;
    // Snapshot reads use read-only RPCs (served during jobs, contract §2.6) and registers, so they also run
    // while a job is queued: they go through the worker queue but never start a job.
    QMetaObject::invokeMethod(ctx_, [this] {
        Snapshot s;
        if (api_) {
            auto &d = api_->dev();
            auto &t = d.transport();
            try {
                s.st = d.rpc().status();
                s.deviceRate = t.read32(KC705_SYS_SAMPLE_RATE);
                s.txLog2 = t.read32(KC705_TX_INTERP) & 7;
                s.orxLog2 = t.read32(KC705_ORX_DECIM) & 7;
                s.txFormat = t.read32(KC705_TX_FORMAT);
                s.orxFormat = t.read32(KC705_ORX_FORMAT);
                s.txBps = t.read32(KC705_PANEL_TX_RATE);
                s.orxBps = t.read32(KC705_PANEL_ORX_RATE);
                s.panelErrors = t.read32(KC705_PANEL_ERRORS);
                s.underflows = t.read32(KC705_TX_UNDERFLOWS);
                s.overflows = t.read32(KC705_ORX_OVERFLOWS);
                s.heartbeat = t.read32(KC705_SYS_FW_HEARTBEAT);
                s.burstStatus = t.read32(KC705_BURST_STATUS);
                s.burstTxLen = t.read32(KC705_BURST_TX_LEN);
                if (s.st.ready) {
                    try {
                        s.rfLo = d.rpc().getLo(KC705_LO_RF_PLL);
                        s.auxLo = d.rpc().getLo(KC705_LO_AUX_LO);
                        s.loValid = true;
                        s.jesd = d.rpc().call(KC705_OP_JESD_STATUS).words;
                    } catch (...) {
                    }
                    try {
                        if (api_->features().hasFw(tcfg::contract::FW_ORX_LO_SRC) &&
                            !api_->features().opMissing(tcfg::contract::op::ORX_LO_SRC_GET)) {
                            s.activeOrxLo = api_->orxLoSrcGet().second;
                        } else if (s.loValid) {
                            s.activeOrxLo = d.rpc().useCaseInfo().orxLo == KC705_LO_AUX_LO ? s.auxLo : s.rfLo;
                        }
                    } catch (...) {
                    }
                }
                try {
                    s.clkLocked = d.rpc().call(KC705_OP_CLK_STATUS).words.at(1);
                } catch (...) {
                }
                if (pollCount_++ % 5 == 0 || cachedProfile_.isEmpty()) {
                    try {
                        cachedProfile_ = QString::fromStdString(d.rpc().profileInfo("").name);
                        cachedUseCase_ = QString::fromStdString(d.rpc().useCaseInfo("").name);
                    } catch (...) {
                    }
                }
                s.profile = cachedProfile_;
                s.useCase = cachedUseCase_;
                if (api_->features().hasRtl(tcfg::contract::RTL_ETH1G)) s.e1gStatus = api_->e1gStatus();
                if (api_->features().hasFw(tcfg::contract::FW_AD9528_RPC)) {
                    try {
                        s.ad9528 = api_->ad9528Status();
                        s.ad9528Valid = true;
                    } catch (...) {
                    }
                }
                if (api_->features().hasCap(tcfg::contract::CAPS_DBG)) {
                    try {
                        for (unsigned m = 0; m < tcfg::dbg::kMeters; m++) s.meters[m] = tcfg::dbg::readMeter(t, m);
                        s.metersValid = true;
                    } catch (...) {
                    }
                }
                s.valid = true;
            } catch (const std::exception &e) {
                emit error("status poll", QString::fromStdString(tcfg::describeError(e)));
            }
        }
        QMetaObject::invokeMethod(this, [this, s]() mutable {
            s.c2h = own_->owner(tcfg::Resource::C2H);
            s.h2c = own_->owner(tcfg::Resource::H2C);
            s.ddr3 = own_->owner(tcfg::Resource::DDR3);
            s.cfg = own_->owner(tcfg::Resource::CFG);
            polling_ = false;
            emit snapshot(s);
        });
    });
}
