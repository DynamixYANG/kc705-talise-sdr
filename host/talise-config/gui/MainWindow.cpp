// SPDX-License-Identifier: MIT
#include <QStyle>
#include "MainWindow.hpp"

#include <QApplication>
#include <QDateTime>
#include <QDialog>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QJsonDocument>
#include <QMenuBar>
#include <QMessageBox>
#include <QScrollArea>
#include <QSettings>
#include <QStandardItemModel>
#include <QTimer>
#include <QVBoxLayout>

#include "InterfaceProbe.hpp"
#include "Pages.hpp"
#include "Style.hpp"

MainWindow::MainWindow(const QString &args, QWidget *parent) : QMainWindow(parent), initialArgs_(args)
{
    setWindowTitle("Talise Config Tool");
    log_ = new QPlainTextEdit;
    log_->setReadOnly(true);
    log_->setFont(ui::monoFont());
    log_->setObjectName("appLog");
    buildMenus();
    waterfall_.setProcessChannelMode(QProcess::MergedChannels);
    connect(&waterfall_, &QProcess::readyReadStandardOutput, this, [this] {
        appendLog("ORx waterfall: " + QString::fromLocal8Bit(waterfall_.readAllStandardOutput()).trimmed());
    });
    connect(&waterfall_, qOverload<int, QProcess::ExitStatus>(&QProcess::finished), this,
            [this](int code, QProcess::ExitStatus status) {
        waterfallOwner_.reset();
        if (code != 0 || status != QProcess::NormalExit)
            appendLog(QString("ORx waterfall exited with code %1").arg(code));
    });
    connect(&waterfall_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError error) {
        if (error == QProcess::FailedToStart) waterfallOwner_.reset();
        appendLog("ORx waterfall: " + waterfall_.errorString());
    });

    auto *central = new QWidget;
    auto *v = new QVBoxLayout(central);
    v->setContentsMargins(0, 0, 0, 0);
    v->setSpacing(0);
    v->addWidget(buildDevBar());
    tabs_ = new QTabWidget;
    tabs_->setDocumentMode(true);
    tabs_->setUsesScrollButtons(true);
    tabs_->tabBar()->hide(); // pages are reached from the grouped navigation list on the left
    nav_ = new QListWidget;
    nav_->setObjectName("nav");
    nav_->setFixedWidth(184);
    nav_->setFocusPolicy(Qt::NoFocus);
    auto *body = new QHBoxLayout;
    body->setSpacing(0);
    body->addWidget(nav_);
    body->addWidget(tabs_, 1);
    v->addLayout(body, 1);
    status_ = new StatusBar;
    v->addWidget(status_);
    setCentralWidget(central);

    pages_ = {makeInitPage(&s_),       makeTxPage(&s_),         makeTxInjPage(&s_),
              makeOrxPage(&s_),        makeCapturePage(&s_, false), makeCalPage(&s_),
              makeJesdPage(&s_),       makeAd9528Page(&s_),     makeBistPage(&s_),     makeMonitorPage(&s_),
              makeDriversPage(&s_),    makeEepromPage(&s_),     makeRegistersPage(&s_)};
    for (Page *p : pages_) {
        auto *sa = new QScrollArea;
        sa->setWidgetResizable(true);
        sa->setFrameShape(QFrame::NoFrame);
        sa->setWidget(p);
        tabs_->addTab(sa, p->name());
        connect(p, &Page::logLine, this, &MainWindow::appendLog);
        connect(p, &Page::requestTab, this, [this](const QString &n) {
            for (int i = 0; i < pages_.size(); i++)
                if (pages_[i]->name() == n) tabs_->setCurrentIndex(i);
        });
    }
    buildNav();
    connect(tabs_, &QTabWidget::currentChanged, this, [this](int i) {
        if (i >= 0 && i < pages_.size()) pages_[i]->onShown();
        for (int r = 0; r < nav_->count(); r++)
            if (nav_->item(r)->data(Qt::UserRole).toInt() == i + 1) { nav_->setCurrentRow(r); break; }
    });

    connect(&s_, &Session::opened, this, &MainWindow::onOpened);
    connect(&s_, &Session::log, this, [this](const QString &m) { appendLog(m); });
    connect(&s_, &Session::closed, this, &MainWindow::onClosed);
    connect(&s_, &Session::error, this, [this](const QString &w, const QString &m) {
        appendLog("[error] " + w + ": " + m);
        status_->setActivity(w + ": " + m, true);
    });
    connect(&s_, &Session::activity, this, [this](const QString &a) {
        if (a != "idle" || !status_->property("err").toBool()) status_->setActivity(a);
    });
    connect(&s_, &Session::featuresChanged, this, [this](const tcfg::Features &f) {
        feat_ = f;
        for (Page *p : pages_) p->onFeatures(f);
        updateTabStates();
    });
    connect(&s_, &Session::snapshot, this, [this](const Snapshot &snap) {
        last_ = snap;
        if (waterfall_.state() == QProcess::Running && snap.activeOrxLo && snap.activeOrxLo != waterfallLo_) {
            const QByteArray update = QByteArray::number(snap.activeOrxLo) + '\n';
            if (waterfall_.write(update) == update.size()) waterfallLo_ = snap.activeOrxLo;
        }
        status_->update(snap, feat_, eth1gMode());
        for (Page *p : pages_) p->onSnapshot(snap);
    });
    connect(&poll_, &QTimer::timeout, &s_, &Session::poll);
    poll_.setInterval(1000);
    resize(1600, 1000);
}

MainWindow::~MainWindow()
{
    stopWaterfall();
}

void MainWindow::buildNav()
{
    struct Group { QString title; QList<QPair<QString, QString>> items; }; // page name -> label
    const QList<Group> groups = {
        {"SET UP", {{"Init", "Init"}, {"Calibration", "Calibration"}, {"JESD / Clocks", "JESD && clocks"}, {"AD9528", "AD9528 clock chip"}}},
        {"SIGNAL PATH", {{"Tx", "Tx"}, {"Tx Injection", "Tx injection"}, {"Receive", "Receive  (ORx / Rx)"}, {"Receive Capture", "Receive capture"}}},
        {"DIAGNOSTICS", {{"BIST", "BIST"}, {"Monitor", "Monitor"}}},
        {"SYSTEM", {{"Drivers", "Drivers"}, {"EEPROM", "EEPROM"}, {"Registers", "Registers  (expert)"}}},
    };
    for (const auto &g : groups) {
        auto *h = new QListWidgetItem(g.title);
        h->setFlags(Qt::NoItemFlags);
        nav_->addItem(h);
        for (const auto &it : g.items) {
            int idx = -1;
            for (int i = 0; i < pages_.size(); i++)
                if (pages_[i]->name() == it.first) idx = i;
            if (idx < 0) continue;
            auto *row = new QListWidgetItem(QString(it.second).replace("&&", "&"));
            row->setData(Qt::UserRole, idx + 1);
            nav_->addItem(row);
        }
    }
    connect(nav_, &QListWidget::currentItemChanged, this, [this](QListWidgetItem *cur, QListWidgetItem *) {
        if (cur && cur->data(Qt::UserRole).toInt() > 0) tabs_->setCurrentIndex(cur->data(Qt::UserRole).toInt() - 1);
    });
    nav_->setCurrentRow(1);
}

Page *MainWindow::page(const QString &n) const
{
    for (Page *p : pages_)
        if (p->name() == n) return p;
    return nullptr;
}

void MainWindow::buildMenus()
{
    auto *file = menuBar()->addMenu("File");
    file->addAction("Load session profile…", this, &MainWindow::loadProfile);
    file->addAction("Save session profile…", this, &MainWindow::saveProfile);
    file->addSeparator();
    file->addAction("Quit", qApp, &QApplication::quit);
    auto *dev = menuBar()->addMenu("Device");
    dev->addAction("Connect", this, &MainWindow::connectDevice);
    dev->addAction("Disconnect", this, [this] { s_.close(); });
    auto *sess = menuBar()->addMenu("Session");
    sess->addAction("Refresh status now", &s_, &Session::poll);
    auto *view = menuBar()->addMenu("View");
    auto *reg = view->addAction("Show Registers tab (expert)");
    reg->setCheckable(true);
    reg->setChecked(true);
    connect(reg, &QAction::toggled, this, [this](bool on) {
        tabs_->setTabVisible(tabs_->count() - 1, on);
        for (int r = 0; r < nav_->count(); r++)
            if (nav_->item(r)->data(Qt::UserRole).toInt() == tabs_->count()) nav_->item(r)->setHidden(!on);
    });
    auto *tools = menuBar()->addMenu("Tools");
#ifdef Q_OS_LINUX
    auto *waterfall = tools->addAction("PCIe C2H ORx Waterfall", this, &MainWindow::startWaterfall);
    waterfall->setShortcut(QKeySequence("Ctrl+Shift+W"));
    tools->addSeparator();
#endif
    tools->addAction("Log…", this, [this] {
        auto *d = new QDialog(this);
        d->setWindowTitle("Talise Config Tool · Log");
        auto *l = new QVBoxLayout(d);
        auto *view = new QPlainTextEdit(log_->toPlainText());
        view->setReadOnly(true);
        view->setFont(ui::monoFont());
        l->addWidget(view);
        d->resize(900, 500);
        d->setAttribute(Qt::WA_DeleteOnClose);
        d->show();
    });
    auto *help = menuBar()->addMenu("Help");
    help->addAction("About", this, [this] {
        QMessageBox::about(this, "Talise Config Tool",
                           "Talise Config Tool (talise-config) for KC705 + ADRV9008-2.\nHost contract v2.0 "
                           "(interface_contract.md). Features are enabled from SYS.FEATURES / CAPS_GET.\n\n"
                           "MIT License, copyright (c) 2026 DynamixYANG.\n"
                           "Uses Qt 6 (Core, Gui, Widgets), dynamically linked, under the LGPL-3.0. "
                           "License texts and the Qt notice: licenses/ in this package and LICENSES.md in the source.");
    });
}

QWidget *MainWindow::buildDevBar()
{
    auto *bar = new QFrame;
    bar->setProperty("role", "devbar");
    auto *l = new QHBoxLayout(bar);
    l->setContentsMargins(8, 4, 8, 4);
    l->setSpacing(6);
    transport_ = ui::combo({"PCIe (XDMA)", "SFP+ 10GbE", "1GbE (RJ45)", "Mock (sim)"},
                           "Transport: PCIe (XDMA) · SFP+ 10GbE · 1GbE (RJ45) config-only, burst only (needs "
                           "SYS.FEATURES.ETH1G, pending RTL) · Mock = simulated board (kc705-sim model)");
    transport_->setObjectName("transportCombo");
    addr_ = ui::combo({"/dev/xdma0"}, "PCIe device prefix or IP address of the selected transport");
    addr_->setEditable(true);
    addr_->setMinimumWidth(ui::textWidth(ui::monoFont(), "192.168.10.200") + 30);
    auto *rescan = ui::button("⟳ Rescan", "Discover devices on the selected transport");
    connectBtn_ = ui::button("Connect", "Open the device (libkc705), detect contract features", "pri");
    connectBtn_->setObjectName("connectButton");
    l->addWidget(ui::dim("Transport"));
    l->addWidget(transport_);
    auto *eth1gSettings = ui::button("1GbE Settings…", "Configure RJ45 addressing and DHCP");
    l->addWidget(eth1gSettings);
    connect(eth1gSettings, &QPushButton::clicked, this, &MainWindow::showEth1gSettings);
    l->addWidget(addr_);
    l->addWidget(rescan);
    l->addWidget(connectBtn_);
    l->addSpacing(10);
    auto addRo = [&](const QString &lbl, const QString &sample, const QString &tip) {
        l->addWidget(ui::dim(lbl));
        auto *r = ui::ro(sample, tip);
        l->addWidget(r);
        return r;
    };
    fpga_ = addRo("FPGA", "0.1.0 · 334430c7", "FPGA version · git hash (SYS.FPGA_VERSION / GIT_HASH)");
    fw_ = addRo("FW", "kc705-cfgd 0x00010000", "Firmware version (VERSION word 0)");
    api_ = addRo("Talise API", "3.6.2.1", "Talise API version (VERSION word 1)");
    arm_ = addRo("ARM", "5.2.0.12", "Talise ARM firmware version (VERSION word 2)");
    l->addStretch(1);
    l->addWidget(ui::dim("Session profile"));
    profileFile_ = ui::ro("bench_2g4.kcfg", "Session profile: all tab settings saved to a .kcfg file (host only)");
    l->addWidget(profileFile_);
    auto *save = ui::button("Save", "Save all settings to a session profile (.kcfg)");
    auto *load = ui::button("Load", "Load a session profile (.kcfg); values are applied per tab");
    l->addWidget(save);
    l->addWidget(load);
    connect(save, &QPushButton::clicked, this, &MainWindow::saveProfile);
    connect(load, &QPushButton::clicked, this, &MainWindow::loadProfile);

    auto applyTransportDefaults = [this](int i) {
        addr_->clear();
        if (i == 0) addr_->addItems({"/dev/xdma0", "/dev/xdma1"});
        else if (i == 1) addr_->addItems({"192.168.10.2"});
        else if (i == 2) addr_->addItems({"dhcp", eth1gFallback()});
        else addr_->addItems({"sim"});
    };
    connect(transport_, qOverload<int>(&QComboBox::currentIndexChanged), this, applyTransportDefaults);
    // initial args (command line) select the transport
    if (initialArgs_.contains("transport=mock")) transport_->setCurrentIndex(3);
    else if (initialArgs_.contains("transport=eth1g") || initialArgs_.contains("link=1gbe")) transport_->setCurrentIndex(2);
    else if (initialArgs_.contains("transport=sfp")) transport_->setCurrentIndex(1);
    applyTransportDefaults(transport_->currentIndex());
    const QRegularExpression re("(?:addr|dev)=([^,]+)");
    const auto m = re.match(initialArgs_);
    if (m.hasMatch()) addr_->setCurrentText(m.captured(1));
    connect(connectBtn_, &QPushButton::clicked, this, [this] {
        if (s_.isOpen()) s_.close();
        else connectDevice();
    });
    eth1gBtn_ = eth1gSettings;
    connect(rescan, &QPushButton::clicked, this, [this] { refreshInterfaces(true); });
    auto *probeTimer = new QTimer(this); // the cable or the card can appear later: look again while no device is open
    connect(probeTimer, &QTimer::timeout, this, [this] { if (!s_.isOpen()) refreshInterfaces(false); });
    probeTimer->start(3000);
    refreshInterfaces(false);
    return bar;
}

// Grey out the transports whose hardware is not there (PCIe card missing, SFP+ / 1GbE cable or NIC not up).
void MainWindow::refreshInterfaces(bool force)
{
    tcfg::InterfaceState st;
    st.pcie = tcfg::pcieThere();
    // the UDP discovery is sent at start-up, on Rescan and whenever a network port comes or goes (not every 3 s)
    const QString ports = tcfg::runningPorts().join(',');
    if (force || !probed_ || ports != lastPorts_) {
        lastPorts_ = ports;
        tcfg::probeUdp(st);
        lastSfp_ = st.sfp; lastEth_ = st.eth1g; lastSfpAddr_ = st.sfpAddr; lastEthAddr_ = st.eth1gAddr;
    } else {
        st.sfp = lastSfp_; st.eth1g = lastEth_; st.sfpAddr = lastSfpAddr_; st.eth1gAddr = lastEthAddr_;
    }
    const bool have[3] = {st.pcie, st.sfp, st.eth1g};
    const QString why[3] = {"PCIe: /dev/xdma0 not found (card not enumerated: power the board first, then reboot the host)",
                            "SFP+: no KC705 answered on a 192.168.10.x network (cable, host NIC or board power)",
                            "1GbE: no KC705 answered on another network (RJ45 cable, board power or its 1GbE port not up)"};
    const QString okTip[3] = {"PCIe: XDMA device present", "SFP+: board answers at " + st.sfpAddr, "1GbE: board answers at " + st.eth1gAddr};
    auto *model = qobject_cast<QStandardItemModel *>(transport_->model());
    for (int i = 0; model && i < 3; i++) {
        auto *item = model->item(i);
        if (!item) continue;
        item->setEnabled(have[i]);
        item->setToolTip(have[i] ? okTip[i] : why[i]);
    }
    if (eth1gBtn_) { eth1gBtn_->setEnabled(st.eth1g); eth1gBtn_->setToolTip(st.eth1g ? "Configure RJ45 addressing and DHCP" : why[2]); }
    const bool changed = !probed_ || have[0] != lastHave_[0] || have[1] != lastHave_[1] || have[2] != lastHave_[2];
    for (int i = 0; i < 3; i++) lastHave_[i] = have[i];
    if (changed || force) appendLog(QString("interfaces: PCIe %1 · SFP+ %2 · 1GbE %3").arg(have[0] ? "present" : "absent").arg(have[1] ? "up " + st.sfpAddr : "absent").arg(have[2] ? "up " + st.eth1gAddr : "absent"));
    // the selected transport vanished (or none was chosen on the command line): move to the first one that is there
    if (!s_.isOpen() && !probed_ && transport_->currentIndex() < 3 && !have[transport_->currentIndex()])
        for (int i = 0; i < 3; i++) if (have[i]) { transport_->setCurrentIndex(i); break; }
    probed_ = true;
}

void MainWindow::showEth1gSettings()
{
    if (!eth1gDialog_) {
        eth1gDialog_ = new QDialog(this);
        eth1gDialog_->setWindowTitle("Transport · 1GbE (RJ45)");
        auto *layout = new QVBoxLayout(eth1gDialog_);
        auto *settings = makeEth1gSettings(&s_);
        layout->addWidget(settings);
        settings->onFeatures(s_.features());
        settings->setConnected(s_.isOpen());
        connect(settings, &Page::logLine, this, &MainWindow::appendLog);
        connect(&s_, &Session::featuresChanged, settings, &Page::onFeatures);
        connect(&s_, &Session::opened, settings, [settings] { settings->setConnected(true); });
        connect(&s_, &Session::closed, settings, [settings] { settings->setConnected(false); });
        connect(&s_, &Session::snapshot, settings, &Page::onSnapshot);
    }
    eth1gDialog_->show();
    eth1gDialog_->raise();
    eth1gDialog_->activateWindow();
}

void MainWindow::startWaterfall()
{
    const QString title = "PCIe C2H ORx Waterfall";
    if (waterfallOwner_) {
        status_->setActivity("The ORx waterfall is already running or starting", false);
        return;
    }
    if (!s_.isOpen() || s_.transportKind() != "pcie" || !last_.valid || !last_.st.ready || s_.busy()) {
        QMessageBox::information(this, title, "Connect via PCIe and wait for the radio to reach READY.");
        return;
    }

    const QString directory = QApplication::applicationDirPath();
    const QString viewer = directory + "/orx_waterfall.py";
    if (!QFileInfo::exists(viewer) || !QFileInfo(directory + "/orx_drain").isExecutable()) {
        QMessageBox::warning(this, title, "The installed ORx waterfall or its C2H reader is missing.");
        return;
    }
    const QRegularExpression devArg("(?:^|,)dev=([^,]+)");
    const auto match = devArg.match(s_.args());
    const QString device = match.hasMatch() ? match.captured(1) : "/dev/xdma0";
    auto owner = tcfg::makeOwnership(s_.ownership().backend());
    tcfg::OwnerInfo current;
    if (!owner->acquire(tcfg::Resource::C2H, "Talise Config Tool · ORx Waterfall", &current)) {
        QMessageBox::warning(this, title, "C2H is in use (" + QString::fromStdString(current.display()) + ").");
        return;
    }
    waterfallOwner_ = std::move(owner);
    auto freq = std::make_shared<uint64_t>();
    const double sampleRate = last_.deviceRate;
    s_.post(title, [freq](tcfg::DeviceApi &api) {
        auto &rpc = api.rpc();
        *freq = api.features().hasFw(tcfg::contract::FW_ORX_LO_SRC) &&
                !api.features().opMissing(tcfg::contract::op::ORX_LO_SRC_GET)
            ? api.orxLoSrcGet().second : rpc.getLo(rpc.useCaseInfo().orxLo);
    }, [this, freq, device, sampleRate, viewer, title](const QString &err) {
        if (!waterfallOwner_) return;
        if (!err.isEmpty() || !s_.isOpen()) {
            waterfallOwner_.reset();
            if (!err.isEmpty()) QMessageBox::warning(this, title, err);
            return;
        }
        waterfallLo_ = *freq;
        waterfall_.start("python3", {viewer, "--follow-lo", "--device", device, "--decim", "1",
                         "--base", QString::number(sampleRate, 'f', 0),
                         "--lo", QString::number(double(*freq) / 1e6, 'f', 6)});
    });
}

void MainWindow::stopWaterfall()
{
    if (waterfall_.state() != QProcess::NotRunning) {
        waterfall_.terminate();
        if (!waterfall_.waitForFinished(5000)) {
            waterfall_.kill();
            waterfall_.waitForFinished();
        }
    }
    waterfallOwner_.reset();
}

QString MainWindow::eth1gFallback() { return QSettings("kc705", "talise-config").value("eth1g/fallback_ip", "192.168.50.254").toString(); }
bool MainWindow::eth1gMode() const { return transport_->currentIndex() == 2; }

QString MainWindow::currentArgs() const
{
    QString extra;
    for (const QString &kv : initialArgs_.split(',', Qt::SkipEmptyParts))
        if (!kv.startsWith("transport=") && !kv.startsWith("addr=") && !kv.startsWith("dev=")) extra += "," + kv;
    switch (transport_->currentIndex()) {
    case 0: return "transport=pcie,dev=" + addr_->currentText() + extra;
    case 1: return "transport=sfp,addr=" + addr_->currentText() + extra;
    case 2: // E1G speaks the UDP control protocol (contract §1.4); "dhcp" = discovery first, then the fallback static IP
        return "transport=sfp,link=1gbe,addr=" + addr_->currentText() + ",fallback=" + eth1gFallback() + extra;
    default: return "transport=mock" + extra;
    }
}

void MainWindow::connectDevice()
{
    const QString a = currentArgs();
    appendLog("connect " + a);
    s_.open(a);
}

void MainWindow::onOpened(const QString &desc)
{
    appendLog("connected: " + desc);
    connectBtn_->setText("Disconnect");
    connectBtn_->setProperty("kind", "");
    connectBtn_->style()->unpolish(connectBtn_);
    connectBtn_->style()->polish(connectBtn_);
    connectBtn_->setToolTip("Connected: " + desc + "\nClick to disconnect");
    setWindowTitle(QString("Talise Config Tool — %1").arg(desc.section(" · ", 0, 0)));
    for (Page *p : pages_) p->setConnected(true);
    s_.post("version", [this](tcfg::DeviceApi &api) {
        const auto v = api.rpc().version();
        const auto &i = api.dev().info();
        const QString fpga = QString::fromStdString(i.fpgaVersionString());
        QMetaObject::invokeMethod(this, [this, v, fpga] {
            fpga_->setFullText(fpga);
            if (v.size() >= 3) {
                fw_->setFullText(QString("0x%1").arg(v[0], 8, 16, QChar('0')));
                api_->setFullText(QString("%1.%2.%3.%4").arg(v[1] >> 24).arg((v[1] >> 16) & 0xFF).arg((v[1] >> 8) & 0xFF).arg(v[1] & 0xFF));
                arm_->setFullText(QString("%1.%2.%3.%4").arg(v[2] >> 24).arg((v[2] >> 16) & 0xFF).arg((v[2] >> 8) & 0xFF).arg(v[2] & 0xFF));
            }
        });
    });
    if (eth1gMode() && !s_.features().hasRtl(tcfg::contract::RTL_ETH1G))
        appendLog("1GbE (RJ45): SYS.FEATURES.ETH1G = 0 on this image (pending RTL)");
    poll_.start();
    s_.poll();
}

void MainWindow::onClosed()
{
    stopWaterfall();
    poll_.stop();
    connectBtn_->setText("Connect");
    connectBtn_->setProperty("kind", "pri");
    connectBtn_->style()->unpolish(connectBtn_);
    connectBtn_->style()->polish(connectBtn_);
    status_->setDisconnected();
    for (Page *p : pages_) p->setConnected(false);
    appendLog("disconnected");
}

void MainWindow::updateTabStates() {}

void MainWindow::appendLog(const QString &l)
{
    log_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss.zzz ") + l);
}

void MainWindow::saveProfile()
{
    const QString fn = QFileDialog::getSaveFileName(this, "Save session profile", "session.kcfg", "Session profile (*.kcfg)");
    if (fn.isEmpty()) return;
    QJsonObject root;
    root["format"] = "talise-config session 1";
    for (Page *p : pages_) {
        QJsonObject o;
        p->saveState(o);
        if (!o.isEmpty()) root[p->name()] = o;
    }
    QFile f(fn);
    if (f.open(QIODevice::WriteOnly)) {
        f.write(QJsonDocument(root).toJson());
        profileFile_->setFullText(QFileInfo(fn).fileName());
        appendLog("saved session profile " + fn);
    }
}

void MainWindow::loadProfile()
{
    const QString fn = QFileDialog::getOpenFileName(this, "Load session profile", {}, "Session profile (*.kcfg)");
    if (fn.isEmpty()) return;
    QFile f(fn);
    if (!f.open(QIODevice::ReadOnly)) return;
    const QJsonObject root = QJsonDocument::fromJson(f.readAll()).object();
    for (Page *p : pages_)
        if (root.contains(p->name())) p->loadState(root[p->name()].toObject());
    profileFile_->setFullText(QFileInfo(fn).fileName());
    appendLog("loaded session profile " + fn + " (values staged in the tabs; press Apply where needed)");
}
