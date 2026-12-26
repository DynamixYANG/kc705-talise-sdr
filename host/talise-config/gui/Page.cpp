// SPDX-License-Identifier: MIT
#include "Page.hpp"

Page::Page(Session *s, const QString &name, QWidget *parent) : QWidget(parent), s_(s), name_(name) {}

Page::Pred Page::fw(uint32_t bit, uint16_t op)
{
    return [bit, op](const tcfg::Features &f) { return f.hasFw(bit) && (op == 0 || !f.opMissing(op)); };
}
Page::Pred Page::rtl(uint32_t bit)
{
    return [bit](const tcfg::Features &f) { return f.hasRtl(bit); };
}
Page::Pred Page::cap(uint32_t bit)
{
    return [bit](const tcfg::Features &f) { return f.hasCap(bit); };
}
Page::Pred Page::both(Pred a, Pred b)
{
    return [a, b](const tcfg::Features &f) { return a(f) && b(f); };
}

QLabel *Page::gate(Pred pred, QList<QWidget *> ws, const QString &what, const QString &tip)
{
    QLabel *b = ui::pendingBadge(what, tip);
    gateBadge(pred, ws, b);
    return b;
}

void Page::gateBadge(Pred pred, QList<QWidget *> ws, QLabel *badge)
{
    Gate g;
    g.pred = pred;
    for (auto *w : ws) g.ws.push_back(w);
    g.badge = badge;
    gates_.push_back(g);
    const bool on = connected_ && pred(feat_);
    for (auto *w : ws) w->setEnabled(on);
    if (badge) badge->setVisible(connected_ && !pred(feat_));
}

void Page::onFeatures(const tcfg::Features &f)
{
    feat_ = f;
    for (auto &g : gates_) {
        const bool present = g.pred(f);
        for (auto &w : g.ws)
            if (w) w->setEnabled(present && connected_);
        if (g.badge) g.badge->setVisible(connected_ && !present);
    }
}

void Page::setConnected(bool c)
{
    connected_ = c;
    onFeatures(feat_);
    if (c) onConnected();
    else onDisconnected();
}

void Page::run(const QString &what, Session::Task fn, std::function<void(const QString &)> done)
{
    s_->post(what, std::move(fn), [this, what, done](const QString &err) {
        log(err.isEmpty() ? what + ": OK" : what + ": " + err);
        if (done) done(err);
    });
}
