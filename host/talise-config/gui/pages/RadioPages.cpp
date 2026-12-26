// SPDX-License-Identifier: MIT
// ORx tab (design.md §3.4, mockup 05_orx) and Rx tab (§3.2, mockup 02_rx: ADRV9009 preview, every control
// really calls the Rx RPC group 0x0090-0x0098; on the ADRV9008-2 the firmware / Talise API answers with an error, shown).
#include <QCheckBox>
#include <QMessageBox>
#include <QGraphicsOpacityEffect>
#include <QStandardItemModel>
#include <QComboBox>
#include <QGridLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QVBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <cmath>

#include "../FlowDiagram.hpp"
#include "../Page.hpp"
#include "../Pages.hpp"
#include "Common.hpp"

using namespace tcfg;

namespace {

// Datasheet-style schematic of the ORx path, same style as the Tx page: Host FPGA on the left, Transceiver Talise on
// the right, signal flowing from the ORx input (right) to the sink (left). Static drawing; the real controls are
// child widgets at fixed design coordinates (the figure has a fixed size).
class OrxLabel : public QLabel {
public:
    OrxLabel(const QString &sample, const QString &tip) : QLabel(sample)
    {
        setToolTip(tip);
        setMinimumWidth(0);
    }
    void setFullText(const QString &s) { setText(s); }
};

class OrxSchematic : public QWidget {
public:
    static constexpr int LY = 300;   // signal line
    OrxSchematic()
    {
        setObjectName("sch");
        setFixedSize(1620, 430);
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
        const QPen line(wire, 1.4);
        const int y = LY;
        auto part = [&](int x0, int x1, const QString &title, const QColor &c) {
            p.setPen(QPen(c, 1, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(x0, 30, x1 - x0, 380), 6, 6);
            p.setPen(QColor("#9aa3ae"));
            p.setFont(bold);
            p.drawText(QRectF(x0 + 10, 36, x1 - x0 - 20, 22), Qt::AlignLeft | Qt::AlignVCenter, title);
        };
        part(10, 598, "Host FPGA", QColor("#3d7a5a"));
        part(612, 1610, "Transceiver Talise", QColor("#4a6fa5"));
        auto box = [&](int x, int yy, int w, int h, const QString &title, const Pal &c) {
            p.setPen(QPen(c.border, 1));
            p.setBrush(c.bg);
            p.drawRoundedRect(QRectF(x + 0.5, yy + 0.5, w - 1, h - 1), 4, 4);
            p.setFont(bold);
            p.setPen(c.title);
            p.drawText(QRectF(x, yy + 4, w, 20), Qt::AlignCenter, title);
        };
        auto arrow = [&](double x0, double y0, double x1, double y1) {
            p.setPen(line);
            p.setBrush(wire);
            p.drawLine(QPointF(x0, y0), QPointF(x1, y1));
            const double a = std::atan2(y1 - y0, x1 - x0), L = 8;
            p.drawPolygon(QPolygonF({QPointF(x1, y1), QPointF(x1 - L * std::cos(a - 0.4), y1 - L * std::sin(a - 0.4)),
                                     QPointF(x1 - L * std::cos(a + 0.4), y1 - L * std::sin(a + 0.4))}));
        };
        // Host FPGA, right to left
        box(20, y - 62, 140, 120, "Sink · C2H / Burst", src);
        box(190, y - 45, 90, 90, "ORX.DECIM", fpga);
        box(295, y - 45, 120, 90, "ORX.SRC", fpga);
        box(440, y - 65, 140, 130, "JESD204B Rx", fpga);
        arrow(190, y, 160, y);
        arrow(295, y, 280, y);
        arrow(440, y, 415, y);
        arrow(625, y, 580, y);
        // Talise: Framer B, QEC, DC offset, ADC, mixer, gain, antenna
        box(625, y - 65, 100, 130, "Framer B", tal);
        arrow(850, y, 725, y);
        box(850, y - 42, 110, 84, "QEC trk", tal);
        arrow(985, y, 960, y);
        box(985, y - 42, 119, 84, "DC Offset", tal);
        arrow(1145, y, 1104, y);
        // ADC: pointed analog side on the right, flat digital side on the left
        arrow(1250, y, 1212, y);
        p.setPen(QPen(tal.border, 1.2));
        p.setBrush(tal.bg);
        p.drawPolygon(QPolygonF({QPointF(1145, y - 38), QPointF(1186, y - 38), QPointF(1212, y), QPointF(1186, y + 38), QPointF(1145, y + 38)}));
        p.setFont(bold);
        p.setPen(tal.title);
        p.drawText(QRectF(1145, y - 12, 54, 24), Qt::AlignCenter, "ADC");
        // mixer
        arrow(1330, y, 1290, y);
        p.setPen(QPen(QColor("#7b8aa0"), 1.2));
        p.setBrush(tal.bg);
        p.drawEllipse(QPointF(1270, y), 20, 20);
        p.setPen(QPen(QColor("#d7dae0"), 1.5));
        p.drawLine(QPointF(1270 - 13, y - 13), QPointF(1270 + 13, y + 13));
        p.drawLine(QPointF(1270 + 13, y - 13), QPointF(1270 - 13, y + 13));
        // gain: variable attenuator
        p.setPen(QPen(tal.border, 1.2));
        p.setBrush(tal.bg);
        p.drawRect(1330, y - 11, 56, 22);
        arrow(1336, y + 20, 1380, y - 20);
        p.setFont(bold);
        p.setPen(tal.title);
        p.drawText(QRectF(1320, y - 40, 76, 16), Qt::AlignCenter, "TIA · Atten");
        // antenna: input feed with a forked head
        arrow(1540, y, 1386, y);
        p.setPen(line);
        p.setBrush(Qt::NoBrush);
        p.drawLine(1540, y, 1540, y - 34);
        p.drawLine(1540, y - 34, 1522, y - 58);
        p.drawLine(1540, y - 34, 1558, y - 58);
        p.drawLine(1540, y - 34, 1540, y - 58);
        p.setFont(bold);
        p.setPen(QColor("#c8f0d8"));
        p.drawText(QRectF(1440, y - 62, 80, 18), Qt::AlignRight | Qt::AlignVCenter, "ORx IN");
        // level meters: boxes above the line, dashed tap down to it
        box(440, 80, 150, 90, "Level · ORx JESD", fpga);
        box(20, 80, 250, 90, "Level · host (after DECIM)", fpga);
        p.setPen(QPen(QColor("#2f7a54"), 1.6, Qt::DashLine));
        p.drawLine(515, 170, 515, y - 65);
        p.drawLine(175, 170, 175, y);
        // Talise digital domain: baseband detector after HB2, tapped between DC Offset and QEC
        box(850, 80, 250, 90, "Level · Talise HB2 (digital)", tal);
        p.setPen(QPen(QColor("#4a6fa5"), 1.6, Qt::DashLine));
        p.drawLine(975, 170, 975, y);
        // LO
        box(1175, 45, 270, 150, "ORx LO", lo);
        QPen dashed(QColor("#c77dff"), 1.8, Qt::DashLine);
        p.setPen(dashed);
        p.drawLine(1270, 195, 1270, y - 26);
        p.setBrush(QColor("#c77dff"));
        p.setPen(Qt::NoPen);
        p.drawPolygon(QPolygonF({QPointF(1270, y - 21), QPointF(1265, y - 31), QPointF(1275, y - 31)}));
    }
};
constexpr int OrxSchematic::LY;

// Rx side of the Receive page (ADRV9009-style Rx1/Rx2 chains, Framer A), same look as OrxSchematic. On the ADRV9008-2 there is no Rx
// in the chip: the host side still works with a digital source (ORX.SRC <> JESD).
class RxSchematic : public QWidget {
public:
    static constexpr int Y1 = 150, Y2 = 270, MID = 210;
    RxSchematic()
    {
        setObjectName("sch");
        setFixedSize(1620, 360);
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
        const QColor wire("#8a93a0");
        QFont bold = font();
        bold.setBold(true);
        const QPen line(wire, 1.4);
        auto part = [&](int x0, int x1, const QString &title, const QColor &c) {
            p.setPen(QPen(c, 1, Qt::DashLine));
            p.setBrush(Qt::NoBrush);
            p.drawRoundedRect(QRectF(x0, 10, x1 - x0, 340), 6, 6);
            p.setPen(QColor("#9aa3ae"));
            p.setFont(bold);
            p.drawText(QRectF(x0 + 10, 14, x1 - x0 - 20, 22), Qt::AlignLeft | Qt::AlignVCenter, title);
        };
        part(10, 598, "Host FPGA", QColor("#3d7a5a"));
        part(612, 1610, "Transceiver Talise (Rx)", QColor("#4a6fa5"));
        auto box = [&](int x, int yy, int w, int h, const QString &title, const Pal &c) {
            p.setPen(QPen(c.border, 1));
            p.setBrush(c.bg);
            p.drawRoundedRect(QRectF(x + 0.5, yy + 0.5, w - 1, h - 1), 4, 4);
            p.setFont(bold);
            p.setPen(c.title);
            p.drawText(QRectF(x, yy + 4, w, 20), Qt::AlignCenter, title);
        };
        auto arrow = [&](double x0, double y0, double x1, double y1) {
            p.setPen(line);
            p.setBrush(wire);
            p.drawLine(QPointF(x0, y0), QPointF(x1, y1));
            const double a = std::atan2(y1 - y0, x1 - x0), L = 8;
            p.drawPolygon(QPolygonF({QPointF(x1, y1), QPointF(x1 - L * std::cos(a - 0.4), y1 - L * std::sin(a - 0.4)),
                                     QPointF(x1 - L * std::cos(a + 0.4), y1 - L * std::sin(a + 0.4))}));
        };
        // Host FPGA: Rx link, slot select, hand-over to the shared ORx sink
        box(20, MID - 50, 250, 100, "to ORX.SRC · DECIM · Sink", src);
        box(295, MID - 45, 120, 90, "ORX.MODE", fpga);
        box(440, Y1 - 60, 140, Y2 - Y1 + 120, "JESD204B Rx (A)", fpga);
        arrow(295, MID, 270, MID);
        arrow(440, MID, 415, MID);
        arrow(625, MID, 580, MID);
        box(20, 50, 125, 80, "Level · Rx1 JESD", fpga);
        box(155, 50, 125, 80, "Level · Rx2 JESD", fpga);
        // Talise: Framer A takes both Rx chains
        box(625, Y1 - 60, 100, Y2 - Y1 + 120, "Framer A", tal);
        for (int y : {Y1, Y2}) {
            arrow(800, y, 725, y);
            box(800, y - 42, 85, 84, "DC", tal);
            arrow(900, y, 885, y);
            box(900, y - 42, 100, 84, "QEC", tal);
            arrow(1015, y, 1000, y);
            box(1015, y - 42, 100, 84, "DEC / PFIR", tal);
            arrow(1145, y, 1115, y);
            arrow(1250, y, 1212, y);
            p.setPen(QPen(tal.border, 1.2));
            p.setBrush(tal.bg);
            p.drawPolygon(QPolygonF({QPointF(1145, y - 38), QPointF(1186, y - 38), QPointF(1212, y), QPointF(1186, y + 38), QPointF(1145, y + 38)}));
            p.setFont(bold);
            p.setPen(tal.title);
            p.drawText(QRectF(1145, y - 12, 54, 24), Qt::AlignCenter, "ADC");
            arrow(1330, y, 1290, y);
            p.setPen(QPen(QColor("#7b8aa0"), 1.2));
            p.setBrush(tal.bg);
            p.drawEllipse(QPointF(1270, y), 20, 20);
            p.setPen(QPen(QColor("#d7dae0"), 1.5));
            p.drawLine(QPointF(1270 - 13, y - 13), QPointF(1270 + 13, y + 13));
            p.drawLine(QPointF(1270 + 13, y - 13), QPointF(1270 - 13, y + 13));
            p.setPen(QPen(tal.border, 1.2));
            p.setBrush(tal.bg);
            p.drawRect(1330, y - 11, 56, 22);
            arrow(1336, y + 20, 1380, y - 20);
            p.setFont(bold);
            p.setPen(tal.title);
            p.drawText(QRectF(1320, y - 40, 76, 16), Qt::AlignCenter, "TIA · Atten");
            arrow(1540, y, 1386, y);
            p.setPen(line);
            p.setBrush(Qt::NoBrush);
            p.drawLine(1540, y, 1540, y - 30);
            p.drawLine(1540, y - 30, 1524, y - 52);
            p.drawLine(1540, y - 30, 1556, y - 52);
            p.drawLine(1540, y - 30, 1540, y - 52);
            p.setFont(bold);
            p.setPen(QColor("#c8f0d8"));
            p.drawText(QRectF(1440, y - 58, 80, 18), Qt::AlignRight | Qt::AlignVCenter, y == Y1 ? "Rx1 IN" : "Rx2 IN");
        }
    }
};
constexpr int RxSchematic::Y1;
constexpr int RxSchematic::Y2;
constexpr int RxSchematic::MID;

class OrxPage : public Page {
public:
    explicit OrxPage(Session *s) : Page(s, "Receive")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *head = new QHBoxLayout;
        head->addWidget(ui::roleLabel("Receive chain", "new"));
        head->addWidget(ui::dim("ORx (observation) or Rx1/Rx2 · one at a time · runtime"));
        head->addSpacing(16);
        mode_ = ui::ro("—", "Which receive path the host sees (ORX.MODE) and the rates of the active mode");
        head->addWidget(mode_, 1);
        auto *rb = ui::button("Read from device", "ORX_INPUT, GET_ORX_GAIN, GET_LO (RF/AUX), ORX_LO_SRC_GET, ORX.SRC / DECIM");
        head->addWidget(rb);
        v->addLayout(head);
        sch_ = new OrxSchematic;
        auto *S = sch_;
        const int y = OrxSchematic::LY;
        auto lab = [&](const QString &sample, const QString &tip) { auto *l = new OrxLabel(sample, tip); l->setParent(S); return l; };
        // ORx input: select, switch read-back, enable
        input_ = ui::combo({"ORx1", "ORx2"}, "ORX_SELECT: input path. With ORx BW > 200 MHz the firmware re-runs steps 2–8");
        auto *inApply = ui::button("Select", "ORX_SELECT (job; may re-run steps 2–8)");
        inRb_ = lab("re-runs 2–8", "ORX_INPUT read-back: input, switch without re-init");
        S->place(input_, 1440, y + 26, 74, 24);
        S->place(inApply, 1518, y + 26, 62, 24);
        S->place(inRb_, 1440, y + 54, 160, 18);
        orxOn_ = ui::toggle("ORx ON", true, "ORX_ENABLE runtime (setRxTxEnable). Turning ORx on turns Rx off first; with both off, Tx tracking calibrations can run");
        orxOn_->setObjectName("orxOnSwitch");
        S->place(orxOn_, 1440, y + 80, 90, 22);
        S->place(gate(fw(contract::FW_CHAN_ENABLE, contract::op::ORX_ENABLE), {orxOn_}, "FW", "ORX_ENABLE (fw_features.CHAN_ENABLE)"), 1440, y + 104, 110, 18);
        // gain
        gainIdx_ = ui::edit("255", "00000", "SET_ORX_GAIN index. No GUI clamp (GET_RANGES orx_index shown on Init)");
        auto *gApply = ui::button("Set", "SET_ORX_GAIN");
        gainRb_ = lab("idx 255 · 0.00 dB", "GET_ORX_GAIN read-back");
        S->place(gainIdx_, 1300, y + 26, 56, 24);
        S->place(gApply, 1360, y + 26, 48, 24);
        S->place(gainRb_, 1300, y + 54, 130, 18);
        // ADC (rate comes from the profile)
        auto *adcRate = lab("profile rate", "ADC rate: set by the profile (read-only)");
        adcRate->setAlignment(Qt::AlignCenter);
        S->place(adcRate, 1125, y + 46, 104, 18);
        // DC offset
        dcM_ = ui::edit("6", "000", "DC_OFFSET_SET mshift (kc705_radio_talise_set_dc_offset)");
        auto *dcApply = ui::button("Set", "DC_OFFSET_SET");
        dcBadge_ = gate(fw(contract::FW_DC_OFFSET, contract::op::DC_OFFSET_SET), {dcM_, dcApply}, "FW", "DC_OFFSET_SET (fw_features.TALISE_ADV)");
        S->place(ui::dim("M"), 992, y - 12, 14, 20);
        S->place(dcM_, 1008, y - 14, 40, 24);
        S->place(dcApply, 1052, y - 14, 46, 24);
        S->place(dcBadge_, 995, y + 18, 100, 18);
        // QEC tracking
        qec_[0] = ui::check("ORx1", true, "TRACK_CAL_ENABLE ORX1_QEC");
        qec_[1] = ui::check("ORx2", true, "TRACK_CAL_ENABLE ORX2_QEC");
        S->place(qec_[0], 866, y - 14, 90, 20);
        S->place(qec_[1], 866, y + 8, 90, 20);
        // Framer B
        framer_ = lab("0x00", "Talise framer B status (JESD_STATUS)");
        framerTest_ = ui::combo({"off", "PRBS7", "PRBS15", "PRBS31", "ramp"}, "Framer B test data replaces live ORx samples. Select off to restore normal ORx.");
        framer_->setAlignment(Qt::AlignCenter);
        S->place(framer_, 633, y - 36, 84, 20);
        S->place(framerTest_, 633, y - 8, 84, 24);
        S->place(gate(fw(contract::FW_FRAMER_TEST, contract::op::FRAMER_TEST), {framerTest_}, "FW", "FRAMER_TEST"), 625, y + 70, 110, 18);
        // Host FPGA: JESD Rx, level meters, ORX.SRC, ORX.DECIM, sink
        jrx_ = lab("DATA", "FPGA Rx link state (JESD_STATUS)");
        jrx_->setAlignment(Qt::AlignCenter);
        S->place(jrx_, 446, y - 10, 128, 20);
        level_ = lab("— dBFS avg\n— pk", "DBG power meter 0 (ORX_JESD, ORx samples at the JESD receiver): mean power and peak over one window, in dBFS. A full-scale sine reads 0 dBFS");
        level_->setWordWrap(true);
        S->place(level_, 446, 104, 140, 40);
        levelHost_ = lab("— dBFS avg\n— pk", "DBG power meter 1 (ORX_HOST): ORx words after ORX.DECIM, what the host receives");
        levelHost_->setWordWrap(true);
        S->place(levelHost_, 28, 104, 236, 40);
        S->place(gate(cap(contract::CAPS_DBG), {level_, levelHost_}, "RTL", "DBG block power meter (SYS.CAPS DBG)"), 446, 150, 120, 18);
        src_ = ui::combo({"JESD ORx", "ramp", "Tx loopback", "DDR3 readback"}, "ORX.SRC SEL (regmap.yaml:212-218)");
        S->place(src_, 303, y - 8, 104, 24);
        decim_ = ui::combo({"÷1", "÷2", "÷4", "÷8"}, "ORX.DECIM LOG2 (host rate = device rate / 2^n)");
        S->place(decim_, 198, y - 8, 74, 24);
        sinkSt_ = lab("FIFO 0\nOVF 0\nlost 0", "ORX.FIFO_LEVEL (bytes in the ORx payload buffer) / OVERFLOWS / LOST_SAMPS. Buffer: 128 MiB DDR3 ring on a FEATURES.DDR_RING image, 512 KiB BRAM FIFO before");
        S->place(sinkSt_, 30, y - 30, 124, 70);
        anaDet_ = lab("— dBFS\nno overload flag", "Talise baseband power detector after HB2 (registers 0x745/0x746, latched by a write, 0.25 dB steps) with the overload flags (0x682/0x685). Digital domain, dBFS");
        anaDet_->setWordWrap(true);
        S->place(anaDet_, 858, 104, 236, 40);
        // LO
        loSrc_ = ui::combo({"RF PLL", "AUX PLL"}, "RF PLL is shared with the Tx LO. ORX_LO_SRC_SET switches the active ORx LO without reinitializing JESD");
        auto *loApply = ui::button("Set src", "ORX_LO_SRC_SET");
        aux_ = ui::edit("2450.000000", "00000.000000", "AUX LO in MHz, Hz resolution: SET_LO(AUX_LO). No GUI range (firmware validates; AUX only changes with radio off)");
        auto *auxApply = ui::button("Set AUX", "SET_LO which=AUX_LO");
        S->place(loSrc_, 1185, 78, 120, 24);
        S->place(loApply, 1312, 78, 70, 24);
        S->place(gate(fw(contract::FW_ORX_LO_SRC, contract::op::ORX_LO_SRC_SET), {loSrc_, loApply}, "FW", "ORX_LO_SRC_SET (fw_features.ORX_LO_SRC)"), 1185, 174, 110, 18);
        S->place(ui::dim("AUX"), 1185, 112, 30, 20);
        S->place(aux_, 1218, 110, 100, 24);
        S->place(ui::dim("MHz"), 1322, 112, 30, 20);
        S->place(auxApply, 1356, 110, 76, 24);
        loRb_ = lab("src RF PLL · 2400.000000 MHz", "ORX_LO_SRC_GET / GET_LO read-back");
        S->place(loRb_, 1185, 150, 255, 20);
        auto *g = new QWidget;
        auto *gl = new QHBoxLayout(g);
        gl->setContentsMargins(0, 0, 0, 0);
        gl->addStretch(1);
        gl->addWidget(S);
        gl->addStretch(1);
        v->addWidget(g);
        buildRx(v);
        result_ = ui::ro("—", "Last action result");
        auto *win = ui::button("ORx-off window…", "TRACK_CAL_RUN_WINDOW: pause ORx so Tx tracking cals can run");
        winMs_ = ui::edit("200", "000000", "Window length in ms");
        v->addLayout(hbox({win, winMs_, ui::dim("ms")}, true));
        v->addWidget(result_);
        v->addStretch(1);

        connect(rb, &QPushButton::clicked, this, [this] { readBack(); });
        connect(inApply, &QPushButton::clicked, this, [this] {
            const uint32_t i = uint32_t(input_->currentIndex());
            if (QMessageBox::question(this, "ORX_SELECT",
                    QString("Select ORx%1?\n\nA running ORx/Rx stream is stopped first and restarted afterwards (data before and after the switch are not continuous).\n"
                            "If this profile fixes the ORx input at init (ORx BW above 200 MHz, e.g. the 491.52 MSPS profile), the radio is re-initialised: RF and JESD drop for several seconds and the calibrations run again.").arg(i + 1)) != QMessageBox::Yes)
                return;
            run(QString("ORX_SELECT %1").arg(i), [this, i](DeviceApi &api) { const std::string n = api.selectOrxInput(i, 180.0); QMetaObject::invokeMethod(this, [this, n] { result_->setText(QString::fromStdString(n)); }); },
                [this](const QString &e) { done("ORX_SELECT", e); });
        });
        auto setGain = [this] {
            bool ok = false;
            const uint32_t idx = gainIdx_->text().trimmed().toUInt(&ok, 0);
            ui::setFlag(gainIdx_, "bad", !ok);
            if (!ok) return;
            run(QString("SET_ORX_GAIN %1").arg(idx), [idx](DeviceApi &api) { api.rpc().setOrxGainIndex(0, idx); }, [this](const QString &e) { done("SET_ORX_GAIN", e); });
        };
        connect(gApply, &QPushButton::clicked, this, setGain);
        connect(gainIdx_, &QLineEdit::returnPressed, this, setGain);
        connect(dcApply, &QPushButton::clicked, this, [this] {
            const uint32_t m = dcM_->text().toUInt(nullptr, 0);
            run("DC_OFFSET_SET", [m](DeviceApi &api) { api.dcOffsetSet(0, m); }, [this](const QString &e) { done("DC_OFFSET_SET", e); });
        });
        for (int c = 0; c < 2; c++)
            connect(qec_[c], &QCheckBox::toggled, this, [this](bool) {
                const uint32_t want = (qec_[0]->isChecked() ? 0x04u : 0u) | (qec_[1]->isChecked() ? 0x08u : 0u);
                run("TRACK_CAL_ENABLE (ORx)", [want](DeviceApi &api) {
                    const uint32_t cur = api.rpc().trackCalGet();
                    api.rpc().trackCalEnable((cur & ~0x0Cu) | want);
                }, [this](const QString &e) { done("TRACK_CAL_ENABLE", e); });
            });
        connect(framerTest_, qOverload<int>(&QComboBox::activated), this, [this](int i) {
            run("FRAMER_TEST", [i](DeviceApi &api) { api.framerTest(uint32_t(i), i != 0); }, [this](const QString &e) { done("FRAMER_TEST", e); });
        });
        connect(src_, qOverload<int>(&QComboBox::activated), this, [this](int i) {
            run("ORX.SRC", [i](DeviceApi &api) { api.dev().transport().write32(KC705_ORX_SRC, uint32_t(i)); }, [this](const QString &e) { done("ORX.SRC", e); });
        });
        connect(decim_, qOverload<int>(&QComboBox::activated), this, [this](int i) {
            run("ORX.DECIM", [i](DeviceApi &api) { api.dev().setRateLog2(api.dev().txRateLog2(), unsigned(i)); }, [this](const QString &e) { done("ORX.DECIM", e); });
        });
        connect(loApply, &QPushButton::clicked, this, [this] {
            const uint32_t src = loSrc_->currentIndex() ? KC705_LO_AUX_LO : KC705_LO_RF_PLL;
            run("ORX_LO_SRC_SET", [src](DeviceApi &api) { api.orxLoSrcSet(src); }, [this](const QString &e) { done("ORX_LO_SRC_SET", e); });
        });
        connect(auxApply, &QPushButton::clicked, this, [this] {
            uint64_t hz = 0;
            const bool ok = mhzTextToHz(aux_->text().toStdString(), hz);
            ui::setFlag(aux_, "bad", !ok);
            if (!ok) return;
            run(QString("SET_LO AUX %1 MHz").arg(mhzText(hz)), [hz](DeviceApi &api) { api.rpc().setLo(KC705_LO_AUX_LO, hz); }, [this](const QString &e) { done("SET_LO AUX", e); });
        });
        connect(orxOn_, &QCheckBox::toggled, this, [this](bool on) { switchPath(on, false, "ORx"); });
        connect(win, &QPushButton::clicked, this, [this] {
            const uint32_t ms = winMs_->text().toUInt(nullptr, 0);
            run(QString("TRACK_CAL_RUN_WINDOW %1 ms").arg(ms), [ms](DeviceApi &api) { api.callJob(KC705_OP_TRACK_CAL_RUN_WINDOW, {ms}, 30.0); }, [this](const QString &e) { done("ORx-off window", e); });
        });
    }

    void done(const QString &what, const QString &e)
    {
        showResult(result_, what, e);
        readBack();
    }

    void readBack()
    {
        s_->postIfIdle("ORx read-back", [this](DeviceApi &api) {
            auto &rpc = api.rpc();
            const auto in = rpc.orxInput();
            const auto g = rpc.getOrxGain(0);
            const uint64_t rf = rpc.getLo(KC705_LO_RF_PLL);
            uint64_t aux = 0;
            try { aux = rpc.getLo(KC705_LO_AUX_LO); } catch (...) {}
            int src = -1;
            if (api.features().hasFw(contract::FW_ORX_LO_SRC) && !api.features().opMissing(contract::op::ORX_LO_SRC_GET)) {
                try { src = int(api.orxLoSrcGet().first); } catch (...) {}
            }
            auto &t = api.dev().transport();
            const uint32_t osrc = t.read32(KC705_ORX_SRC), lvl = t.read32(KC705_ORX_FIFO_LEVEL), ovf = t.read32(KC705_ORX_OVERFLOWS),
                           lost = t.read32(KC705_ORX_LOST_SAMPS);
            const bool ring = api.features().hasRtl(contract::RTL_DDR_RING); // T9: ORx payload buffer is a 128 MiB DDR3 ring
            const unsigned l2 = api.dev().orxRateLog2();
            const uint32_t track = rpc.trackCalGet();
            const ReceiveState rs = api.receiveState();
            const int regIn = api.features().hasRtl(contract::RTL_HDR_V2) ? int(t.read32(KC705_ORX_INPUT) & 0xF) : -1; // header v2 orx_input
            bool orxOn = true;
            try { orxOn = api.chanEnableGet().orx != 0; } catch (...) {}
            // Talise baseband detector (register names/addresses only; see docs/handover/talise-config-gui.md)
            QString ana;
            try {
                api.spiWrite(0, 0x745, 1); // latch
                api.spiWrite(0, 0x746, 1);
                api.spiWrite(0, 0x687, 0);
                const auto p1 = api.spiRead(0, 0x745, 1), p2 = api.spiRead(0, 0x746, 1);
                const auto ov1 = api.spiRead(0, 0x682, 1), ov2 = api.spiRead(0, 0x685, 1);
                if (p1.size() && p2.size() && ov1.size() && ov2.size()) {
                    const unsigned o = ov1[0] | (ov2[0] << 8);
                    QStringList fl;
                    if (ov1[0] & 0x40) fl << "APD hi";
                    if (ov1[0] & 0x20) fl << "APD lo";
                    if (ov1[0] & 0x18) fl << "ADC ovr";
                    if (ov2[0] & 0x01) fl << "dig sat";
                    Q_UNUSED(o);
                    ana = QString("%1 dBFS%2\n%3").arg(-p1[0] / 4.0, 0, 'f', 2).arg(p2[0] ? QString(" · ORx2 %1").arg(-p2[0] / 4.0, 0, 'f', 2) : QString()).arg(fl.isEmpty() ? QString("no overload flag") : fl.join(" · "));
                }
            } catch (...) { ana = "analog det n/a"; }
            QMetaObject::invokeMethod(this, [=] {
                regIn_ = regIn;
                chipIn_ = int(in.first);
                applyState(rs, orxOn, l2);
                input_->setCurrentIndex(int(in.first) & 1);
                inRb_->setFullText(in.second ? "switch w/o re-init" : "re-runs 2–8");
                gainRb_->setFullText(QString("idx %1 · %2 dB").arg(g.first).arg(g.second / 1000.0, 0, 'f', 2));
                if (!gainIdx_->hasFocus()) gainIdx_->setText(QString::number(g.first));
                if (aux && !aux_->hasFocus()) aux_->setText(mhzText(aux));
                const bool useAux = src == int(KC705_LO_AUX_LO);
                loRb_->setFullText(src < 0 ? QString("RF %1 · AUX %2 MHz").arg(mhzText(rf), aux ? mhzText(aux) : "—")
                                           : QString("src %1 · %2 MHz").arg(useAux ? "AUX" : "RF PLL", mhzText(useAux ? aux : rf)));
                src_->setCurrentIndex(int(osrc & 3));
                decim_->setCurrentIndex(int(l2));
                const double capB = ring ? 128.0 * 1048576 : 512.0 * 1024;
                const bool mib = capB >= 1048576;
                const double unit = mib ? 1048576.0 : 1024.0;
                const auto num = [unit](double b) { return QString::number(b / unit, 'f', b / unit >= 100 ? 0 : 1); };
                sinkSt_->setFullText(QString("FIFO %1 / %2 %3\nOVF %4\nlost %5").arg(num(lvl), num(capB), mib ? "MiB" : "KiB").arg(ovf).arg(lost));
                if (!ana.isEmpty()) anaDet_->setFullText(ana);
                QSignalBlocker b0(qec_[0]), b1(qec_[1]);
                qec_[0]->setChecked(track & 0x04);
                qec_[1]->setChecked(track & 0x08);
                QSignalBlocker r0(rxQec_[0]), r1(rxQec_[1]);
                rxQec_[0]->setChecked(track & 0x01);
                rxQec_[1]->setChecked(track & 0x02);
            });
        });
    }

    // ---- Rx side (T22) ---------------------------------------------------------------------------------------------
    void buildRx(QVBoxLayout *v)
    {
        rxSch_ = new RxSchematic;
        auto *S = rxSch_;
        auto lab = [&](const QString &sample, const QString &tip) { auto *l = new OrxLabel(sample, tip); l->setParent(S); return l; };
        rxOn_ = ui::toggle("Rx ON", false, "Rx1 + Rx2 on (TALISE_setRxTxEnable + ORX.MODE = 1, two slots). Turning Rx on turns ORx off first; with both off, Tx tracking calibrations can run. "
                                           "The ADRV9008-2 has no Rx: the chip refuses, the host path still switches and shows data from a digital source (ORX.SRC <> JESD)");
        rxOn_->setObjectName("rxOnSwitch");
        S->place(rxOn_, 1440, 40, 90, 22);
        S->place(gate(fw(contract::FW_RX_API, contract::op::RX_ENABLE), {}, "FW", "RX_ENABLE (fw_features.RX_API): the chip side of Rx on. The ADRV9008-2 profile has no Rx, so the host path switches alone"), 1440, 66, 120, 18);
        const int ys[2] = {RxSchematic::Y1, RxSchematic::Y2};
        for (int c = 0; c < 2; c++) {
            const int y = ys[c];
            const QString n = QString::number(c + 1);
            rxGain_[c] = ui::edit("255", "00000", "SET_RX_GAIN index (TALISE_setRxManualGain). No GUI clamp");
            auto *gA = ui::button("Set", "SET_RX_GAIN");
            rxGainRb_[c] = lab("idx — · — dB", "GET_RX_GAIN read-back");
            S->place(rxGain_[c], 1300, y + 26, 56, 24);
            S->place(gA, 1360, y + 26, 48, 24);
            S->place(rxGainRb_[c], 1300, y + 54, 130, 18);
            auto *adcRate = lab("profile rate", "ADC rate: set by the profile (read-only)");
            adcRate->setAlignment(Qt::AlignCenter);
            S->place(adcRate, 1125, y + 46, 104, 18);
            rxPwr_[c] = lab("— dBFS", "RX_DEC_POWER (TALISE_getRxDecPower): power after decimation, digital");
            rxPwr_[c]->setAlignment(Qt::AlignCenter);
            auto *pA = ui::button("Power", "RX_DEC_POWER");
            S->place(pA, 1030, y - 14, 70, 24);
            S->place(rxPwr_[c], 1020, y + 16, 90, 18);
            rxQec_[c] = ui::check("trk", true, "TRACK_CAL_ENABLE Rx" + n + " QEC");
            rxHd2_[c] = ui::check("HD2", false, "RX_HD2_CFG (TALISE_setRxHd2Config)");
            S->place(rxQec_[c], 918, y - 14, 70, 20);
            S->place(rxHd2_[c], 918, y + 8, 70, 20);
            rxDig_[c] = ui::check("Dig", true, "RX_DIG_DC (TALISE_setDigDcOffsetEn)");
            S->place(rxDig_[c], 812, y - 6, 70, 20);
            rxLevel_[c] = lab("—", "DBG power meter (Rx" + n + " at the JESD receiver)");
            rxLevel_[c]->setWordWrap(true);
            S->place(rxLevel_[c], 28 + 135 * c, 80, 112, 44);
            connect(gA, &QPushButton::clicked, this, [this, c] {
                const uint32_t idx = rxGain_[c]->text().toUInt(nullptr, 0);
                run("SET_RX_GAIN", [this, c, idx](DeviceApi &api) {
                    api.setRxGain(uint32_t(c), idx);
                    const auto g = api.getRxGain(uint32_t(c));
                    QMetaObject::invokeMethod(this, [this, c, g] { rxGainRb_[c]->setFullText(QString("idx %1 · %2 dB").arg(g.first).arg(g.second / 1000.0)); });
                }, [this](const QString &e) { showResult(result_, "SET_RX_GAIN", e); });
            });
            connect(pA, &QPushButton::clicked, this, [this, c] {
                run("RX_DEC_POWER", [this, c](DeviceApi &api) {
                    const int32_t p = api.rxDecPowerMdbfs(uint32_t(c));
                    QMetaObject::invokeMethod(this, [this, c, p] { rxPwr_[c]->setFullText(QString("%1 dBFS").arg(p / 1000.0, 0, 'f', 2)); });
                }, [this](const QString &e) { showResult(result_, "RX_DEC_POWER", e); });
            });
            connect(rxHd2_[c], &QCheckBox::toggled, this, [this](bool) {
                const uint32_t m = (rxHd2_[0]->isChecked() ? 1u : 0u) | (rxHd2_[1]->isChecked() ? 2u : 0u);
                run("RX_HD2_CFG", [m](DeviceApi &api) { api.rxHd2(m); }, [this](const QString &e) { showResult(result_, "RX_HD2_CFG", e); });
            });
            connect(rxDig_[c], &QCheckBox::toggled, this, [this](bool) {
                const uint32_t m = (rxDig_[0]->isChecked() ? 1u : 0u) | (rxDig_[1]->isChecked() ? 2u : 0u);
                run("RX_DIG_DC", [m](DeviceApi &api) { api.rxDigDc(m); }, [this](const QString &e) { showResult(result_, "RX_DIG_DC", e); });
            });
            connect(rxQec_[c], &QCheckBox::toggled, this, [this](bool) {
                const uint32_t want = (rxQec_[0]->isChecked() ? 0x01u : 0u) | (rxQec_[1]->isChecked() ? 0x02u : 0u);
                run("TRACK_CAL_ENABLE (Rx)", [want](DeviceApi &api) {
                    const uint32_t cur = api.rpc().trackCalGet();
                    api.rpc().trackCalEnable((cur & ~0x03u) | want);
                }, [this](const QString &e) { done("TRACK_CAL_ENABLE", e); });
            });
        }
        // Framer A status
        rxFramer_ = lab("0x00", "Talise framer A status (FRAMER_A_STATUS)");
        rxFramer_->setAlignment(Qt::AlignCenter);
        auto *frA = ui::button("Read", "FRAMER_A_STATUS");
        S->place(rxFramer_, 633, RxSchematic::MID - 26, 84, 20);
        S->place(frA, 643, RxSchematic::MID + 2, 64, 24);
        rxLink_ = lab("—", "FPGA Rx link state (JESD_STATUS)");
        rxLink_->setAlignment(Qt::AlignCenter);
        S->place(rxLink_, 446, RxSchematic::MID - 10, 128, 20);
        rxModeLbl_ = lab("MODE 0", "ORX.MODE: 0 = ORx on slot 0, 1 = Rx1 / Rx2 on slots 0 / 1 (sampled at stream start)");
        rxModeLbl_->setAlignment(Qt::AlignCenter);
        S->place(rxModeLbl_, 303, RxSchematic::MID - 10, 104, 20);
        rxHand_ = lab("sink as above\\n", "The Rx slots go through the same ORX.SRC / ORX.DECIM / sink as the ORx path (shared packetizer: Rx and ORx do not stream at the same time)");
        rxHand_->setAlignment(Qt::AlignCenter);
        rxHand_->setText("same SRC · DECIM · sink\nas the ORx path above");
        S->place(rxHand_, 28, RxSchematic::MID - 14, 234, 40);
        connect(frA, &QPushButton::clicked, this, [this] {
            run("FRAMER_A_STATUS", [this](DeviceApi &api) {
                const uint32_t st = api.framerAStatus();
                QMetaObject::invokeMethod(this, [this, st] { rxFramer_->setFullText(hex32(st, 2)); });
            }, [this](const QString &e) { showResult(result_, "FRAMER_A_STATUS", e); });
        });
        connect(rxOn_, &QCheckBox::toggled, this, [this](bool on) { switchPath(on, true, "Rx"); });
        auto *g = new QWidget;
        auto *gl = new QHBoxLayout(g);
        gl->setContentsMargins(0, 0, 0, 0);
        gl->addStretch(1);
        gl->addWidget(S);
        gl->addStretch(1);
        v->addWidget(g);
    }

    // One of the two switches changed: at most one path stays on; both off is fine (Tx tracking cals get their gap)
    void switchPath(bool on, bool isRx, const QString &what)
    {
        if (syncing_) return;
        const bool newOrx = isRx ? (on ? false : orxOn_->isChecked()) : on;
        const bool newRx = isRx ? on : (on ? false : rxOn_->isChecked());
        syncing_ = true;
        orxOn_->setChecked(newOrx);
        rxOn_->setChecked(newRx);
        syncing_ = false;
        auto note = std::make_shared<std::string>();
        run(QString("%1 %2").arg(what, on ? "on" : "off"), [newOrx, newRx, note](DeviceApi &api) { *note = api.setReceivePath(newOrx, newRx); },
            [this, newRx, note](const QString &e) {
                if (e.isEmpty()) rxLatched_ = newRx;
                showResult(result_, "Receive path", e.isEmpty() ? QString::fromStdString(*note) : e);
                readBack();
            });
    }

    void applyState(const ReceiveState &rs, bool orxOn, unsigned l2)
    {
        if (!rs.multi) rxLatched_ = false;
        if (!rs.rxMode) rxLatched_ = false;
        const bool rxOn = rs.multi && rs.rxMode && rxLatched_ && !orxOn;
        syncing_ = true;
        orxOn_->setChecked(orxOn);
        rxOn_->setChecked(rxOn);
        syncing_ = false;
        rxOn_->setEnabled(rs.multi);
        rxOn_->setToolTip(rs.multi ? rxOn_->toolTip() : "This FPGA image has no Rx slots (FEATURES.MULTI_RX)");
        orxMode_ = !rxOn && orxOn;
        auto dim = [](QWidget *w, bool active) {
            auto *e = qobject_cast<QGraphicsOpacityEffect *>(w->graphicsEffect());
            if (!e) { e = new QGraphicsOpacityEffect(w); w->setGraphicsEffect(e); }
            e->setOpacity(active ? 1.0 : 0.45);
        };
        dim(sch_, orxOn);
        dim(rxSch_, rxOn);
        rxModeLbl_->setFullText(rs.multi ? QString("MODE %1").arg(rs.rxMode ? 1 : 0) : "no MODE reg");
        // only the current mode's rates: ADC/JESD rate, decimation, host rate, stream bandwidth
        const unsigned nSlots = rxOn ? 2 : 1;
        const uint32_t jesd = rxOn ? rs.rateRx : rs.rateOrx;
        QString txt;
        if (!orxOn && !rxOn) {
            txt = "ORx and Rx off · Tx tracking calibrations can run now";
        } else {
            const QString who = rxOn ? "Rx1 + Rx2" : "ORx";
            if (jesd) {
                const double host = double(jesd) / double(1u << l2);
                txt = QString("%1 · JESD %2 MSPS · ÷%3 · host %4 MSPS · %5 MB/s (%6 slot%7)").arg(who).arg(jesd / 1e6, 0, 'f', 2).arg(1 << l2)
                          .arg(host / 1e6, 0, 'f', 2).arg(host * 4 * nSlots / 1e6, 0, 'f', 0).arg(nSlots).arg(nSlots > 1 ? "s" : "");
            } else {
                txt = QString("%1 · rate not reported by the firmware (SYS.RATE_%2 = 0)%3").arg(who, rxOn ? "RX" : "ORX", rxOn ? " · chip has no Rx: digital source only" : "");
            }
        }
        // streaming limit (PCIe ~1 GB/s measured): ORx needs ÷2 or more at 491.52 MSPS, two Rx slots need ÷4 or more
        const unsigned minLog2 = rxOn ? 2 : (jesd >= 400000000u ? 1 : 0);
        if ((orxOn || rxOn) && l2 < minLog2) txt += QString(" · ⚠ too fast for streaming over PCIe, use ÷%1 or more (capture is fine)").arg(1 << minLog2);
        if (orxOn && regIn_ >= 0)
            txt += QString(" · packet header orx_input ORx%1").arg(regIn_ + 1) +
                   (regIn_ != chipIn_ ? " (differs from the chip input: applies at the next stream start)" : "");
        mode_->setFullText(txt);
        // Q02: grey out the rates the PCIe link cannot carry for streaming (two Rx slots at /1 and /2 drop packets; capture is fine)
        if (auto *m = qobject_cast<QStandardItemModel *>(decim_->model())) {
            for (int i = 0; i < m->rowCount(); i++) {
                const bool bad = unsigned(i) < minLog2 && (orxOn || rxOn);
                m->item(i)->setEnabled(!bad);
                m->item(i)->setToolTip(bad ? "This rate exceeds the PCIe stream bandwidth (packets are dropped). Capture works at every rate." : QString());
            }
        }
        src_->setItemText(0, rxOn ? "JESD Rx" : "JESD ORx");
    }

    void onConnected() override { readBack(); }
    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        if (s.jesd.size() >= 4) {
            jrx_->setFullText(QString("FPGA %1").arg(hex32(s.jesd[1], 2)));
            rxLink_->setFullText(QString("link %1").arg(hex32(s.jesd[1], 2)));
            framer_->setFullText(hex32(s.jesd[3], 2));
        }
        if (s.metersValid) {
            auto fmt = [](const tcfg::dbg::MeterReading &m) {
                if (!m.valid) return QString("no window yet");
                if (m.avgDbfs < -150) return QString("no signal");
                return QString("%1 dBFS avg\n%2 dBFS pk%3").arg(m.avgDbfs, 0, 'f', 1).arg(m.peakDbfs, 0, 'f', 1).arg(m.clips ? QString(" · %1 clips").arg(m.clips) : QString());
            };
            level_->setFullText(fmt(s.meters[tcfg::dbg::ORX_JESD]));
            rxLevel_[0]->setFullText(s_->features().hasRtl(contract::RTL_PM_SCAN) ? fmt(s.meters[tcfg::dbg::RX1_JESD]) : QString("not measured"));
            rxLevel_[1]->setFullText(s_->features().hasRtl(contract::RTL_PM_SCAN) ? fmt(s.meters[tcfg::dbg::RX2_JESD]) : QString("not measured"));
            const auto &h = s.meters[tcfg::dbg::ORX_HOST];
            // Images with the time-shared meter engine (T27) measure the JESD ports only: meter 1 is then Rx1_JESD, tied off
            // until a second receiver exists, and never gets a window. Say so instead of showing "no signal" for ever.
            const bool jesdOnly = s_->features().hasRtl(contract::RTL_PM_SCAN) || (s.meters[tcfg::dbg::ORX_JESD].valid && !h.valid && ++hostMissing_ > 5);
            if (h.valid) hostMissing_ = 0;
            levelHost_->setFullText(h.valid && h.avgDbfs > -150 ? QString("%1 dBFS avg\n%2 dBFS pk").arg(h.avgDbfs, 0, 'f', 1).arg(h.peakDbfs, 0, 'f', 1)
                                    : jesdOnly ? QString("not measured\n(JESD ports only)") : QString("no signal"));
        }
        if (isVisible()) readBack();
    }
    int hostMissing_ = 0; // polls in a row without a window on meter 1 while the ORx JESD meter has one
    void saveState(QJsonObject &o) const override
    {
        o["aux_mhz"] = aux_->text();
        o["gain_idx"] = gainIdx_->text();
    }
    void loadState(const QJsonObject &o) override
    {
        if (o.contains("aux_mhz")) aux_->setText(o["aux_mhz"].toString());
        if (o.contains("gain_idx")) gainIdx_->setText(o["gain_idx"].toString());
    }

private:
    OrxSchematic *sch_;
    RxSchematic *rxSch_;
    QCheckBox *rxOn_, *rxQec_[2], *rxHd2_[2], *rxDig_[2];
    QLineEdit *rxGain_[2];
    OrxLabel *rxGainRb_[2], *rxPwr_[2], *rxLevel_[2], *rxFramer_, *rxLink_, *rxModeLbl_, *rxHand_;
    ui::ElideLabel *mode_;
    bool syncing_ = false, rxLatched_ = false, orxMode_ = true;
    int regIn_ = -1, chipIn_ = 0;
    QComboBox *input_, *framerTest_, *src_, *decim_, *loSrc_;
    QLineEdit *gainIdx_, *dcM_, *aux_, *winMs_;
    QCheckBox *qec_[2], *orxOn_;
    OrxLabel *anaDet_, *inRb_, *gainRb_, *framer_, *jrx_, *sinkSt_, *loRb_, *level_, *levelHost_;
    ui::ElideLabel *result_;
    QLabel *dcBadge_;
};

// ---------------------------------------------------------------------------------------------------------------

} // namespace

Page *makeOrxPage(Session *s) { return new OrxPage(s); }
