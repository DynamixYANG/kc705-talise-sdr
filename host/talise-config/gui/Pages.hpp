// SPDX-License-Identifier: MIT
// Tab factories (tab order design.md §1.1).
#pragma once
#include "Page.hpp"

Page *makeInitPage(Session *s);
Page *makeTxPage(Session *s);
Page *makeTxInjPage(Session *s);
Page *makeOrxPage(Session *s);
Page *makeCapturePage(Session *s, bool rx);
Page *makeCalPage(Session *s);
Page *makeJesdPage(Session *s);
Page *makeAd9528Page(Session *s);
Page *makeBistPage(Session *s);
Page *makeMonitorPage(Session *s);
Page *makeDriversPage(Session *s);
Page *makeEepromPage(Session *s);
Page *makeRegistersPage(Session *s);
Page *makeEth1gSettings(Session *s);
