// SPDX-License-Identifier: MIT
// Base of every tab: access to the device session, feature gates ("pending RTL / FW" badges that disappear by
// themselves once the contract feature bit appears) and small helpers.
#pragma once

#include <QJsonObject>
#include <QLabel>
#include <QList>
#include <QPointer>
#include <QWidget>

#include <functional>

#include "Session.hpp"
#include "Widgets.hpp"

class Page : public QWidget {
    Q_OBJECT
public:
    using Pred = std::function<bool(const tcfg::Features &)>;
    Page(Session *s, const QString &name, QWidget *parent = nullptr);
    const QString &name() const { return name_; }
    virtual void onFeatures(const tcfg::Features &f);
    virtual void onSnapshot(const Snapshot &) {}
    virtual void onConnected() {}
    virtual void onDisconnected() {}
    virtual void onShown() {}
    virtual void openWaveFile(const QString &) {} // Tx Injection (also used by --txinj)
    virtual void saveState(QJsonObject &) const {}
    virtual void loadState(const QJsonObject &) {}
    bool connected() const { return connected_; }
    void setConnected(bool c);

    // Feature predicates (contract §0): bit set AND the op has not answered BAD_OPCODE / NOT_SUPPORTED
    static Pred fw(uint32_t bit, uint16_t op = 0);
    static Pred rtl(uint32_t bit);
    static Pred cap(uint32_t bit);
    static Pred both(Pred a, Pred b);

signals:
    void logLine(QString line);
    void requestTab(QString name);

protected:
    // Disable ws and show badge (if any) while pred is false. Returns the badge.
    QLabel *gate(Pred pred, QList<QWidget *> ws, const QString &what = "FW", const QString &tip = {});
    void gateBadge(Pred pred, QList<QWidget *> ws, QLabel *badge);
    void run(const QString &what, Session::Task fn, std::function<void(const QString &)> done = {});
    void log(const QString &l) { emit logLine(name_ + ": " + l); }
    Session *s_;
    tcfg::Features feat_;
    bool connected_ = false;

private:
    struct Gate {
        Pred pred;
        QList<QPointer<QWidget>> ws;
        QPointer<QLabel> badge;
    };
    QList<Gate> gates_;
    QString name_;
};
