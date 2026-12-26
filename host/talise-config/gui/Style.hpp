// SPDX-License-Identifier: MIT
// Dark Qt style matching the approved mockups (style.css colours).
#pragma once
#include <QColor>
#include <QString>

namespace ui {
inline const QColor kBg("#24282e"), kPanel("#272b32"), kField("#1a1d22"), kBorder("#3a414b"), kText("#d7dae0"),
    kDim("#9aa3ae"), kAccent("#8fb7ff"), kBlue("#3a7bd5"), kGreen("#33cc44"), kYellow("#ffbb33"), kRed("#ff4444"),
    kOrange("#ff9955"), kPlotBg("#111316"), kGrid("#2c3138");
QString styleSheet();
void applyDarkPalette();
} // namespace ui
