// SPDX-License-Identifier: MIT
// Receive Capture tab (design.md §3.5): DDR3 burst capture of the active receive path (ORx, or Rx1 + Rx2) → readback → FFT / waterfall.
// Not dependent on SoapySDR or a continuous C2H stream. Readback shares C2H with Soapy until the separate readback
// channel RTL exists (contract §1.2 CFG block, RB_ROUTE); the config-channel pacer is 1 Gb/s per direction.
#include <array>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QElapsedTimer>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include <cmath>

#include "../Page.hpp"
#include "../Pages.hpp"
#include "../Plot.hpp"
#include "Common.hpp"
#include "Dsp.hpp"
#include "kc705/Burst.hpp"

using namespace tcfg;

namespace {

class CapturePage : public Page {
public:
    CapturePage(Session *s, bool rx) : Page(s, "Receive Capture"), rx_(false)
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *tb = new QHBoxLayout;
        start_ = ui::button("▶ Start", "Auto-repeat burst captures at the interval", "pri");
        auto *stop = ui::button("■ Stop", "Stop auto-repeat");
        single_ = ui::button("Single capture", "One burst capture + readback");
        single_->setObjectName("orxCaptureSingle");
        view_ = ui::combo({"Spectrum + waterfall", "Spectrum", "Time (I/Q)"}, "View");
        chan_ = ui::combo({"ORx"}, "Channel: follows the Receive page (ORx, or Rx1 + Rx2 / Rx1 / Rx2 when Rx is the active path)");
        chan_->setObjectName("captureChannel");
        auto *save = ui::button("Save .cf32", "Save the last capture as interleaved float32 I/Q");
        auto *png = ui::button("PNG", "Save the plots as PNG");
        tb->addWidget(start_);
        tb->addWidget(stop);
        tb->addWidget(single_);
        tb->addSpacing(12);
        tb->addWidget(ui::dim("View"));
        tb->addWidget(view_);
        tb->addWidget(ui::dim("Ch"));
        tb->addWidget(chan_);
        tb->addWidget(save);
        tb->addWidget(png);
        tb->addStretch(1);
        tb->addWidget(ui::dim("Mode:"));
        tb->addWidget(ui::roleLabel("Burst (DDR3)", "ro", "Capture into the DDR3 capture region, then read back"));
        modeLbl_ = ui::roleLabel("ORx", "ro", "Active receive path (ORX.MODE): set on the Receive page");
        tb->addWidget(modeLbl_);
        v->addLayout(tb);
        auto *h = new QHBoxLayout;
        auto *plots = new QVBoxLayout;
        spec_ = new PlotWidget("Receive spectrum");
        spec_->setXLabel("MHz");
        spec_->setYLabel("dBFS");
        spec_->setYRange(-140, 0);
        spec_->setPlaceholder("Press Single capture or Start");
        specTrace_ = spec_->addTrace("live", QColor("#f5c542"));
        maxTrace_ = spec_->addTrace("max hold", QColor("#7aa2f7"));
        spec2Trace_ = spec_->addTrace("Rx2", QColor("#5ad1c0"));
        max2Trace_ = spec_->addTrace("Rx2 max hold", QColor("#c792ea"));
        wf_ = new WaterfallWidget;
        wf_->setMinimumHeight(140);
        plots->addWidget(spec_, 3);
        plots->addWidget(wf_, 2);
        h->addLayout(plots, 3);
        auto *side = new QVBoxLayout;
        side->addWidget(buildCapturePanel());
        side->addWidget(buildFftPanel());
        side->addWidget(buildMeasPanel());
        side->addStretch(1);
        h->addLayout(side, 1);
        v->addLayout(h, 1);
        result_ = ui::ro("—", "Last capture result");
        result_->setObjectName("orxCaptureResult");
        v->addWidget(result_);
        timer_ = new QTimer(this);
        connect(timer_, &QTimer::timeout, this, [this] { captureOnce(); });
        connect(start_, &QPushButton::clicked, this, [this] {
            timer_->start(std::max(10, interval_->text().toInt()));
            captureOnce();
        });
        connect(stop, &QPushButton::clicked, this, [this] { timer_->stop(); });
        connect(single_, &QPushButton::clicked, this, [this] { captureOnce(); });
        connect(save, &QPushButton::clicked, this, [this] { saveCf32(); });
        connect(png, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getSaveFileName(this, "PNG", "capture.png", "PNG (*.png)");
            if (!f.isEmpty()) grab().save(f);
        });
        connect(view_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) { wf_->setVisible(i == 0); redraw(); });
    }

    QWidget *buildCapturePanel()
    {
        auto *g = ui::group("Capture · Burst (DDR3)", "ARM → capture N samples into the DDR3 capture region → READBACK → FFT. Samples between captures are dropped");
        auto *grid = new QGridLayout(g);
        src_ = ui::combo({"JESD ORx", "ramp", "Tx loopback"}, "ORX.SRC for the capture (JESD = the receive path selected on the Receive page; Rx has no JESD link on the ADRV9008-2)");
        src_->setObjectName("orxCaptureSource");
        decim_ = ui::ro("÷1 · 000.00 MSPS", "ORX.DECIM and the resulting capture rate");
        len_ = ui::edit("65536", "000000000", "Length N: samples per channel per capture. No GUI clamp (Max N shown)");
        maxN_ = ui::ro("125 829 120", "Capture region (DDR_SIZE / 2) / 4 B per sc16 sample");
        auto *runBox = new QHBoxLayout;
        interval_ = ui::edit("250", "000000", "Auto-repeat interval in ms");
        runBox->addWidget(ui::dim("Interval"));
        runBox->addWidget(interval_);
        runBox->addWidget(ui::dim("ms"));
        runBox->addStretch(1);
        cps_ = ui::ro("0.0", "Measured captures per second");
        link_ = ui::ro("PCIe · cap 1.0 Gb/s per direction", "Config-tool data channel: pacer CFG.RATE_Q, 1 Gb/s per direction (contract §1.2)");
        rbRate_ = ui::ro("00.0 MS/s", "Readback throughput in MS/s (1.0 Gb/s sc16 = 31.25 MS/s)");
        c2h_ = ui::ro("SoapySDR (pid 00000)", "c2h0 owner now (lock file, contract §4)");
        int r = 0;
        gridRow(grid, r++, "Mode", {roText("Burst (DDR3)", "Read-only")});
        gridRow(grid, r++, "Source", {src_});
        gridRow(grid, r++, "Decim", {decim_});
        gridRow(grid, r++, "Length N", {len_});
        gridRow(grid, r++, "Max N", {maxN_});
        grid->addWidget(ui::dim("Run"), r, 0);
        grid->addLayout(runBox, r++, 1);
        gridRow(grid, r++, "Captures/s", {cps_});
        cfgBadge_ = gate(rtl(contract::RTL_CFG_CHAN), {}, "RTL", "Separate config readback channel + pacer (SYS.FEATURES.CFG_CHAN)");
        gridRow(grid, r++, "Link", {link_, cfgBadge_});
        gridRow(grid, r++, "Readback", {rbRate_});
        gridRow(grid, r++, "C2H now", {c2h_});
        dmaBadge_ = gate(rtl(contract::RTL_BURST_FIX), {}, "RTL", "burst_dma fix pending (RTL). Until a separate readback channel exists, readback shares C2H with Soapy and waits while Soapy streams");
        grid->addWidget(dmaBadge_, r++, 0, 1, 2);
        connect(src_, qOverload<int>(&QComboBox::activated), this, [this](int i) {
            resetAverage();
            run("ORX.SRC", [i](DeviceApi &api) { api.dev().transport().write32(KC705_ORX_SRC, uint32_t(i)); });
        });
        return g;
    }

    QWidget *buildFftPanel()
    {
        auto *g = ui::group("FFT / Display");
        auto *grid = new QGridLayout(g);
        fft_ = ui::combo({"1024", "2048", "4096", "8192", "16384", "32768", "65536"}, "FFT size");
        fft_->setCurrentIndex(3);
        win_ = ui::combo({"Rect", "Hann", "Blackman-Harris", "Flat Top"}, "Window");
        win_->setCurrentIndex(2);
        avg_ = ui::edit("4", "0000", "Exponential average (captures)");
        maxHold_ = ui::check("Max hold", false, "Show the max-hold trace");
        ref_ = ui::edit("0", "-0000", "Reference level (dBFS, top of the plot)");
        range_ = ui::edit("140", "0000", "Display range (dB)");
        gridRow(grid, 0, "FFT", {fft_, win_});
        gridRow(grid, 1, "Average", {avg_, maxHold_});
        gridRow(grid, 2, "Ref / range", {ref_, range_, ui::dim("dB")});
        connect(maxHold_, &QCheckBox::toggled, this, [this](bool on) {
            spec_->setTraceVisible(maxTrace_, on);
            maxHoldDb_.clear();
            max2Db_.clear();
        });
        spec_->setTraceVisible(maxTrace_, false);
        spec_->setTraceVisible(spec2Trace_, false);
        spec_->setTraceVisible(max2Trace_, false);
        for (auto *e : {ref_, range_}) connect(e, &QLineEdit::editingFinished, this, [this] { redraw(); });
        return g;
    }

    QWidget *buildMeasPanel()
    {
        auto *g = ui::group("Markers · Measurements", "Peak search on the averaged spectrum");
        auto *vl = new QVBoxLayout(g);
        meas_ = ui::table({"Item", "Value"}, 6);
        const char *items[] = {"Peak 1", "Peak 2", "Noise floor", "SFDR", "Avg power", "Peak sample"};
        for (int i = 0; i < 6; i++) {
            ui::setCell(meas_, i, 0, items[i]);
            ui::setCell(meas_, i, 1, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
        }
        meas_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        ui::fitTableHeight(meas_);
        vl->addWidget(meas_);
        return g;
    }

    void resetAverage()
    {
        avgDb_.clear();
        maxHoldDb_.clear();
        avg2Db_.clear();
        max2Db_.clear();
    }

    void captureOnce()
    {
        if (inFlight_ || !connected_) return;
        bool ok = false;
        const size_t n = size_t(len_->text().trimmed().toULongLong(&ok));
        ui::setFlag(len_, "bad", !ok || n == 0);
        if (!ok || n == 0) return;
        // RX lane (FEATURES.BURST_RX_LANE): the capture runs on its own DDR3 lane, so it does not wait for a Tx playback or a
        // Tx Injection load, and needs no DDR3 ownership. Without the lane the whole burst engine is shared with Tx Injection.
        const bool lane = s_->features().hasRtl(contract::RTL_BURST_RX_LANE);
        ownsDdr_ = false;
        if (!lane) {
            OwnerInfo cur;
            if (!s_->ownership().acquire(Resource::DDR3, "Talise Config Tool · " + name().toStdString(), &cur)) {
                showResult(result_, "Capture", "DDR3 busy: " + QString::fromStdString(cur.display()));
                timer_->stop();
                return;
            }
            ownsDdr_ = true;
        }
        inFlight_ = true;
        const uint32_t src = uint32_t(src_->currentIndex());
        // the dB average and max hold belong to one signal: start over when the source or rate changes
        if (src != avgSrc_ || rate_ != avgRate_) resetAverage();
        avgSrc_ = src;
        avgRate_ = rate_;
        // channel selection: ORx = slot 0; Rx mode: Rx1 + Rx2 (both slots), Rx1 or Rx2
        std::vector<size_t> chans = {0};
        if (rxMode_) chans = chan_->currentIndex() == 0 ? std::vector<size_t>{0, 1} : std::vector<size_t>{size_t(chan_->currentIndex() - 1)};
        const size_t nch = chans.size();
        auto data = std::make_shared<std::array<std::vector<cf>, 2>>();
        for (size_t k = 0; k < nch; k++) (*data)[k].resize(n);
        auto secs = std::make_shared<double>(0);
        s_->post("Burst capture", [data, secs, n, src, lane, chans, nch](DeviceApi &api) {
            auto &tr = api.dev().transport();
            if (tr.read32(KC705_ORX_SRC) != src) {
                if (tr.read32(KC705_ORX_CTRL) & KC705_ORX_CTRL_ENABLE_MASK)
                    throw std::runtime_error("ORx stream is running with another source: stop it first");
                tr.write32(KC705_ORX_SRC, src);
            }
            kc705::BurstManager bm(tr);
            kc705::BurstArm a;
            a.play = false;
            a.capture = true;
            a.immediate = true;
            a.captureTimes = n;
            a.captureChans = chans;
            if (lane) {
                bm.armRx(a);
                if (!bm.waitDoneRx(5.0)) throw std::runtime_error("capture timeout (BURST.STATUS_RX)");
            } else {
                bm.arm(a);
                if (!bm.waitDone(5.0)) throw std::runtime_error("capture timeout (BURST.STATUS)");
            }
            QElapsedTimer t;
            t.start();
            void *buffs[2] = {(*data)[0].data(), nch > 1 ? (*data)[1].data() : nullptr};
            uint64_t first = 0;
            const size_t got = bm.readback(kc705::HostFormat::CF32, buffs, n, first, 10.0, lane);
            for (size_t k = 0; k < nch; k++) (*data)[k].resize(got);
            *secs = t.elapsed() / 1000.0;
        }, [this, data, secs](const QString &e) {
            inFlight_ = false;
            if (ownsDdr_) s_->ownership().release(Resource::DDR3);
            ownsDdr_ = false;
            if (!e.isEmpty()) {
                showResult(result_, "Capture", e);
                timer_->stop();
                return;
            }
            last_ = (*data)[0];
            last2_ = (*data)[1];
            const double msps = *secs > 0 ? readbackMsps(last_.size(), unsigned(1 + (last2_.empty() ? 0 : 1)), *secs) : 0;
            rbRate_->setFullText(QString("%1 MS/s").arg(msps, 0, 'f', 1));
            const qint64 now = QDateTime::currentMSecsSinceEpoch();
            if (lastAt_) cps_->setFullText(QString::number(1000.0 / std::max<qint64>(1, now - lastAt_), 'f', 1));
            lastAt_ = now;
            showResult(result_, QString("Capture %L1 samples").arg(last_.size()), {});
            process();
        });
    }

    void process()
    {
        if (last_.empty()) return;
        size_t nfft = size_t(fft_->currentText().toUInt());
        while (nfft > last_.size() && nfft > 64) nfft /= 2;
        auto db = welchDbfs(last_.data(), last_.size(), nfft, Window(win_->currentIndex()));
        const double a = 1.0 / std::max(1, avg_->text().toInt());
        if (avgDb_.size() != db.size()) avgDb_ = db;
        else
            for (size_t i = 0; i < db.size(); i++) avgDb_[i] = float((1 - a) * avgDb_[i] + a * db[i]);
        if (maxHoldDb_.size() != db.size()) maxHoldDb_ = db;
        else
            for (size_t i = 0; i < db.size(); i++) maxHoldDb_[i] = std::max(maxHoldDb_[i], db[i]);
        if (!last2_.empty()) {
            size_t n2 = nfft;
            while (n2 > last2_.size() && n2 > 64) n2 /= 2;
            auto d2 = welchDbfs(last2_.data(), last2_.size(), n2, Window(win_->currentIndex()));
            if (avg2Db_.size() != d2.size()) avg2Db_ = d2;
            else for (size_t i = 0; i < d2.size(); i++) avg2Db_[i] = float((1 - a) * avg2Db_[i] + a * d2[i]);
            if (max2Db_.size() != d2.size()) max2Db_ = d2;
            else for (size_t i = 0; i < d2.size(); i++) max2Db_[i] = std::max(max2Db_[i], d2[i]);
        } else {
            avg2Db_.clear();
            max2Db_.clear();
        }
        redraw();
        const double fs = rate_ > 0 ? rate_ : 1.0;
        const auto pk = findPeaks(avgDb_, 2);
        auto binHz = [&](size_t b) { return (double(b) - double(avgDb_.size()) / 2) * fs / double(avgDb_.size()); };
        QList<PlotWidget::Marker> mk;
        for (size_t i = 0; i < pk.size() && i < 2; i++) {
            ui::setCell(meas_, int(i), 1, QString("%1 MHz · %2 dBFS").arg(binHz(pk[i].bin) / 1e6, 0, 'f', 3).arg(pk[i].db, 0, 'f', 1), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            mk << PlotWidget::Marker{binHz(pk[i].bin) / 1e6, pk[i].db, QString("M%1").arg(i + 1), QColor("#ffffff")};
        }
        spec_->setMarkers(mk);
        std::vector<float> s = avgDb_;
        std::nth_element(s.begin(), s.begin() + s.size() / 2, s.end());
        const float floorDb = s[s.size() / 2];
        ui::setCell(meas_, 2, 1, QString("%1 dBFS/bin").arg(floorDb, 0, 'f', 1), {}, true, Qt::AlignRight | Qt::AlignVCenter);
        if (pk.size() >= 2) ui::setCell(meas_, 3, 1, QString("%1 dB").arg(pk[0].db - pk[1].db, 0, 'f', 1), {}, true, Qt::AlignRight | Qt::AlignVCenter);
        const auto c = computeCcdf(last_.data(), last_.size());
        ui::setCell(meas_, 4, 1, QString("%1 dBFS").arg(c.avgDbfs, 0, 'f', 1), {}, true, Qt::AlignRight | Qt::AlignVCenter);
        ui::setCell(meas_, 5, 1, QString("%1 dBFS").arg(c.peakDbfs, 0, 'f', 1), {}, true, Qt::AlignRight | Qt::AlignVCenter);
        wf_->pushRow(db, refDb() - rangeDb(), refDb());
    }

    double refDb() const { return ref_->text().toDouble(); }
    double rangeDb() const { return std::max(10.0, range_->text().toDouble()); }

    void redraw()
    {
        if (avgDb_.empty()) return;
        const double fs = rate_ > 0 ? rate_ : 1.0;
        const double dx = fs / 1e6 / double(avgDb_.size());
        spec_->setTraceY(specTrace_, avgDb_, -fs / 2e6, dx);
        spec_->setTraceY(maxTrace_, maxHoldDb_, -fs / 2e6, dx);
        spec_->setTraceVisible(spec2Trace_, !avg2Db_.empty());
        spec_->setTraceVisible(max2Trace_, !avg2Db_.empty() && maxHold_->isChecked());
        if (!avg2Db_.empty()) {
            spec_->setTraceY(spec2Trace_, avg2Db_, -fs / 2e6, fs / 1e6 / double(avg2Db_.size()));
            spec_->setTraceY(max2Trace_, max2Db_, -fs / 2e6, fs / 1e6 / double(avg2Db_.size()));
        }
        spec_->setXRange(-fs / 2e6, fs / 2e6);
        spec_->setYRange(refDb() - rangeDb(), refDb());
    }

    void saveCf32()
    {
        if (last_.empty()) return;
        const QString f = QFileDialog::getSaveFileName(this, "Save capture", "capture.cf32", "cf32 (*.cf32)");
        if (f.isEmpty()) return;
        QFile out(f);
        if (out.open(QIODevice::WriteOnly)) out.write(reinterpret_cast<const char *>(last_.data()), qint64(last_.size() * sizeof(cf)));
        if (!last2_.empty()) {
            QFile out2(f + ".ch2");
            if (out2.open(QIODevice::WriteOnly)) out2.write(reinterpret_cast<const char *>(last2_.data()), qint64(last2_.size() * sizeof(cf)));
        }
        QFile js(f + ".json");
        if (js.open(QIODevice::WriteOnly)) js.write(QString("{\"sample_rate\": %1}\n").arg(rate_, 0, 'f', 3).toUtf8());
    }

    void onConnected() override
    {
        s_->post("BURST.DDR_SIZE", [this](DeviceApi &api) {
            const uint32_t d = api.dev().transport().read32(KC705_BURST_DDR_SIZE);
            QMetaObject::invokeMethod(this, [this, d] { maxN_->setFullText(QString("%L1").arg(uint64_t(d) / 2 / 4)); });
        });
    }
    void onDisconnected() override { timer_->stop(); }
    // the source follows the active receive path (ORX.MODE): ORx = slot 0, Rx = slots 0 / 1
    void applyMode(bool rx)
    {
        if (rx == rxMode_ && chan_->count() > 0) return;
        rxMode_ = rx;
        QSignalBlocker b(chan_);
        chan_->clear();
        chan_->addItems(rx ? QStringList{"Rx1 + Rx2", "Rx1", "Rx2"} : QStringList{"ORx"});
        modeLbl_->setText(rx ? "Rx" : "ORx");
        src_->setItemText(0, rx ? "JESD Rx" : "JESD ORx");
        resetAverage();
    }
    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        rate_ = rxMode_ && rateRx_ ? double(rateRx_) / double(1u << s.orxLog2) : pathRate(s.deviceRate, s.orxLog2);
        decim_->setFullText(QString("÷%1 · %2 MSPS").arg(1 << s.orxLog2).arg(QString::fromStdString(fmtMsps(rate_))));
        c2h_->setFullText(QString::fromStdString(s.c2h.display()));
        if (isVisible()) s_->postIfIdle("Receive mode", [this](DeviceApi &api) {
            const bool rx = api.features().hasRtl(contract::RTL_MULTI_RX) && (api.dev().transport().read32(KC705_ORX_MODE) & 1);
            const uint32_t rateRx = rx ? api.dev().transport().read32(KC705_SYS_RATE_RX) : 0;
            QMetaObject::invokeMethod(this, [this, rx, rateRx] { rateRx_ = rateRx; applyMode(rx); });
        });
        const QString k = s_->transportKind();
        const QString lk = k == "pcie" ? "PCIe" : k == "sfp" ? (s_->args().contains("1gbe") ? "1GbE" : "SFP+") : k == "mock" ? "Mock" : k;
        link_->setFullText(lk + " · cap 1.0 Gb/s per direction");
    }

private:
    bool rx_;
    QPushButton *start_, *single_;
    QComboBox *view_, *chan_, *src_, *fft_, *win_;
    QLineEdit *len_, *interval_, *avg_, *ref_, *range_;
    QCheckBox *maxHold_;
    ui::ElideLabel *decim_, *maxN_, *cps_, *link_, *rbRate_, *c2h_, *result_;
    QLabel *cfgBadge_, *dmaBadge_;
    PlotWidget *spec_;
    WaterfallWidget *wf_;
    QTableWidget *meas_;
    QTimer *timer_;
    int specTrace_, maxTrace_;
    std::vector<cf> last_, last2_;
    std::vector<float> avgDb_, maxHoldDb_, avg2Db_, max2Db_;
    int spec2Trace_ = 0, max2Trace_ = 0;
    bool rxMode_ = false;
    uint32_t rateRx_ = 0;
    QLabel *modeLbl_ = nullptr;
    double rate_ = 0, avgRate_ = 0;
    uint32_t avgSrc_ = ~0u;
    qint64 lastAt_ = 0;
    bool inFlight_ = false, ownsDdr_ = false;
};

} // namespace

Page *makeCapturePage(Session *s, bool rx) { return new CapturePage(s, rx); }
