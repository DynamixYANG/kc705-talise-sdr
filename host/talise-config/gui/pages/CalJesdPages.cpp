// SPDX-License-Identifier: MIT
// Calibration tab (design.md §3.6, mockup 08) and JESD / Clocks tab (§3.7, mockup 09).
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <cmath>
#include <QGridLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include "../FlowDiagram.hpp"
#include "../Page.hpp"
#include "../Pages.hpp"
#include "Common.hpp"

using namespace tcfg;

namespace {

constexpr int kNumInit = int(sizeof(kInitCals) / sizeof(kInitCals[0]));
constexpr int kNumTrack = int(sizeof(kTrackCals) / sizeof(kTrackCals[0]));

class CalPage : public Page {
public:
    explicit CalPage(Session *s) : Page(s, "Calibration")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *top = new QHBoxLayout;
        top->addWidget(buildInit(), 3);
        auto *right = new QVBoxLayout;
        right->addWidget(buildTrack());
        right->addWidget(buildWindow());
        top->addLayout(right, 3);
        v->addLayout(top);
        auto *bottom = new QHBoxLayout;
        bottom->addWidget(buildExtLol(), 1);
        bottom->addWidget(buildRetune(), 1);
        bottom->addWidget(buildMisc(), 1);
        v->addLayout(bottom);
        result_ = ui::ro("—", "Last action result");
        v->addWidget(result_);
        v->addStretch(1);
    }

    QWidget *buildInit()
    {
        auto *g = ui::group("Init Calibrations", "TALISE_runInitCals bits. Mask is used by the next INIT or Run now");
        auto *vl = new QVBoxLayout(g);
        init_ = ui::table({"", "Bit", "Name", "Path", "Last"}, kNumInit);
        for (int i = 0; i < kNumInit; i++) {
            auto *it = new QTableWidgetItem;
            it->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            it->setCheckState(Qt::Checked);
            init_->setItem(i, 0, it);
            ui::setCell(init_, i, 1, hex32(kInitCals[i].bit, 5), {}, true);
            ui::setCell(init_, i, 2, kInitCals[i].name);
            init_->item(i, 2)->setToolTip(kInitCals[i].tip);
            ui::setCell(init_, i, 3, kInitCals[i].path, QColor("#9aa3ae"));
            ui::setCell(init_, i, 4, "—", {}, true);
        }
        init_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        ui::fitTableHeight(init_);
        vl->addWidget(init_);
        auto *def = ui::button("Use-case default", "Mask 0xFFFFFFFF: firmware uses the use-case init cals (rpc.yaml:85)");
        auto *allTx = ui::button("All Tx", "use_case.c TX_INIT_CALS");
        auto *allOrx = ui::button("All ORx", "use_case.c ORX_INIT_CALS");
        auto *none = ui::button("None", "Clear all bits");
        mask_ = ui::ro("0x000E1DDF", "Mask from the checked rows");
        vl->addLayout(hbox({def, allTx, allOrx, none, ui::dim("Mask"), mask_}));
        auto *set = ui::button("Set as INIT mask", "CAL_INIT_MASK_SET");
        auto *runNow = ui::button("▶ Run now", "CAL_RUN (job) with the checked mask. Tx cals drive the Tx outputs", "warn");
        auto *abort = ui::button("Abort", "CAL_ABORT (TALISE_abortInitCals)");
        auto *st = ui::button("Status", "CAL_STATUS: done / error masks → Last column");
        auto *ab = gate(fw(contract::FW_CAL_ABORT, contract::op::CAL_ABORT), {abort}, "FW", "CAL_ABORT (fw_features.CAL_ABORT)");
        vl->addLayout(hbox({set, runNow, abort, ab, st}));
        connect(init_, &QTableWidget::itemChanged, this, [this](QTableWidgetItem *) { updMask(); });
        connect(def, &QPushButton::clicked, this, [this] { useDefault_ = true; setMask(0xFFFFFFFFu); });
        connect(allTx, &QPushButton::clicked, this, [this] { setMask(kTxInitCals); });
        connect(allOrx, &QPushButton::clicked, this, [this] { setMask(kOrxInitCals); });
        connect(none, &QPushButton::clicked, this, [this] { setMask(0); });
        connect(set, &QPushButton::clicked, this, [this] {
            const uint32_t m = mask();
            run("CAL_INIT_MASK_SET", [m](DeviceApi &api) { api.rpc().call(KC705_OP_CAL_INIT_MASK_SET, {m}); }, [this](const QString &e) { showResult(result_, "CAL_INIT_MASK_SET", e); });
        });
        connect(runNow, &QPushButton::clicked, this, [this] {
            const uint32_t m = mask();
            if (m & kTxInitCals) {
                if (QMessageBox::warning(this, "Run init cals", QString("Run init cals %1 now?\n\nTx calibrations drive the Tx outputs: check the load / attenuator.").arg(hex32(m)),
                                         QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
                    return;
            }
            run(QString("CAL_RUN %1").arg(hex32(m)), [m](DeviceApi &api) { api.callJob(KC705_OP_CAL_RUN, {m}, 120.0); }, [this](const QString &e) {
                showResult(result_, "CAL_RUN", e);
                readStatus();
            });
        });
        connect(abort, &QPushButton::clicked, this, [this] { run("CAL_ABORT", [](DeviceApi &api) { api.calAbort(); }, [this](const QString &e) { showResult(result_, "CAL_ABORT", e); }); });
        connect(st, &QPushButton::clicked, this, [this] { readStatus(); });
        return g;
    }

    QWidget *buildTrack()
    {
        auto *g = ui::group("Tracking Calibrations", "TRACK_CAL_ENABLE / GET / STATUS (radio.h:57-62). Tx QEC / LOL only run while ORx enable is low");
        auto *vl = new QVBoxLayout(g);
        track_ = ui::table({"", "Name", "Path", "Err", "%", "Metric", "Iter", "Upd", "Pend"}, kNumTrack);
        for (int i = 0; i < kNumTrack; i++) {
            auto *it = new QTableWidgetItem;
            it->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            it->setCheckState(Qt::Unchecked);
            track_->setItem(i, 0, it);
            ui::setCell(track_, i, 1, kTrackCals[i].name);
            track_->item(i, 1)->setToolTip(kTrackCals[i].tip);
            ui::setCell(track_, i, 2, kTrackCals[i].path, QColor("#9aa3ae"));
            for (int c = 3; c < 9; c++) ui::setCell(track_, i, c, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
        }
        track_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        ui::fitTableHeight(track_);
        vl->addWidget(track_);
        auto *apply = ui::button("Apply enables", "TRACK_CAL_ENABLE with the checked rows");
        auto *ref = ui::button("Refresh", "TRACK_CAL_GET + TRACK_CAL_STATUS per cal");
        vl->addLayout(hbox({apply, ref, ui::hint("Tx QEC/LOL run only in ORx-off windows", "radio.h:55-56")}));
        connect(apply, &QPushButton::clicked, this, [this] {
            uint32_t m = 0;
            for (int i = 0; i < kNumTrack; i++)
                if (track_->item(i, 0)->checkState() == Qt::Checked) m |= kTrackCals[i].bit;
            run(QString("TRACK_CAL_ENABLE %1").arg(hex32(m, 2)), [m](DeviceApi &api) { api.rpc().trackCalEnable(m); }, [this](const QString &e) {
                showResult(result_, "TRACK_CAL_ENABLE", e);
                readTrack();
            });
        });
        connect(ref, &QPushButton::clicked, this, [this] { readTrack(); });
        return g;
    }

    QWidget *buildWindow()
    {
        auto *g = ui::group("ORx-off Window", "TRACK_CAL_RUN_WINDOW: drop ORx enable for ms so Tx QEC / LOL tracking can run");
        auto *h = new QHBoxLayout(g);
        winMs_ = ui::edit("200", "000000", "Window in ms");
        auto *runW = ui::button("Run window", "TRACK_CAL_RUN_WINDOW (job)");
        autoWin_ = ui::check("every", false, "GUI timer: open a window every N s");
        every_ = ui::edit("10", "00000", "Period in s");
        h->addWidget(ui::dim("ms"));
        h->addWidget(winMs_);
        h->addWidget(runW);
        h->addWidget(autoWin_);
        h->addWidget(every_);
        h->addWidget(ui::dim("s"));
        h->addStretch(1);
        winTimer_ = new QTimer(this);
        connect(winTimer_, &QTimer::timeout, this, [this] { runWindow(); });
        connect(runW, &QPushButton::clicked, this, [this] { runWindow(); });
        connect(autoWin_, &QCheckBox::toggled, this, [this](bool on) {
            if (on) winTimer_->start(std::max(1, every_->text().toInt()) * 1000);
            else winTimer_->stop();
        });
        return g;
    }

    QWidget *buildExtLol()
    {
        auto *g = ui::group("Ext. Tx LOL", "TX_LO_LEAKAGE_EXTERNAL needs the PA loopback, run per Tx (radio.h:35)");
        auto *grid = new QGridLayout(g);
        grid->addWidget(ui::dim("Tx → coupler thru → 30 dB → 5644"), 0, 0, 1, 3);
        grid->addWidget(ui::dim("coupler −20 dB port → ORx"), 1, 0, 1, 3);
        auto *r1 = ui::button("Reset Tx1", "EXT_LOL_RESET ch Tx1 (TALISE_resetExtTxLolChannel)");
        auto *r2 = ui::button("Reset Tx2", "EXT_LOL_RESET ch Tx2");
        auto *b = gate(fw(contract::FW_EXT_LOL_RESET, contract::op::EXT_LOL_RESET), {r1, r2}, "FW", "EXT_LOL_RESET");
        grid->addLayout(hbox({r1, r2, b}), 2, 0, 1, 3);
        for (int c = 0; c < 2; c++)
            connect(c ? r2 : r1, &QPushButton::clicked, this, [this, c] {
                run("EXT_LOL_RESET", [c](DeviceApi &api) { api.extLolReset(uint32_t(c + 1)); }, [this](const QString &e) { showResult(result_, "EXT_LOL_RESET", e); });
            });
        return g;
    }

    QWidget *buildRetune()
    {
        auto *g = ui::group("LO Retune", "LO_RETUNE or SET_LO. Auto re-cal runs LO-dependent calibrations after a change greater than 100 MHz.");
        auto *grid = new QGridLayout(g);
        trx_ = ui::edit("2400.000000", "00000.000000", "TRX LO (RF PLL) in MHz, Hz resolution. No GUI range");
        aux_ = ui::edit("2450.000000", "00000.000000", "AUX LO in MHz, Hz resolution. No GUI range");
        auto *a1 = ui::button("Apply", "LO_RETUNE / SET_LO which=RF_PLL");
        auto *a2 = ui::button("Apply", "LO_RETUNE / SET_LO which=AUX_LO");
        autoRc_ = ui::check("Auto re-cal on LO change", true, "LO_RETUNE flags RECAL|AUTO_RECAL");
        gridRow(grid, 0, "TRX LO", {trx_, ui::dim("MHz"), a1});
        gridRow(grid, 1, "AUX LO", {aux_, ui::dim("MHz"), a2});
        grid->addWidget(autoRc_, 2, 0, 1, 2);
        retBadge_ = ui::pendingBadge("FW", "LO_RETUNE (fw_features.LO_RETUNE): until then SET_LO retunes the PLL only, no re-cal");
        grid->addWidget(retBadge_, 3, 0, 1, 2);
        connect(a1, &QPushButton::clicked, this, [this] { retune(KC705_LO_RF_PLL, trx_); });
        connect(a2, &QPushButton::clicked, this, [this] { retune(KC705_LO_AUX_LO, aux_); });
        return g;
    }

    QWidget *buildMisc()
    {
        auto *g = ui::group("Tracking Batch · DC Offset", "TRACK_BATCH (setTrackingCalsBatchSize) and DC_OFFSET (same as ORx tab)");
        auto *grid = new QGridLayout(g);
        batch_ = ui::combo({"500 µs", "200 µs"}, "TRACK_BATCH");
        auto *ba = ui::button("Set", "TRACK_BATCH set");
        dcM_ = ui::edit("14", "000", "ORx DC offset M-shift, 8–20");
        auto *da = ui::button("Set", "DC_OFFSET_SET");
        gridRow(grid, 0, "Batch", {batch_, ba});
        gridRow(grid, 1, "DC offset M", {dcM_, da});
        grid->addLayout(hbox({gate(fw(contract::FW_TRACK_BATCH), {batch_, ba}, "FW", "TRACK_BATCH"),
                            gate(fw(contract::FW_DC_OFFSET), {dcM_, da}, "FW", "DC_OFFSET_SET")}), 2, 0, 1, 2);
        grid->addWidget(ui::dim("Cal snapshot / compare: use the 5644R"), 3, 0, 1, 2);
        connect(ba, &QPushButton::clicked, this, [this] {
            const uint32_t b = uint32_t(batch_->currentIndex());
            run("TRACK_BATCH", [b](DeviceApi &api) { api.trackBatch(b, true); }, [this](const QString &e) { showResult(result_, "TRACK_BATCH", e); });
        });
        connect(da, &QPushButton::clicked, this, [this] {
            const uint32_t m = dcM_->text().toUInt(nullptr, 0);
            run("DC_OFFSET_SET", [m](DeviceApi &api) { api.dcOffsetSet(0, m); }, [this](const QString &e) { showResult(result_, "DC_OFFSET_SET", e); });
        });
        return g;
    }

    uint32_t mask() const
    {
        if (useDefault_) return 0xFFFFFFFFu;
        uint32_t m = 0;
        for (int i = 0; i < kNumInit; i++)
            if (init_->item(i, 0)->checkState() == Qt::Checked) m |= kInitCals[i].bit;
        return m;
    }
    void setMask(uint32_t m)
    {
        const bool def = m == 0xFFFFFFFFu;
        {
            QSignalBlocker b(init_);
            for (int i = 0; i < kNumInit; i++) init_->item(i, 0)->setCheckState(!def && (m & kInitCals[i].bit) ? Qt::Checked : Qt::Unchecked);
        }
        useDefault_ = def;
        mask_->setFullText(def ? "0xFFFFFFFF (use case)" : hex32(m));
    }
    void updMask()
    {
        useDefault_ = false;
        mask_->setFullText(hex32(mask()));
    }
    void runWindow()
    {
        const uint32_t ms = winMs_->text().toUInt(nullptr, 0);
        run(QString("TRACK_CAL_RUN_WINDOW %1 ms").arg(ms), [ms](DeviceApi &api) { api.callJob(KC705_OP_TRACK_CAL_RUN_WINDOW, {ms}, 30.0); },
            [this](const QString &e) { showResult(result_, "ORx-off window", e); });
    }
    void retune(uint32_t which, QLineEdit *e)
    {
        uint64_t hz = 0;
        const bool ok = mhzTextToHz(e->text().toStdString(), hz);
        ui::setFlag(e, "bad", !ok);
        if (!ok) return;
        const bool rc = autoRc_->isChecked();
        run(QString("LO %1 MHz").arg(mhzText(hz)), [which, hz, rc](DeviceApi &api) {
            if (api.features().hasFw(contract::FW_LO_RETUNE) && !api.features().opMissing(contract::op::LO_RETUNE)) api.loRetune(which, hz, false, rc);
            else api.rpc().setLo(which, hz);
        }, [this](const QString &err) { showResult(result_, "LO retune", err); });
    }
    void readStatus()
    {
        s_->post("CAL_STATUS", [this](DeviceApi &api) {
            const auto w = api.rpc().call(KC705_OP_CAL_STATUS).words;
            const uint32_t m = api.rpc().call(KC705_OP_CAL_INIT_MASK_GET).words.at(0);
            QMetaObject::invokeMethod(this, [this, w, m] {
                const uint32_t done = w.size() > 0 ? w[0] : 0, err = w.size() > 1 ? w[1] : 0;
                for (int i = 0; i < kNumInit; i++) {
                    const uint32_t b = kInitCals[i].bit;
                    ui::setCell(init_, i, 4, err & b ? "ERR" : done & b ? "done" : "—", err & b ? QColor("#ff6666") : done & b ? QColor("#5ad18a") : QColor(), true);
                }
                setMask(m);
            });
        });
    }
    void readTrack()
    {
        s_->post("TRACK_CAL status", [this](DeviceApi &api) {
            const uint32_t en = api.rpc().trackCalGet();
            std::vector<std::vector<uint32_t>> st;
            for (int i = 0; i < kNumTrack; i++) {
                try { st.push_back(api.rpc().call(KC705_OP_TRACK_CAL_STATUS, {kTrackCals[i].bit}).words); } catch (...) { st.push_back({}); }
            }
            QMetaObject::invokeMethod(this, [this, en, st] {
                for (int i = 0; i < kNumTrack; i++) {
                    track_->item(i, 0)->setCheckState(en & kTrackCals[i].bit ? Qt::Checked : Qt::Unchecked);
                    for (int c = 0; c < 6; c++)
                        ui::setCell(track_, i, 3 + c, c < int(st[i].size()) ? (c == 0 || c == 5 ? hex32(st[i][c], 2) : QString::number(st[i][c])) : "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
                }
            });
        });
    }
    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid || (!s.rfLo && !s.auxLo)) return;
        if (!trx_->hasFocus() && !trx_->isModified() && s.rfLo) trx_->setText(QString::number(s.rfLo / 1e6, 'f', 6));
        if (!aux_->hasFocus() && !aux_->isModified() && s.auxLo) aux_->setText(QString::number(s.auxLo / 1e6, 'f', 6));
    }
    void onConnected() override
    {
        readStatus();
        readTrack();
    }
    void onFeatures(const Features &f) override
    {
        Page::onFeatures(f);
        retBadge_->setVisible(!f.hasFw(contract::FW_LO_RETUNE));
    }

private:
    QTableWidget *init_, *track_;
    ui::ElideLabel *mask_, *result_;
    QLineEdit *winMs_, *every_, *trx_, *aux_, *dcM_;
    QCheckBox *autoWin_, *autoRc_;
    QComboBox *batch_;
    QTimer *winTimer_;
    QLabel *retBadge_;
    bool useDefault_ = false;
};

// ---------------------------------------------------------------------------------------------------------------

class JesdPage : public Page {
public:
    explicit JesdPage(Session *s) : Page(s, "JESD / Clocks")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *top = new QHBoxLayout;
        top->addWidget(buildClockTree(), 3);
        top->addWidget(buildLinks(), 2);
        v->addLayout(top);
        auto *mid = new QHBoxLayout;
        mid->addWidget(buildPanel(), 1);
        mid->addWidget(buildTime(), 1);
        mid->addWidget(buildXport(), 1);
        v->addLayout(mid);
        auto *lg = ui::group("Link Event Log", "GUI-side log of JESD / clock state changes");
        auto *ll = new QVBoxLayout(lg);
        events_ = new QPlainTextEdit;
        events_->setReadOnly(true);
        events_->setFont(ui::monoFont());
        events_->setMinimumHeight(110);
        ll->addWidget(events_);
        v->addWidget(lg, 1);
        result_ = ui::ro("—", "Last action result");
        v->addWidget(result_);
    }

    QWidget *buildClockTree()
    {
        auto *g = ui::group("Clock Tree", "Ref → AD9528 → DEVCLK / FPGA ref / SYSREF; Si5324 for the 10GbE refclk; Talise RF / AUX PLL");
        auto *vl = new QVBoxLayout(g);
        auto *f = new FlowDiagram;
        auto *ref = f->addNode("ref", "Ref", FlowNode::Ext, 0, 0);
        refSel_ = ui::combo({"INTERNAL"}, "CLK_SELECT source. External 10 MHz is unavailable on the current KC705 + ADRV9008-2 clock path.");
        ref->body()->addWidget(refSel_);
        auto *ad = f->addNode("ad", "AD9528", FlowNode::Source, 0, 1, 2);
        pll1_ = new ui::Led;
        pll2_ = new ui::Led;
        ad->body()->addLayout(hbox({pll1_, ui::dim("PLL1"), pll2_, ui::dim("PLL2")}, false));
        adBadge_ = gate(fw(contract::FW_AD9528_RPC, contract::op::AD9528_STATUS), {}, "FW", "AD9528_STATUS (fw_features.AD9528_RPC)");
        ad->body()->addWidget(adBadge_);
        auto *go = ui::button("AD9528 tab", "Open the AD9528 tab");
        ad->body()->addWidget(go);
        auto *dev = f->addNode("devclk", "DEVCLK 245.76", FlowNode::Talise, 0, 2);
        rfLed_ = new ui::Led;
        auxLed_ = new ui::Led;
        dev->body()->addLayout(hbox({rfLed_, ui::dim("RF PLL"), auxLed_, ui::dim("AUX")}, false));
        auto *fr = f->addNode("fref", "FPGA ref / GTX", FlowNode::Fpga, 1, 2);
        clkSt_ = ui::ro("locked 0x0F", "CLK_STATUS locked_mask");
        fr->body()->addWidget(clkSt_);
        auto *si = f->addNode("si", "Si5324", FlowNode::Source, 2, 1);
        si->body()->addWidget(roText("10GbE refclk", "SFP+ refclk (CLK_STATUS bit)"));
        auto *mcs = f->addNode("mcs", "SYSREF · MCS", FlowNode::Talise, 2, 2);
        mcs_ = ui::ro("—", "MCS_STATUS from the most recent Talise synchronization");
        mcs->body()->addWidget(mcs_);
        auto *mb = ui::button("Read MCS", "MCS_STATUS");
        mcs->body()->addWidget(mb);
        mcs->body()->addWidget(gate(fw(contract::FW_MCS_STATUS, contract::op::MCS_STATUS), {mb}, "FW", "MCS_STATUS"));
        f->link("ref", "ad");
        f->link("ad", "devclk");
        f->link("ad", "fref");
        f->link("ad", "mcs");
        vl->addWidget(f);
        connect(go, &QPushButton::clicked, this, [this] { emit requestTab("AD9528"); });
        connect(refSel_, qOverload<int>(&QComboBox::activated), this, [this](int i) {
            if (QMessageBox::question(this, "CLK_SELECT", QString("Switch the reference to %1? Clocks and links re-lock.").arg(refSel_->currentText())) != QMessageBox::Yes) return;
            run("CLK_SELECT", [i](DeviceApi &api) { api.rpc().call(KC705_OP_CLK_SELECT, {uint32_t(i)}, 10.0); }, [this](const QString &e) { showResult(result_, "CLK_SELECT", e); });
        });
        connect(mb, &QPushButton::clicked, this, [this] {
            run("MCS_STATUS", [this](DeviceApi &api) {
                const auto w = api.mcsStatus();
                QMetaObject::invokeMethod(this, [this, w] { mcs_->setFullText(w.empty() ? "—" : hex32(w[0])); });
            }, [this](const QString &e) { showResult(result_, "MCS_STATUS", e); });
        });
        return g;
    }

    QWidget *buildLinks()
    {
        auto *g = ui::group("JESD204B Links", "JESD_STATUS (rpc.yaml:55); JESD_CFG for L/M/F/K");
        auto *vl = new QVBoxLayout(g);
        links_ = ui::table({"Link", "FPGA", "Talise", "Decode"}, 2);
        ui::setCell(links_, 0, 0, "Tx · Deframer A");
        ui::setCell(links_, 1, 0, "ORx · Framer B");
        for (int r = 0; r < 2; r++)
            for (int c = 1; c < 4; c++) ui::setCell(links_, r, c, "—", {}, true);
        links_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
        ui::fitTableHeight(links_);
        vl->addWidget(links_);
        lanes_ = ui::ro("lane mask 0x0F", "JESD_STATUS lane_mask");
        vl->addWidget(lanes_);
        auto *relink = ui::button("RELINK", "JESD_RELINK (job): links drop and come back");
        auto *eye = ui::button("ORx eye scan", "Measure GTX receiver errors over a 9 × 9 grid without eye DMA");
        auto *eyeLane = ui::combo({"ORx lane 0", "ORx lane 1"}, "Receiver GTX lane");
        auto *prbs = ui::button("PRBS → BIST", "JESD PRBS lives in BIST L2");
        vl->addLayout(hbox({relink, eyeLane, eye,
                            gate(fw(contract::FW_EYESCAN), {eyeLane, eye}, "FW", "GTX DRP eye scan"), prbs}));
        auto *gtx = new QHBoxLayout;
        diff_ = ui::edit("8", "000", "GTX TXDIFFCTRL");
        post_ = ui::edit("3", "000", "GTX TXPOSTCURSOR");
        pre_ = ui::edit("0", "000", "GTX TXPRECURSOR");
        auto *ga = ui::button("Set GTX", "GTX_DRIVE set, all lanes");
        gtx->addWidget(ui::dim("GTX diff"));
        gtx->addWidget(diff_);
        gtx->addWidget(ui::dim("post"));
        gtx->addWidget(post_);
        gtx->addWidget(ui::dim("pre"));
        gtx->addWidget(pre_);
        gtx->addWidget(ga);
        gtx->addWidget(gate(fw(contract::FW_GTX_DRIVE, contract::op::GTX_DRIVE), {diff_, post_, pre_, ga}, "FW", "GTX_DRIVE"));
        gtx->addStretch(1);
        vl->addLayout(gtx);
        vl->addStretch(1);
        connect(relink, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, "RELINK", "Re-establish both JESD links? Streams stop briefly.") != QMessageBox::Yes) return;
            run("JESD_RELINK", [](DeviceApi &api) { api.callJob(KC705_OP_JESD_RELINK, {}, 30.0); }, [this](const QString &e) { showResult(result_, "JESD_RELINK", e); });
        });
        connect(eye, &QPushButton::clicked, this, [this, eyeLane] {
            const uint32_t lane = uint32_t(eyeLane->currentIndex());
            run("XCVR_EYESCAN", [this, lane](DeviceApi &api) {
                api.callJob(KC705_OP_XCVR_EYESCAN, {1, lane}, 30.0);
                const auto words = api.call(contract::op::XCVR_EYE_RESULT).words;
                if (words.size() != 165 || words[0] != lane || words[1] != 9 || words[2] != 9)
                    throw kc705::Error("Incomplete GTX eye scan");
                QMetaObject::invokeMethod(this, [this, lane, words] {
                    auto *dialog = new QDialog(this);
                    dialog->setAttribute(Qt::WA_DeleteOnClose);
                    dialog->setWindowTitle(QString("ORx GTX eye · lane %1").arg(lane));
                    auto *layout = new QVBoxLayout(dialog);
                    layout->addWidget(ui::dim("Cells show errors / sample counter. Axes are GTX offset codes."));
                    auto *map = new QTableWidget(9, 9);
                    QStringList horizontal, vertical;
                    for (int i = 0; i < 9; ++i) {
                        horizontal << QString::number(8 * i - 32);
                        vertical << QString::number(64 - 16 * i);
                    }
                    map->setHorizontalHeaderLabels(horizontal);
                    map->setVerticalHeaderLabels(vertical);
                    map->horizontalHeader()->setSectionResizeMode(QHeaderView::Stretch);
                    map->setEditTriggers(QAbstractItemView::NoEditTriggers);
                    for (int row = 0; row < 9; ++row) {
                        for (int col = 0; col < 9; ++col) {
                            const size_t index = size_t(3 + 2 * (row * 9 + col));
                            const uint32_t samples = words[index], errors = words[index + 1];
                            auto *item = new QTableWidgetItem(QString("%1 / %2").arg(errors).arg(samples));
                            item->setTextAlignment(Qt::AlignCenter);
                            if (samples) {
                                const double ratio = double(errors) / samples;
                                const double hue = 0.34 * (1.0 - std::clamp(std::log10(1.0 + ratio * 1000.0) / 3.0, 0.0, 1.0));
                                item->setBackground(QColor::fromHsvF(hue, 0.72, 0.46));
                                item->setForeground(Qt::white);
                            }
                            map->setItem(row, col, item);
                        }
                    }
                    layout->addWidget(map);
                    dialog->resize(860, 375);
                    dialog->show();
                });
            }, [this](const QString &e) { showResult(result_, "XCVR_EYESCAN", e); });
        });
        connect(prbs, &QPushButton::clicked, this, [this] { emit requestTab("BIST"); });
        connect(ga, &QPushButton::clicked, this, [this] {
            const uint32_t d = diff_->text().toUInt(nullptr, 0), po = post_->text().toUInt(nullptr, 0), pr = pre_->text().toUInt(nullptr, 0);
            run("GTX_DRIVE", [d, po, pr](DeviceApi &api) {
                api.gtxDrive(0, 0xff, d, po, pr, true);
            }, [this](const QString &e) { showResult(result_, "GTX_DRIVE", e); });
        });
        return g;
    }

    QWidget *buildPanel()
    {
        auto *g = ui::group("Errors · Rates", "PANEL.ERRORS latched bits (regmap.yaml PANEL), TX_RATE / ORX_RATE");
        auto *grid = new QGridLayout(g);
        const char *names[] = {"TXJ", "ORJ", "PCIE", "UF", "SEQ", "LATE", "OVF"};
        auto *h = new QHBoxLayout;
        for (int i = 0; i < 7; i++) {
            errLed_[i] = new ui::Led(ui::Led::Green);
            h->addWidget(errLed_[i]);
            h->addWidget(ui::dim(names[i]));
        }
        h->addStretch(1);
        grid->addLayout(h, 0, 0, 1, 2);
        txRate_ = ui::ro("0000.0 MB/s", "PANEL.TX_RATE");
        orxRate_ = ui::ro("0000.0 MB/s", "PANEL.ORX_RATE");
        gridRow(grid, 1, "Tx rate", {txRate_});
        gridRow(grid, 2, "ORx rate", {orxRate_});
        auto *clr = ui::button("Clear", "Write PANEL.ERRORS (clears the latched bits)");
        grid->addWidget(clr, 3, 0);
        connect(clr, &QPushButton::clicked, this, [this] { run("PANEL clear", [](DeviceApi &api) { api.dev().transport().write32(KC705_PANEL_ERRORS, 0); }); });
        return g;
    }

    QWidget *buildTime()
    {
        auto *g = ui::group("Time · PPS · TDD", "TIME block (regmap.yaml:120-145), TDD block (273-297)");
        auto *grid = new QGridLayout(g);
        now_ = ui::ro("0000000000000", "TIME.NOW (ticks)");
        pps_ = ui::ro("00000", "TIME.PPS_COUNT");
        tdd_ = ui::ro("off · frame 0", "TDD.CTRL / FRAME_LEN");
        gridRow(grid, 0, "Now", {now_});
        gridRow(grid, 1, "PPS count", {pps_});
        gridRow(grid, 2, "TDD", {tdd_});
        return g;
    }

    QWidget *buildXport()
    {
        auto *g = ui::group("Transport", "XPORT block (regmap.yaml:83-119)");
        auto *grid = new QGridLayout(g);
        xsel_ = ui::ro("PCIe · up", "XPORT.SEL / STATUS");
        xpk_ = ui::ro("rx 0 · tx 0 · drop 0", "XPORT.RX_PKTS / TX_PKTS / DROPS");
        xc2h_ = ui::ro("0 / hwm 0", "XPORT.C2H_LEVEL / C2H_HWM");
        gridRow(grid, 0, "Select", {xsel_});
        gridRow(grid, 1, "Packets", {xpk_});
        gridRow(grid, 2, "C2H FIFO", {xc2h_});
        return g;
    }

    // TALISE_readDeframerStatus: 7 valid checksum, 6 EOF err, 5 EOMF err, 4 FS lost, 3 LMFC out (n/a), 2 user data valid,
    // 1 SYSREF received, 0 sync error. 0x86 = checksum ok + user data + SYSREF = link up.
    static QString decodeDeframer(uint32_t d)
    {
        QStringList s;
        if (d & 0x80) s << "CHK ok";
        if (d & 0x04) s << "DATA";
        if (d & 0x02) s << "SYSREF";
        if (d & 0x40) s << "EOF err";
        if (d & 0x20) s << "EOMF err";
        if (d & 0x10) s << "FS lost";
        if (d & 0x01) s << "SYNC err";
        return s.isEmpty() ? "—" : s.join(" · ");
    }
    // TALISE_readFramerStatus: 5 SYNC neg-edge seen, 3 SYNCB IN select, 2 SYNCB level, 1 SYSREF phase err, 0 SYSREF received
    static QString decodeFramer(uint32_t f)
    {
        QStringList s;
        if (f & 0x01) s << "SYSREF";
        if (f & 0x02) s << "SYSREF err";
        s << ((f & 0x04) ? "SYNC hi" : "SYNC lo");
        if (f & 0x20) s << "SYNC edge";
        return s.join(" · ");
    }

    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        if (s.jesd.size() >= 5) {
            ui::setCell(links_, 0, 1, hex32(s.jesd[0], 2), {}, true);
            ui::setCell(links_, 1, 1, hex32(s.jesd[1], 2), {}, true);
            ui::setCell(links_, 0, 2, hex32(s.jesd[2], 2), {}, true);
            ui::setCell(links_, 1, 2, hex32(s.jesd[3], 2), {}, true);
            ui::setCell(links_, 0, 3, decodeDeframer(s.jesd[2]));
            ui::setCell(links_, 1, 3, decodeFramer(s.jesd[3]));
            lanes_->setFullText(QString("lane mask %1").arg(hex32(s.jesd[4], 2)));
        }
        const QString st = QString("jesd %1 · clk %2 · lo %3").arg(s.jesd.size() >= 4 ? hex32(s.jesd[0], 2) + "/" + hex32(s.jesd[1], 2) + "/" + hex32(s.jesd[2], 2) + "/" + hex32(s.jesd[3], 2) : "—", hex32(s.clkLocked, 2), hex32(s.st.loLockedMask, 1));
        if (st != lastState_) {
            events_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss.zzz  ") + st);
            lastState_ = st;
        }
        clkSt_->setFullText(QString("locked %1").arg(hex32(s.clkLocked, 2)));
        rfLed_->setState(s.st.loLockedMask & 1 ? ui::Led::Green : ui::Led::Red);
        auxLed_->setState(s.st.loLockedMask & 2 ? ui::Led::Green : ui::Led::Off);
        if (s.ad9528Valid) {
            pll1_->setState(s.ad9528.pll1Ld() ? ui::Led::Green : ui::Led::Red);
            pll2_->setState(s.ad9528.pll2Ld() ? ui::Led::Green : ui::Led::Red);
        }
        for (int i = 0; i < 7; i++) errLed_[i]->setState(s.panelErrors >> i & 1 ? ui::Led::Red : ui::Led::Green);
        txRate_->setFullText(QString("%1 MB/s").arg(s.txBps / 1e6, 0, 'f', 1));
        orxRate_->setFullText(QString("%1 MB/s").arg(s.orxBps / 1e6, 0, 'f', 1));
        if (isVisible()) readRegs();
    }

    void readRegs()
    {
        s_->postIfIdle("JESD/clock regs", [this](DeviceApi &api) {
            auto &t = api.dev().transport();
            const uint64_t now = (uint64_t(t.read32(KC705_TIME_NOW_HI)) << 32) | t.read32(KC705_TIME_NOW_LO);
            const uint32_t pps = t.read32(KC705_TIME_PPS_COUNT), tc = t.read32(KC705_TDD_CTRL), fl = t.read32(KC705_TDD_FRAME_LEN);
            const uint32_t sel = t.read32(KC705_XPORT_SEL), xs = t.read32(KC705_XPORT_STATUS), rx = t.read32(KC705_XPORT_RX_PKTS),
                           tx = t.read32(KC705_XPORT_TX_PKTS), dr = t.read32(KC705_XPORT_DROPS), lv = t.read32(KC705_XPORT_C2H_LEVEL),
                           hwm = t.read32(KC705_XPORT_C2H_HWM);
            uint32_t src = 0;
            try { src = api.rpc().call(KC705_OP_CLK_STATUS).words.at(0); } catch (...) {}
            QMetaObject::invokeMethod(this, [=] {
                now_->setFullText(QString::number(now));
                pps_->setFullText(QString::number(pps));
                tdd_->setFullText(QString("%1 · frame %2").arg(tc & 1 ? "on" : "off").arg(fl));
                xsel_->setFullText(QString("sel %1 · %2").arg(sel).arg(xs & 1 ? "PCIe up" : xs & 2 ? "SFP up" : "down"));
                xpk_->setFullText(QString("rx %1 · tx %2 · drop %3").arg(rx).arg(tx).arg(dr));
                xc2h_->setFullText(QString("%1 / hwm %2").arg(lv).arg(hwm));
                QSignalBlocker b(refSel_);
                refSel_->setCurrentIndex(src ? 1 : 0);
            });
        });
    }

private:
    QComboBox *refSel_;
    ui::Led *pll1_, *pll2_, *rfLed_, *auxLed_, *errLed_[7];
    QLabel *adBadge_;
    ui::ElideLabel *clkSt_, *mcs_, *lanes_, *txRate_, *orxRate_, *now_, *pps_, *tdd_, *xsel_, *xpk_, *xc2h_, *result_;
    QTableWidget *links_;
    QLineEdit *diff_, *post_, *pre_;
    QPlainTextEdit *events_;
    QString lastState_;
};

} // namespace

Page *makeCalPage(Session *s) { return new CalPage(s); }
Page *makeJesdPage(Session *s) { return new JesdPage(s); }
