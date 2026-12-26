// SPDX-License-Identifier: MIT
// Fixed bottom status bar (design.md §1.4): state LED, activity, profile/use case, rates (MSPS + MS/s),
// JESD, PLL locks, LO, C2H/H2C/DDR3 ownership, temperatures, UF/OVF.
#pragma once

#include <QFrame>
#include <QLabel>

#include "Session.hpp"
#include "Widgets.hpp"

class StatusBar : public QFrame {
    Q_OBJECT
public:
    explicit StatusBar(QWidget *parent = nullptr);
    void setActivity(const QString &a, bool error = false);
    void update(const Snapshot &s, const tcfg::Features &f, bool eth1g);
    void setDisconnected();

private:
    QLabel *seg(const QString &tip, const QString &sample = {});
    ui::Led *stateLed_;
    QLabel *state_, *activity_, *profile_, *rates_, *jesd_, *pll_, *lo_, *c2h_, *h2c_, *ddr3_, *temp_, *cnt_;
    ui::Led *ledClk_, *ledRf_, *ledAux_;
};
