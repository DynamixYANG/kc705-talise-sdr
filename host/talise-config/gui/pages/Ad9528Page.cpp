// SPDX-License-Identifier: MIT
// AD9528 tab (design.md §3.7a, mockup 10_ad9528): interactive block diagram modelled on the ADI CSG evaluation
// software, live status, 14-output table and Advanced. Class A actions (status poll, Read All, SYSREF request) are
// live; everything else is staged in Edit mode and written by AD9528_STAGE + AD9528_APPLY (job: re-runs CLOCKS →
// READY). Frequency-limit checks are advisory (red), never block Apply.
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QGridLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QTableWidget>
#include <QTimer>
#include <QVBoxLayout>

#include "../FlowDiagram.hpp"
#include "../Page.hpp"
#include "../Pages.hpp"
#include "Ad9528Model.hpp"
#include "Ad9528Regs.hpp"
#include "Common.hpp"

using namespace tcfg;

namespace {

QString mhz(double hz, int prec = 3) { return QString::number(hz / 1e6, 'f', prec); }

class Ad9528Page : public Page {
public:
    explicit Ad9528Page(Session *s) : Page(s, "AD9528")
    {
        def_ = Ad9528Cfg::firmwareDefault();
        chip_ = def_;
        cfg_ = def_;
        img_ = ad9528ImageFrom(def_);
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        v->addLayout(buildToolbar());
        auto *mid = new QHBoxLayout;
        mid->addWidget(buildDiagram(), 3);
        auto *right = new QVBoxLayout;
        right->addWidget(buildStatus());
        right->addWidget(buildOutputs(), 1);
        mid->addLayout(right, 2);
        v->addLayout(mid);
        v->addLayout(buildAdvanced());
        result_ = ui::ro("—", "Last action result");
        v->addWidget(result_);
        v->addStretch(1);
        loadWidgets(cfg_);
        setEdit(false);
        showAdvanced();
        src_->setFullText("firmware default (not read)");
        recompute();
        pollTimer_ = new QTimer(this);
        connect(pollTimer_, &QTimer::timeout, this, [this] { pollStatus(); });
    }

    QHBoxLayout *buildToolbar()
    {
        auto *h = new QHBoxLayout;
        readAll_ = ui::button("⟳ Read All", "AD9528_REG_READ over all register windows (class A, read only)");
        vcoCal_ = ui::button("VCO Cal", "Stage a PLL2 VCO calibration (0x203 bit0) — Edit mode");
        sync_ = ui::button("SYNC", "Stage an output SYNC (0x32A bit0) — Edit mode");
        auto *reset = ui::button("RESET", "Soft reset is done by Apply + Re-init (CLOCKS step re-runs ad9528_setup)");
        reset->setEnabled(false);
        poll_ = ui::check("Poll", true, "Poll AD9528_STATUS (class A)");
        pollMs_ = ui::edit("500", "000000", "Poll interval in ms");
        edit_ = ui::toggle("Edit mode", false, "AD9528 is set once by the CLOCKS init step. Applying re-runs CLOCKS and a full Re-init: the JESD links drop and Soapy / captures stop");
        staged_ = ui::ro("0 staged", "Register bytes that differ from the chip image");
        apply_ = ui::button("Apply + Re-init…", "AD9528_STAGE (clear + append) then AD9528_APPLY (job: steps 1–8)", "pri");
        discard_ = ui::button("Discard", "Drop staged edits");
        auto *regmap = ui::button("Reg Map…", "Register image (read-back or firmware default) with staged bytes");
        fwBadge_ = gate(fw(contract::FW_AD9528_RPC, contract::op::AD9528_STATUS), {readAll_}, "FW", "AD9528 RPC group 0x0072–0x0077 (fw_features.AD9528_RPC)");
        for (QWidget *w : {(QWidget *)readAll_, (QWidget *)vcoCal_, (QWidget *)sync_, (QWidget *)reset, (QWidget *)poll_, (QWidget *)pollMs_}) h->addWidget(w);
        h->addWidget(ui::dim("ms"));
        h->addSpacing(12);
        for (QWidget *w : {(QWidget *)edit_, (QWidget *)staged_, (QWidget *)apply_, (QWidget *)discard_}) h->addWidget(w);
        h->addStretch(1);
        h->addWidget(fwBadge_);
        h->addWidget(regmap);
        connect(readAll_, &QPushButton::clicked, this, [this] { readAll(); });
        connect(edit_, &QCheckBox::toggled, this, [this](bool on) {
            if (on && !qApp->property("tcfgNoConfirm").toBool() &&
                QMessageBox::warning(this, "Edit mode", "Edits are staged and only written by Apply + Re-init.\n\nApplying re-runs CLOCKS and the full init: "
                                                        "JESD links drop, SoapySDR streams and captures stop.",
                                     QMessageBox::Ok | QMessageBox::Cancel) != QMessageBox::Ok) {
                QSignalBlocker b(edit_);
                edit_->setChecked(false);
                return;
            }
            setEdit(on);
        });
        connect(discard_, &QPushButton::clicked, this, [this] {
            extra_.clear();
            cfg_ = chip_;
            loadWidgets(cfg_);
            recompute();
        });
        connect(apply_, &QPushButton::clicked, this, [this] { applyStaged(); });
        connect(regmap, &QPushButton::clicked, this, [this] { showRegMap(); });
        connect(vcoCal_, &QPushButton::clicked, this, [this] { extra_[0x203] = uint8_t((img_.count(0x203) ? img_.at(0x203) : 0) | 1); recompute(); });
        connect(sync_, &QPushButton::clicked, this, [this] { extra_[0x32A] = 1; recompute(); });
        connect(poll_, &QCheckBox::toggled, this, [this](bool on) { restartPoll(on); });
        connect(pollMs_, &QLineEdit::editingFinished, this, [this] { restartPoll(poll_->isChecked()); });
        return h;
    }

    QLineEdit *num(const QString &t, const QString &sample, const QString &tip)
    {
        auto *e = ui::edit(t, sample, tip);
        editables_ << e;
        connect(e, &QLineEdit::editingFinished, this, [this] { fromWidgets(); });
        return e;
    }
    QComboBox *cb(const QStringList &items, const QString &tip)
    {
        auto *c = ui::combo(items, tip);
        editables_ << c;
        connect(c, qOverload<int>(&QComboBox::activated), this, [this](int) { fromWidgets(); });
        return c;
    }
    QCheckBox *ck(const QString &t, const QString &tip)
    {
        auto *c = ui::check(t, false, tip);
        editables_ << c;
        connect(c, &QCheckBox::toggled, this, [this](bool) { fromWidgets(); });
        return c;
    }

    QWidget *buildDiagram()
    {
        auto *g = ui::group("Block diagram · AD9528 on the ADRV9008-2 card", "Click-free: edit values on the blocks (Edit mode). Frequencies are computed live; red = outside datasheet limits (advisory)");
        auto *vl = new QVBoxLayout(g);
        f_ = new FlowDiagram;
        auto *refa = f_->addNode("REFA", "REFA", FlowNode::Ext, 0, 0);
        refaEn_ = ck("En", "PLL1_CTRL REFA receiver enable (0x108 bit3)");
        refaHz_ = num("0", "0000.000000", "REFA frequency in MHz (0 = absent: J401 not connected, VCXO free-runs, main.c:110)");
        refa->body()->addLayout(hbox({refaEn_, refaHz_}, false));
        auto *refb = f_->addNode("REFB", "REFB", FlowNode::Ext, 1, 0);
        refbEn_ = ck("En", "PLL1_CTRL REFB receiver enable (0x108 bit4). REFB is not wired on the card");
        refb->body()->addWidget(refbEn_);
        auto *ra = f_->addNode("RA", "R_A ÷", FlowNode::Source, 0, 1);
        refaDiv_ = num("1", "00000", "PLL1 REFA divider (0x100, 10 bit)");
        ra->body()->addWidget(refaDiv_);
        auto *rb = f_->addNode("RB", "R_B ÷", FlowNode::Source, 1, 1);
        refbDiv_ = num("1", "00000", "PLL1 REFB divider (0x102, 10 bit)");
        rb->body()->addWidget(refbDiv_);
        auto *pfd1 = f_->addNode("PFD1", "PFD1 · CP1", FlowNode::Source, 0, 2);
        cp1_ = num("5", "00000", "PLL1 charge pump µA (0x106)");
        pfd1Hz_ = ui::ro("000.000 MHz", "PFD1 frequency = REF / R");
        pfd1->body()->addLayout(hbox({cp1_, ui::dim("µA")}, false));
        pfd1->body()->addWidget(pfd1Hz_);
        auto *vcxo = f_->addNode("VCXO", "VCXO", FlowNode::Lo, 0, 3);
        vcxoHz_ = num("122.880000", "0000.000000", "VCXO frequency in MHz (Y401 122.88 MHz)");
        vcxo->body()->addLayout(hbox({vcxoHz_, ui::dim("MHz")}, false));
        auto *n1 = f_->addNode("N1", "N1 ÷", FlowNode::Source, 1, 2);
        n1_ = num("4", "00000", "PLL1 feedback divider N1 (0x104)");
        n1->body()->addWidget(n1_);
        auto *dbl = f_->addNode("X2", "×2", FlowNode::Source, 2, 0);
        dbl_ = ck("Doubler", "PLL2 frequency doubler (0x202 bit5)");
        dbl->body()->addWidget(dbl_);
        auto *r1 = f_->addNode("R1", "R1 ÷", FlowNode::Source, 2, 1);
        r1_ = num("1", "000", "PLL2 R1 divider (0x207, 5 bit)");
        r1->body()->addWidget(r1_);
        auto *pfd2 = f_->addNode("PFD2", "PFD2 · CP2", FlowNode::Source, 2, 2);
        cp2_ = num("805", "00000", "PLL2 charge pump µA (0x200, 3.5 µA steps)");
        pfd2Hz_ = ui::ro("000.000 MHz", "PFD2 frequency (limit 275 MHz)");
        pfd2->body()->addLayout(hbox({cp2_, ui::dim("µA")}, false));
        pfd2->body()->addWidget(pfd2Hz_);
        auto *vco = f_->addNode("VCO", "VCO", FlowNode::Lo, 2, 3);
        vcoHz_ = ui::ro("0000.000 MHz", "VCO = PFD2 × M1 × N2 (3450–4025 MHz)");
        vcoLd_ = new ui::Led;
        vco->body()->addWidget(vcoHz_);
        vco->body()->addLayout(hbox({vcoLd_, ui::dim("PLL2 LD")}, false));
        auto *m1 = f_->addNode("M1", "M1 ÷", FlowNode::Source, 2, 4);
        m1_ = cb({"3", "4", "5"}, "PLL2 VCO divider M1 (0x204): 3, 4 or 5");
        m1->body()->addWidget(m1_);
        auto *n2 = f_->addNode("N2", "N2 ÷", FlowNode::Source, 3, 3);
        n2_ = num("10", "00000", "PLL2 N2 divider (0x208, 1–256); feedback A/B at 0x201 = M1 × N2");
        n2->body()->addWidget(n2_);
        auto *sr = f_->addNode("SYSREF", "SYSREF", FlowNode::Source, 0, 4, 2);
        k_ = num("64", "000000", "SYSREF K divider (0x400): f = (VCO / 2) ÷ K");
        srMode_ = cb({"N-shot", "continuous", "PRBS", "stop"}, "SYSREF pattern (0x402 bits 13:12): 0 N-shot, 1 continuous, 2 PRBS, 3 stop");
        nshot_ = ui::edit("4", "000", "N-shot pulses for Request");
        srHz_ = ui::ro("0000.000 kHz", "f_SYSREF");
        reqBtn_ = ui::button("Request", "AD9528_SYSREF (class A): single / N-shot pulse via the HAL request path");
        sr->body()->addLayout(hbox({ui::dim("K"), k_}, false));
        sr->body()->addWidget(srMode_);
        sr->body()->addLayout(hbox({ui::dim("N"), nshot_, reqBtn_}, false));
        sr->body()->addWidget(srHz_);
        gate(fw(contract::FW_AD9528_RPC, contract::op::AD9528_SYSREF), {reqBtn_}, "FW");
        auto *bus = f_->addNode("BUS", "Channel source bus", FlowNode::Source, 4, 0, 1, 5);
        busTxt_ = ui::ro("VCO÷M1 0000.000 MHz · VCXO 000.000 MHz · SYSREF", "Sources for OUT0–OUT13");
        bus->body()->addWidget(busTxt_);
        f_->link("REFA", "RA");
        f_->link("REFB", "RB");
        f_->link("RA", "PFD1");
        f_->link("PFD1", "VCXO");
        f_->link("X2", "R1");
        f_->link("R1", "PFD2");
        f_->link("PFD2", "VCO");
        f_->link("VCO", "M1");
        f_->linkV("N1", "PFD1", true);
        f_->linkV("N2", "VCO", true);
        f_->region("PLL1", {"REFA", "REFB", "RA", "RB", "PFD1", "VCXO", "N1"}, QColor("#5a6270"));
        f_->region("PLL2", {"X2", "R1", "PFD2", "VCO", "M1", "N2"}, QColor("#5a6270"));
        vl->addWidget(f_);
        connect(reqBtn_, &QPushButton::clicked, this, [this] {
            const uint32_t n = nshot_->text().toUInt(nullptr, 0);
            const uint32_t mode = n > 1 ? 1 : 0;
            run("AD9528_SYSREF", [mode, n](DeviceApi &api) { api.ad9528Sysref(mode, n); }, [this](const QString &e) { showResult(result_, "SYSREF request", e); });
        });
        return g;
    }

    QWidget *buildStatus()
    {
        auto *g = ui::group("Status · live", "AD9528_STATUS (READBACK 0x508/0x509) or MON.AD9528_STAT when present");
        auto *grid = new QGridLayout(g);
        const char *names[] = {"PLL1 LD", "PLL2 LD", "VCXO", "REFA", "REFB", "VCO cal"};
        for (int i = 0; i < 6; i++) {
            st_[i] = new ui::Led;
            grid->addLayout(hbox({st_[i], ui::dim(names[i])}, false), i / 3, i % 3);
        }
        rb_ = ui::ro("0x00 0x00", "READBACK 0x508 / 0x509");
        age_ = ui::ro("—", "Time of the last status");
        src_ = ui::ro("firmware default (not read)", "Where the shown configuration comes from");
        grid->addWidget(ui::dim("READBACK"), 2, 0);
        grid->addWidget(rb_, 2, 1);
        grid->addWidget(age_, 2, 2);
        grid->addWidget(ui::dim("Config"), 3, 0);
        grid->addWidget(src_, 3, 1, 1, 2);
        return g;
    }

    QWidget *buildOutputs()
    {
        auto *g = ui::group("Output channels · OUT0–OUT13", "Per output: source, divider, coarse phase, fine delay, driver, enable (channel PD 0x501)");
        auto *vl = new QVBoxLayout(g);
        out_ = ui::table({"Ch", "Use", "Src", "Div", "Freq (MHz)", "Ph", "Fine", "Drv", "On"}, 14);
        for (int ch = 0; ch < 14; ch++) {
            ui::setCell(out_, ch, 0, QString::number(ch), {}, true);
            ui::setCell(out_, ch, 1, QString::fromStdString(def_.out[size_t(ch)].use.empty() ? "—" : def_.out[size_t(ch)].use));
            auto &w = ow_[ch];
            w.src = cb({"VCO", "VCXO", "SYS·VCO", "SYS·VCXO"}, "Channel divider source (0x300+3n bits 7:5)");
            w.div = num("1", "0000", "Channel divider 1–256 (0x302+3n)");
            w.ph = num("0", "000", "Coarse phase (bits 13:8)");
            w.fine = num("0", "000", "Fine delay (bits 4:0)");
            w.drv = cb({"LVDS", "LVDS boost", "HSTL"}, "Driver mode (bits 15:14)");
            w.en = ck("", "Output enable (channel PD mask 0x501)");
            out_->setCellWidget(ch, 2, w.src);
            out_->setCellWidget(ch, 3, w.div);
            ui::setCell(out_, ch, 4, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
            out_->setCellWidget(ch, 5, w.ph);
            out_->setCellWidget(ch, 6, w.fine);
            out_->setCellWidget(ch, 7, w.drv);
            out_->setCellWidget(ch, 8, w.en);
        }
        const int widths[] = {28, 0, 92, 48, 78, 38, 38, 92, 30};
        for (int c = 0; c < 9; c++) {
            if (c == 1) continue;
            out_->horizontalHeader()->setSectionResizeMode(c, QHeaderView::Fixed);
            out_->setColumnWidth(c, widths[c]);
        }
        out_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        out_->horizontalHeader()->setMinimumSectionSize(24);
        out_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        out_->verticalHeader()->setDefaultSectionSize(26);
        for (int ch = 0; ch < 14; ch++) out_->setRowHeight(ch, 26);
        ui::fitTableHeight(out_);
        vl->addWidget(out_);
        return g;
    }

    QHBoxLayout *buildAdvanced()
    {
        auto *h = new QHBoxLayout;
        auto mk = [&](const QString &title, const QString &tip) {
            auto *g = ui::group(title, tip);
            auto *grid = new QGridLayout(g);
            h->addWidget(g, 1);
            return grid;
        };
        auto *a = mk("Advanced · PLL1", "PLL1_CTRL 0x108 (read-back image)");
        adv_[0] = ui::ro("0x000000", "PLL1_CTRL 0x108");
        adv_[1] = ui::ro("Stay on REFB", "REF mode bits 18:16 (0 = stay on REFB)");
        gridRow(a, 0, "PLL1 ctrl", {adv_[0]});
        gridRow(a, 1, "REF mode", {adv_[1]});
        auto *b = mk("Advanced · PLL2", "0x202 / 0x203 / 0x205 (read-back image)");
        adv_[2] = ui::ro("0x00 · 0x00", "PLL2_CTRL 0x202 · VCO_CTRL 0x203");
        adv_[3] = ui::ro("0x0000", "Loop filter 0x205 (Rpole2 / Rzero / Cpole1 codes)");
        gridRow(b, 0, "Ctrl / VCO", {adv_[2]});
        gridRow(b, 1, "Loop filter", {adv_[3]});
        auto *c = mk("Advanced · SYSREF", "0x402 SYSREF_CTRL, 0x32B sync ignore");
        adv_[4] = ui::ro("0x0000", "SYSREF_CTRL 0x402");
        adv_[5] = ui::ro("0x0000", "CHANNEL_SYNC_IGNORE 0x32B");
        gridRow(c, 0, "SYSREF ctrl", {adv_[4]});
        gridRow(c, 1, "Sync ignore", {adv_[5]});
        auto *d = mk("Advanced · Status · Power · SPI", "0x500–0x507");
        adv_[6] = ui::ro("0x00 / 0x00", "STAT_MON0 0x505 / STAT_MON1 0x506");
        adv_[7] = ui::ro("0x0000", "Channel PD mask 0x501");
        gridRow(d, 0, "STAT_MON0/1", {adv_[6]});
        gridRow(d, 1, "Channel PD", {adv_[7]});
        return h;
    }

    void loadWidgets(const Ad9528Cfg &c)
    {
        loading_ = true;
        refaEn_->setChecked(c.refaEn);
        refbEn_->setChecked(c.refbEn);
        refaHz_->setText(QString::number(c.refaHz / 1e6, 'f', 6));
        refaDiv_->setText(QString::number(c.refaDiv));
        refbDiv_->setText(QString::number(c.refbDiv));
        cp1_->setText(QString::number(c.cp1Ua));
        vcxoHz_->setText(QString::number(c.vcxoHz / 1e6, 'f', 6));
        n1_->setText(QString::number(c.n1));
        dbl_->setChecked(c.pll2Doubler);
        r1_->setText(QString::number(c.r1));
        cp2_->setText(QString::number(c.cp2Ua));
        m1_->setCurrentText(QString::number(c.m1));
        n2_->setText(QString::number(c.n2));
        k_->setText(QString::number(c.sysrefK));
        srMode_->setCurrentIndex(int(std::min(3u, c.sysrefMode)));
        for (int ch = 0; ch < 14; ch++) {
            const auto &o = c.out[size_t(ch)];
            auto &w = ow_[ch];
            w.src->setCurrentIndex(int(o.src));
            w.div->setText(QString::number(o.div));
            w.ph->setText(QString::number(o.coarsePh));
            w.fine->setText(QString::number(o.fineDelay));
            w.drv->setCurrentIndex(int(o.drv));
            w.en->setChecked(o.enabled);
        }
        loading_ = false;
    }

    void fromWidgets()
    {
        if (loading_) return;
        Ad9528Cfg c = cfg_;
        auto u = [](QLineEdit *e, unsigned &dst) {
            bool ok = false;
            const unsigned v = e->text().trimmed().toUInt(&ok, 0);
            ui::setFlag(e, "bad", !ok);
            if (ok) dst = v;
        };
        auto d = [](QLineEdit *e, double &dst) {
            bool ok = false;
            const double v = e->text().trimmed().toDouble(&ok);
            ui::setFlag(e, "bad", !ok);
            if (ok) dst = v * 1e6;
        };
        c.refaEn = refaEn_->isChecked();
        c.refbEn = refbEn_->isChecked();
        d(refaHz_, c.refaHz);
        u(refaDiv_, c.refaDiv);
        u(refbDiv_, c.refbDiv);
        u(cp1_, c.cp1Ua);
        d(vcxoHz_, c.vcxoHz);
        u(n1_, c.n1);
        c.pll2Doubler = dbl_->isChecked();
        u(r1_, c.r1);
        u(cp2_, c.cp2Ua);
        c.m1 = m1_->currentText().toUInt();
        u(n2_, c.n2);
        u(k_, c.sysrefK);
        c.sysrefMode = unsigned(srMode_->currentIndex());
        for (int ch = 0; ch < 14; ch++) {
            auto &o = c.out[size_t(ch)];
            auto &w = ow_[ch];
            o.src = Ad9528Src(w.src->currentIndex());
            u(w.div, o.div);
            u(w.ph, o.coarsePh);
            u(w.fine, o.fineDelay);
            o.drv = Ad9528Drv(w.drv->currentIndex());
            o.enabled = w.en->isChecked();
        }
        cfg_ = c;
        recompute();
    }

    void recompute()
    {
        const auto p = planAd9528(cfg_);
        auto bad = [&](const char *id) { return std::find(p.nodeViolations.begin(), p.nodeViolations.end(), id) != p.nodeViolations.end(); };
        pfd1Hz_->setFullText(mhz(p.pfd1Hz) + " MHz");
        pfd2Hz_->setFullText(mhz(p.pfd2Hz) + " MHz");
        vcoHz_->setFullText(mhz(p.vcoHz, 1) + " MHz");
        srHz_->setFullText(QString::number(p.sysrefHz / 1e3, 'f', 3) + " kHz");
        busTxt_->setFullText(QString("VCO÷M1 %1 MHz · VCXO %2 MHz · SYSREF %3 MHz").arg(mhz(p.chanSrcHz, 1), mhz(cfg_.vcxoHz), mhz(p.sysrefSrcHz, 2)));
        for (const char *id : {"PFD1", "PFD2", "VCO", "M1", "N2", "VCXO", "SYSREF"})
            if (auto *n = f_->node(id)) n->setViolation(bad(id));
        ui::setFlag(vcoHz_, "bad", bad("VCO"));
        ui::setFlag(pfd2Hz_, "bad", bad("PFD2"));
        ui::setFlag(pfd1Hz_, "bad", bad("PFD1"));
        for (int ch = 0; ch < 14; ch++) {
            const bool on = cfg_.out[size_t(ch)].enabled;
            const bool v = bad(QString("OUT%1").arg(ch).toLatin1().constData());
            ui::setCell(out_, ch, 4, on ? mhz(p.outHz[size_t(ch)]) : "—", v ? QColor("#ff6666") : QColor(), true, Qt::AlignRight | Qt::AlignVCenter);
            if (v) out_->item(ch, 4)->setToolTip("Outside the datasheet output limit (advisory, does not block Apply)");
        }
        // staged = byte diff vs chip image, plus one-shot actions
        std::vector<std::string> what;
        pairs_ = ad9528Encode(cfg_, img_, &what);
        for (const auto &[a, b] : extra_) pairs_.push_back(uint32_t(a) << 8 | b);
        stagedWhat_ = what;
        for (const auto &[a, b] : extra_) stagedWhat_.push_back(QString("0x%1: action -> 0x%2").arg(a, 3, 16, QChar('0')).arg(b, 2, 16, QChar('0')).toStdString());
        staged_->setFullText(QString("%1 staged").arg(pairs_.size()));
        ui::setFlag(staged_, "staged", !pairs_.empty());
        markStaged();
        QStringList viol;
        for (const auto &s : p.violations) viol << QString::fromStdString(s);
        if (!viol.isEmpty()) result_->setBaseTip("Advisory limits:\n" + viol.join("\n"));
    }

    void markStaged()
    {
        auto mark = [](QWidget *w, bool on) { ui::setFlag(w, "staged", on); };
        mark(refaDiv_, cfg_.refaDiv != chip_.refaDiv);
        mark(refbDiv_, cfg_.refbDiv != chip_.refbDiv);
        mark(n1_, cfg_.n1 != chip_.n1);
        mark(cp1_, cfg_.cp1Ua != chip_.cp1Ua);
        mark(r1_, cfg_.r1 != chip_.r1);
        mark(cp2_, cfg_.cp2Ua != chip_.cp2Ua);
        mark(m1_, cfg_.m1 != chip_.m1);
        mark(n2_, cfg_.n2 != chip_.n2);
        mark(k_, cfg_.sysrefK != chip_.sysrefK);
        mark(srMode_, cfg_.sysrefMode != chip_.sysrefMode);
        for (int ch = 0; ch < 14; ch++) {
            const auto &a = cfg_.out[size_t(ch)], &b = chip_.out[size_t(ch)];
            mark(ow_[ch].src, a.src != b.src);
            mark(ow_[ch].div, a.div != b.div);
            mark(ow_[ch].ph, a.coarsePh != b.coarsePh);
            mark(ow_[ch].fine, a.fineDelay != b.fineDelay);
            mark(ow_[ch].drv, a.drv != b.drv);
        }
    }

    void setEdit(bool on)
    {
        editing_ = on;
        for (QWidget *w : editables_) w->setEnabled(on);
        vcoCal_->setEnabled(on);
        sync_->setEnabled(on);
        discard_->setEnabled(on);
        apply_->setEnabled(on && connected_ && feat_.hasFw(contract::FW_AD9528_RPC));
    }

    void onFeatures(const Features &f) override
    {
        Page::onFeatures(f);
        apply_->setEnabled(editing_ && connected_ && f.hasFw(contract::FW_AD9528_RPC));
        restartPoll(poll_->isChecked());
    }

    void restartPoll(bool on)
    {
        if (on && connected_) pollTimer_->start(std::max(100, pollMs_->text().toInt()));
        else pollTimer_->stop();
    }

    void showStatus(const Ad9528Status &s)
    {
        const bool v[] = {s.pll1Ld(), s.pll2Ld(), s.vcxoOk(), s.refaOk(), s.refbOk(), !s.vcoCalBusy()};
        for (int i = 0; i < 6; i++) st_[i]->setState(v[i] ? ui::Led::Green : (i == 4 ? ui::Led::Off : ui::Led::Red));
        vcoLd_->setState(s.pll2Ld() ? ui::Led::Green : ui::Led::Red);
        rb_->setFullText(QString("%1 %2").arg(hex32(s.reg508, 2), hex32(s.reg509, 2)));
        age_->setFullText("last " + QDateTime::currentDateTime().toString("HH:mm:ss"));
    }

    void pollStatus()
    {
        if (!isVisible()) return;
        if (!feat_.hasFw(contract::FW_AD9528_RPC) || feat_.opMissing(contract::op::AD9528_STATUS)) return;
        s_->postIfIdle("AD9528_STATUS", [this](DeviceApi &api) {
            const auto st = api.ad9528Status();
            QMetaObject::invokeMethod(this, [this, st] { showStatus(st); });
        });
    }

    void readAll()
    {
        run("AD9528 Read All", [this](DeviceApi &api) {
            Ad9528Image img;
            for (const auto &r : ad9528ReadRanges()) {
                const auto b = api.ad9528RegRead(r.addr, r.count);
                for (size_t i = 0; i < b.size(); i++) img[uint16_t(r.addr + i)] = b[i];
            }
            QMetaObject::invokeMethod(this, [this, img] {
                img_ = img;
                chip_ = ad9528Decode(img_, def_);
                cfg_ = chip_;
                extra_.clear();
                loadWidgets(cfg_);
                src_->setFullText("chip read-back " + QDateTime::currentDateTime().toString("HH:mm:ss"));
                showAdvanced();
                recompute();
            });
        }, [this](const QString &e) { showResult(result_, "Read All", e); });
    }

    void showAdvanced()
    {
        auto b = [this](uint16_t a) { return img_.count(a) ? uint32_t(img_.at(a)) : 0u; };
        const uint32_t p1 = b(0x108) | b(0x109) << 8 | b(0x10A) << 16;
        adv_[0]->setFullText(hex32(p1, 6));
        const uint32_t mode = (p1 >> 16) & 7;
        adv_[1]->setFullText(mode == 0 ? "Stay on REFB" : QString("mode %1").arg(mode));
        adv_[2]->setFullText(QString("%1 · %2").arg(hex32(b(0x202), 2), hex32(b(0x203), 2)));
        adv_[3]->setFullText(hex32(b(0x205) | b(0x206) << 8, 4));
        adv_[4]->setFullText(hex32(b(0x402) | b(0x403) << 8, 4));
        adv_[5]->setFullText(hex32(b(0x32B) | b(0x32C) << 8, 4));
        adv_[6]->setFullText(QString("%1 / %2").arg(hex32(b(0x505), 2), hex32(b(0x506), 2)));
        adv_[7]->setFullText(hex32(b(0x501) | b(0x502) << 8, 4));
    }

    void applyStaged()
    {
        if (pairs_.empty()) {
            showResult(result_, "Apply", "nothing staged");
            return;
        }
        if (!qApp->property("tcfgNoConfirm").toBool() &&
            QMessageBox::warning(this, "Apply + Re-init", QString("Write %1 staged AD9528 register bytes and re-run init steps 1–8?\n\n"
                                                                  "JESD links drop; SoapySDR streams and captures stop.").arg(pairs_.size()),
                                 QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes)
            return;
        const auto pairs = pairs_;
        run("AD9528 Apply + Re-init", [pairs](DeviceApi &api) {
            api.ad9528Stage(0, {});
            for (size_t i = 0; i < pairs.size(); i += 500)
                api.ad9528Stage(1, std::vector<uint32_t>(pairs.begin() + long(i), pairs.begin() + long(std::min(pairs.size(), i + 500))));
            api.ad9528Apply(0, 180.0);
        }, [this](const QString &e) {
            showResult(result_, "AD9528 Apply + Re-init", e);
            if (e.isEmpty()) {
                QSignalBlocker b(edit_);
                edit_->setChecked(false);
                setEdit(false);
                readAll();
            }
        });
    }

    void showRegMap()
    {
        auto *d = new QDialog(this);
        d->setWindowTitle("AD9528 register map");
        d->setAttribute(Qt::WA_DeleteOnClose);
        auto *vl = new QVBoxLayout(d);
        std::map<uint16_t, uint8_t> staged;
        for (auto p : pairs_) staged[uint16_t(p >> 8)] = uint8_t(p);
        auto *t = ui::table({"Addr", "Value", "Staged"}, int(img_.size()));
        int r = 0;
        for (const auto &[a, b] : img_) {
            ui::setCell(t, r, 0, QString("0x%1").arg(a, 3, 16, QChar('0')), {}, true);
            ui::setCell(t, r, 1, hex32(b, 2), {}, true);
            ui::setCell(t, r, 2, staged.count(a) ? hex32(staged[a], 2) : "", QColor("#f5c542"), true);
            r++;
        }
        vl->addWidget(roText(src_->fullText(), "Image source"));
        vl->addWidget(t);
        d->resize(420, 600);
        d->show();
    }

    void onConnected() override
    {
        restartPoll(poll_->isChecked());
        if (feat_.hasFw(contract::FW_AD9528_RPC)) readAll();
    }
    void onDisconnected() override { pollTimer_->stop(); }
    void onSnapshot(const Snapshot &s) override
    {
        if (s.valid && s.ad9528Valid) showStatus(s.ad9528);
        else if (s.valid) { // no AD9528_RPC: the existing CLK_STATUS RPC reports PLL2 lock (firmware ad9528_readback bit 1)
            st_[1]->setState(s.clkLocked & 1 ? ui::Led::Green : ui::Led::Red);
            rb_->setFullText(s.clkLocked & 1 ? "CLK_STATUS: PLL2 locked" : "CLK_STATUS: PLL2 UNLOCKED");
        }
    }

private:
    struct OutW {
        QComboBox *src, *drv;
        QLineEdit *div, *ph, *fine;
        QCheckBox *en;
    };
    Ad9528Cfg def_, chip_, cfg_;
    Ad9528Image img_;
    std::map<uint16_t, uint8_t> extra_;
    std::vector<uint32_t> pairs_;
    std::vector<std::string> stagedWhat_;
    FlowDiagram *f_;
    QPushButton *readAll_, *vcoCal_, *sync_, *apply_, *discard_, *reqBtn_;
    QCheckBox *poll_, *edit_, *refaEn_, *refbEn_, *dbl_;
    QLineEdit *pollMs_, *refaHz_, *refaDiv_, *refbDiv_, *cp1_, *vcxoHz_, *n1_, *r1_, *cp2_, *n2_, *k_, *nshot_;
    QComboBox *m1_, *srMode_;
    ui::ElideLabel *staged_, *pfd1Hz_, *pfd2Hz_, *vcoHz_, *srHz_, *busTxt_, *rb_, *age_, *src_, *adv_[8], *result_;
    ui::Led *st_[6], *vcoLd_;
    QTableWidget *out_;
    OutW ow_[14];
    QList<QWidget *> editables_;
    QLabel *fwBadge_;
    QTimer *pollTimer_;
    bool editing_ = false, loading_ = false;
};

} // namespace

Page *makeAd9528Page(Session *s) { return new Ad9528Page(s); }
