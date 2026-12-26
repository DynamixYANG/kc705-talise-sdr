// SPDX-License-Identifier: MIT
// Tx tab (design.md §2.3, mockup 03_tx): chain diagram with live runtime controls, Tx LO (shared RF PLL),
// Advanced and the attenuation table placeholder. No GUI range limits: values go to firmware as typed.
#include <QApplication>
#include <QComboBox>
#include <QGridLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QPushButton>
#include <QCheckBox>
#include <QVBoxLayout>

#include <cmath>
#include <QPainter>
#include <QPainterPath>
#include "../Page.hpp"
#include "../Pages.hpp"
#include "Common.hpp"
#include "../TxSource.hpp"

using namespace tcfg;


namespace {

constexpr int STX_PW = 815;

// Datasheet-style schematic of the Tx path: white figure, navy line work, standard symbols. Static drawing here;
// the real controls are child widgets placed at fixed design coordinates (the figure is a fixed-size drawing).
class SchLabel : public QLabel {
public:
    SchLabel(const QString &sample, const QString &tip) : QLabel(sample)
    {
        setToolTip(tip);
        setMinimumWidth(0);
    }
    void setFullText(const QString &s) { setText(s); }
};

class TxSchematic : public QWidget {
public:
    static constexpr int LY[2] = {190, 490};   // lane centre lines (Tx1, Tx2)
    static constexpr int MID = 340;            // between the lanes
    static constexpr int STX = 765;            // first interpolation block
    TxSchematic()
    {
        setObjectName("sch");
        setFixedSize(1620, 630);
        setStyleSheet("#sch QLabel{background:transparent;border:none}");
    }
    void place(QWidget *w, int x, int y, int ww, int hh)
    {
        w->setParent(this);
        w->setGeometry(x, y, ww, hh);
        w->show();
    }

protected:
    void paintEvent(QPaintEvent *) override
    {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing);
        struct Pal { QColor bg, border, title; };
        const Pal fpga{QColor("#1f3329"), QColor("#2f7a54"), QColor("#c8f0d8")};
        const Pal src{QColor("#352c1e"), QColor("#8a6a3a"), QColor("#ffe2b0")};
        const Pal tal{QColor("#232c3b"), QColor("#3d5a8a"), QColor("#cfe0ff")};
        const Pal lo{QColor("#33213a"), QColor("#8a4a9a"), QColor("#f0d0ff")};
        const QColor wire("#8a93a0");
        QFont base = font();
        QFont bold = base;
        bold.setBold(true);
        QFont small = base;
        small.setPointSizeF(base.pointSizeF() > 0 ? base.pointSizeF() * 0.9 : 9);
        const QPen line(wire, 1.4);
        auto part = [&](int x0, int x1, const QString &title, const QColor &c) {
            p.setPen(QPen(c, 1, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(x0, 30, x1 - x0, 580), 6, 6);
            p.setPen(QColor("#9aa3ae"));
            p.setFont(bold);
            p.drawText(QRectF(x0 + 10, 36, x1 - x0 - 20, 22), Qt::AlignLeft | Qt::AlignVCenter, title);
        };
        part(10, 598, "Host FPGA", QColor("#3d7a5a"));
        part(612, 1610, "Transceiver Talise", QColor("#4a6fa5"));
        auto box = [&](int x, int y, int w, int h, const QString &title, const Pal &c) {
            p.setPen(QPen(c.border, 1));
            p.setBrush(c.bg);
            p.drawRoundedRect(QRectF(x + 0.5, y + 0.5, w - 1, h - 1), 4, 4);
            p.setFont(bold);
            p.setPen(c.title);
            p.drawText(QRectF(x, y + 4, w, 20), Qt::AlignCenter, title);
        };
        auto arrow = [&](double x0, double y0, double x1, double y1) {
            p.setPen(line);
            p.setBrush(wire);
            p.drawLine(QPointF(x0, y0), QPointF(x1, y1));
            const double a = std::atan2(y1 - y0, x1 - x0), L = 8;
            p.drawPolygon(QPolygonF({QPointF(x1, y1), QPointF(x1 - L * std::cos(a - 0.4), y1 - L * std::sin(a - 0.4)),
                                     QPointF(x1 - L * std::cos(a + 0.4), y1 - L * std::sin(a + 0.4))}));
        };
        box(190, LY[0] - 65, 90, LY[1] - LY[0] + 130, "TX.INTERP", fpga);
        box(20, MID - 30, 140, 62, "Host stream format", fpga); // TX.FORMAT: unpack of the host / DDR stream, ahead of TX.INTERP
        box(440, LY[0] - 65, 140, LY[1] - LY[0] + 130, "JESD204B Tx", fpga);
        box(625, LY[0] - 65, 100, LY[1] - LY[0] + 130, "Deframer A", tal);
        for (int c = 0; c < 2; c++) {
            const int y = LY[c];
            const QString n = QString::number(c + 1);
            box(20, y - 62, 140, 120, "Source Tx" + n, src);
            box(310, y - 55, 100, 110, "TPL ch" + n, fpga);
            // Talise Tx NCO: a digital tone generator in the Talise Tx input, upstream of the PFIR (Tx NCO API: tuned
            // against the Tx input rate, "6 dB back off to prevent the NCO from clipping the Tx PFIR filter")
            box(735, y - 100, 96, 46, "Tx NCO", tal);
            arrow(745, y - 54, 745, y - 2);
            box(1020, y - 42, 84, 84, "QEC · LOL", tal);
            arrow(160, y, 190, y);
            arrow(280, y, 310, y);
            arrow(410, y, 440, y);
            arrow(580, y, 625, y);
            arrow(725, y, STX, y);
            const char *nm[4] = {"PFIR", "THB1", "THB2", "INT5"};
            for (int k = 0; k < 4; k++) {
                const int x = STX + 60 * k;
                p.setPen(QPen(tal.border, 1));
                p.setBrush(tal.bg);
                p.drawRect(x, y - 23, 46, 46);
                p.setFont(small);
                p.setPen(tal.title);
                p.drawText(QRectF(x - 7, y + 26, 60, 16), Qt::AlignCenter, nm[k]);
                if (k < 3) arrow(x + 46, y, x + 60, y);
            }
            arrow(STX + 60 * 3 + 46, y, 1020, y);
            p.setFont(small);
            p.setPen(QColor("#9aa3ae"));
            p.drawText(QRectF(STX, y + 70, 48, 18), Qt::AlignLeft | Qt::AlignVCenter, "Power");
            // DAC: flat digital side on the left, pointed analog side on the right
            arrow(1104, y, 1145, y);
            p.setPen(QPen(tal.border, 1.2));
            p.setBrush(tal.bg);
            p.drawPolygon(QPolygonF({QPointF(1145, y - 38), QPointF(1186, y - 38), QPointF(1212, y), QPointF(1186, y + 38), QPointF(1145, y + 38)}));
            p.setFont(bold);
            p.setPen(tal.title);
            p.drawText(QRectF(1145, y - 12, 54, 24), Qt::AlignCenter, "DAC");
            // mixer
            arrow(1212, y, 1250, y);
            p.setPen(QPen(QColor("#7b8aa0"), 1.2));
            p.setBrush(tal.bg);
            p.drawEllipse(QPointF(1270, y), 20, 20);
            p.setPen(QPen(QColor("#d7dae0"), 1.5));
            p.drawLine(QPointF(1270 - 13, y - 13), QPointF(1270 + 13, y + 13));
            p.drawLine(QPointF(1270 + 13, y - 13), QPointF(1270 - 13, y + 13));
            // DSA: variable attenuator
            arrow(1290, y, 1330, y);
            p.setPen(QPen(tal.border, 1.2));
            p.setBrush(tal.bg);
            p.drawRect(1330, y - 11, 56, 22);
            arrow(1336, y + 20, 1380, y - 20);
            p.setFont(bold);
            p.setPen(tal.title);
            p.drawText(QRectF(1330, y - 40, 56, 16), Qt::AlignCenter, "DSA");
            // antenna: feed turns up into a mast with a forked head
            p.setPen(line);
            p.setBrush(Qt::NoBrush);
            p.drawLine(1386, y, 1540, y);
            p.drawLine(1540, y, 1540, y - 34);
            p.drawLine(1540, y - 34, 1522, y - 58);
            p.drawLine(1540, y - 34, 1558, y - 58);
            p.drawLine(1540, y - 34, 1540, y - 58);
            p.setFont(bold);
            p.setPen(QColor("#c8f0d8"));
            p.drawText(QRectF(1440, y - 62, 80, 18), Qt::AlignRight | Qt::AlignVCenter, "Tx" + n + " OUT");
        }
        box(1175, MID - 55, 200, 110, "TRX LO · RF PLL", lo);
        QPen dashed(QColor("#c77dff"), 1.8, Qt::DashLine);
        p.setPen(dashed);
        p.drawLine(1270, MID - 55, 1270, LY[0] + 26);
        p.drawLine(1270, MID + 55, 1270, LY[1] - 26);
        p.setBrush(QColor("#c77dff"));
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygonF({QPointF(1270, LY[0] + 21), QPointF(1265, LY[0] + 31), QPointF(1275, LY[0] + 31)}));
        p.drawPolygon(QPolygonF({QPointF(1270, LY[1] - 21), QPointF(1265, LY[1] - 31), QPointF(1275, LY[1] - 31)}));
    }
};
constexpr int TxSchematic::LY[2];

class TxPage : public Page {
public:
    explicit TxPage(Session *s) : Page(s, "Tx")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *head = new QHBoxLayout;
        head->addWidget(ui::roleLabel("Tx chain", "new", "Runtime: every control applies immediately (RPC / register)"));
        head->addWidget(ui::dim("runtime · all controls live"));
        head->addStretch(1);
        ensm_ = ui::ro("RADIO ON", "ENSM / radio state from STATUS");
        head->addWidget(ui::dim("ENSM"));
        head->addWidget(ensm_);
        auto *rb = ui::button("Read from device", "GET_TX_ATTEN ×2, GET_LO, CHAN_ENABLE_GET, TX.INTERP / FORMAT");
        head->addWidget(rb);
        autoRb_ = ui::check("Auto-refresh 1 s", true, "Refresh read-backs with the 1 s status poll");
        head->addWidget(autoRb_);
        v->addLayout(head);
        v->addWidget(buildChain());
        v->addWidget(buildAdvanced());
        v->addWidget(buildAttenTable());
        result_ = ui::ro("—", "Last action result (firmware / Talise status)");
        auto *foot = new QHBoxLayout;
        foot->addWidget(ui::dim("Test signals (H2C · FPGA DDS · Tx NCO · DDR3 waveform)"));
        auto *go = ui::button("Tx Injection tab", "Open the Tx Injection tab");
        connect(go, &QPushButton::clicked, this, [this] { emit requestTab("Tx Injection"); });
        foot->addWidget(go);
        foot->addSpacing(16);
        foot->addWidget(result_, 1);
        v->addLayout(foot);
        v->addStretch(1);
        connect(rb, &QPushButton::clicked, this, [this] { readBack(); });
    }

    QWidget *buildChain()
    {
        sch_ = new TxSchematic;
        auto *S = sch_;
        auto lab = [&](const QString &sample, const QString &tip) { auto *l = new SchLabel(sample, tip); l->setParent(S); return l; };
        for (int c = 0; c < 2; c++) {
            const QString n = QString::number(c + 1);
            const int y = TxSchematic::LY[c];
            srcSel_[c] = ui::combo({"External", "DDR module"}, "Tx" + n + " data source ahead of TX.INTERP: external host stream (Soapy / UHD) or the DDR module. The FPGA DDS is the TPL ch box (after TX.INTERP); the Talise NCO is in the Talise block; test signals are configured on the Tx Injection page");
            outOn_[c] = ui::check("Output on", true, "Tx" + n + " digital output at the TPL: off sends zeros (TPL source = DDS, DDS off)");
            ncoChk_[c] = ui::check("On", false, "Tx" + n + " takes the Talise Tx NCO test tone (set up and start it on the Tx Injection page; the NCO runs on both Tx)");
            ncoChk_[c]->setObjectName("txNco" + n);
            S->place(ncoChk_[c], 750, y - 78, 70, 20);
            connect(ncoChk_[c], &QCheckBox::clicked, this, [this, c](bool on) { applySource(c, on ? TxSource::Nco : TxSource::External); });
            srcSel_[c]->setObjectName("txSource" + n);
            S->place(srcSel_[c], 30, y - 28, 120, 24);
            S->place(outOn_[c], 316, y + 24, 90, 20);
            connect(srcSel_[c], qOverload<int>(&QComboBox::activated), this, [this, c](int i) {
                static const int kinds[2] = {TxSource::External, TxSource::Ddr};
                applySource(c, kinds[i]);
            });
            tplSel_[c] = ui::combo({"DMA", "DDS"}, "ADI TX TPL DAC_DDS_SEL ch" + n + " (TX_SRC)");
            tplSel_[c]->setObjectName("txTpl" + n);
            S->place(tplSel_[c], 320, y - 8, 80, 24);
            txLvl_[c] = lab("Tx1 -48.6 dBFS", c ? "DBG power meter 3 (TX2_JESD): level at the TPL input (after TX.INTERP), in dBFS" : "DBG power meter 2 (TX1_JESD): level at the TPL input (after TX.INTERP), in dBFS. The FPGA DDS inside the TPL is not seen here");
            txLvl_[c]->setAlignment(Qt::AlignCenter);
            S->place(txLvl_[c], 314, y - 31, 92, 20);
            for (int k = 0; k < 4; k++) {
                interpStage_[c][k] = lab("×2", "Interpolation factor from the profile (PROFILE_DETAIL)");
                interpStage_[c][k]->setAlignment(Qt::AlignCenter);
                stageRate_[c][k] = lab("1966.08", "Sample rate after this stage, MSPS");
                stageRate_[c][k]->setAlignment(Qt::AlignCenter);
                const int x = TxSchematic::STX + 60 * k;
                S->place(interpStage_[c][k], x, y - 12, 46, 24);
                S->place(stageRate_[c][k], x - 7, y + 48, 60, 18);
            }
            dpw_[c] = lab("-13.1 dBFS", "Average Tx IQ power at the JESD port (TALISE_getTxSamplePower)");
            S->place(dpw_[c], STX_PW, y + 70, 80, 18);
            dpw_[c]->setFullText("— dBFS");
            dpw_[c]->setObjectName("txPower" + n);
            txLvl_[c]->setObjectName("txMeter" + n);
            qec_[c] = ui::check("QEC", true, "TX" + n + "_QEC tracking (TRACK_CAL_ENABLE). Runs only while both the ORx and the Rx path are off (UG-1295 p96/p98): turn them off on the Receive page, or use its ORx-off window.");
            lol_[c] = ui::check("LOL", true, "TX" + n + "_LOL tracking (TRACK_CAL_ENABLE). Runs only while both the ORx and the Rx path are off (UG-1295 p96/p98): turn them off on the Receive page, or use its ORx-off window.");
            S->place(qec_[c], 1032, y - 12, 62, 20);
            S->place(lol_[c], 1032, y + 10, 62, 20);
            dacRate_[c] = lab("1966.08 MSPS", "DAC rate from the profile");
            dacRate_[c]->setAlignment(Qt::AlignCenter);
            S->place(dacRate_[c], 1125, y + 46, 104, 18);
            atten_[c] = ui::edit("30.000", "000.000", "SET_TX_ATTEN Tx" + n + " in dB (sent as mdB). Shows the attenuation read back from the chip. No GUI clamp: firmware validates");
            auto *minus = ui::button("−", "Attenuation − step");
            auto *plus = ui::button("+", "Attenuation + step");
            auto *app = ui::button("Set", "SET_TX_ATTEN Tx" + n);
            minus->setStyleSheet("padding:0"); plus->setStyleSheet("padding:0");
            S->place(atten_[c], 1314, y + 26, 56, 24);
            S->place(minus, 1374, y + 26, 28, 24);
            S->place(plus, 1405, y + 26, 28, 24);
            S->place(app, 1436, y + 26, 48, 24);
            attenRb_[c] = lab("", {});
            attenRb_[c]->hide();
            txOn_[c] = ui::check("On", false, "TX_ENABLE (runtime TALISE_setRxTxEnable). Off = PA path muted");
            onRb_[c] = lab("enabled", "CHAN_ENABLE_GET read-back");
            S->place(txOn_[c], 1500, y + 26, 50, 20);
            S->place(onRb_[c], 1500, y + 48, 80, 18);
            connect(app, &QPushButton::clicked, this, [this, c] { setAtten(c, 0); });
            connect(minus, &QPushButton::clicked, this, [this, c] { setAtten(c, -1); });
            connect(plus, &QPushButton::clicked, this, [this, c] { setAtten(c, +1); });
            connect(atten_[c], &QLineEdit::returnPressed, this, [this, c] { setAtten(c, 0); });
            connect(txOn_[c], &QCheckBox::toggled, this, [this](bool) { applyTxEnable(); });
            connect(qec_[c], &QCheckBox::toggled, this, [this](bool) { applyTrack(); });
            connect(lol_[c], &QCheckBox::toggled, this, [this](bool) { applyTrack(); });
            connect(outOn_[c], &QCheckBox::toggled, this, [this, c](bool on) {
                run(QString("Tx%1 output %2").arg(c + 1).arg(on ? "on" : "off"), [c, on](DeviceApi &api) {
                    if (!on) api.txDds(uint32_t(c), 0, 0, 0, 0, false);
                    api.txSrc(uint32_t(c), on ? contract::TX_SRC_DMA : contract::TX_SRC_DDS);
                }, [this](const QString &e) { showResult(result_, "Tx output", e); });
            });
            connect(tplSel_[c], qOverload<int>(&QComboBox::activated), this, [this, c](int i) {
                // DDS in the TPL (after TX.INTERP) is a Tx source of its own: the Source box steps aside and the
                // Tx Injection page starts the tones. DMA hands the channel back to External unless it was DDR / NCO.
                if (i == 1) TxSource::sel[c] = TxSource::Dds;
                else if (TxSource::sel[c] == TxSource::Dds) TxSource::sel[c] = TxSource::External;
                syncClaim(c);
                const uint32_t source = i == 0 ? contract::TX_SRC_DMA : contract::TX_SRC_DDS;
                run(QString("TX_SRC ch%1=%2").arg(c + 1).arg(source),
                    [c, source](DeviceApi &api) { api.txSrc(uint32_t(c), source); },
                    [this](const QString &e) { showResult(result_, "TX_SRC", e); });
            });
        }
        S->place(powBadge_ = gate(fw(contract::FW_TX_POWER, contract::op::TX_SAMPLE_POWER), {dpw_[0], dpw_[1]}, "FW", "TX_SAMPLE_POWER (fw_features.TX_POWER): TALISE_getTxSamplePower"), STX_PW + 90, TxSchematic::LY[0] + 70, 120, 18);
        interp_ = ui::combo({"×1", "×2", "×4", "×8", "×16"}, "TX.INTERP: FPGA interpolation, shared by both channels");
        fmt_ = ui::combo({"sc16", "sc12"}, "TX.FORMAT: wire sample format of the host / DDR stream (unpacked ahead of TX.INTERP), shared by both channels");
        S->place(interp_, 198, TxSchematic::MID - 12, 74, 24);
        S->place(fmt_, 50, TxSchematic::MID - 2, 80, 24);
        jesdInfo_ = lab("L=4 M=4", "JESD204B Tx link (JESD_CFG)");
        jesdState_ = lab("Link 0x03", "FPGA Tx link state (JESD_STATUS)");
        S->place(jesdInfo_, 446, TxSchematic::MID - 26, 128, 20);
        S->place(jesdState_, 446, TxSchematic::MID + 2, 128, 20);
        S->place(gate(cap(contract::CAPS_DBG), {txLvl_[0], txLvl_[1]}, "RTL", "DBG power meters (SYS.CAPS.DBG)"), 310, TxSchematic::LY[0] + 60, 100, 18);
        hostLvl_ = lab("", {});
        hostLvl_->hide();
        defr_ = lab("0x86 ok", "Talise deframer A status (JESD_STATUS)");
        S->place(defr_, 633, TxSchematic::MID - 10, 84, 20);
        lo_ = ui::edit("2400.000000", "00000.000000", "RF PLL frequency in MHz, Hz resolution. No GUI range: firmware validates");
        auto *loApply = ui::button("Apply", "LO_RETUNE or SET_LO");
        loLed_ = new ui::Led(ui::Led::Off);
        autoRecal_ = ui::check("Re-cal", true, "LO_RETUNE can re-run LO-dependent calibrations after a change greater than 100 MHz. SET_LO only retunes the PLL.");
        S->place(lo_, 1185, TxSchematic::MID - 16, 100, 24);
        S->place(loApply, 1292, TxSchematic::MID - 16, 70, 24);
        S->place(loLed_, 1355, TxSchematic::MID - 48, 12, 12);
        S->place(autoRecal_, 1185, TxSchematic::MID + 18, 90, 20);
        connect(loApply, &QPushButton::clicked, this, [this] { applyLo(); });
        connect(lo_, &QLineEdit::returnPressed, this, [this] { applyLo(); });
        connect(interp_, qOverload<int>(&QComboBox::activated), this, [this](int i) {
            run(QString("TX.INTERP log2=%1").arg(i), [i](DeviceApi &api) { api.dev().setRateLog2(unsigned(i), api.dev().orxRateLog2()); },
                [this](const QString &e) { showResult(result_, "TX.INTERP", e); });
        });
        connect(fmt_, qOverload<int>(&QComboBox::activated), this, [this](int i) {
            const uint32_t f = i ? KC705_FORMAT_SC12 : KC705_FORMAT_SC16;
            run("TX.FORMAT", [f](DeviceApi &api) { api.dev().transport().write32(KC705_TX_FORMAT, f); },
                [this](const QString &e) { showResult(result_, "TX.FORMAT", e); });
        });
        gate(fw(contract::FW_TX_DDS, contract::op::TX_SRC), {tplSel_[0], tplSel_[1], outOn_[0], outOn_[1], srcSel_[0], srcSel_[1]}, "FW", "TX_SRC (fw_features.TX_DDS)");
        S->place(srcBadge_ = ui::pendingBadge("RTL", "TX.SRC_SEL (SYS.FEATURES bit 11) is not in this bitstream: the DDR module drives both channels together, a single channel cannot be mixed with another source"), 30, TxSchematic::LY[0] + 30, 120, 18);
        gateBadge(rtl(contract::RTL_TX_SRC_SEL), {}, srcBadge_);
        enBadge_ = gate(fw(contract::FW_CHAN_ENABLE, contract::op::TX_ENABLE), {txOn_[0], txOn_[1]}, "FW", "TX_ENABLE (fw_features.CHAN_ENABLE)");
        S->place(enBadge_, 1520, TxSchematic::MID - 9, 100, 18);
        auto *g = new QWidget;
        auto *gl = new QHBoxLayout(g);
        gl->setContentsMargins(0, 0, 0, 0);
        gl->addStretch(1);
        gl->addWidget(S);
        gl->addStretch(1);
        return g;
    }

    QWidget *buildAdvanced()
    {
        auto *g = ui::group("Advanced", "Talise DAC, attenuation and PA alarm settings");
        auto *grid = new QGridLayout(g);
        dacFs_ = ui::combo({"0 dB", "+3 dB"}, "Stage DAC boost for the next initialization");
        auto *stage = ui::button("Stage for next Init", "DAC_FULL_SCALE applies before Talise ARM load");
        attMode_ = ui::combo({"SPI", "GPIO"}, "Attenuation control mode");
        attStep_ = ui::combo({"0.05 dB", "0.1 dB", "0.2 dB", "0.4 dB"}, "Attenuation step");
        auto *atten = ui::button("Set attenuation mode", "TX_ATTEN_MODE");
        paEn_ = ui::toggle("PA alarm measurement", false, "Reads threshold alarms. This silicon does not autonomously attenuate the RF output.");
        paAvg_ = ui::edit("5", "00000", "PA averaging duration code, 0–14");
        paThr_ = ui::edit("0x0B", "0x0000", "Shared Tx1/Tx2 power threshold code, 1–8191");
        auto *paApply = ui::button("Set alarm threshold", "PA_PROT_SET");
        auto *paRead = ui::button("Read PA alarm", "Read the current threshold and alarm flags");
        auto *alarms = ui::ro("—", "Live PA alarm flags in hexadecimal");
        auto *reg = ui::button("→ Registers", "Open the Registers tab (Talise SPI)");
        gridRow(grid, 0, "DAC boost", {dacFs_, stage, gate(fw(contract::FW_DAC_FULL_SCALE), {dacFs_, stage})});
        gridRow(grid, 1, "Attenuation", {attMode_, attStep_, atten, gate(fw(contract::FW_ATTEN_MODE), {attMode_, attStep_, atten})});
        gridRow(grid, 2, "PA monitor", {paEn_, ui::dim("Avg"), paAvg_, ui::dim("Threshold"), paThr_, paApply,
            gate(fw(contract::FW_PA_MEASURE), {paEn_, paAvg_, paThr_, paApply, paRead})});
        gridRow(grid, 3, "PA alarms", {alarms, paRead, reg});
        connect(reg, &QPushButton::clicked, this, [this] { emit requestTab("Registers"); });
        connect(stage, &QPushButton::clicked, this, [this] {
            const uint32_t fs = uint32_t(dacFs_->currentIndex());
            run("Stage DAC boost", [fs](DeviceApi &api) { api.dacFullScale(fs, true); },
                [this](const QString &e) { showResult(result_, "Stage DAC boost for next Init", e); });
        });
        connect(atten, &QPushButton::clicked, this, [this] {
            const uint32_t mode = uint32_t(attMode_->currentIndex()), step = uint32_t(50u << attStep_->currentIndex());
            run("TX_ATTEN_MODE", [mode, step](DeviceApi &api) { api.txAttenMode(mode, step, true); },
                [this, step](const QString &e) {
                    if (e.isEmpty()) stepMdb_ = step;
                    showResult(result_, "TX_ATTEN_MODE", e);
                });
        });
        connect(paApply, &QPushButton::clicked, this, [this] {
            const uint32_t en = paEn_->isChecked();
            bool avgOk = false, thrOk = false;
            const uint32_t avg = paAvg_->text().toUInt(&avgOk, 0), thr = paThr_->text().toUInt(&thrOk, 0);
            if (!avgOk || !thrOk || avg > 14 || thr < 1 || thr > 8191) {
                showResult(result_, "PA threshold", "Average must be 0–14 and threshold must be 1–8191");
                return;
            }
            run("PA_PROT_SET", [=](DeviceApi &api) { api.paProtSet({en, avg, thr, 0, 0}); },
                [this](const QString &e) { showResult(result_, "PA alarm measurement", e); });
        });
        connect(paRead, &QPushButton::clicked, this, [this, alarms] {
            run("PA_PROT_GET", [this, alarms](DeviceApi &api) {
                const auto words = api.paProtGet();
                if (words.size() < 6) throw kc705::Error("Incomplete PA alarm response");
                QMetaObject::invokeMethod(this, [this, alarms, words] {
                    paEn_->setChecked(words[0] != 0);
                    paAvg_->setText(QString::number(words[1]));
                    paThr_->setText(hex32(words[2]));
                    alarms->setFullText(hex32(words[5], 2));
                });
            }, [this](const QString &e) { showResult(result_, "PA alarm readback", e); });
        });
        return g;
    }

    QWidget *buildAttenTable()
    {
        auto *g = ui::group("Attenuation Table (fine adjust)", "Placeholder: whether Talise exposes a loadable Tx attenuation table is to be checked against the API");
        auto *v = new QVBoxLayout(g);
        auto *t = ui::table({"Entry", "Atten (dB)", "Tx1 code", "Tx2 code", "Note"}, 7);
        const char *note[] = {"max output", "", "", "", "", "", "FW max"};
        for (int i = 0; i < 7; i++) {
            ui::setCell(t, i, 0, QString::number(i), {}, true);
            ui::setCell(t, i, 1, QString::number(i * 7.0, 'f', 2), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            ui::setCell(t, i, 2, "—", {}, true);
            ui::setCell(t, i, 3, "—", {}, true);
            ui::setCell(t, i, 4, note[i], QColor("#9aa3ae"));
        }
        ui::fitTableHeight(t);
        auto *badge = ui::roleLabel("layout only", "pending", "Not wired: no Talise API for a Tx atten table is confirmed");
        v->addLayout(hbox({ui::dim("Table"), ui::combo({"default (linear)"}, "Atten table"), badge}));
        v->addWidget(t);
        return g;
    }

    void setAtten(int c, int dir)
    {
        double db = 0;
        if (!parseNum(atten_[c], db)) return;
        if (dir) {
            db += dir * (stepMdb_ / 1000.0);
            atten_[c]->setText(QString::number(db, 'f', 3));
        }
        const int64_t mdb = toMilli(db);
        run(QString("SET_TX_ATTEN Tx%1 %2 mdB").arg(c + 1).arg(mdb), [c, mdb](DeviceApi &api) { api.rpc().setTxAtten(uint32_t(c), uint32_t(mdb)); },
            [this, c](const QString &e) {
                showResult(result_, QString("SET_TX_ATTEN Tx%1").arg(c + 1), e);
                readBack();
            });
    }

    // Source dropdown: External and DDR module are routed here (TX_SRC = DMA, TX.SRC_SEL); the DDS (TPL ch) and the Talise NCO (NCO box)
    // are only claimed, their start / stop buttons are on the Tx Injection page.
    // Source box, TPL ch box and the NCO box show who owns channel c: exactly one of them is "active".
    void syncClaim(int c)
    {
        const int k = TxSource::sel[c];
        srcSel_[c]->setPlaceholderText(k == TxSource::Dds ? "TPL DDS" : "Talise NCO");
        srcSel_[c]->setCurrentIndex(k == TxSource::External ? 0 : k == TxSource::Ddr ? 1 : -1);
        tplSel_[c]->setCurrentIndex(k == TxSource::Dds ? 1 : 0);
        ncoChk_[c]->setChecked(k == TxSource::Nco);
    }

    void applySource(int c, int kind)
    {
        auto &st = TxSource::sel;
        st[c] = kind;
        syncClaim(c);
        const uint32_t ddr = TxSource::mask(TxSource::Ddr);
        const bool perChannel = s_->features().hasRtl(contract::RTL_TX_SRC_SEL);
        QString note;
        if (kind == TxSource::Dds || kind == TxSource::Nco)
            note = "Tx" + QString::number(c + 1) + (kind == TxSource::Dds ? " takes the TPL DDS" : " takes the Talise NCO") + ": set it up and start it on the Tx Injection page";
        else if (kind == TxSource::Ddr && !perChannel)
            note = "This bitstream has no per-channel source (TX.SRC_SEL): the DDR module drives both channels together";
        const bool nco = TxSource::mask(TxSource::Nco) != 0;
        run(QString("Tx%1 source %2").arg(c + 1).arg(kind), [c, kind, ddr, perChannel, nco](DeviceApi &api) {
            if (kind == TxSource::External || kind == TxSource::Ddr) {
                api.txDds(uint32_t(c), 0, 0, 0, 0, false);
                api.txDds(uint32_t(c), 1, 0, 0, 0, false);
                api.txSrc(uint32_t(c), contract::TX_SRC_DMA);
            }
            if (perChannel) api.dev().transport().write32(KC705_TX_SRC_SEL, ddr);
            if (!nco && api.features().hasFw(contract::FW_TX_NCO))
                try { api.txNco(false, 0, 0); } catch (...) {}
        }, [this, note](const QString &e) { showResult(result_, "Tx source", e.isEmpty() ? note : e); });
    }

    void applyTxEnable()
    {
        const uint32_t mask = (txOn_[0]->isChecked() ? 1u : 0u) | (txOn_[1]->isChecked() ? 2u : 0u);
        run(QString("TX_ENABLE mask=%1").arg(mask), [mask](DeviceApi &api) { api.txEnable(mask); },
            [this](const QString &e) { showResult(result_, "TX_ENABLE", e); readBack(); });
    }

    void applyTrack()
    {
        uint32_t want = 0;
        if (lol_[0]->isChecked()) want |= 0x10;
        if (lol_[1]->isChecked()) want |= 0x20;
        if (qec_[0]->isChecked()) want |= 0x40;
        if (qec_[1]->isChecked()) want |= 0x80;
        run("TRACK_CAL_ENABLE (Tx)", [want](DeviceApi &api) {
            const uint32_t cur = api.rpc().trackCalGet();
            api.rpc().trackCalEnable((cur & ~0xF0u) | want);
        }, [this](const QString &e) { showResult(result_, "TRACK_CAL_ENABLE", e); });
    }

    void applyLo()
    {
        uint64_t hz = 0;
        const bool ok = mhzTextToHz(lo_->text().toStdString(), hz);
        ui::setFlag(lo_, "bad", !ok);
        if (!ok) return;
        const bool autoRc = autoRecal_->isChecked();
        run(QString("Tx LO %1 MHz").arg(mhzText(hz)), [hz, autoRc](DeviceApi &api) {
            if (api.features().hasFw(contract::FW_LO_RETUNE) && !api.features().opMissing(contract::op::LO_RETUNE))
                api.loRetune(KC705_LO_RF_PLL, hz, false, autoRc);
            else
                api.rpc().setLo(KC705_LO_RF_PLL, hz); // Legacy firmware: PLL only, no re-cal
        }, [this](const QString &e) { showResult(result_, "Tx LO", e); });
    }

    void readBack()
    {
        s_->postIfIdle("Tx read-back", [this](DeviceApi &api) {
            auto &rpc = api.rpc();
            uint32_t a[2] = {0, 0};
            for (int c = 0; c < 2; c++) a[c] = rpc.getTxAtten(uint32_t(c));
            const uint64_t lo = rpc.getLo(KC705_LO_RF_PLL);
            const auto rg = rpc.ranges();
            ChanEnable ce;
            bool haveCe = false;
            if (api.features().hasFw(contract::FW_CHAN_ENABLE) && !api.features().opMissing(contract::op::CHAN_ENABLE_GET)) {
                try { ce = api.chanEnableGet(); haveCe = true; } catch (...) {}
            }
            std::vector<uint32_t> pd, pw;
            try { pd = api.profileDetail(); } catch (...) {}
            if (api.features().hasFw(contract::FW_TX_POWER) && !api.features().opMissing(contract::op::TX_SAMPLE_POWER)) {
                try {
                    pw = api.txSamplePower();
                    if (!pw.empty() && !pw[0] && api.features().hasFw(contract::FW_PA_MEASURE)) { // measurement off: switch it on, alarms stay out of reach
                        api.paProtSet({1, 8, 8191, 0, 0});
                        pw = api.txSamplePower();
                    }
                } catch (...) { pw.clear(); }
            }
            const uint32_t fmt = api.dev().transport().read32(KC705_TX_FORMAT);
            const unsigned l2 = api.dev().txRateLog2();
            uint32_t orxIn = 0;
            try { orxIn = api.rpc().orxInput().first; } catch (...) {}
            QMetaObject::invokeMethod(this, [=] {
                // ORx2 is an antenna input on this card: the Tx tracking cals need the Tx seen through the ORx and are not run
                for (int c = 0; c < 2; c++) {
                    qec_[c]->setEnabled(orxIn == 0);
                    lol_[c]->setEnabled(orxIn == 0);
                    const QString why = orxIn == 0 ? QString() : "Paused: ORx2 is selected (antenna input, not the Tx loop). The setting is kept and runs again when ORx1 is selected again. ";
                    for (QCheckBox *cb : {qec_[c], lol_[c]}) {
                        if (!cb->property("baseTip").isValid()) cb->setProperty("baseTip", cb->toolTip());
                        cb->setToolTip(why + cb->property("baseTip").toString());
                    }
                }
                for (int c = 0; c < 2; c++) attenRb_[c]->setFullText(QString("%1 dB").arg(a[c] / 1000.0, 0, 'f', 3));
                for (int c = 0; c < 2; c++) // show the real attenuation in the editor until the user types (a blind "Set" must not change it)
                    if (!atten_[c]->hasFocus() && !atten_[c]->isModified()) atten_[c]->setText(QString::number(a[c] / 1000.0, 'f', 3));
                if (rg.txAttenStepMdb) stepMdb_ = rg.txAttenStepMdb;
                if (!lo_->hasFocus()) lo_->setText(mhzText(lo));
                interp_->setCurrentIndex(int(l2));
                if (pd.size() >= 5) {
                    double rate = 491.52, total = 1; // input rate of the only profile (tx491_orx491)
                    for (int k = 0; k < 4; k++) total *= pd[k] ? pd[k] : 1;
                    for (int c = 0; c < 2; c++) {
                        double r = rate;
                        for (int k = 0; k < 4; k++) {
                            r *= pd[k] ? pd[k] : 1;
                            interpStage_[c][k]->setText(QString("↑%1").arg(pd[k]));
                            stageRate_[c][k]->setText(QString::number(r, 'f', 2));
                        }
                        dacRate_[c]->setFullText(QString("%1 MSPS").arg(rate * total, 0, 'f', 2));
                    }
                }
                fmt_->setCurrentIndex(fmt == KC705_FORMAT_SC12 ? 1 : 0);
                if (pw.size() >= 3)
                    for (int c = 0; c < 2; c++) {
                        const uint32_t v = pw[1 + c];
                        dpw_[c]->setFullText(!pw[0] || !v ? "no signal" : QString("%1 dBFS").arg(10.0 * std::log10(v / 32768.0), 0, 'f', 1));
                    }
                for (int c = 0; c < 2; c++) {
                    onRb_[c]->setFullText(haveCe ? ((ce.tx >> c) & 1 ? "enabled" : "disabled") : "— (CHAN_ENABLE)");
                    if (haveCe) {
                        QSignalBlocker b(txOn_[c]);
                        txOn_[c]->setChecked((ce.tx >> c) & 1);
                    }
                }
            });
        });
    }

    void onConnected() override { readBack(); }
    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        ensm_->setFullText(s.st.ready ? "RADIO ON" : "NOT READY");
        loLed_->setState(s.st.loLockedMask & 1 ? ui::Led::Green : ui::Led::Red);
        if (s.jesd.size() >= 3) {
            jesdState_->setFullText(QString("Link %1").arg(hex32(s.jesd[0], 2)));
            const uint32_t d = s.jesd[2];
            QString st = "Not linked";
            if (d & 0x100) st = "Config invalid";
            else if (d & 0x01) st = "Sync error";
            else if (d & 0x70) st = "Framing error";
            else if ((d & 0x04) && (d & 0x80)) st = "Link up";
            defr_->setFullText(st);
            defr_->setToolTip(QString("Talise deframer A status %1 (TALISE_readDeframerStatus)\n"
                                      "bit 7 checksum matched ILAS: %2\nbit 2 user data valid: %3\nbit 1 SYSREF received: %4\n"
                                      "bit 0 sync error: %5\nbits 4-6 framing events (FS / EOMF / EOF): %6\nbit 8 JESD config invalid: %7")
                                  .arg(hex32(d, 2)).arg(d >> 7 & 1).arg(d >> 2 & 1).arg(d >> 1 & 1).arg(d & 1).arg(d >> 4 & 7).arg(d >> 8 & 1));
        }
        if (s.metersValid) {
            auto fmt = [](const char *n, const tcfg::dbg::MeterReading &m) {
                if (!m.valid) return QString("%1 no window yet").arg(n).trimmed();
                if (m.avgDbfs < -150) return QString("%1 no signal").arg(n).trimmed();
                return QString("%1 %2 dBFS").arg(n).arg(m.avgDbfs, 0, 'f', 1).trimmed();
            };
            txLvl_[0]->setFullText(fmt("", s.meters[tcfg::dbg::TX1_JESD]));
            txLvl_[1]->setFullText(fmt("", s.meters[tcfg::dbg::TX2_JESD]));
            for (int c = 0; c < 2; c++) {
                const auto &m = s.meters[c ? tcfg::dbg::TX2_JESD : tcfg::dbg::TX1_JESD];
                if (m.valid) txLvl_[c]->setToolTip(QString("DBG power meter: average %1 dBFS, peak %2 dBFS, %3 clips").arg(m.avgDbfs, 0, 'f', 1).arg(m.peakDbfs, 0, 'f', 1).arg(m.clips));
            }
            hostLvl_->setFullText(fmt("host", s.meters[tcfg::dbg::TX_HOST]));
        }
        if (autoRb_->isChecked() && isVisible()) readBack();
    }
    void saveState(QJsonObject &o) const override
    {
        o["lo_mhz"] = lo_->text();
        o["atten1_db"] = atten_[0]->text();
        o["atten2_db"] = atten_[1]->text();
        o["auto_recal"] = autoRecal_->isChecked();
    }
    void loadState(const QJsonObject &o) override
    {
        if (o.contains("lo_mhz")) lo_->setText(o["lo_mhz"].toString());
        if (o.contains("atten1_db")) atten_[0]->setText(o["atten1_db"].toString());
        if (o.contains("atten2_db")) atten_[1]->setText(o["atten2_db"].toString());
        if (o.contains("auto_recal")) autoRecal_->setChecked(o["auto_recal"].toBool());
    }

private:
    ui::ElideLabel *ensm_, *result_;
    SchLabel *interpStage_[2][4], *stageRate_[2][4], *dpw_[2], *dacRate_[2], *txLvl_[2], *hostLvl_, *jesdInfo_, *jesdState_, *defr_, *attenRb_[2], *onRb_[2];
    TxSchematic *sch_;
    QLabel *powBadge_ = nullptr, *srcBadge_ = nullptr;
    QComboBox *srcSel_[2], *interp_, *fmt_, *tplSel_[2], *dacFs_, *attMode_, *attStep_;
    QLineEdit *atten_[2], *lo_, *paAvg_, *paThr_;
    QCheckBox *outOn_[2], *ncoChk_[2], *txOn_[2], *qec_[2], *lol_[2], *autoRecal_, *autoRb_, *paEn_;
    ui::Led *loLed_;
    QLabel *enBadge_;
    uint32_t stepMdb_ = 50;
};

} // namespace

Page *makeTxPage(Session *s) { return new TxPage(s); }
