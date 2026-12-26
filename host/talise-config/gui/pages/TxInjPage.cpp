// SPDX-License-Identifier: MIT
// Tx Injection tab (design.md §3.3a, mockup 04_tx_injection): test-signal sources (host H2C, FPGA TPL DDS, Talise
// Tx NCO, DDR3 custom waveform) and the waveform analysis (Welch spectrum, power envelope, CCDF, statistics).
// Every radiating action asks for confirmation first. Waveform checks: sample rate vs Tx path rate, size vs the
// DDR3 Tx region (BURST.DDR_SIZE / 2). Load is gated on SYS.FEATURES.BURST_FIX (burst_dma bug, contract §1.1).
#include <QApplication>
#include <QComboBox>
#include <QDir>
#include <QJsonDocument>
#include <QJsonObject>
#include <QCheckBox>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QGridLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QProgressBar>
#include <QPushButton>
#include <QTableWidget>
#include <QVBoxLayout>

#include <chrono>
#include <thread>

#include "../Page.hpp"
#include "../Pages.hpp"
#include "../Plot.hpp"
#include "Common.hpp"
#include "../TxSource.hpp"
#include "Dsp.hpp"
#include "WaveCheck.hpp"
#include "kc705/Burst.hpp"

using namespace tcfg;

namespace {

bool confirmTx(QWidget *w, const QString &what)
{
    if (qApp->property("tcfgNoConfirm").toBool()) return true;
    return QMessageBox::warning(w, "Transmit", what + "\n\nThe ADRV9008 will radiate on the Tx ports. Check the load / attenuator, "
                                                     "Tx power (≤ −10 dBm on the bench) and the 868 MHz duty-cycle limit.",
                                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) == QMessageBox::Yes;
}


// abort a running playback and wait for the engine to go idle (LOAD and ARM are ignored while it runs)
void stopPlayback(kc705::BurstManager &bm)
{
    constexpr uint32_t busy = KC705_BURST_STATUS_ARMED_MASK | KC705_BURST_STATUS_RUNNING_MASK | KC705_BURST_STATUS_LOADING_MASK;
    if (!(bm.status() & busy)) return;
    bm.abort();
    for (int i = 0; i < 2000 && (bm.status() & busy); i++) std::this_thread::sleep_for(std::chrono::milliseconds(1));
}

class TxInjPage : public Page {
public:
    explicit TxInjPage(Session *s) : Page(s, "Tx Injection")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *head = new QHBoxLayout;
        head->addWidget(ui::roleLabel("Tx Injection", "new"));
        head->addWidget(ui::dim("test signals and the DDR module"));
        head->addStretch(1);
        active_ = ui::ro("none", "Active Tx source (TX_SRC read-back / last action)");
        head->addWidget(ui::dim("Active source"));
        head->addWidget(active_);
        v->addLayout(head);
        auto *row = new QHBoxLayout;
        row->addWidget(buildH2c(), 1);
        row->addWidget(buildDds(), 1);
        row->addWidget(buildNco(), 1);
        v->addLayout(row);
        auto *bottom = new QHBoxLayout;
        bottom->addWidget(buildPlayback(), 1);
        bottom->addWidget(buildPlots(), 2);
        v->addLayout(bottom, 1);
        result_ = ui::ro("—", "Last action result");
        v->addWidget(result_);
    }

    QWidget *buildH2c()
    {
        auto *g = ui::group("Host stream (H2C)", "Continuous host Tx stream (SoapySDR / H2C). Owner from the h2c0 lock file");
        auto *grid = new QGridLayout(g);
        h2cOwner_ = ui::ro("SoapySDR (pid 00000)", "h2c0 owner (contract §4)");
        h2cRate_ = ui::ro("000.00 MSPS sc16", "Tx path rate · TX.FORMAT");
        h2cFifo_ = ui::ro("000 % · UF 0 · LATE 0", "TX.FIFO_LEVEL / FIFO_SIZE · UNDERFLOWS · LATE");
        h2cSeq_ = ui::ro("0", "TX.SEQ_ERRS");
        gridRow(grid, 0, "Owner", {h2cOwner_});
        gridRow(grid, 1, "Rate", {h2cRate_});
        gridRow(grid, 2, "FIFO", {h2cFifo_});
        gridRow(grid, 3, "Seq errs", {h2cSeq_});
        grid->setRowStretch(4, 1);
        return g;
    }

    QWidget *buildDds()
    {
        auto *g = ui::group("FPGA DDS (Tx TPL)", "ADI TX TPL DDS: TX_DDS + TX_SRC (fw_features.TX_DDS). Sits after TX.INTERP, runs at the JESD rate. Images built with the polynomial DDS (T26) have a worst spur of about -62.6 dBc on a single tone (bit-model); CORDIC images about -90 dBc");
        auto *vl = new QVBoxLayout(g);
        ddsMode_ = ui::combo({"Single CW", "Two CW Tones"}, "One or two DDS tones per channel");
        ddsCh_[0] = ui::check("Tx1", true, "Apply to Tx1");
        ddsCh_[1] = ui::check("Tx2", false, "Apply to Tx2");
        vl->addLayout(hbox({ui::dim("Mode"), ddsMode_}));
        vl->addWidget(ui::dim("Used by the channels whose TPL ch is DDS (Tx page)"));
        auto *grid = new QGridLayout;
        grid->addWidget(ui::dim("Freq (MHz)"), 0, 1);
        grid->addWidget(ui::dim("Scale (dBFS)"), 0, 2);
        grid->addWidget(ui::dim("Phase (°)"), 0, 3);
        for (int t = 0; t < 2; t++) {
            grid->addWidget(ui::dim(QString("Tone %1").arg(t + 1)), t + 1, 0);
            ddsF_[t] = ui::edit(t ? "11.000000" : "10.000000", "-0000.000000", "Tone frequency in MHz (Hz resolution). No GUI limit");
            ddsS_[t] = ui::edit("-12.0", "-000.00", "Tone scale in dBFS (sent as mdBFS)");
            ddsP_[t] = ui::edit("90", "000.0", "Tone phase in degrees (sent as mdeg)");
            grid->addWidget(ddsF_[t], t + 1, 1);
            grid->addWidget(ddsS_[t], t + 1, 2);
            grid->addWidget(ddsP_[t], t + 1, 3);
        }
        vl->addLayout(grid);
        ddsOn_ = ui::button("▶ Tx", "TX_DDS enable + TX_SRC = DDS (asks for confirmation)", "tx");
        auto *stop = ui::button("■ Stop", "TX_DDS disable, TX_SRC = DMA");
        ddsBadge_ = gate(fw(contract::FW_TX_DDS, contract::op::TX_DDS), {ddsOn_, stop}, "FW", "TX_DDS / TX_SRC (fw_features.TX_DDS)");
        vl->addLayout(hbox({ddsOn_, stop, ddsBadge_}));
        connect(ddsMode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) {
            for (QWidget *w : {(QWidget *)ddsF_[1], (QWidget *)ddsS_[1], (QWidget *)ddsP_[1]}) w->setEnabled(i == 1);
        });
        ddsMode_->setCurrentIndex(1);
        connect(ddsOn_, &QPushButton::clicked, this, [this] { startDds(); });
        connect(stop, &QPushButton::clicked, this, [this] {
            const uint32_t mask = chMask();
            run("DDS stop", [mask](DeviceApi &api) {
                for (uint32_t c = 0; c < 2; c++)
                    if (mask >> c & 1) {
                        api.txDds(c, 0, 0, 0, 0, false);
                        api.txDds(c, 1, 0, 0, 0, false);
                        api.txSrc(c, contract::TX_SRC_DMA);
                    }
            }, [this](const QString &e) { showResult(result_, "DDS stop", e); if (e.isEmpty()) active_->setFullText("H2C"); });
        });
        return g;
    }

    QWidget *buildNco()
    {
        auto *g = ui::group("Talise Tx NCO", "TX_NCO: TALISE_enableTxNco test tone. Firmware answers DENIED unless Tx atten ≥ its guard");
        auto *grid = new QGridLayout(g);
        nco_[0] = ui::edit("10000", "-0000000", "NCO frequency in kHz, applied to the channels whose Tx NCO box is on (Tx page)");
        nco_[1] = nco_[0];
        gridRow(grid, 0, "Frequency", {nco_[0], ui::dim("kHz")});
        grid->addWidget(ui::dim("Used by the channels whose Tx NCO is on (Tx page, Talise block)"), 1, 0, 1, 2);
        grid->addWidget(ui::roleLabel("⚠ forces max analog out", "warn", "TALISE_enableTxNco forces the Tx attenuation to maximum analog output power (6 dB digital back-off): the tone level is not the one set on the Tx page"), 2, 0, 1, 2);
        ncoOn_ = ui::button("▶ NCO on", "TX_NCO enable (asks for confirmation)", "tx");
        auto *off = ui::button("■ Off", "TX_NCO disable");
        auto *badge = gate(fw(contract::FW_TX_NCO, contract::op::TX_NCO), {ncoOn_, off}, "FW", "TX_NCO (fw_features.TX_NCO)");
        grid->addLayout(hbox({ncoOn_, off, badge}), 3, 0, 1, 2);
        grid->setRowStretch(4, 1);
        connect(ncoOn_, &QPushButton::clicked, this, [this] {
            const int32_t a = nco_[0]->text().toInt(), b = a;
            TxSource::ncoKhz = a;
            if (!TxSource::mask(TxSource::Nco)) { showResult(result_, "TX_NCO", "No channel has Tx NCO on: tick the NCO box in the Talise block of the Tx page first (the NCO runs on both Tx)"); return; }
            if (!confirmTx(this, QString("Talise Tx NCO on: %1 kHz").arg(a))) return;
            run("TX_NCO on", [a, b](DeviceApi &api) { api.txNco(true, a, b); }, [this](const QString &e) {
                showResult(result_, "TX_NCO", e);
                if (e.isEmpty()) active_->setFullText("Talise NCO");
            });
        });
        connect(off, &QPushButton::clicked, this, [this] {
            run("TX_NCO off", [](DeviceApi &api) { api.txNco(false, 0, 0); }, [this](const QString &e) { showResult(result_, "TX_NCO off", e); });
        });
        return g;
    }

    QWidget *buildPlayback()
    {
        auto *g = ui::group("DDR module · waveform playback", "File → checks → Load → DDR3 → Play. The module plays a 1 or 2 channel file; the Tx page decides which Tx channels take its data");
        auto *grid = new QGridLayout(g);
        file_ = ui::ro("nr_tdd_100m.cf32", "Waveform file");
        file_->setFullText("—");
        auto *browse = ui::button("Browse…", "Pick a .cf32 file (one channel; sample rate from a .json sidecar if present)");
        // Fixed format: one channel of interleaved float32 I/Q, stored as sc16 in DDR3 (kept as hidden widgets so the
        // load / analysis code keeps its indices: cf32 = 0, 1 channel = 0, sc16 = 0)
        fileFmt_ = ui::combo({"cf32"});
        fileCh_ = ui::combo({"1 channel"});
        fileRate_ = ui::edit("122.88", "0000.000000", "File sample rate in MSPS (from the .json sidecar or typed)");
        pathRate_ = ui::ro("122.88 MSPS", "Tx path rate = device rate / 2^TX.INTERP");
        match_ = ui::roleLabel("—", "dim");
        wire_ = ui::combo({"sc16"});
        samples_ = ui::ro("0 000 000 / ch", "Samples per channel");
        dur_ = ui::ro("00.000 ms", "Duration at the Tx path rate");
        size_ = ui::ro("0 000 000 000 B", "Size on wire, padded to 64 B");
        repeat_ = ui::edit("0", "000000", "BURST.TX_REPEAT: playbacks, 0 = loop until Stop");
        trig_ = ui::combo({"immediate", "at time"}, "Start now or at a TIME tick");
        region_ = new QProgressBar;
        region_->setTextVisible(true);
        region_->setFormat("— / — MiB");
        region_->setToolTip("Tx region = BURST.DDR_SIZE / 2 (Burst.cpp:25)");
        checks_ = ui::ro("—", "Waveform checks: rate match, size ≤ Tx region, length padded to 64 B");
        ddrLoaded_ = ui::ro("nr_tdd_100m.cf32", "File loaded into the Tx region");
        ddrStatus_ = ui::ro("not playing", "BURST.STATUS");
        ddrLoaded_->setFullText("—");
        auto *toTx = ui::button("Tx page", "Choose per Tx channel whether it takes the DDR module or another source");
        connect(toTx, &QPushButton::clicked, this, [this] { emit requestTab("Tx"); });
        int r = 0;
        gridRow(grid, r++, "Status", {ddrStatus_, ui::dim("used by"), toTx});
        gridRow(grid, r++, "Loaded", {ddrLoaded_});
        grid->addWidget(ui::dim("File"), r, 0);
        grid->addLayout(hbox({file_, browse}, false), r++, 1);
        auto *fmtFixed = ui::ro("cf32 · 1 channel · sc16 in DDR3", "Fixed: one channel of interleaved float32 I/Q, stored as sc16 in DDR3. Both Tx channels can use it (the second copies the first)");
        fmtFixed->setFullText("cf32 · 1 channel · sc16 in DDR3");
        gridRow(grid, r++, "File format", {fmtFixed});
        gridRow(grid, r++, "File sample rate", {fileRate_, ui::dim("MSPS")});
        gridRow(grid, r++, "Tx path rate", {pathRate_, match_});
        gridRow(grid, r++, "Samples", {samples_, ui::dim("duration"), dur_});
        gridRow(grid, r++, "Size on wire", {size_});
        gridRow(grid, r++, "Repeat", {repeat_, ui::dim("Trigger"), trig_});
        grid->addWidget(ui::dim("DDR3 Tx region"), r, 0);
        grid->addWidget(region_, r++, 1);
        grid->addWidget(checks_, r++, 0, 1, 2);
        load_ = ui::button("Load → DDR3", "BurstManager::load (needs SYS.FEATURES.BURST_FIX and passed checks)", "pri");
        play_ = ui::button("▶ Play", "BURST arm play (asks for confirmation)", "tx");
        auto *stop = ui::button("■ Stop", "BURST abort");
        burstBadge_ = gate(rtl(contract::RTL_BURST_FIX), {}, "RTL", "burst_dma bug: playback untested until SYS.FEATURES.BURST_FIX");
        grid->addLayout(hbox({load_, play_, stop, burstBadge_}), r++, 0, 1, 2);
        grid->setColumnStretch(1, 1);
        grid->setRowStretch(r, 1);
        connect(browse, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getOpenFileName(this, "Waveform", {}, "Waveforms (*.cf32)");
            if (!f.isEmpty()) openFile(f);
        });
                connect(fileRate_, &QLineEdit::editingFinished, this, [this] { recheck(false); });
        connect(load_, &QPushButton::clicked, this, [this] { loadDdr(); });
        connect(play_, &QPushButton::clicked, this, [this] {
            if (!confirmTx(this, "Play the DDR3 waveform")) return;
            const uint32_t rep = repeat_->text().toUInt(nullptr, 0);
            const int log2 = loadedLog2_;
            const bool hasDds = feat_.hasFw(contract::FW_TX_DDS);
            const bool perCh = feat_.hasRtl(contract::RTL_TX_SRC_SEL);
            const uint32_t ddrMask = perCh ? TxSource::mask(TxSource::Ddr) : 3u;
            if (!ddrMask) { showResult(result_, "BURST play", "No channel has Source = DDR module: choose it on the Tx page first"); return; }
            run("BURST play", [rep, log2, hasDds, perCh, ddrMask](DeviceApi &api) {
                if (perCh) api.dev().transport().write32(KC705_TX_SRC_SEL, ddrMask);
                if (hasDds) { // a DDS left on would keep the DAC on the DDS and the playback would not reach it
                    api.txSrc(0, contract::TX_SRC_DMA);
                    api.txSrc(1, contract::TX_SRC_DMA);
                }
                kc705::BurstManager bm(api.dev().transport());
                stopPlayback(bm);
                if (log2 >= 0) api.dev().setRateLog2(unsigned(log2), api.dev().orxRateLog2());
                kc705::BurstArm a;
                a.play = true;
                a.capture = false;
                a.immediate = true;
                a.repeat = rep;
                bm.arm(a);
            }, [this](const QString &e) { showResult(result_, "BURST play", e); if (e.isEmpty()) active_->setFullText("DDR module"); });
        });
        connect(stop, &QPushButton::clicked, this, [this] {
            run("BURST abort", [](DeviceApi &api) { kc705::BurstManager(api.dev().transport()).abort(); },
                [this](const QString &e) { showResult(result_, "BURST abort", e); if (e.isEmpty()) active_->setFullText("none"); });
        });
        recheck(false);
        return g;
    }

    QWidget *buildPlots()
    {
        auto *w = new QWidget;
        auto *grid = new QGridLayout(w);
        grid->setContentsMargins(0, 0, 0, 0);
        spec_ = new PlotWidget("Spectrum (whole file, Welch)");
        spec_->setXLabel("MHz");
        spec_->setYLabel("dBFS");
        spec_->setPlaceholder("load a waveform file");
        env_ = new PlotWidget("Power envelope vs time");
        env_->setXLabel("ms");
        env_->setYLabel("dBFS");
        env_->setPlaceholder("load a waveform file");
        ccdf_ = new PlotWidget("CCDF");
        ccdf_->setLogY(true);
        ccdf_->setXLabel("PAPR (dB)");
        ccdf_->setPlaceholder("load a waveform file");
        auto *sg = ui::group("Waveform Statistics");
        auto *sl = new QVBoxLayout(sg);
        stats_ = ui::table({"Item", "Value"}, 8);
        const char *items[] = {"Avg power", "Peak power", "PAPR @ 0.1 %", "PAPR @ 0.01 %", "File length", "Sample rate", "Duration", "Duty (on time)"};
        for (int i = 0; i < 8; i++) {
            ui::setCell(stats_, i, 0, items[i]);
            ui::setCell(stats_, i, 1, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
        }
        stats_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        ui::fitTableHeight(stats_);
        sl->addWidget(stats_);
        sl->addStretch(1);
        grid->addWidget(spec_, 0, 0);
        grid->addWidget(env_, 0, 1);
        grid->addWidget(ccdf_, 1, 0);
        grid->addWidget(sg, 1, 1);
        return w;
    }

    uint32_t chMask() const { return TxSource::mask(TxSource::Dds); } // channels whose Tx page TPL ch is DDS

    void startDds()
    {
        const uint32_t mask = chMask();
        if (!mask) { showResult(result_, "DDS start", "No channel has TPL ch = DDS: choose it on the Tx page first"); return; }
        const int tones = ddsMode_->currentIndex() + 1;
        struct T { uint64_t f; int32_t s; uint32_t p; bool neg; };
        std::vector<T> ts;
        for (int t = 0; t < tones; t++) {
            QString ft = ddsF_[t]->text().trimmed();
            const bool neg = ft.startsWith('-');
            if (neg) ft.remove(0, 1);
            uint64_t hz = 0;
            const bool ok = mhzTextToHz(ft.toStdString(), hz);
            ui::setFlag(ddsF_[t], "bad", !ok);
            double s = 0, p = 0;
            if (!ok || !parseNum(ddsS_[t], s) || !parseNum(ddsP_[t], p)) return;
            ts.push_back({hz, int32_t(toMilli(s)), uint32_t(toMilli(p)), neg});
        }
        if (!confirmTx(this, QString("FPGA DDS: %1 tone(s) on Tx mask %2").arg(tones).arg(mask))) return;
        run("DDS start", [mask, ts](DeviceApi &api) {
            for (uint32_t c = 0; c < 2; c++) {
                if (!(mask >> c & 1)) continue;
                for (size_t t = 0; t < 2; t++) {
                    if (t < ts.size()) api.txDds(c, uint32_t(t), ts[t].neg ? uint64_t(-int64_t(ts[t].f)) : ts[t].f, ts[t].s, ts[t].p, true);
                    else api.txDds(c, uint32_t(t), 0, 0, 0, false);
                }
                api.txSrc(c, contract::TX_SRC_DDS);
            }
        }, [this](const QString &e) { showResult(result_, "DDS start", e); if (e.isEmpty()) active_->setFullText("FPGA DDS"); });
    }

    void openWaveFile(const QString &f) override { openFile(f); }

    void openFile(const QString &f)
    {
        file_->setFullText(f);
        const double sr = sidecarRate(f.toStdString());
        if (sr > 0) fileRate_->setText(QString::number(sr / 1e6, 'f', 6));
        recheck(true);
    }

    void recheck(bool analyse)
    {
        WaveCheckInput in;
        const QString f = file_->fullText();
        const bool haveFile = f != "—" && QFileInfo::exists(f);
        in.fileBytes = haveFile ? uint64_t(QFileInfo(f).size()) : 0;
        in.fileFmt = FileFmt(fileFmt_->currentIndex());
        in.fileChans = unsigned(fileCh_->currentIndex() + 1);
        double mr = 0;
        in.fileRate = parseNum(fileRate_, mr) ? mr * 1e6 : 0;
        in.txPathRate = pathRate(devRate_, txLog2_);
        fileLog2_ = -1; // the FPGA interpolates DDR3 playback too: match device rate / 2^n, n = 0..3
        for (int n = 0; n <= 3 && fileLog2_ < 0; n++)
            if (ratesMatch(in.fileRate, pathRate(devRate_, unsigned(n)))) fileLog2_ = n;
        if (fileLog2_ >= 0) in.txPathRate = pathRate(devRate_, unsigned(fileLog2_));
        in.wire = WireFmt(wire_->currentIndex());
        in.ddrSize = ddrSize_;
        const auto res = checkWaveform(in);
        pathRate_->setFullText(QString::fromStdString(fmtMsps(in.txPathRate)) + " MSPS");
        match_->setText(!haveFile || !res.rateKnown ? "—" : res.rateOk ? (unsigned(fileLog2_) == txLog2_ ? QString("● match") : QString("● TX.INTERP ×%1 on Load").arg(1 << fileLog2_)) : QString("✗ mismatch"));
        match_->setProperty("role", !haveFile || !res.rateKnown ? "dim" : res.rateOk ? "ok" : "err");
        match_->style()->unpolish(match_);
        match_->style()->polish(match_);
        samples_->setFullText(QString("%L1 / ch").arg(res.samplesPerChan));
        dur_->setFullText(QString("%1 ms").arg(res.durationS * 1e3, 0, 'f', 3));
        size_->setFullText(QString("%L1 B").arg(res.paddedBytes));
        if (res.txRegion) {
            region_->setRange(0, 1000);
            region_->setValue(int(std::min(1000.0, res.usedPct * 10)));
            region_->setFormat(QString("%1 / %2 MiB · %3 %").arg(res.paddedBytes / 1048576.0, 0, 'f', 1).arg(res.txRegion / 1048576.0, 0, 'f', 0).arg(res.usedPct, 0, 'f', 1));
        }
        QStringList msgs;
        if (!res.shapeMsg.empty()) msgs << QString::fromStdString(res.shapeMsg);
        if (!res.rateMsg.empty()) msgs << QString::fromStdString(res.rateMsg);
        if (!res.sizeMsg.empty()) msgs << QString::fromStdString(res.sizeMsg);
        const bool ok = haveFile && res.loadAllowed();
        checks_->setProperty("role", !haveFile ? "dim" : ok ? "ok" : "err");
        checks_->setFullText(!haveFile ? "no file" : ok ? "✓ Checks passed · rate match · size ≤ Tx region · padded to 64 B" : "✗ " + msgs.join(" · "));
        checks_->style()->unpolish(checks_);
        checks_->style()->polish(checks_);
        loadOk_ = ok;
        load_->setEnabled(connected_ && ok && feat_.hasRtl(contract::RTL_BURST_FIX));
        if (analyse && haveFile) analyseFile(f, in.fileFmt, in.fileChans, in.fileRate > 0 ? in.fileRate : in.txPathRate);
    }

    void analyseFile(const QString &f, FileFmt fmt, unsigned chans, double rate)
    {
        std::vector<cf> x;
        std::string err;
        if (!loadWaveFile(f.toStdString(), fmt, chans, 0, x, 0, &err) || x.empty()) {
            showResult(result_, "Open waveform", QString::fromStdString(err.empty() ? "empty file" : err));
            return;
        }
        const auto w = welchDbfs(x.data(), x.size(), 4096, Window::FlatTop);
        spec_->clearTraces();
        const int t = spec_->addTrace("Welch", QColor("#f5c542"));
        const double dx = rate / 1e6 / double(w.size());
        spec_->setTraceY(t, w, -rate / 2e6, dx);
        spec_->setXRange(-rate / 2e6, rate / 2e6);
        spec_->autoY();
        const auto e = powerEnvelopeDbfs(x.data(), x.size(), 2000);
        env_->clearTraces();
        const int te = env_->addTrace("env", QColor("#4fd1e8"));
        const double durMs = double(x.size()) / rate * 1e3;
        env_->setTraceY(te, e, 0, durMs / double(e.size()));
        env_->setXRange(0, durMs);
        env_->autoY();
        const auto c = computeCcdf(x.data(), x.size());
        ccdf_->clearTraces();
        const int tc = ccdf_->addTrace("CCDF", QColor("#ff8fd0"));
        QVector<QPointF> pts;
        for (size_t i = 0; i < c.papr.size(); i++)
            if (c.prob[i] > 0) pts << QPointF(c.papr[i], c.prob[i]);
        ccdf_->setTrace(tc, pts);
        ccdf_->setXRange(0, 12);
        ccdf_->setYRange(1e-5, 1);
        ccdf_->setHLines({{1e-3, QColor("#f5c542"), "0.1 %"}, {1e-4, QColor("#f5c542"), "0.01 %"}});
        const QString v[] = {QString("%1 dBFS").arg(c.avgDbfs, 0, 'f', 1), QString("%1 dBFS").arg(c.peakDbfs, 0, 'f', 1),
                             QString("%1 dB").arg(c.papr01, 0, 'f', 1), QString("%1 dB").arg(c.papr001, 0, 'f', 1),
                             QString("%L1 samp/ch").arg(x.size()), QString::fromStdString(fmtMsps(rate)) + " MSPS",
                             QString("%1 ms").arg(durMs, 0, 'f', 3), QString("%1 %").arg(c.dutyOn * 100, 0, 'f', 1)};
        for (int i = 0; i < 8; i++) ui::setCell(stats_, i, 1, v[i], {}, true, Qt::AlignRight | Qt::AlignVCenter);
    }

    void loadDdr()
    {
        const QString f = file_->fullText();
        const FileFmt fmt = FileFmt(fileFmt_->currentIndex());
        const unsigned chans = unsigned(fileCh_->currentIndex() + 1);
        const uint8_t wire = wire_->currentIndex() ? KC705_FORMAT_SC12 : KC705_FORMAT_SC16;
        OwnerInfo cur;
        if (!s_->ownership().acquire(Resource::DDR3, "Talise Config Tool · Tx Injection", &cur)) {
            showResult(result_, "Load → DDR3", "DDR3 busy: " + QString::fromStdString(cur.display()));
            return;
        }
        const int log2 = fileLog2_;
        run("Load → DDR3", [f, fmt, chans, wire, log2](DeviceApi &api) {
            std::vector<std::vector<cf>> ch(chans);
            for (unsigned c = 0; c < chans; c++) {
                std::string err;
                if (!loadWaveFile(f.toStdString(), fmt, chans, c, ch[c], 0, &err)) throw std::runtime_error(err);
            }
            std::vector<const void *> ptrs;
            std::vector<size_t> idx;
            for (unsigned c = 0; c < chans; c++) {
                ptrs.push_back(ch[c].data());
                idx.push_back(c);
            }
            kc705::BurstManager bm(api.dev().transport());
            stopPlayback(bm);
            if (log2 >= 0) api.dev().setRateLog2(unsigned(log2), api.dev().orxRateLog2());
            bm.load(idx, kc705::HostFormat::CF32, ptrs.data(), ch[0].size(), wire);
        }, [this, f, log2](const QString &e) {
            s_->ownership().release(Resource::DDR3);
            if (e.isEmpty()) loadedLog2_ = log2;
            showResult(result_, "Load → DDR3", e);
            if (e.isEmpty()) ddrLoaded_->setFullText(QFileInfo(f).fileName());
        });
    }

    void onFeatures(const Features &f) override
    {
        Page::onFeatures(f);
        load_->setEnabled(connected_ && loadOk_ && f.hasRtl(contract::RTL_BURST_FIX));
        play_->setEnabled(connected_ && f.hasRtl(contract::RTL_BURST_FIX));
    }
    void onConnected() override
    {
        s_->post("BURST.DDR_SIZE", [this](DeviceApi &api) {
            const uint32_t d = api.dev().transport().read32(KC705_BURST_DDR_SIZE);
            QMetaObject::invokeMethod(this, [this, d] { ddrSize_ = d; recheck(false); });
        });
    }
    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        h2cOwner_->setFullText(QString::fromStdString(s.h2c.display()));
        const bool changed = s.deviceRate != devRate_ || s.txLog2 != txLog2_;
        devRate_ = s.deviceRate;
        txLog2_ = s.txLog2;
        h2cRate_->setFullText(QString("%1 MSPS %2").arg(QString::fromStdString(fmtMsps(pathRate(devRate_, txLog2_))), s.txFormat == KC705_FORMAT_SC12 ? "sc12" : "sc16"));
        h2cFifo_->setFullText(QString("UF %1").arg(s.underflows));
        const uint32_t b = s.burstStatus;
        QString bs = b & KC705_BURST_STATUS_LOADING_MASK ? "loading"
                   : b & KC705_BURST_STATUS_RUNNING_MASK ? "playing / capturing"
                   : b & KC705_BURST_STATUS_ARMED_MASK   ? "armed"
                   : b & KC705_BURST_STATUS_DONE_MASK    ? "done" : "idle";
        if (b & KC705_BURST_STATUS_ERROR_MASK) bs += " · ERROR";
        ddrStatus_->setFullText(QString("%1 · TX_LEN %L2 B · ×%3").arg(bs).arg(s.burstTxLen).arg(1 << s.txLog2));
        if (changed) recheck(false);
    }

private:
    ui::ElideLabel *active_, *h2cOwner_, *h2cRate_, *h2cFifo_, *h2cSeq_, *ddrLoaded_, *ddrStatus_, *file_, *pathRate_, *samples_, *dur_,
        *size_, *checks_, *result_;
    QComboBox *ddsMode_, *fileFmt_, *fileCh_, *wire_, *trig_;
    QCheckBox *ddsCh_[2];
    QLineEdit *ddsF_[2], *ddsS_[2], *ddsP_[2], *nco_[2], *fileRate_, *repeat_;
    QPushButton *ddsOn_, *ncoOn_, *load_, *play_;
    QLabel *ddsBadge_, *match_, *burstBadge_;
    QProgressBar *region_;
    PlotWidget *spec_, *env_, *ccdf_;
    QTableWidget *stats_;
    double devRate_ = 0;
    unsigned txLog2_ = 0;
    uint64_t ddrSize_ = 0;
    bool loadOk_ = false;
    int fileLog2_ = -1, loadedLog2_ = -1; // TX.INTERP that fits the selected / loaded file
};

} // namespace

Page *makeTxInjPage(Session *s) { return new TxInjPage(s); }
