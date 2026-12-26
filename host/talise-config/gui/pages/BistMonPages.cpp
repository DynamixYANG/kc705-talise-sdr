// SPDX-License-Identifier: MIT
#include <array>
// BIST tab (design.md §3.8, mockup 11) and Monitor tab (§3.9, mockup 12).
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QLineEdit>
#include <QMessageBox>
#include <QThread>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QTableWidget>
#include <QTextStream>
#include <QTimer>
#include <QVBoxLayout>

#include "../FlowDiagram.hpp"
#include "../Page.hpp"
#include "../Pages.hpp"
#include "../Plot.hpp"
#include "Common.hpp"
#include "Dbg.hpp"
#include "Dsp.hpp"
#include "kc705/Burst.hpp"

using namespace tcfg;

namespace {

// bist-debug-plan.md §2.1 taps; stage 0 = possible today without DBG RTL (bist-debug-plan.md:9, §2.4)
struct Tap {
    const char *id, *name;
    bool stage0;
    const char *tip;
};
const Tap kTaps[] = {
    {"t0", "0 ORX_JESD", true, "ORx JESD samples: ORX.SRC=0, DECIM 0"},
    {"t1", "1 ORX_SRC", false, "After the ORX.SRC mux (DBG)"},
    {"t2", "2 ORX_HOST", true, "Host-side ORx samples (C2H / burst)"},
    {"t3", "3 TX_JESD", true, "Tx JESD samples via ORX.SRC=2 (digital loopback) + DECIM 0"},
    {"t4", "4 TX_HOST", false, "Host Tx samples before interpolation (DBG)"},
    {"t5", "5 TX_LB_SRC", false, "Tx loopback source (DBG)"},
    {"t6", "6 RAMP", true, "FPGA ramp generator: ORX.SRC=1"},
};

struct Suite {
    const char *id, *name, *impl;
    bool tx, newBit;
    const char *tip;
};
const Suite kSuite[] = {
    {"L0", "Registers / identity / status", "host", false, false, "Block IDs, DEVICE_ID, PROTO_VERSION, radio status (bist-plan L0)"},
    {"L1", "Capture path + DDR3 (ramp)", "host", false, false, "ORX.SRC=1 ramp → burst capture → check increments "},
    {"L2", "JESD PHY PRBS", "FW", false, false, "JESD_PRBS and per-lane error counts"},
    {"L3", "JESD sample PN", "FW", true, false, "Framer / deframer PN; Tx direction radiates → Tx must be off"},
    {"L4", "Digital loopback tone", "host", true, false, "Loopback D (ORX.SRC=2) + FPGA DDS from Tx Injection"},
    {"L5", "Talise Tx NCO", "FW", true, false, "TX_NCO stimulus · radiates"},
    {"L6", "RF coupler loop", "host", true, false, "External coupler loop · radiates"},
    {"L7a", "DBG taps: ramp, ORx tap compare", "host", false, false, "DBG: tap 6 ramp must step by the tap rate; tap 1 against tap 0 must match (needs SYS.CAPS.DBG)"},
    {"L7b", "Power meter against capture", "host", false, false, "DBG power meter 0 against the power of a tap-0 capture, within 1.5 dB (needs SYS.CAPS.DBG). Loopbacks A / B: run by hand, they radiate"},
};

// DBG tap capture: CAP_CTRL selects the tap(s), the normal burst capture takes the samples, CAP_CTRL goes back to 0.
struct TapData {
    std::vector<std::complex<int16_t>> ch[2];
    unsigned rateLog2 = 0;
    uint32_t lat = 0;
};
TapData captureTaps(DeviceApi &api, const dbg::TapCfg &cfg, size_t n)
{
    auto &t = api.dev().transport();
    TapData d;
    const uint32_t oldSrc = t.read32(KC705_ORX_SRC);
    std::string err;
    try {
        dbg::tapEnable(t, cfg);
        const auto st = dbg::tapStatus(t);
        if (st.cfgErr) throw std::runtime_error("DBG refused this tap combination (CAP_STATUS.CFG_ERR)");
        d.rateLog2 = st.rateLog2;
        d.lat = st.lat;
        kc705::BurstManager bm(t);
        kc705::BurstArm a;
        a.play = false;
        a.capture = true;
        a.immediate = true;
        a.captureTimes = n;
        const bool dual = cfg.b >= 0;
        a.captureChans = dual ? std::vector<size_t>{0, 1} : std::vector<size_t>{0};
        for (auto &c : d.ch) c.assign(n, {});
        void *b[2] = {d.ch[0].data(), d.ch[1].data()};
        bm.arm(a);
        if (!bm.waitDone(5.0)) throw std::runtime_error("capture timeout");
        uint64_t first = 0;
        const size_t got = bm.readback(kc705::HostFormat::CS16, b, n, first, 10.0);
        for (auto &c : d.ch) c.resize(got);
    } catch (const std::exception &e) {
        err = e.what();
    }
    dbg::tapDisable(t);   // always back to the normal ORx capture
    t.write32(KC705_ORX_SRC, oldSrc);
    if (!err.empty()) throw std::runtime_error(err);
    return d;
}
double avgDbfs(const std::vector<std::complex<int16_t>> &x)
{
    if (x.empty()) return -300;
    double p = 0;
    for (auto &v : x) p += double(v.real()) * v.real() + double(v.imag()) * v.imag();
    return dbg::powerToDbfs(uint64_t(p / double(x.size())));
}

class BistPage : public Page {
public:
    explicit BistPage(Session *s) : Page(s, "BIST")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *top = new QHBoxLayout;
        top->addWidget(buildPath(), 1);
        top->addWidget(buildSuite(), 1);
        v->addLayout(top);
        auto *bottom = new QHBoxLayout;
        bottom->addWidget(buildCapture(), 1);
        bottom->addWidget(buildLoop(), 1);
        bottom->addWidget(buildPrbs(), 1);
        v->addLayout(bottom);
        auto *lg = ui::group("Report", "Test log; JSON report via Save");
        auto *ll = new QVBoxLayout(lg);
        log_ = new QPlainTextEdit;
        log_->setReadOnly(true);
        log_->setFont(ui::monoFont());
        log_->setMinimumHeight(100);
        ll->addWidget(log_);
        v->addWidget(lg, 1);
    }

    QWidget *buildPath()
    {
        auto *g = ui::group("dp_core datapath · taps and loopbacks", "Click a tap = Tap A (blue), Shift+click = Tap B. Dashed / grey = needs the DBG block");
        auto *vl = new QVBoxLayout(g);
        f_ = new FlowDiagram;
        auto add = [&](const QString &id, const QString &title, FlowNode::Kind k, int r, int c, const QString &tip, bool grey) {
            auto *n = f_->addNode(id, title, k, r, c);
            n->setToolTip(tip);
            n->setDisabledLook(grey);
            connect(n, &FlowNode::clicked, this, [this](const QString &nid, Qt::KeyboardModifiers m) { pick(nid, m); });
            return n;
        };
        add("t4", "H2C · TX_HOST", FlowNode::Fpga, 0, 0, kTaps[4].tip, !kTaps[4].stage0);
        add("interp", "TX.INTERP", FlowNode::Fpga, 0, 1, "FPGA interpolator", false);
        add("t3", "JESD Tx · TX_JESD", FlowNode::Fpga, 0, 2, kTaps[3].tip, false);
        add("ad_tx", "ADRV9008 Tx", FlowNode::Talise, 0, 3, "Talise Tx chain", false);
        add("rf", "RF · coupler loop", FlowNode::Ext, 1, 4, "External: Tx → coupler → 30 dB → 5644; −20 dB port → ORx", false);
        add("t5", "TX_LB_SRC", FlowNode::Fpga, 1, 1, kTaps[5].tip, true);
        add("burst", "BURST · DDR3", FlowNode::Fpga, 1, 2, "DDR3 burst play / capture", false);
        add("t6", "RAMP", FlowNode::Source, 1, 0, kTaps[6].tip, false);
        add("t2", "C2H · ORX_HOST", FlowNode::Fpga, 2, 0, kTaps[2].tip, false);
        add("t1", "ORX.SRC · DECIM", FlowNode::Fpga, 2, 1, kTaps[1].tip, false);
        add("t0", "JESD Rx · ORX_JESD", FlowNode::Fpga, 2, 2, kTaps[0].tip, false);
        add("ad_orx", "ADRV9008 ORx", FlowNode::Talise, 2, 3, "Talise ORx chain", false);
        f_->link("t4", "interp");
        f_->link("interp", "t3");
        f_->link("t3", "ad_tx");
        f_->link("ad_orx", "t0");
        f_->link("t0", "t1");
        f_->link("t1", "t2");
        f_->linkV("t3", "burst", true, QColor("#5ad18a"));
        f_->linkV("t6", "t2", true);
        f_->addLabel("Loopbacks: A, B (DBG.LB_CTRL) · C, D (ORX.SRC) · PHY PRBS: GTX↔lane", 3, 0, 5, "Loopbacks (bist-debug-plan §3.1)");
        f_->region("FPGA", {"t4", "interp", "t3", "t5", "burst", "t6", "t2", "t1", "t0"}, QColor("#3d7a5a"));
        f_->region("ADRV9008-2", {"ad_tx", "ad_orx"}, QColor("#4a6fa5"));
        vl->addWidget(f_);
        return g;
    }

    QWidget *buildSuite()
    {
        auto *g = ui::group("Test suite · bist-plan L0–L7", "One row per bist-plan-2026-12-12.md group");
        auto *vl = new QVBoxLayout(g);
        const int n = int(sizeof(kSuite) / sizeof(kSuite[0]));
        suite_ = ui::table({"", "Test", "Runs on", "RF output", "Needs new FPGA", "Last result"}, n);
        for (int i = 0; i < n; i++) {
            auto *it = new QTableWidgetItem;
            it->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            it->setCheckState(i < 2 ? Qt::Checked : Qt::Unchecked);
            suite_->setItem(i, 0, it);
            ui::setCell(suite_, i, 1, QString("%1 %2").arg(kSuite[i].id, kSuite[i].name));
            suite_->item(i, 1)->setToolTip(QString("%1 %2\n%3").arg(kSuite[i].id, kSuite[i].name, kSuite[i].tip));
            ui::setCell(suite_, i, 2, kSuite[i].impl, QColor("#9aa3ae"));
            ui::setCell(suite_, i, 3, kSuite[i].tx ? "⚠ radiates" : "—", kSuite[i].tx ? QColor("#ff9f43") : QColor());
            ui::setCell(suite_, i, 4, kSuite[i].newBit ? "yes" : "no");
            ui::setCell(suite_, i, 5, "—", {}, true);
        }
        suite_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        ui::fitTableHeight(suite_);
        vl->addWidget(suite_);
        auto *runSel = ui::button("Run selected", "Runs the non-radiating tests (L0, L1, L7a, L7b). The tests that radiate are skipped", "pri");
        auto *quick = ui::button("Quick self-test", "L0 only");
        auto *save = ui::button("JSON report…", "Save the last results as JSON");
        vl->addLayout(hbox({runSel, quick, save}));
        connect(runSel, &QPushButton::clicked, this, [this] { runSelected(false); });
        connect(quick, &QPushButton::clicked, this, [this] { runSelected(true); });
        connect(save, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getSaveFileName(this, "BIST report", "bist_report.json", "JSON (*.json)");
            if (f.isEmpty()) return;
            QFile out(f);
            if (out.open(QIODevice::WriteOnly)) out.write(QJsonDocument(report_).toJson());
        });
        return g;
    }

    QWidget *buildCapture()
    {
        auto *g = ui::group("Capture", "Tap A / B capture; stage 0 maps taps to ORX.SRC / DECIM and uses the burst path");
        auto *grid = new QGridLayout(g);
        tapA_ = roText("0 ORX_JESD", "Tap A (click)");
        tapB_ = ui::ro("—", "Tap B (Shift+click)");
        n_ = ui::edit("65536", "000000000", "Samples");
        map_ = roText("ORX.SRC=0 · DECIM ÷1", "Stage-0 mapping for Tap A");
        auto *arm = ui::button("Arm + show", "Set ORX.SRC / DECIM for Tap A, then open Receive Capture");
        auto *dual = ui::button("Compare B / A", "Capture Tap A and Tap B together (DBG dual capture) and report B against A: gain, phase, delay. Both taps must be device-rate taps (0, 1, 3, 5 in loopback A, 6)");
        cmpRes_ = ui::ro("—", "B / A result");
        auto *normal = ui::button("Normal ORx", "CAP_CTRL.EN = 0 and ORX.SRC = 0: ORx Capture goes back to the ORx pipeline");
        connect(normal, &QPushButton::clicked, this, [this] {
            run("Normal ORx", [](DeviceApi &api) {
                auto &t = api.dev().transport();
                if (api.features().hasCap(contract::CAPS_DBG)) dbg::tapDisable(t);
                t.write32(KC705_ORX_SRC, 0);
            }, [this](const QString &e) { logLine(e.isEmpty() ? QString("capture source: normal ORx") : "normal ORx: " + e); });
        });
        gridRow(grid, 0, "Tap A", {tapA_});
        gridRow(grid, 1, "Tap B", {tapB_});
        gridRow(grid, 2, "Samples", {n_});
        gridRow(grid, 3, "Mapping", {map_});
        grid->addLayout(hbox({arm, dual, normal}), 4, 0, 1, 2);
        gridRow(grid, 5, "B / A", {cmpRes_});
        capBadge_ = gate(cap(contract::CAPS_DBG), {dual}, "RTL", "DBG tap capture (SYS.CAPS.DBG)");
        capBadge_->setToolTip("Taps 1, 4, 5 and the B / A comparison need the DBG block");
        grid->addWidget(capBadge_, 6, 0, 1, 2);
        connect(dual, &QPushButton::clicked, this, [this] { runCompare(); });
        connect(arm, &QPushButton::clicked, this, [this] {
            const int src = tapA_id_ == "t3" ? 2 : tapA_id_ == "t6" ? 1 : 0;
            const bool needDbg = tapA_id_ == "t1" || tapA_id_ == "t4" || tapA_id_ == "t5";
            if (needDbg) {
                const unsigned tap = unsigned(tapA_id_.mid(1).toInt());
                run("BIST tap", [tap](DeviceApi &api) { dbg::tapEnable(api.dev().transport(), {tap, -1, 0}); }, [this](const QString &e) {
                    logLine(e.isEmpty() ? "DBG tap A set, CAP_CTRL.EN = 1: ORx Capture now shows this tap. Press 'Normal ORx' to go back" : "tap: " + e);
                    if (e.isEmpty()) emit requestTab("Receive Capture");
                });
                return;
            }
            run("BIST tap", [src](DeviceApi &api) {
                api.dev().transport().write32(KC705_ORX_SRC, uint32_t(src));
                api.dev().setRateLog2(api.dev().txRateLog2(), 0);
            }, [this](const QString &e) {
                logLine(e.isEmpty() ? "tap set: " + map_->fullText() : "tap: " + e);
                if (e.isEmpty()) emit requestTab("Receive Capture");
            });
        });
        return g;
    }

    QWidget *buildLoop()
    {
        auto *g = ui::group("Loopback", "D: Tx to ORx in the FPGA (ORX.SRC = 2). C: Tx host words to ORx (ORX.SRC = 4). A and B (DBG.LB_CTRL) feed the ORx samples back into the Tx path: they drive the DAC and radiate");
        auto *grid = new QGridLayout(g);
        lb_ = ui::combo({"D · Tx→ORx digital", "A · ORx JESD→Tx (device rate)", "B · ORx decim→Tx interp (host rate)", "C · Tx host words→ORx"}, "Loopback");
        lbSt_ = roText("off", "Read-back of ORX.SRC and DBG.LB_STATUS");
        lbGain_ = ui::edit("0.25", "0.000", "A / B: loopback gain, linear (1.0 = unity, 0 mutes). Start low");
        lbTimeout_ = ui::edit("10", "000", "A / B: seconds (PPS) until the loopback mutes itself, 0 = no limit");
        lbDelay_ = ui::edit("0", "000", "A: extra delay, 0 to 255 device clocks (2 ticks each)");
        auto *on = ui::button("Enable", "Start the selected loopback");
        auto *off = ui::button("Disable", "Stop A / B (DBG.LB_CTRL = 0) and set ORX.SRC = 0");
        gridRow(grid, 0, "Loop", {lb_});
        gridRow(grid, 1, "Gain", {lbGain_});
        gridRow(grid, 2, "Timeout (s)", {lbTimeout_});
        gridRow(grid, 3, "Delay A", {lbDelay_});
        gridRow(grid, 4, "State", {lbSt_});
        grid->addLayout(hbox({on, off}), 5, 0, 1, 2);
        grid->addWidget(ui::dim("Stimulus: Tx Injection (FPGA DDS)"), 6, 0, 1, 2);
        lbBadge_ = gate(cap(contract::CAPS_DBG), {lbGain_, lbTimeout_, lbDelay_}, "RTL", "DBG block (SYS.CAPS.DBG): loopbacks A / B / C");
        grid->addWidget(lbBadge_, 7, 0, 1, 2);
        lbOn_ = on;
        auto upd = [this] {
            const int m = lb_->currentIndex();
            const bool dbgOk = connected_ && feat_.hasCap(contract::CAPS_DBG);
            lbOn_->setEnabled(connected_ && (m == 0 || dbgOk));
            const bool ab = m == 1 || m == 2;
            lbGain_->setEnabled(dbgOk && ab);
            lbTimeout_->setEnabled(dbgOk && ab);
            lbDelay_->setEnabled(dbgOk && m == 1);
        };
        connect(lb_, qOverload<int>(&QComboBox::currentIndexChanged), this, upd);
        connect(this, &Page::requestTab, this, [] {});
        lbUpd_ = upd;
        connect(on, &QPushButton::clicked, this, [this] { startLoop(); });
        connect(off, &QPushButton::clicked, this, [this] {
            run("Loopback off", [](DeviceApi &api) {
                auto &t = api.dev().transport();
                if (api.features().hasCap(contract::CAPS_DBG)) dbg::loopbackOff(t);
                t.write32(KC705_ORX_SRC, 0);
            }, [this](const QString &e) {
                lbSt_->setFullText(e.isEmpty() ? "off" : e);
                logLine("loopback: " + (e.isEmpty() ? QString("off") : e));
            });
        });
        return g;
    }

    void startLoop()
    {
        const int m = lb_->currentIndex();
        if (m == 0 || m == 3) {
            const uint32_t src = m == 0 ? 2 : 4;
            run(m == 0 ? "Loopback D" : "Loopback C", [src](DeviceApi &api) { api.dev().transport().write32(KC705_ORX_SRC, src); }, [this, m](const QString &e) {
                const QString n = m == 0 ? "D" : "C";
                lbSt_->setFullText(e.isEmpty() ? QString("%1 on (ORX.SRC=%2)").arg(n).arg(m == 0 ? 2 : 4) : e);
                logLine("loopback " + n + ": " + (e.isEmpty() ? QString("on") : e));
            });
            return;
        }
        bool ok1 = false, ok2 = false, ok3 = false;
        const double gain = lbGain_->text().trimmed().toDouble(&ok1);
        const uint32_t to = lbTimeout_->text().trimmed().toUInt(&ok2, 0);
        const uint32_t dl = lbDelay_->text().trimmed().toUInt(&ok3, 0);
        ui::setFlag(lbGain_, "bad", !ok1 || gain < 0 || gain > 1.0);
        ui::setFlag(lbTimeout_, "bad", !ok2);
        ui::setFlag(lbDelay_, "bad", !ok3 || dl > 255);
        if (!ok1 || gain < 0 || gain > 1.0 || !ok2 || !ok3 || dl > 255) return;
        const QString name = m == 1 ? "A" : "B";
        if (QMessageBox::warning(this, "Loopback " + name,
                QString("Loopback %1 feeds the ORx samples into the Tx DAC. Tx1 / Tx2 will radiate whatever the ORx input carries, at gain %2.\n\n"
                        "Check that the Tx output is terminated or attenuated (20 dB or more) first. It mutes itself after %3 s.\n\nStart it?")
                    .arg(name).arg(gain).arg(to ? QString::number(to) : QString("no limit")),
                QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        dbg::LoopbackCfg c;
        c.mode = unsigned(m);
        c.gain = gain;
        c.timeoutS = to;
        c.delay = dl;
        run("Loopback " + name, [c](DeviceApi &api) {
            auto &t = api.dev().transport();
            if (c.mode == 2) {
                // B needs TX.INTERP = ORX.DECIM and a single Tx channel
                const uint32_t dec = t.read32(KC705_ORX_DECIM) & 3;
                if ((t.read32(KC705_TX_INTERP) & 3) != dec) throw kc705::Error("Loopback B needs TX.INTERP equal to ORX.DECIM");
            }
            dbg::loopbackArm(t, c);
        }, [this, name](const QString &e) {
            logLine("loopback " + name + ": " + (e.isEmpty() ? QString("armed") : e));
            if (!e.isEmpty()) lbSt_->setFullText(e);
        });
    }

    void updateLoopStatus(const Snapshot &)
    {
        if (!connected_ || !feat_.hasCap(contract::CAPS_DBG) || !isVisible()) return;
        s_->postIfIdle("loopback status", [this](DeviceApi &api) {
            auto &t = api.dev().transport();
            const auto st = dbg::loopbackStatus(t);
            const uint32_t src = t.read32(KC705_ORX_SRC) & 7;
            QString txt;
            if (st.armed) {
                txt = QString("%1 %2%3%4").arg(st.mode == 2 ? "B" : "A", st.active ? "active" : "armed, idle", st.expired ? " · timeout" : "", st.underrun ? " · underrun" : "");
                if (st.mode == 1) txt += QString(" · latency %1 ticks").arg(st.lat);
            } else if (src == 2) txt = "D on (ORX.SRC=2)";
            else if (src == 4) txt = "C on (ORX.SRC=4)";
            else txt = st.expired ? "off · A/B timed out" : "off";
            QMetaObject::invokeMethod(this, [this, txt] { lbSt_->setFullText(txt); });
        });
    }

    QWidget *buildPrbs()
    {
        auto *g = ui::group("JESD PRBS (L2)", "PHY PRBS interrupts the selected JESD link. Normal data is restored after the test.");
        auto *grid = new QGridLayout(g);
        dir_ = ui::combo({"Tx (deframer)", "ORx (framer)"}, "Direction");
        order_ = ui::combo({"PRBS7", "PRBS15", "PRBS31"}, "Order");
        dur_ = ui::edit("1000", "000000", "Duration in ms");
        res_ = ui::ro("lane errs — / — / — / —", "JESD_PRBS_RESULT lane0..3");
        auto *runP = ui::button("Run PRBS", "JESD_PRBS");
        gridRow(grid, 0, "Dir", {dir_, order_});
        gridRow(grid, 1, "Duration", {dur_, ui::dim("ms")});
        gridRow(grid, 2, "Result", {res_});
        grid->addLayout(hbox({runP, gate(fw(contract::FW_JESD_PRBS), {runP}, "FW", "JESD PHY PRBS")}), 3, 0, 1, 2);
        connect(runP, &QPushButton::clicked, this, [this] {
            const uint32_t d = uint32_t(dir_->currentIndex()), o = std::array<uint32_t, 3>{7, 15, 31}.at(size_t(order_->currentIndex())), ms = dur_->text().toUInt();
            run("JESD_PRBS", [this, d, o, ms](DeviceApi &api) {
                api.callJob(KC705_OP_JESD_PRBS, {d, o, ms}, ms / 1000.0 + 10.0);
                const auto w = api.rpc().call(KC705_OP_JESD_PRBS_RESULT).words;
                QMetaObject::invokeMethod(this, [this, w] {
                    QStringList l;
                    for (auto x : w) l << QString::number(x);
                    res_->setFullText("lane errs " + l.join(" / "));
                });
            }, [this](const QString &e) { logLine("JESD_PRBS: " + (e.isEmpty() ? QString("done") : e)); });
        });
        return g;
    }

    void pick(const QString &id, Qt::KeyboardModifiers m)
    {
        const Tap *t = nullptr;
        for (const auto &x : kTaps)
            if (id == x.id) t = &x;
        if (!t) return;
        if (!t->stage0 && !feat_.hasCap(contract::CAPS_DBG)) {
            logLine(QString("tap %1 needs the DBG block (not in this FPGA image)").arg(t->name));
            return;
        }
        if (m & Qt::ShiftModifier) {
            if (!tapB_id_.isEmpty()) f_->node(tapB_id_)->setActive(false);
            tapB_id_ = id;
            tapB_->setFullText(t->name);
        } else {
            if (!tapA_id_.isEmpty()) f_->node(tapA_id_)->setActive(false);
            tapA_id_ = id;
            tapA_->setFullText(t->name);
            map_->setFullText(id == "t3" ? "ORX.SRC=2 · DECIM ÷1" : id == "t6" ? "ORX.SRC=1 · DECIM ÷1" : "ORX.SRC=0 · DECIM ÷1");
        }
        f_->node(id)->setActive(true);
    }

    void logLine(const QString &l) { log_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss  ") + l); }

    void setLast(int row, const QString &r, bool ok)
    {
        ui::setCell(suite_, row, 5, r, ok ? QColor("#5ad18a") : QColor("#ff6666"), true);
        QJsonObject o;
        o["test"] = kSuite[row].id;
        o["result"] = r;
        o["pass"] = ok;
        o["time"] = QDateTime::currentDateTime().toString(Qt::ISODate);
        QJsonArray a = report_["results"].toArray();
        a.append(o);
        report_["results"] = a;
    }

    void runSelected(bool quick)
    {
        report_ = QJsonObject{{"tool", "talise-config"}, {"started", QDateTime::currentDateTime().toString(Qt::ISODate)}};
        const int n = int(sizeof(kSuite) / sizeof(kSuite[0]));
        for (int i = 0; i < n; i++) {
            const bool sel = quick ? i == 0 : suite_->item(i, 0)->checkState() == Qt::Checked;
            if (!sel) continue;
            if (i == 0) runL0();
            else if (i == 1) runL1();
            else if (i == 7) runL7a();
            else if (i == 8) runL7b();
            else {
                const QString why = kSuite[i].tx ? "not run: radiates (run manually from Tx Injection)" : QString("pending %1").arg(kSuite[i].impl);
                setLast(i, kSuite[i].tx ? "skipped (TX)" : "pending", false);
                logLine(QString("%1: %2").arg(kSuite[i].id, why));
            }
        }
    }


    void onFeatures(const Features &f) override
    {
        Page::onFeatures(f);
        if (lbUpd_) lbUpd_();
    }
    void onConnected() override
    {
        if (lbUpd_) lbUpd_();
    }
    void onSnapshot(const Snapshot &s) override { updateLoopStatus(s); }

    void runCompare()
    {
        if (tapB_id_.isEmpty()) {
            logLine("Compare B / A: Shift+click a second tap in the diagram first");
            return;
        }
        const unsigned a = unsigned(tapA_id_.mid(1).toInt()), b = unsigned(tapB_id_.mid(1).toInt());
        bool ok = false;
        const size_t n = std::min<size_t>(1u << 20, std::max<uint32_t>(1024, n_->text().trimmed().toUInt(&ok, 0)));
        OwnerInfo cur;
        if (!s_->ownership().acquire(Resource::DDR3, "Talise Config Tool · BIST tap compare", &cur)) {
            logLine("Compare B / A: DDR3 busy");
            return;
        }
        s_->post("BIST tap compare", [this, a, b, n](DeviceApi &api) {
            std::string err;
            QString res;
            try {
                const auto d = captureTaps(api, {a, int(b), 0}, n);
                std::vector<std::complex<float>> x(d.ch[0].size()), y(d.ch[1].size());
                for (size_t i = 0; i < x.size(); i++) x[i] = {float(d.ch[0][i].real()), float(d.ch[0][i].imag())};
                for (size_t i = 0; i < y.size(); i++) y[i] = {float(d.ch[1][i].real()), float(d.ch[1][i].imag())};
                const size_t m = std::min(x.size(), y.size());
                const auto r = dbg::compareTaps(x.data(), y.data(), m);
                res = r.ok ? QString("gain %1 dB · phase %2° · delay %3 samples · match %4").arg(r.gainDb, 0, 'f', 2).arg(r.phaseDeg, 0, 'f', 1).arg(r.delay).arg(r.corr, 0, 'f', 3)
                           : QString("no signal on one of the taps");
            } catch (const std::exception &e) { err = e.what(); }
            QMetaObject::invokeMethod(this, [this, err, res] {
                s_->ownership().release(Resource::DDR3);
                cmpRes_->setFullText(err.empty() ? res : QString::fromStdString(err));
                logLine("compare: " + cmpRes_->fullText());
            });
        });
    }

    // L7a: tap 6 ramp steps by the tap's sample spacing; tap 1 is the ORX.SRC output, so it must equal tap 0 with ORX.SRC = 0
    void runL7a()
    {
        if (!feat_.hasCap(contract::CAPS_DBG)) {
            setLast(7, "needs DBG", false);
            logLine("L7a: this FPGA image has no DBG block");
            return;
        }
        OwnerInfo cur;
        if (!s_->ownership().acquire(Resource::DDR3, "Talise Config Tool · BIST L7a", &cur)) {
            setLast(7, "DDR3 busy", false);
            return;
        }
        s_->post("BIST L7a", [this](DeviceApi &api) {
            std::string err;
            QString txt;
            bool ok = false;
            try {
                auto &t = api.dev().transport();
                const uint32_t oldSrc = t.read32(KC705_ORX_SRC);
                t.write32(KC705_ORX_SRC, 0);
                const auto ramp = captureTaps(api, {6, -1, 0}, 4096);
                const auto rc = dbg::checkRamp(ramp.ch[0], 1u << ramp.rateLog2);
                const auto both = captureTaps(api, {0, 1, 0}, 4096);
                std::vector<std::complex<float>> x(both.ch[0].size()), y(both.ch[1].size());
                for (size_t i = 0; i < x.size(); i++) x[i] = {float(both.ch[0][i].real()), float(both.ch[0][i].imag())};
                for (size_t i = 0; i < y.size(); i++) y[i] = {float(both.ch[1][i].real()), float(both.ch[1][i].imag())};
                const auto cmp = dbg::compareTaps(x.data(), y.data(), std::min(x.size(), y.size()), 8);
                t.write32(KC705_ORX_SRC, oldSrc);
                const bool cmpOk = !cmp.ok || (std::abs(cmp.gainDb) < 0.5 && cmp.delay == 0);   // no signal: nothing to compare
                ok = rc.ok && cmpOk;
                txt = QString("ramp %1 samples, %2 bad steps; tap1/tap0 %3").arg(rc.samples).arg(rc.bad)
                          .arg(cmp.ok ? QString("gain %1 dB, delay %2").arg(cmp.gainDb, 0, 'f', 2).arg(cmp.delay) : QString("no signal"));
            } catch (const std::exception &e) { err = e.what(); }
            QMetaObject::invokeMethod(this, [this, err, txt, ok] {
                s_->ownership().release(Resource::DDR3);
                setLast(7, err.empty() ? (ok ? "PASS" : "FAIL") : "FAIL", err.empty() && ok);
                logLine("L7a: " + (err.empty() ? txt : QString::fromStdString(err)));
            });
        });
    }

    // L7b: DBG power meter 0 against the power measured on a tap-0 capture
    void runL7b()
    {
        if (!feat_.hasCap(contract::CAPS_DBG)) {
            setLast(8, "needs DBG", false);
            logLine("L7b: this FPGA image has no DBG block");
            return;
        }
        OwnerInfo cur;
        if (!s_->ownership().acquire(Resource::DDR3, "Talise Config Tool · BIST L7b", &cur)) {
            setLast(8, "DDR3 busy", false);
            return;
        }
        s_->post("BIST L7b", [this](DeviceApi &api) {
            std::string err;
            QString txt;
            bool ok = false;
            try {
                auto &t = api.dev().transport();
                dbg::meterSetup(t, 14, true);
                const uint32_t seq0 = dbg::readMeter(t, dbg::ORX_JESD).seq;
                const auto cap = captureTaps(api, {0, -1, 0}, 16384);
                const double capDb = avgDbfs(cap.ch[0]);
                dbg::MeterReading m;
                for (int i = 0; i < 40; i++) {   // wait for a window that finished after the capture started
                    m = dbg::readMeter(t, dbg::ORX_JESD);
                    if (m.seq != seq0 && m.valid) break;
                    QThread::msleep(25);
                }
                if (!m.valid) throw std::runtime_error("power meter produced no window");
                const bool quiet = capDb < -100 && m.avgDbfs < -100;
                ok = quiet || std::abs(m.avgDbfs - capDb) <= 1.5;
                txt = QString("meter %1 dBFS, capture %2 dBFS").arg(m.avgDbfs, 0, 'f', 2).arg(capDb, 0, 'f', 2);
            } catch (const std::exception &e) { err = e.what(); }
            QMetaObject::invokeMethod(this, [this, err, txt, ok] {
                s_->ownership().release(Resource::DDR3);
                setLast(8, err.empty() ? (ok ? "PASS" : "FAIL") : "FAIL", err.empty() && ok);
                logLine("L7b: " + (err.empty() ? txt : QString::fromStdString(err)));
            });
        });
    }

    void runL0()
    {
        s_->post("BIST L0", [this](DeviceApi &api) {
            auto &t = api.dev().transport();
            struct B { const char *n; uint32_t a, v; };
            const B blocks[] = {{"SYS", KC705_SYS_BLOCK_ID, KC705_SYS_BLOCK_ID_VALUE}, {"XPORT", KC705_XPORT_BLOCK_ID, KC705_XPORT_BLOCK_ID_VALUE},
                                {"TIME", KC705_TIME_BLOCK_ID, KC705_TIME_BLOCK_ID_VALUE}, {"TX", KC705_TX_BLOCK_ID, KC705_TX_BLOCK_ID_VALUE},
                                {"ORX", KC705_ORX_BLOCK_ID, KC705_ORX_BLOCK_ID_VALUE}, {"BURST", KC705_BURST_BLOCK_ID, KC705_BURST_BLOCK_ID_VALUE},
                                {"TDD", KC705_TDD_BLOCK_ID, KC705_TDD_BLOCK_ID_VALUE}, {"PANEL", KC705_PANEL_BLOCK_ID, KC705_PANEL_BLOCK_ID_VALUE},
                                {"MBOX", KC705_MBOX_BLOCK_ID, KC705_MBOX_BLOCK_ID_VALUE}};
            QStringList bad;
            for (const auto &b : blocks)
                if (t.read32(b.a) != b.v) bad << QString("%1=%2").arg(b.n, hex32(t.read32(b.a)));
            if (t.read32(KC705_SYS_DEVICE_ID) != KC705_SYS_DEVICE_ID_RESET) bad << "DEVICE_ID";
            const auto st = api.rpc().status();
            QMetaObject::invokeMethod(this, [this, bad, st] {
                const bool ok = bad.isEmpty();
                setLast(0, ok ? (st.ready ? "PASS · ready" : "PASS · radio not ready") : "FAIL", ok);
                logLine(ok ? "L0: block IDs, DEVICE_ID ok" : "L0: mismatch " + bad.join(", "));
            });
        }, [this](const QString &e) { if (!e.isEmpty()) { setLast(0, "ERR", false); logLine("L0: " + e); } });
    }

    void runL1()
    {
        OwnerInfo cur;
        if (!s_->ownership().acquire(Resource::DDR3, "Talise Config Tool · BIST L1", &cur)) {
            setLast(1, "DDR3 busy", false);
            return;
        }
        s_->post("BIST L1", [this](DeviceApi &api) {
            auto &t = api.dev().transport();
            const uint32_t oldSrc = t.read32(KC705_ORX_SRC);
            t.write32(KC705_ORX_SRC, 1); // ramp
            kc705::BurstManager bm(t);
            kc705::BurstArm a;
            a.play = false;
            a.capture = true;
            a.immediate = true;
            a.captureTimes = 4096;
            a.captureChans = {0};
            std::vector<std::complex<int16_t>> buf(4096);
            size_t got = 0;
            uint64_t first = 0;
            std::string err;
            try {
                bm.arm(a);
                if (!bm.waitDone(5.0)) throw std::runtime_error("capture timeout");
                void *b[1] = {buf.data()};
                got = bm.readback(kc705::HostFormat::CS16, b, buf.size(), first, 10.0);
            } catch (const std::exception &e) { err = e.what(); }
            t.write32(KC705_ORX_SRC, oldSrc);
            size_t steps = 0;
            for (size_t i = 1; i < got; i++)
                if (int16_t(buf[i].real() - buf[i - 1].real()) == 1 || int16_t(buf[i].real() - buf[i - 1].real()) == -1) steps++;
            QMetaObject::invokeMethod(this, [this, err, got, steps] {
                s_->ownership().release(Resource::DDR3);
                const bool ok = err.empty() && got > 1 && steps + 8 >= got - 1;
                setLast(1, ok ? "PASS" : "FAIL", ok);
                logLine(err.empty() ? QString("L1: %1 samples, %2 unit steps").arg(got).arg(steps) : "L1: " + QString::fromStdString(err));
            });
        });
    }

private:
    FlowDiagram *f_;
    QTableWidget *suite_;
    QPlainTextEdit *log_;
    ui::ElideLabel *tapA_, *tapB_, *map_, *lbSt_, *res_, *cmpRes_;
    QLabel *capBadge_;
    QLineEdit *n_, *dur_;
    QComboBox *lb_, *dir_, *order_;
    QLabel *lbBadge_;
    QLineEdit *lbGain_, *lbTimeout_, *lbDelay_;
    QPushButton *lbOn_;
    std::function<void()> lbUpd_;
    QString tapA_id_ = "t0", tapB_id_;
    QJsonObject report_;
};

// ---------------------------------------------------------------------------------------------------------------

struct MonPoint {
    QString name, source, unit;
    double nominal, alarm;
    QColor color;
    int kind; // 0 Talise temp, 1 MON reg (mC / mV), 2 AuxADC n, 3 rail vout r, 4 greyed
    uint32_t arg;
    bool temp;
};

class MonitorPage : public Page {
public:
    explicit MonitorPage(Session *s) : Page(s, "Monitor")
    {
        pts_ = {
            {"Talise die", "TEMPERATURE", "°C", 0, 85, QColor("#f5c542"), 0, 0, true},
            {"FPGA die", "XADC (MON)", "°C", 0, 85, QColor("#ff8fd0"), 1, 0xA010, true},
            {"FPGA die max", "XADC (MON)", "°C", 0, 85, QColor("#c77dff"), 1, 0xA014, true},
            {"DDR3 SODIMM", "I2C", "°C", 0, 85, QColor("#7a7a7a"), 4, 0, true},
            {"VCCINT", "XADC (MON)", "V", 1.0, 3, QColor("#4fd1e8"), 1, 0xA018, false},
            {"VCCAUX", "XADC (MON)", "V", 1.8, 3, QColor("#5ad18a"), 1, 0xA01C, false},
            {"VCCBRAM", "XADC (MON)", "V", 1.0, 3, QColor("#7aa2f7"), 1, 0xA020, false},
            {"AuxADC0", "Talise AuxADC (nominal)", "V", 0, 3.3, QColor("#ff9f43"), 2, 0, false},
            {"AuxADC1", "Talise AuxADC (nominal)", "V", 0, 3.3, QColor("#e17055"), 2, 1, false},
            {"AuxADC2", "Talise AuxADC (nominal)", "V", 0, 3.3, QColor("#fdcb6e"), 2, 2, false},
            {"AuxADC3", "Talise AuxADC (nominal)", "V", 0, 3.3, QColor("#a29bfe"), 2, 3, false},
        };
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *tb = new QHBoxLayout;
        run_ = ui::toggle("Run", true, "Sample the checked points");
        win_ = ui::combo({"5 min", "30 min", "2 h"}, "Time window");
        win_->setCurrentIndex(1);
        int_ = ui::edit("1", "0000", "Sample interval in s");
        ymode_ = ui::combo({"% of nominal", "absolute"}, "Voltage axis");
        auto *clear = ui::button("Clear", "Drop the recorded samples");
        csv_ = ui::check("CSV", false, "Append the checked points to a CSV file");
        path_ = ui::edit("monitor.csv", "monitor_0000.csv", "CSV path", false);
        dur_ = ui::ro("00:00:00 · 000000 rows", "Recorded duration and CSV rows");
        for (QWidget *w : {(QWidget *)run_, (QWidget *)ui::dim("Window"), (QWidget *)win_, (QWidget *)ui::dim("Interval"), (QWidget *)int_, (QWidget *)ui::dim("s"),
                           (QWidget *)ui::dim("V axis"), (QWidget *)ymode_, (QWidget *)clear, (QWidget *)csv_, (QWidget *)path_})
            tb->addWidget(w);
        tb->addStretch(1);
        tb->addWidget(dur_);
        v->addLayout(tb);
        auto *h = new QHBoxLayout;
        auto *plots = new QVBoxLayout;
        tplot_ = new PlotWidget("Temperature (°C)");
        vplot_ = new PlotWidget("Voltage");
        tplot_->setXLabel("min");
        vplot_->setXLabel("min");
        tplot_->setPlaceholder("no temperature point checked");
        vplot_->setPlaceholder("voltage points pending FW / RTL");
        plots->addWidget(tplot_, 1);
        plots->addWidget(vplot_, 1);
        h->addLayout(plots, 3);
        auto *lg = ui::group("Signals to plot and record", "Only checked points are polled, plotted and written to CSV (fewer SPI / MBOX accesses while jobs run)");
        auto *ll = new QVBoxLayout(lg);
        legend_ = ui::table({"", "Name", "Source", "Now", "Min", "Max", "Nom"}, int(pts_.size()));
        for (int i = 0; i < int(pts_.size()); i++) {
            const auto &p = pts_[size_t(i)];
            auto *it = new QTableWidgetItem;
            it->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
            it->setCheckState(i == 0 ? Qt::Checked : Qt::Unchecked);
            legend_->setItem(i, 0, it);
            ui::setCell(legend_, i, 1, p.name, p.color);
            ui::setCell(legend_, i, 2, p.source, QColor("#9aa3ae"));
            for (int c = 3; c < 7; c++) ui::setCell(legend_, i, c, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
            if (p.nominal > 0) ui::setCell(legend_, i, 6, QString::number(p.nominal, 'f', 2), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            traceT_.push_back(-1);
        }
        legend_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        ui::fitTableHeight(legend_);
        ll->addWidget(legend_);
        monBadge_ = ui::pendingBadge("RTL", "XADC / MON block (SYS.FEATURES.MON, CAPS.XADC). AuxADC: fw_features.AUXADC");
        ll->addWidget(monBadge_);
        ll->addStretch(1);
        h->addWidget(lg, 2);
        v->addLayout(h, 1);
        data_.resize(pts_.size());
        for (int i = 0; i < int(pts_.size()); i++) {
            auto *pl = pts_[size_t(i)].temp ? tplot_ : vplot_;
            traceT_[size_t(i)] = pl->addTrace(pts_[size_t(i)].name, pts_[size_t(i)].color);
        }
        tplot_->setHLines({{85, QColor("#ff6666"), "85 °C"}});
        timer_ = new QTimer(this);
        connect(timer_, &QTimer::timeout, this, [this] { sample(); });
        connect(run_, &QCheckBox::toggled, this, [this](bool on) { restart(on); });
        connect(int_, &QLineEdit::editingFinished, this, [this] { restart(run_->isChecked()); });
        connect(clear, &QPushButton::clicked, this, [this] {
            for (auto &d : data_) d.clear();
            t0_ = 0;
            redraw();
        });
        connect(ymode_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int) { redraw(); });
    }

    bool available(const MonPoint &p) const
    {
        switch (p.kind) {
        case 0: return true;
        case 1: return feat_.hasRtl(contract::RTL_MON) && feat_.hasCap(contract::CAPS_XADC);
        case 2: return feat_.hasFw(contract::FW_AUXADC) && !feat_.opMissing(contract::op::AUXADC_READ);
        case 3: return feat_.hasRtl(contract::RTL_PMBUS) && feat_.hasRtl(contract::RTL_MON);
        default: return false;
        }
    }

    void onFeatures(const Features &f) override
    {
        Page::onFeatures(f);
        for (int i = 0; i < int(pts_.size()); i++) {
            const bool a = available(pts_[size_t(i)]);
            auto *it = legend_->item(i, 0);
            it->setFlags(a ? (Qt::ItemIsUserCheckable | Qt::ItemIsEnabled) : Qt::ItemIsUserCheckable);
            legend_->item(i, 1)->setForeground(a ? pts_[size_t(i)].color : QColor("#5a6270"));
        }
        monBadge_->setVisible(!f.hasRtl(contract::RTL_MON));
        if (f.hasRtl(contract::RTL_PMBUS) && f.hasFw(contract::FW_PMBUS) && !railsLoaded_) loadRails();
        restart(run_->isChecked());
    }

    void loadRails()
    {
        railsLoaded_ = true;
        s_->post("PMBUS_RAILS", [this](DeviceApi &api) {
            const auto rails = api.pmbusRails();
            QMetaObject::invokeMethod(this, [this, rails] {
                for (const auto &r : rails) {
                    MonPoint p{QString::fromStdString(r.name), QString("PMBus 0x%1 p%2").arg(r.addr, 2, 16).arg(r.page), "V", 0, 3,
                               QColor::fromHsv(int(r.id * 37 % 360), 160, 230), 3, r.id, false};
                    pts_.push_back(p);
                    data_.emplace_back();
                    const int row = legend_->rowCount();
                    legend_->insertRow(row);
                    auto *it = new QTableWidgetItem;
                    it->setFlags(Qt::ItemIsUserCheckable | Qt::ItemIsEnabled);
                    it->setCheckState(Qt::Unchecked);
                    legend_->setItem(row, 0, it);
                    ui::setCell(legend_, row, 1, p.name, p.color);
                    ui::setCell(legend_, row, 2, p.source, QColor("#9aa3ae"));
                    for (int c = 3; c < 7; c++) ui::setCell(legend_, row, c, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
                    traceT_.push_back(vplot_->addTrace(p.name, p.color));
                }
                ui::fitTableHeight(legend_);
            });
        });
    }

    void restart(bool on)
    {
        if (on && connected_) timer_->start(std::max(100, int(int_->text().toDouble() * 1000)));
        else timer_->stop();
    }

    void sample()
    {
        std::vector<int> want;
        for (int i = 0; i < int(pts_.size()); i++)
            if (legend_->item(i, 0)->checkState() == Qt::Checked && available(pts_[size_t(i)])) want.push_back(i);
        if (want.empty()) return;
        const auto pts = pts_;
        s_->postIfIdle("Monitor sample", [this, want, pts](DeviceApi &api) {
            std::vector<std::pair<int, double>> vals;
            for (int i : want) {
                const auto &p = pts[size_t(i)];
                try {
                    double v = 0;
                    if (p.kind == 0) v = api.rpc().temperatureMdegc() / 1000.0;
                    else if (p.kind == 1) v = int32_t(api.dev().transport().read32(p.arg)) / 1000.0;
                    else if (p.kind == 2) v = api.auxadcRead(p.arg, 16).second / 1000.0;
                    else if (p.kind == 3) v = int32_t(api.dev().transport().read32(contract::mon::railVout(p.arg))) / 1000.0;
                    vals.push_back({i, v});
                } catch (...) {}
            }
            QMetaObject::invokeMethod(this, [this, vals] { addSamples(vals); });
        });
    }

    void addSamples(const std::vector<std::pair<int, double>> &vals)
    {
        const double now = QDateTime::currentMSecsSinceEpoch() / 1000.0;
        if (!t0_) t0_ = now;
        const double winS = (win_->currentIndex() == 0 ? 5 : win_->currentIndex() == 1 ? 30 : 120) * 60.0;
        QStringList row{QDateTime::currentDateTime().toString(Qt::ISODateWithMs)};
        for (const auto &[i, v] : vals) {
            auto &d = data_[size_t(i)];
            d.push_back({now, v});
            while (!d.empty() && now - d.front().first > winS) d.erase(d.begin());
            double mn = v, mx = v;
            for (const auto &s : d) {
                mn = std::min(mn, s.second);
                mx = std::max(mx, s.second);
            }
            const auto &p = pts_[size_t(i)];
            const int prec = p.temp ? 1 : 3;
            ui::setCell(legend_, i, 3, QString::number(v, 'f', prec), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            ui::setCell(legend_, i, 4, QString::number(mn, 'f', prec), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            ui::setCell(legend_, i, 5, QString::number(mx, 'f', prec), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            row << QString("%1=%2").arg(p.name).arg(v);
        }
        if (csv_->isChecked()) {
            QFile f(path_->text());
            if (f.open(QIODevice::Append | QIODevice::Text)) {
                QTextStream(&f) << row.join(",") << "\n";
                rows_++;
            }
        }
        const int el = int(now - t0_);
        dur_->setFullText(QString("%1:%2:%3 · %4 rows").arg(el / 3600, 2, 10, QChar('0')).arg(el / 60 % 60, 2, 10, QChar('0')).arg(el % 60, 2, 10, QChar('0')).arg(rows_));
        redraw();
    }

    void redraw()
    {
        const bool pct = ymode_->currentIndex() == 0;
        for (int i = 0; i < int(pts_.size()); i++) {
            const auto &p = pts_[size_t(i)];
            auto *pl = p.temp ? tplot_ : vplot_;
            QVector<QPointF> q;
            const auto &d = data_[size_t(i)];
            const double base = p.nominal > 0 ? p.nominal : (d.empty() ? 1 : d.front().second);
            for (const auto &s : d) q << QPointF((s.first - t0_) / 60.0, (!p.temp && pct && base != 0) ? (s.second / base - 1) * 100 : s.second);
            pl->setTrace(traceT_[size_t(i)], q);
        }
        vplot_->setYLabel(pct ? "% of nominal" : "V");
        vplot_->setHLines(pct ? QList<PlotWidget::HLine>{{3, QColor("#ff6666"), "+3 %"}, {-3, QColor("#ff6666"), "−3 %"}} : QList<PlotWidget::HLine>{});
        const double winMin = win_->currentIndex() == 0 ? 5 : win_->currentIndex() == 1 ? 30 : 120;
        double xmax = 0;
        for (const auto &d : data_)
            if (!d.empty()) xmax = std::max(xmax, (d.back().first - t0_) / 60.0);
        tplot_->setXRange(std::max(0.0, xmax - winMin), std::max(xmax, 1.0));
        vplot_->setXRange(std::max(0.0, xmax - winMin), std::max(xmax, 1.0));
        tplot_->autoY();
        vplot_->autoY();
    }

    void onConnected() override { restart(run_->isChecked()); }
    void onDisconnected() override { timer_->stop(); }

private:
    std::vector<MonPoint> pts_;
    std::vector<std::vector<std::pair<double, double>>> data_;
    std::vector<int> traceT_;
    QCheckBox *run_, *csv_;
    QComboBox *win_, *ymode_;
    QLineEdit *int_, *path_;
    ui::ElideLabel *dur_;
    PlotWidget *tplot_, *vplot_;
    QTableWidget *legend_;
    QLabel *monBadge_;
    QTimer *timer_;
    double t0_ = 0;
    int rows_ = 0;
    bool railsLoaded_ = false;
};

} // namespace

Page *makeBistPage(Session *s) { return new BistPage(s); }
Page *makeMonitorPage(Session *s) { return new MonitorPage(s); }
