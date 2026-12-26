// SPDX-License-Identifier: MIT
#pragma once

#include <QComboBox>
#include <QListWidget>
#include <QMainWindow>
#include <QPlainTextEdit>
#include <QProcess>
#include <QPushButton>
#include <QTabWidget>
#include <QTimer>

#include "Page.hpp"
#include "Session.hpp"
#include "StatusBar.hpp"

class QDialog;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(const QString &args, QWidget *parent = nullptr);
    ~MainWindow() override;
    QTabWidget *tabs() { return tabs_; }
    Session *session() { return &s_; }
    QList<Page *> pages() const { return pages_; }
    Page *page(const QString &name) const;
    QPlainTextEdit *logView() { return log_; }
    void connectDevice();
    bool eth1gMode() const;
    static QString eth1gFallback();
    void refreshInterfaces(bool force);

private:
    void buildMenus();
    void showEth1gSettings();
    void startWaterfall();
    void stopWaterfall();
    QWidget *buildDevBar();
    void onOpened(const QString &desc);
    void onClosed();
    void appendLog(const QString &l);
    void updateTabStates();
    void saveProfile();
    void loadProfile();
    QString currentArgs() const;

    Session s_;
    QTabWidget *tabs_;
    QListWidget *nav_ = nullptr;
    void buildNav();
    QList<Page *> pages_;
    StatusBar *status_;
    QComboBox *transport_, *addr_;
    QPushButton *connectBtn_;
    ui::ElideLabel *fpga_, *fw_, *api_, *arm_, *profileFile_;
    QPlainTextEdit *log_;
    QTimer poll_;
    QString initialArgs_;
    tcfg::Features feat_;
    Snapshot last_;
    QDialog *eth1gDialog_ = nullptr;
    QPushButton *eth1gBtn_ = nullptr;
    bool probed_ = false, lastHave_[3] = {false, false, false}, lastSfp_ = false, lastEth_ = false;
    QString lastPorts_, lastSfpAddr_, lastEthAddr_;
    std::unique_ptr<tcfg::IOwnership> waterfallOwner_;
    QProcess waterfall_;
    uint64_t waterfallLo_ = 0;
};
