// SPDX-License-Identifier: MIT
#include "StatusBar.hpp"

#include <QHBoxLayout>

#include "RateMath.hpp"
#include "kc705/kc705_rpc_ops.h"

StatusBar::StatusBar(QWidget *parent) : QFrame(parent)
{
    setProperty("role", "statusbar");
    auto *l = new QHBoxLayout(this);
    l->setContentsMargins(6, 2, 6, 2);
    l->setSpacing(0);
    auto addSep = [&] {
        auto *f = new QFrame;
        f->setFrameShape(QFrame::VLine);
        f->setStyleSheet("color:#333a43");
        l->addSpacing(6);
        l->addWidget(f);
        l->addSpacing(6);
    };
    stateLed_ = new ui::Led(ui::Led::Off);
    state_ = seg("Radio state: SYS.RADIO_STATE / STATUS (READY, INIT n/9, ERROR)", "INIT 9/9");
    l->addWidget(stateLed_);
    l->addSpacing(4);
    l->addWidget(state_);
    addSep();
    activity_ = new ui::ElideLabel("Idle", Qt::ElideRight);
    activity_->setToolTip("What the tool is doing now (job step, capture, playback, last error)");
    activity_->setMinimumWidth(ui::textWidth(font(), "ORx burst capture 3.6/s"));
    activity_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    l->addWidget(activity_, 1);
    addSep();
    profile_ = seg("Active profile · use case (PROFILE_INFO / USE_CASE_INFO)", "tx491_orx491 · dpd_2t1r");
    l->addWidget(profile_);
    addSep();
    rates_ = seg("Device / host sample rate (SYS.SAMPLE_RATE, TX.INTERP, ORX.DECIM) and live throughput in MS/s "
                 "(PANEL.TX_RATE / ORX_RATE bytes/s ÷ bytes per sample)",
                 "491.52 / 122.88 MSPS · TX 491.5 / ORX 122.9 MS/s");
    l->addWidget(rates_);
    addSep();
    jesd_ = seg("JESD204B link state (JESD_STATUS): Tx deframer / ORx framer", "JESD Tx DATA ORx DATA");
    l->addWidget(jesd_);
    addSep();
    pll_ = seg("PLL locks: CLK (CLK_STATUS), RF / AUX (STATUS lo_locked_mask)", "PLL");
    l->addWidget(pll_);
    ledClk_ = new ui::Led;
    ledRf_ = new ui::Led;
    ledAux_ = new ui::Led;
    for (auto [led, name] : {std::pair{ledClk_, "CLK"}, std::pair{ledRf_, "RF"}, std::pair{ledAux_, "AUX"}}) {
        l->addSpacing(4);
        auto *t = new QLabel(name);
        l->addWidget(t);
        l->addSpacing(2);
        l->addWidget(led);
    }
    addSep();
    lo_ = seg("RF LO (GET_LO RF_PLL)", "LO 2400.000000 MHz");
    l->addWidget(lo_);
    addSep();
    c2h_ = seg("ORx stream owner (c2h0.owner lock file, contract §4)", "C2H: SoapySDR (pid 99999)");
    h2c_ = seg("Tx stream owner (h2c0.owner)", "H2C: free");
    ddr3_ = seg("DDR3 burst engine owner (ddr3.owner) or state", "DDR3: burst capture");
    auto *own = new QLabel("Streams");
    own->setStyleSheet("color:#8a94a2");
    l->addWidget(own);
    l->addSpacing(6);
    l->addWidget(c2h_);
    addSep();
    l->addWidget(h2c_);
    addSep();
    l->addWidget(ddr3_);
    addSep();
    temp_ = seg("Temperatures: ADRV9008 (TEMPERATURE), FPGA (XADC, pending RTL/FW)", "T AD 63.0 °C · T FPGA 58.4 °C");
    l->addWidget(temp_);
    addSep();
    cnt_ = seg("TX.UNDERFLOWS · ORX.OVERFLOWS", "Underflows 000000 · Overflows 000000"); // sized for counts up to six digits, not the zero state
    l->addWidget(cnt_);
    setDisconnected();
}

QLabel *StatusBar::seg(const QString &tip, const QString &sample)
{
    auto *e = new ui::ElideLabel("-", Qt::ElideRight);
    e->setBaseTip(tip);
    if (!sample.isEmpty()) e->setSample(sample);
    e->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Preferred);
    return e;
}

void StatusBar::setActivity(const QString &a, bool err)
{
    auto *e = static_cast<ui::ElideLabel *>(activity_);
    e->setFullText(a == "idle" ? "Idle" : a);
    e->setStyleSheet(err ? "color:#ff7a7a" : (a == "idle" ? "color:#8a94a2" : ""));
}

static void setT(QLabel *l, const QString &t) { static_cast<ui::ElideLabel *>(l)->setFullText(t); }

void StatusBar::setDisconnected()
{
    stateLed_->setState(ui::Led::Off);
    setT(state_, "OFFLINE");
    setT(profile_, "-");
    setT(rates_, "-");
    setT(jesd_, "JESD -");
    setT(lo_, "LO -");
    setT(c2h_, "ORx -");
    setT(h2c_, "Tx -");
    setT(ddr3_, "DDR3 -");
    setT(temp_, "Temp —");
    setT(cnt_, "Underflows - · Overflows -");
    for (auto *l : {ledClk_, ledRf_, ledAux_}) l->setState(ui::Led::Off);
}

void StatusBar::update(const Snapshot &s, const tcfg::Features &f, bool eth1g)
{
    if (!s.valid) return;
    if (s.st.errStep) {
        stateLed_->setState(ui::Led::Red);
        setT(state_, QString("ERROR step %1").arg(s.st.errStep));
    } else if (s.st.ready) {
        stateLed_->setState(ui::Led::Green);
        setT(state_, "READY");
    } else {
        stateLed_->setState(s.st.step ? ui::Led::Yellow : ui::Led::Off);
        setT(state_, s.st.step ? QString("INIT %1/9").arg(s.st.step) : "IDLE");
    }
    setT(profile_, (s.profile.isEmpty() ? "-" : s.profile) + " · " + (s.useCase.isEmpty() ? "-" : s.useCase));
    const unsigned bps = s.orxFormat == KC705_FORMAT_SC12 ? 3 : 4;
    const double host = tcfg::pathRate(s.deviceRate, s.orxLog2);
    if (eth1g) setT(rates_, QString("%1 MSPS · 1GbE (RJ45) · config only · pacer 1 Gb/s per direction").arg(QString::fromStdString(tcfg::fmtMsps(s.deviceRate))));
    else setT(rates_, QString::fromStdString(tcfg::rateSegment(s.deviceRate, host, s.txBps, s.orxBps, bps)));
    if (s.jesd.size() >= 2) {
        static const char *tx[] = {"WAIT", "CGS", "ILAS", "DATA"};
        static const char *rx[] = {"RESET", "PHY", "CGS", "DATA"};
        setT(jesd_, QString("JESD Tx %1 ORx %2").arg(tx[s.jesd[0] & 3], rx[s.jesd[1] & 3]));
    } else setT(jesd_, "JESD -");
    ledClk_->setState(s.clkLocked ? ui::Led::Green : ui::Led::Red);
    ledRf_->setState(s.st.loLockedMask & 1 ? ui::Led::Green : ui::Led::Red);
    ledAux_->setState(s.st.loLockedMask & 2 ? ui::Led::Green : ui::Led::Off);
    setT(lo_, s.loValid ? "LO " + QString::fromStdString(tcfg::hzToMhzText(s.rfLo)) + " MHz" : "LO -");
    auto own = [](const tcfg::OwnerInfo &o) { return QString::fromStdString(o.display()); };
    setT(c2h_, eth1g ? "ORx n/a" : "ORx " + own(s.c2h));
    setT(h2c_, eth1g ? "Tx n/a" : "Tx " + own(s.h2c));
    setT(ddr3_, "DDR3 " + own(s.ddr3));
    const QString tf = f.hasCap(tcfg::contract::CAPS_XADC) && f.hasFw(tcfg::contract::FW_XADC) ? "-" : "n/a";
    setT(temp_, QString("Talise %1 °C · FPGA %2").arg(s.st.tempMdegc / 1000.0, 0, 'f', 1).arg(tf == "-" ? "—" : "n/a"));
    setT(cnt_, QString("Underflows %1 · Overflows %2").arg(s.underflows).arg(s.overflows));
}
