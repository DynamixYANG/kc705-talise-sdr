// SPDX-License-Identifier: MIT
// Shared tables and helpers for the pages.
#pragma once

#include <QGridLayout>
#include <QHeaderView>
#include <QStyle>
#include <QHBoxLayout>
#include <QString>
#include <QVBoxLayout>

#include "Page.hpp"
#include "RateMath.hpp"
#include "Widgets.hpp"
#include "kc705/kc705_regmap.h"
#include "kc705/kc705_rpc_ops.h"

struct CalBit {
    const char *name;
    uint32_t bit;
    const char *path;
    const char *tip;
};
// Talise init calibrations, same bits as firmware radio.h:27-42
inline const CalBit kInitCals[] = {
    {"TX_BB_FILTER", 0x00000001, "Tx", "Tx baseband filter"},
    {"ADC_TUNER", 0x00000002, "Tx/ORx", "ADC tuner"},
    {"TIA_3DB_CORNER", 0x00000004, "ORx", "TIA 3 dB corner"},
    {"DC_OFFSET", 0x00000008, "ORx", "DC offset"},
    {"TX_ATTENUATION_DELAY", 0x00000010, "Tx", "Tx attenuation delay"},
    {"FLASH_CAL", 0x00000040, "ADC", "ADC flash"},
    {"PATH_DELAY", 0x00000080, "Tx/ORx", "Path delay"},
    {"TX_LO_LEAKAGE_INTERNAL", 0x00000100, "Tx", "Tx LO leakage, internal loopback"},
    {"TX_LO_LEAKAGE_EXTERNAL", 0x00000200, "Tx · PA loop", "Tx LO leakage, external: needs the PA loopback (coupler -> ORx)"},
    {"TX_QEC_INIT", 0x00000400, "Tx", "Tx QEC"},
    {"LOOPBACK_RX_LO_DELAY", 0x00000800, "LB", "Loopback Rx LO delay"},
    {"LOOPBACK_RX_RX_QEC_INIT", 0x00001000, "LB", "Loopback Rx QEC"},
    {"ORX_LO_DELAY", 0x00010000, "ORx · optional", "ORx LO delay: not in the default mask"},
    {"ORX_QEC_INIT", 0x00020000, "ORx", "ORx QEC"},
    {"TX_DAC", 0x00040000, "Tx", "Tx DAC"},
    {"ADC_STITCHING", 0x00080000, "ORx", "ADC stitching"},
};
inline const CalBit kTrackCals[] = {
    {"ORX1_QEC", 0x04, "ORx", "ORx1 QEC tracking"}, {"ORX2_QEC", 0x08, "ORx", "ORx2 QEC tracking"},
    {"TX1_LOL", 0x10, "Tx", "Tx1 LO leakage tracking (runs in ORx-off windows)"},
    {"TX2_LOL", 0x20, "Tx", "Tx2 LO leakage tracking (runs in ORx-off windows)"},
    {"TX1_QEC", 0x40, "Tx", "Tx1 QEC tracking (runs in ORx-off windows)"},
    {"TX2_QEC", 0x80, "Tx", "Tx2 QEC tracking (runs in ORx-off windows)"},
};
// use_case.c:18-27
constexpr uint32_t kTxInitCals = 0x01 | 0x02 | 0x10 | 0x40 | 0x100 | 0x400 | 0x800 | 0x1000 | 0x40000;
constexpr uint32_t kOrxInitCals = 0x02 | 0x04 | 0x08 | 0x40 | 0x20000 | 0x80000;
constexpr uint32_t kLoopbackCals = 0x800 | 0x1000;

inline QString hex32(uint32_t v, int w = 8) { return QString("0x%1").arg(v, w, 16, QChar('0')).toUpper().replace("0X", "0x"); }
inline QString mhzText(uint64_t hz) { return QString::fromStdString(tcfg::hzToMhzText(hz)); }

// Grid row helper: label + widgets (+ trailing hint) in a QGridLayout
inline void gridRow(QGridLayout *g, int row, const QString &label, std::initializer_list<QWidget *> ws, const QString &tip = {})
{
    auto *l = ui::dim(label, tip);
    g->addWidget(l, row, 0);
    auto *h = new QHBoxLayout;
    h->setSpacing(6);
    for (QWidget *w : ws) h->addWidget(w);
    h->addStretch(1);
    g->addLayout(h, row, 1);
}

inline QHBoxLayout *hbox(std::initializer_list<QWidget *> ws, bool stretch = true)
{
    auto *h = new QHBoxLayout;
    h->setSpacing(6);
    for (QWidget *w : ws) h->addWidget(w);
    if (stretch) h->addStretch(1);
    return h;
}

inline QWidget *wrap(QLayout *l)
{
    auto *w = new QWidget;
    l->setContentsMargins(0, 0, 0, 0);
    w->setLayout(l);
    return w;
}

#include <cmath>
// Number entry without range checks (design: only firmware / Talise validate). Marks the field red if not a number.
inline bool parseNum(QLineEdit *e, double &v)
{
    bool ok = false;
    v = e->text().trimmed().toDouble(&ok);
    ui::setFlag(e, "bad", !ok);
    return ok;
}
inline int64_t toMilli(double v) { return int64_t(std::llround(v * 1000.0)); }
// Last-result line: green "OK ..." or red error text, full text in the tooltip.
inline void showResult(ui::ElideLabel *l, const QString &what, const QString &err)
{
    l->setProperty("role", err.isEmpty() ? "ok" : "err");
    l->setFullText(err.isEmpty() ? what + ": OK" : what + ": " + err);
    l->style()->unpolish(l);
    l->style()->polish(l);
}

// Read-only box that shows a fixed text (ui::ro only sizes from its sample)
inline ui::ElideLabel *roText(const QString &t, const QString &tip = {})
{
    auto *l = ui::ro(t, tip);
    l->setFullText(t);
    return l;
}
