// SPDX-License-Identifier: MIT
// Drivers tab, 1GbE transport settings, EEPROM tab (read only),
// Registers tab (§3.10, mockup 15, expert).
#include <QApplication>
#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QFile>
#include <QFileDialog>
#include <QGridLayout>
#include <QLineEdit>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QSettings>
#include <QSplitter>
#include <QTabWidget>
#include <QTableWidget>
#include <QTextStream>
#include <QTimer>
#include <QTreeWidget>
#include <QVBoxLayout>

#include "../MainWindow.hpp"
#include "../Page.hpp"
#include "../Pages.hpp"
#include "Common.hpp"
#include "Fru.hpp"

extern const char *kRegmapYaml; // generated from docs/regmap/regmap.yaml at configure time (tcfg_regmap.cpp)

using namespace tcfg;

namespace {

QString ipText(uint32_t ip) { return QString("%1.%2.%3.%4").arg(ip >> 24).arg((ip >> 16) & 0xFF).arg((ip >> 8) & 0xFF).arg(ip & 0xFF); }
bool ipParse(const QString &t, uint32_t &ip)
{
    const QStringList p = t.trimmed().split('.');
    if (p.size() != 4) return false;
    ip = 0;
    for (const QString &x : p) {
        bool ok = false;
        const uint32_t v = x.toUInt(&ok);
        if (!ok || v > 255) return false;
        ip = ip << 8 | v;
    }
    return true;
}

// ---------------------------------------------------------------------------------------------------------------
class DriversPage : public Page {
public:
    explicit DriversPage(Session *s) : Page(s, "Drivers")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *head = new QHBoxLayout;
        head->addWidget(ui::dim("Config file"));
        cfgPath_ = ui::edit("/etc/kc705/soapy_kc705.conf", "/etc/kc705/soapy_kc705.conf____", "SoapyKC705 config file (module support pending: NEW)", false);
        auto *load = ui::button("Load", "Read key=value settings");
        auto *save = ui::button("Save", "Write key=value settings");
        auto *defs = ui::button("Apply defaults", "Reset the form to the documented defaults (docs/host.md)");
        head->addStretch(1);
        head->addWidget(cfgPath_);
        head->addWidget(load);
        head->addWidget(save);
        head->addWidget(defs);
        head->addWidget(ui::newBadge("SoapyKC705 has no config file support yet"));
        v->addLayout(head);
        auto *tabs = new QTabWidget;
        tabs->addTab(buildSoapy(), "SoapySDR");
        tabs->addTab(buildUhd(), "UHD (USRP)");
        tabs->setTabEnabled(1, false);
        tabs->setTabToolTip(1, "Not implemented — requires FPGA + host changes");
        v->addWidget(tabs);
        v->addStretch(1);
        connect(save, &QPushButton::clicked, this, [this] { saveCfg(); });
        connect(load, &QPushButton::clicked, this, [this] { loadCfg(); });
        connect(defs, &QPushButton::clicked, this, [this] { applyDefaults(); });
        applyDefaults();
        refreshClients();
    }

    QLineEdit *field(const QString &key, const QString &def, const QString &sample, const QString &tip)
    {
        auto *e = ui::edit(def, sample, tip, false);
        fields_[key] = e;
        defaults_[key] = def;
        return e;
    }
    QComboBox *choice(const QString &key, const QStringList &items, const QString &tip)
    {
        auto *c = ui::combo(items, tip);
        choices_[key] = c;
        defaults_[key] = items.first();
        return c;
    }

    QWidget *buildSoapy()
    {
        auto *w = new QWidget;
        auto *grid = new QGridLayout(w);
        auto *dev = ui::group("Device / Discovery", "Device args (docs/host.md; driver key host/soapy/Registration.cpp:12)");
        auto *dg = new QGridLayout(dev);
        int r = 0;
        gridRow(dg, r++, "driver", {roText("kc705", "Soapy driver key")});
        gridRow(dg, r++, "transport", {choice("transport", {"auto", "pcie", "sfp", "mock"}, "Transport (1GbE is config-only: no Soapy streaming)")});
        gridRow(dg, r++, "dev", {field("dev", "/dev/xdma0", "/dev/xdma0__", "PCIe device path")});
        gridRow(dg, r++, "addr", {field("addr", "192.168.10.2", "000.000.000.000", "SFP address (ctrl 49705 / data 49706)")});
        gridRow(dg, r++, "format", {choice("format", {"sc16", "sc12"}, "Wire format")});
        gridRow(dg, r++, "stream fmt", {choice("stream_format", {"CS16", "CF32", "CS12"}, "Default host stream format (native CS16)")});
        gridRow(dg, r++, "clock / time", {choice("clock_source", {"internal", "external"}, "clock_source"), choice("time_source", {"internal", "external"}, "time_source")});
        gridRow(dg, r++, "ready_timeout", {field("ready_timeout", "60", "0000", "Seconds to wait for the radio")});
        auto *ch = ui::group("Channels / Antennas / Gains", "Fixed mapping in KC705Device.cpp:143-146 (antennas), :218-221 (gains)");
        auto *cl = new QVBoxLayout(ch);
        auto *t = ui::table({"Dir", "Ch", "Path", "Antenna", "Gain"}, 3);
        const char *rows[3][5] = {{"TX", "0", "Tx1", "TX", "ATT (−atten dB)"}, {"TX", "1", "Tx2", "TX", "ATT (−atten dB)"}, {"RX", "0", "ORx", "ORX1 / ORX2", "ORX"}};
        for (int i = 0; i < 3; i++)
            for (int c = 0; c < 5; c++) ui::setCell(t, i, c, rows[i][c]);
        t->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
        ui::fitTableHeight(t);
        cl->addWidget(t);
        cl->addLayout(hbox({ui::dim("Default RX antenna"), choice("orx_input", {"ORX1", "ORX2"}, "orx_input at open")}));
        auto *buf = ui::group("Buffers / Threading (PCIe)", "docs/host.md device args");
        auto *bg = new QGridLayout(buf);
        r = 0;
        gridRow(bg, r++, "rx_bufs", {field("rx_bufs", "16", "00000", "RX DMA buffers")});
        gridRow(bg, r++, "dma_payload", {field("dma_payload", "65504", "000000", "DMA payload bytes (≤ 65504)")});
        gridRow(bg, r++, "tx_inflight", {field("tx_inflight", "8", "0000", "Tx buffers in flight")});
        gridRow(bg, r++, "rt prio rx / tx", {field("rx_rt_prio", "0", "000", "RX thread RT priority"), field("tx_rt_prio", "0", "000", "TX thread RT priority")});
        gridRow(bg, r++, "cpu rx / tx", {field("rx_cpu", "-1", "000", "RX thread CPU (-1 any)"), field("tx_cpu", "-1", "000", "TX thread CPU")});
        auto *defb = ui::group("Defaults at open", "profile / use_case re-initialize the radio at open");
        auto *fg = new QGridLayout(defb);
        gridRow(fg, 0, "profile", {field("profile", "", "tx491_orx491____", "Profile at open (empty = keep)")});
        gridRow(fg, 1, "use_case", {field("use_case", "", "dpd_2t1r______", "Use case at open (empty = keep)")});
        gridRow(fg, 2, "default LO", {field("default_lo_mhz", "", "00000.000000", "LO at open in MHz (NEW)"), ui::newBadge()});
        auto *perm = ui::group("Permissions · what Soapy may change", "Enforced in the Soapy module / ownership layer (NEW)");
        auto *pg = new QGridLayout(perm);
        const char *items[] = {"LO", "Tx atten / ORx gain", "ORx input", "Tracking cals", "Profile / use case", "Init cal mask"};
        for (int i = 0; i < 6; i++) {
            auto *c = choice(QString("perm_%1").arg(i), i < 4 ? QStringList{"allowed", "locked"} : QStringList{"locked", "allowed"}, "Permission");
            gridRow(pg, i, items[i], {c});
        }
        auto *cli = ui::group("Active Soapy Clients", "From the ownership lock files (contract §4)");
        auto *ccl = new QVBoxLayout(cli);
        clients_ = ui::table({"Resource", "PID", "Process", "Purpose", "Since"}, 4);
        clients_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
        ui::fitTableHeight(clients_);
        ccl->addWidget(clients_);
        backend_ = ui::ro("lockfile:/run/kc705", "Ownership backend");
        auto *ref = ui::button("Refresh", "Re-read the lock files");
        ccl->addLayout(hbox({backend_, ref}));
        connect(ref, &QPushButton::clicked, this, [this] { refreshClients(); });
        grid->addWidget(dev, 0, 0, 2, 1);
        grid->addWidget(ch, 0, 1);
        grid->addWidget(buf, 1, 1);
        grid->addWidget(defb, 0, 2);
        grid->addWidget(perm, 1, 2);
        grid->addWidget(cli, 2, 0, 1, 3);
        return w;
    }

    QWidget *buildUhd()
    {
        auto *w = new QWidget;
        auto *g = new QGridLayout(w);
        g->addWidget(ui::roleLabel("Not implemented — requires FPGA + host changes", "warn"), 0, 0, 1, 2);
        const char *f[] = {"Device args", "Subdev spec", "Master clock", "OTW format", "Time / PPS sync"};
        for (int i = 0; i < 5; i++) {
            auto *e = ui::edit("", "0000000000000000", "Placeholder", false);
            e->setEnabled(false);
            gridRow(g, i + 1, f[i], {e});
        }
        w->setEnabled(false);
        return w;
    }

    void applyDefaults()
    {
        for (auto it = fields_.begin(); it != fields_.end(); ++it) it.value()->setText(defaults_.value(it.key()));
        for (auto it = choices_.begin(); it != choices_.end(); ++it) it.value()->setCurrentIndex(0);
    }
    void saveCfg()
    {
        QFile f(cfgPath_->text());
        if (!f.open(QIODevice::WriteOnly | QIODevice::Text)) {
            emit logLine("Drivers: cannot write " + cfgPath_->text());
            return;
        }
        QTextStream o(&f);
        o << "# SoapyKC705 settings written by talise-config\n";
        for (auto it = fields_.begin(); it != fields_.end(); ++it) o << it.key() << "=" << it.value()->text() << "\n";
        for (auto it = choices_.begin(); it != choices_.end(); ++it) o << it.key() << "=" << it.value()->currentText() << "\n";
    }
    void loadCfg()
    {
        QFile f(cfgPath_->text());
        if (!f.open(QIODevice::ReadOnly | QIODevice::Text)) {
            emit logLine("Drivers: cannot read " + cfgPath_->text());
            return;
        }
        while (!f.atEnd()) {
            const QString l = QString::fromUtf8(f.readLine()).trimmed();
            if (l.startsWith('#') || !l.contains('=')) continue;
            const QString k = l.section('=', 0, 0), val = l.section('=', 1);
            if (fields_.contains(k)) fields_[k]->setText(val);
            if (choices_.contains(k)) choices_[k]->setCurrentText(val);
        }
    }
    void refreshClients()
    {
        backend_->setFullText(QString::fromStdString(s_->ownership().backend()));
        const Resource res[] = {Resource::C2H, Resource::H2C, Resource::DDR3, Resource::CFG};
        clients_->setRowCount(4);
        for (int i = 0; i < 4; i++) {
            const auto o = s_->ownership().owner(res[i]);
            ui::setCell(clients_, i, 0, resourceName(res[i]));
            ui::setCell(clients_, i, 1, o.free ? "—" : QString::number(o.pid), {}, true);
            ui::setCell(clients_, i, 2, o.free ? "free" : QString::fromStdString(o.process) + (o.stale ? " (stale)" : ""));
            ui::setCell(clients_, i, 3, QString::fromStdString(o.purpose));
            ui::setCell(clients_, i, 4, o.sinceUnix ? QDateTime::fromSecsSinceEpoch(o.sinceUnix).toString("yyyy-MM-dd HH:mm:ss") : "—", {}, true);
        }
        ui::fitTableHeight(clients_);
    }
    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        if (++tick_ % 5 == 0) refreshClients();
    }

private:
    QMap<QString, QLineEdit *> fields_;
    QMap<QString, QComboBox *> choices_;
    QMap<QString, QString> defaults_;
    QLineEdit *cfgPath_;
    QTableWidget *clients_;
    ui::ElideLabel *backend_;
    int tick_ = 0;
};

// ---------------------------------------------------------------------------------------------------------------
class Eth1gSettings : public Page {
public:
    explicit Eth1gSettings(Session *s) : Page(s, "1GbE (RJ45)")
    {
        auto *layout = new QVBoxLayout(this);
        layout->addWidget(buildAddressing());
    }

    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        if (!feat_.hasRtl(contract::RTL_ETH1G) || !isVisible()) return;
        s_->postIfIdle("E1G status", [this](DeviceApi &api) {
            auto &t = api.dev().transport();
            const uint32_t st = t.read32(contract::e1g::STATUS), ip = t.read32(contract::e1g::IP_ADDR), m = t.read32(contract::e1g::NETMASK),
                           cfg = t.read32(contract::e1g::IP_CFG);
            QMetaObject::invokeMethod(this, [=] {
                link_->setFullText(st & 1 ? QString("up · %1 Mb/s").arg((st >> 1 & 3) == 2 ? 1000 : (st >> 1 & 3) == 1 ? 100 : 10) : "link down");
                eff_->setFullText(QString("%1 / %2 · %3").arg(ipText(ip), ipText(m), contract::e1g::ipStateName(cfg)));
            });
        });
    }

private:
    QWidget *buildAddressing()
    {
        auto *g = ui::group("Transport · 1GbE (RJ45) addressing", "Contract 1.1 §1.4.1: DHCP first; without a lease the board adopts the static fallback (default 192.168.50.254/24). "
                                                                 "Host side: Connect with addr=dhcp tries broadcast discovery first, then the fallback IP");
        auto *grid = new QGridLayout(g);
        dhcp_ = ui::check("DHCP", true, "E1G.CTRL.DHCP_EN (reset 1). Off = static fallback only");
        QSettings st("kc705", "talise-config");
        fbIp_ = ui::edit(st.value("eth1g/fallback_ip", "192.168.50.254").toString(), "000.000.000.000", "Fallback static IP (E1G.FALLBACK_IP, reset 192.168.50.254). Also used by the host when discovery finds nothing", false);
        fbMask_ = ui::edit(st.value("eth1g/fallback_mask", "255.255.255.0").toString(), "000.000.000.000", "E1G.FALLBACK_MASK (reset 255.255.255.0)", false);
        dhcpTo_ = ui::edit(st.value("eth1g/dhcp_timeout_ms", "30000").toString(), "0000000", "E1G.DHCP_TIMEOUT_MS: no lease within this → fallback", true);
        auto *saveHost = ui::button("Save (host)", "Store for the Transport combo (QSettings)");
        auto *writeBoard = ui::button("Write to board", "E1G.CTRL DHCP_EN, FALLBACK_IP, FALLBACK_MASK, DHCP_TIMEOUT_MS (needs SYS.FEATURES.ETH1G_DHCP)");
        auto *renew = ui::button("DHCP renew", "E1G.CTRL.DHCP_RENEW (w1p)");
        eff_ = ui::ro("192.168.50.254 / 255.255.255.0 · static fallback", "Effective E1G.IP_ADDR / NETMASK · IP_CFG state");
        link_ = ui::ro("link down", "E1G.STATUS");
        auto *pace = roText("1 Gb/s per direction", "CFG pacer: one bucket for readback (FPGA→host), one for load (host→FPGA) (contract 1.1)");
        int r = 0;
        grid->addWidget(dhcp_, r, 0);
        grid->addLayout(hbox({ui::dim("Fallback IP"), fbIp_, ui::dim("mask"), fbMask_, ui::dim("DHCP timeout"), dhcpTo_, ui::dim("ms")}), r++, 1);
        grid->addLayout(hbox({saveHost, writeBoard, renew, gate(rtl(contract::RTL_ETH1G_DHCP), {writeBoard, renew}, "RTL", "1GbE DHCP client (SYS.FEATURES.ETH1G_DHCP)")}), r++, 1);
        gridRow(grid, r++, "Effective", {eff_});
        gridRow(grid, r++, "Link", {link_});
        gridRow(grid, r++, "Pacer", {pace});
        grid->addWidget(ui::hint("Router: exclude .254 from the DHCP pool or reserve it for the board MAC", "contract §1.4.1 router note"), r++, 0, 1, 2);
        connect(saveHost, &QPushButton::clicked, this, [this] {
            uint32_t ip = 0, m = 0;
            const bool ok = ipParse(fbIp_->text(), ip), okm = ipParse(fbMask_->text(), m);
            ui::setFlag(fbIp_, "bad", !ok);
            ui::setFlag(fbMask_, "bad", !okm);
            if (!ok || !okm) return;
            QSettings st("kc705", "talise-config");
            st.setValue("eth1g/fallback_ip", ipText(ip));
            st.setValue("eth1g/fallback_mask", ipText(m));
            st.setValue("eth1g/dhcp_timeout_ms", dhcpTo_->text().trimmed());
            emit logLine("Transport: 1GbE fallback " + ipText(ip) + " saved");
        });
        connect(writeBoard, &QPushButton::clicked, this, [this] {
            uint32_t ip = 0, m = 0;
            if (!ipParse(fbIp_->text(), ip) || !ipParse(fbMask_->text(), m)) return;
            const uint32_t to = dhcpTo_->text().toUInt();
            const bool dh = dhcp_->isChecked();
            run("E1G addressing", [ip, m, to, dh](DeviceApi &api) {
                auto &t = api.dev().transport();
                t.write32(contract::e1g::FALLBACK_IP, ip);
                t.write32(contract::e1g::FALLBACK_MASK, m);
                t.write32(contract::e1g::DHCP_TIMEOUT_MS, to);
                const uint32_t c = t.read32(contract::e1g::CTRL);
                t.write32(contract::e1g::CTRL, dh ? (c | contract::e1g::CTRL_DHCP_EN) : (c & ~contract::e1g::CTRL_DHCP_EN));
            });
        });
        connect(renew, &QPushButton::clicked, this, [this] {
            run("DHCP renew", [](DeviceApi &api) {
                auto &t = api.dev().transport();
                t.write32(contract::e1g::CTRL, t.read32(contract::e1g::CTRL) | contract::e1g::CTRL_DHCP_RENEW);
            });
        });
        return g;
    }

    QLineEdit *fbIp_, *fbMask_, *dhcpTo_;
    QCheckBox *dhcp_;
    ui::ElideLabel *eff_, *link_;
};

// EEPROM: read only. Example image (FRU v1.0, checksums valid) until a real read happens.
std::vector<uint8_t> exampleFru()
{
    std::vector<uint8_t> img(256, 0xFF);
    auto tl = [](std::vector<uint8_t> &a, const std::string &s) {
        a.push_back(uint8_t(0xC0 | s.size()));
        a.insert(a.end(), s.begin(), s.end());
    };
    std::vector<uint8_t> board{0x01, 0x00, 0x19};
    const uint32_t minutes = 15000000; // 2024-07-08
    board.push_back(uint8_t(minutes));
    board.push_back(uint8_t(minutes >> 8));
    board.push_back(uint8_t(minutes >> 16));
    tl(board, "Analog Devices");
    tl(board, "EXAMPLE ADRV9008-2 EVM");
    tl(board, "EXAMPLE0001");
    tl(board, "EXAMPLE-PN");
    tl(board, "");
    board.push_back(0xC1);
    while ((board.size() + 1) % 8) board.push_back(0);
    board[1] = uint8_t((board.size() + 1) / 8);
    uint8_t sum = 0;
    for (auto b : board) sum = uint8_t(sum + b);
    board.push_back(uint8_t(-sum));
    std::vector<uint8_t> hdr{0x01, 0, 0, 1, 0, uint8_t(1 + board.size() / 8), 0};
    sum = 0;
    for (auto b : hdr) sum = uint8_t(sum + b);
    hdr.push_back(uint8_t(-sum));
    // DC Load record (VITA 57.1 type 0x02): VADJ 2.5 V nom, 2.375–2.625 V, 0 mV ripple, 0–1000 mA
    std::vector<uint8_t> dc{0x00, 250 & 0xFF, 0, 237, 0, 6, 1, 0, 0, 0, 0, 0xE8, 0x03};
    dc[1] = 250 & 0xFF; dc[2] = 0; dc[3] = 237 & 0xFF; dc[4] = 0; dc[5] = 6; dc[6] = 1;
    sum = 0;
    for (auto b : dc) sum = uint8_t(sum + b);
    std::vector<uint8_t> mr{0x02, 0x82, uint8_t(dc.size()), uint8_t(-sum), 0};
    sum = 0;
    for (int i = 0; i < 4; i++) sum = uint8_t(sum + mr[size_t(i)]);
    mr[4] = uint8_t(-sum);
    mr.insert(mr.end(), dc.begin(), dc.end());
    std::copy(hdr.begin(), hdr.end(), img.begin());
    std::copy(board.begin(), board.end(), img.begin() + 8);
    std::copy(mr.begin(), mr.end(), img.begin() + 8 + long(board.size()));
    return img;
}

class EepromPage : public Page {
public:
    explicit EepromPage(Session *s) : Page(s, "EEPROM")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *tb = new QHBoxLayout;
        dev_ = ui::combo({"FMC HPC · 0x50 (CH1)", "FMC LPC · 0x50 (CH2)", "KC705 · 0x54 (CH3)"}, "EEPROM_READ target (contract §2.4): CH1 = FMC HPC EVM ID EEPROM @0x50 via PCA9548 CH1; CH2 = FMC LPC @0x50; CH3 = KC705 M24C08 @0x54");
        auto *scan = ui::button("Scan I²C", "I2C_SCAN on the selected PCA9548 channel (read probes only)");
        auto *read = ui::button("Read", "EEPROM_READ 256 B (1 KiB for the M24C08)");
        auto *verify = ui::button("Verify", "Read again and compare");
        ack_ = new ui::Led;
        example_ = ui::roleLabel("EXAMPLE DATA — not read from hardware", "example", "Shown until a real EEPROM_READ succeeds");
        auto *exp = ui::button("Export…", "Save as .bin / Intel HEX / JSON (host side only, nothing is written to the EEPROM)");
        fmt_ = ui::combo({"Binary (.bin)", "Intel HEX", "JSON"}, "Export format");
        for (QWidget *w : {(QWidget *)ui::dim("Device"), (QWidget *)dev_, (QWidget *)scan, (QWidget *)read, (QWidget *)verify, (QWidget *)ack_, (QWidget *)ui::dim("ACK"),
                           (QWidget *)example_})
            tb->addWidget(w);
        tb->addStretch(1);
        tb->addWidget(fmt_);
        tb->addWidget(exp);
        tb->addWidget(gate(fw(contract::FW_I2C, contract::op::EEPROM_READ), {scan, read, verify}, "FW", "I2C read (fw_features.I2C)"));
        v->addLayout(tb);
        auto *top = new QHBoxLayout;
        auto *dg = ui::group("Device", "Bus path, address, part");
        auto *dgl = new QGridLayout(dg);
        path_ = ui::ro("PCA9548 @0x74 · CH1 FMC_HPC_IIC", "I²C path");
        addr_ = ui::ro("0x50 (GA0 = GA1 = 0)", "7-bit address");
        part_ = ui::ro("U702 M24C02 · 256 B", "Device type / capacity");
        checks_ = ui::ro("header ok · board ok · multirecord ok", "FRU checksums");
        last_ = ui::ro("never", "Last successful read");
        gridRow(dgl, 0, "Path", {path_});
        gridRow(dgl, 1, "Address", {addr_});
        gridRow(dgl, 2, "Part", {part_});
        gridRow(dgl, 3, "WP pin", {roText("not readable", "Write-protect pin state cannot be read")});
        gridRow(dgl, 4, "FRU checks", {checks_});
        gridRow(dgl, 5, "Last read", {last_});
        top->addWidget(dg, 1);
        auto *bg = ui::group("Decoded FRU · Board Info", "IPMI FRU v1.0 Board Info area");
        auto *bgl = new QVBoxLayout(bg);
        board_ = ui::table({"Field", "Value"}, 7);
        board_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        ui::fitTableHeight(board_);
        bgl->addWidget(board_);
        top->addWidget(bg, 1);
        auto *mg = ui::group("MultiRecord Area", "Records (type, length, checksums) and VITA 57.1 DC Load / DC Output decode");
        auto *mgl = new QVBoxLayout(mg);
        recs_ = ui::table({"Type", "Name", "Len", "Checks"}, 4);
        recs_->horizontalHeader()->setSectionResizeMode(1, QHeaderView::Stretch);
        ui::fitTableHeight(recs_);
        dc_ = ui::table({"DC", "Nom V", "Min V", "Max V", "Rip mV", "Imin mA", "Imax mA"}, 2);
        dc_->horizontalHeader()->setSectionResizeMode(0, QHeaderView::Stretch);
        ui::fitTableHeight(dc_);
        mgl->addWidget(recs_);
        mgl->addWidget(dc_);
        top->addWidget(mg, 1);
        v->addLayout(top);
        auto *rg = ui::group("Raw", "Hex + ASCII");
        auto *rgl = new QVBoxLayout(rg);
        hex_ = new QPlainTextEdit;
        hex_->setReadOnly(true);
        hex_->setFont(ui::monoFont());
        hex_->setLineWrapMode(QPlainTextEdit::NoWrap);
        hex_->setMinimumHeight(300);
        rgl->addWidget(hex_);
        v->addWidget(rg, 1);
        log_ = ui::ro("—", "Operation log (scan / read only)");
        v->addWidget(log_);
        connect(dev_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) {
            showDevice(i);
            showImage(exampleFru(), true); // never leave another device's bytes under this one's name
            last_->setFullText("never");
            if (canRead_) doRead(false);
        });
        connect(read, &QPushButton::clicked, this, [this] { doRead(false); });
        connect(verify, &QPushButton::clicked, this, [this] { doRead(true); });
        connect(scan, &QPushButton::clicked, this, [this] {
            const uint32_t ch = uint32_t(dev_->currentIndex() + 1);
            run("I2C_SCAN", [this, ch](DeviceApi &api) {
                const auto acks = api.i2cScan(0, ch);
                QStringList l;
                for (size_t a = 0; a < acks.size(); a++)
                    if (acks[a]) l << QString("0x%1").arg(a, 2, 16, QChar('0'));
                QMetaObject::invokeMethod(this, [this, l] { showResult(log_, "I2C_SCAN ACK", l.isEmpty() ? QString() : QString()); log_->setFullText("I2C_SCAN ACK: " + (l.isEmpty() ? QString("none") : l.join(" "))); });
            }, [this](const QString &e) { if (!e.isEmpty()) showResult(log_, "I2C_SCAN", e); });
        });
        connect(exp, &QPushButton::clicked, this, [this] { doExport(); });
        showDevice(0);
        showImage(exampleFru(), true);
    }

    // the real contents as soon as the board can give them (read only)
    void onFeatures(const Features &f) override
    {
        Page::onFeatures(f);
        const bool can = f.hasFw(contract::FW_I2C);
        const bool first = can && !canRead_;
        canRead_ = can;
        if (first) doRead(false);
    }

    void showDevice(int i)
    {
        const char *paths[] = {"PCA9548 @0x74 · CH1 FMC_HPC_IIC", "PCA9548 @0x74 · CH2 FMC_LPC_IIC", "PCA9548 @0x74 · CH3 EEPROM_IIC"};
        const char *addrs[] = {"0x50 (GA0 = GA1 = 0)", "0x50", "0x54–0x57"};
        const char *parts[] = {"U702 M24C02 · 256 B", "FMC FRU EEPROM", "M24C08 · 1 KiB"};
        path_->setFullText(paths[i]);
        addr_->setFullText(addrs[i]);
        part_->setFullText(parts[i]);
    }

    void showImage(const std::vector<uint8_t> &img, bool example)
    {
        img_ = img;
        example_->setVisible(example);
        const auto f = decodeFru(img);
        checks_->setFullText(f.blank ? "blank (all 0xFF / 0x00)" : QString("header %1 · board %2 · multirecord %3").arg(f.headerOk ? "ok" : "BAD", f.boardOk ? "ok" : (f.boardPresent ? "BAD" : "—"), f.multiOk ? "ok" : "BAD"));
        const QString vals[] = {QString::number(f.language), QString("%1 (0x%2)").arg(QString::fromStdString(f.mfgDate)).arg(f.mfgMinutes, 6, 16, QChar('0')),
                                QString::fromStdString(f.manufacturer), QString::fromStdString(f.productName), QString::fromStdString(f.serial),
                                QString::fromStdString(f.partNumber), QString::fromStdString(f.fruFileId)};
        const char *names[] = {"Language", "Mfg date", "Manufacturer", "Product", "Serial", "Part number", "FRU file ID"};
        for (int i = 0; i < 7; i++) {
            ui::setCell(board_, i, 0, names[i]);
            ui::setCell(board_, i, 1, vals[i].isEmpty() ? "—" : vals[i], {}, true);
        }
        recs_->setRowCount(int(f.records.size()));
        for (int i = 0; i < int(f.records.size()); i++) {
            const auto &r = f.records[size_t(i)];
            ui::setCell(recs_, i, 0, hex32(r.type, 2), {}, true);
            ui::setCell(recs_, i, 1, QString::fromStdString(r.name));
            ui::setCell(recs_, i, 2, QString::number(r.length), {}, true);
            ui::setCell(recs_, i, 3, r.headerOk && r.dataOk ? "ok" : "BAD", r.headerOk && r.dataOk ? QColor("#5ad18a") : QColor("#ff6666"));
        }
        ui::fitTableHeight(recs_);
        dc_->setRowCount(int(f.dc.size()));
        for (int i = 0; i < int(f.dc.size()); i++) {
            const auto &d = f.dc[size_t(i)];
            ui::setCell(dc_, i, 0, QString("%1 #%2").arg(d.load ? "Load" : "Output").arg(d.outputNumber));
            const QString c[] = {QString::number(d.nomV, 'f', 3), QString::number(d.minV, 'f', 3), QString::number(d.maxV, 'f', 3), QString::number(d.rippleMv),
                                 QString::number(d.minMa), QString::number(d.maxMa)};
            for (int k = 0; k < 6; k++) ui::setCell(dc_, i, k + 1, c[k], {}, true, Qt::AlignRight | Qt::AlignVCenter);
        }
        ui::fitTableHeight(dc_);
        QString h;
        for (size_t o = 0; o < img.size(); o += 16) {
            QString hx, as;
            for (size_t k = 0; k < 16 && o + k < img.size(); k++) {
                const uint8_t b = img[o + k];
                hx += QString("%1 ").arg(b, 2, 16, QChar('0')).toUpper();
                as += (b >= 32 && b < 127) ? QChar(b) : QChar('.');
            }
            h += QString("%1  %2 %3\n").arg(o, 4, 16, QChar('0')).arg(hx, -48).arg(as);
        }
        hex_->setPlainText(h);
    }

    void doRead(bool verify)
    {
        const uint32_t target = uint32_t(dev_->currentIndex());
        const uint32_t len = target == 2 ? 1024 : 256;
        run(verify ? "EEPROM verify" : "EEPROM_READ", [this, target, len, verify](DeviceApi &api) {
            std::vector<uint8_t> img;
            for (uint32_t off = 0; off < len; off += 256) {
                const auto b = api.eepromRead(target, off, std::min<uint32_t>(256, len - off));
                img.insert(img.end(), b.begin(), b.end());
            }
            QMetaObject::invokeMethod(this, [this, img, verify] {
                ack_->setState(ui::Led::Green);
                if (verify) {
                    const bool same = !example_->isVisible() && img == img_;
                    log_->setFullText(same ? "Verify: identical" : "Verify: DIFFERENT from the last read");
                    return;
                }
                showImage(img, false);
                last_->setFullText(QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));
                log_->setFullText(QString("EEPROM_READ %1 B ok").arg(img.size()));
            });
        }, [this](const QString &e) {
            if (!e.isEmpty()) {
                ack_->setState(ui::Led::Red);
                showResult(log_, "EEPROM_READ", e);
            }
        });
    }

    void doExport()
    {
        const int f = fmt_->currentIndex();
        const QString suf = f == 0 ? "bin" : f == 1 ? "hex" : "json";
        const QString path = QFileDialog::getSaveFileName(this, "Export EEPROM", QString("eeprom%1.%2").arg(example_->isVisible() ? "_EXAMPLE" : "", suf));
        if (path.isEmpty()) return;
        QFile out(path);
        if (!out.open(QIODevice::WriteOnly)) return;
        if (f == 0) out.write(reinterpret_cast<const char *>(img_.data()), qint64(img_.size()));
        else if (f == 1) out.write(QByteArray::fromStdString(toIntelHex(img_)));
        else out.write(QByteArray::fromStdString(fruToJson(decodeFru(img_), img_, dev_->currentText().toStdString() + (example_->isVisible() ? " (EXAMPLE DATA)" : ""))));
    }

private:
    bool canRead_ = false;
    QComboBox *dev_, *fmt_;
    ui::Led *ack_;
    QLabel *example_;
    ui::ElideLabel *path_, *addr_, *part_, *checks_, *last_, *log_;
    QTableWidget *board_, *recs_, *dc_;
    QPlainTextEdit *hex_;
    std::vector<uint8_t> img_;
};

// ---------------------------------------------------------------------------------------------------------------
struct RmField {
    QString name, bits, desc;
};
struct RmReg {
    QString name, access, desc;
    uint32_t offset = 0;
    QList<RmField> fields;
};
struct RmBlock {
    QString name, desc;
    uint32_t base = 0;
    QList<RmReg> regs;
    bool contract = false;
};

QString yamlVal(const QString &s, const QString &key)
{
    const QRegularExpression re(key + R"RX(:\s*("([^"]*)"|'([^']*)'|[^,}]+))RX");
    const auto m = re.match(s);
    if (!m.hasMatch()) return {};
    if (m.capturedLength(2)) return m.captured(2);
    if (m.capturedLength(3)) return m.captured(3);
    return m.captured(1).trimmed();
}

QList<RmBlock> parseRegmap(const QString &yaml)
{
    QList<RmBlock> out;
    RmBlock *b = nullptr;
    RmReg *r = nullptr;
    bool inFields = false;
    for (const QString &raw : yaml.split('\n')) {
        const QString line = raw.section('#', 0, 0).trimmed().isEmpty() && raw.contains('#') ? QString() : raw;
        const int ind = int(line.indexOf(QRegularExpression("\\S")));
        if (ind < 0) continue;
        const QString t = line.trimmed();
        if (ind == 2 && t.startsWith("- name:")) {
            out.append(RmBlock{t.mid(7).trimmed(), {}, 0, {}, false});
            b = &out.last();
            r = nullptr;
            inFields = false;
            continue;
        }
        if (!b) continue;
        if (ind == 4 && t.startsWith("base:")) b->base = t.mid(5).trimmed().section(' ', 0, 0).toUInt(nullptr, 0);
        else if (ind == 4 && t.startsWith("desc:")) b->desc = t.mid(5).trimmed();
        else if (ind == 6 && t.startsWith("- {")) {
            b->regs.append(RmReg{yamlVal(t, "name"), yamlVal(t, "access"), yamlVal(t, "desc"), yamlVal(t, "offset").toUInt(nullptr, 0), {}});
            r = &b->regs.last();
            inFields = false;
        } else if (ind == 6 && t.startsWith("- name:")) {
            b->regs.append(RmReg{t.mid(7).trimmed(), {}, {}, 0, {}});
            r = &b->regs.last();
            inFields = false;
        } else if (r && ind == 8 && t.startsWith("offset:")) r->offset = t.mid(7).trimmed().section(' ', 0, 0).toUInt(nullptr, 0);
        else if (r && ind == 8 && t.startsWith("access:")) r->access = t.mid(7).trimmed();
        else if (r && ind == 8 && t.startsWith("desc:")) r->desc = t.mid(5).trimmed();
        else if (r && ind == 8 && t.startsWith("fields:")) inFields = true;
        else if (r && inFields && ind >= 10 && t.startsWith("- {")) r->fields.append(RmField{yamlVal(t, "name"), yamlVal(t, "bits"), yamlVal(t, "desc")});
    }
    // Contract v1.1 additions (pending RTL: read 0 on today's images)
    out.append(RmBlock{"SYS+ (contract)", "SYS additions §1.1", 0, {{"FEATURES", "ro", "RTL feature bits", 0x34, {}}, {"CONTRACT_VERSION", "ro", "", 0x38, {}}, {"FW_FEATURES", "ro", "", 0x3C, {}}, {"PKT_CLK_HZ", "ro", "", 0x40, {}}}, true});
    out.append(RmBlock{"MON (contract)", "Telemetry mirror §1.5", 0xA000, {{"BLOCK_ID", "ro", "", 0, {}}, {"SEQ", "ro", "", 4, {}}, {"VALID", "ro", "", 8, {}}, {"FPGA_TEMP_MC", "ro", "", 0x10, {}}, {"AD_TEMP_MC", "ro", "", 0x40, {}}, {"AD9528_STAT", "ro", "", 0xA0, {}}, {"PMBUS_VALID", "ro", "", 0xC4, {}}}, true});
    out.append(RmBlock{"CFG (contract)", "Config channel §1.3", 0xC000, {{"BLOCK_ID", "ro", "", 0, {}}, {"CTRL", "rw", "RB_ROUTE LD_ROUTE PACE_EN LINK[5:4]", 4, {}}, {"CMD", "w1p", "", 8, {}}, {"STATUS", "ro", "", 0xC, {}}, {"RATE_Q", "rw", "Q8.24 bytes / pkt_clk", 0x10, {}}, {"OWNER", "rw", "", 0x44, {}}, {"THRU_BPS", "ro", "", 0x48, {}}, {"RATE_Q_TX", "rw", "1.1", 0x4C, {}}, {"RATE_Q_RX", "rw", "1.1", 0x50, {}}}, true});
    out.append(RmBlock{"E1G (contract)", "1GbE RJ45 §1.4", 0xD000, {{"BLOCK_ID", "ro", "", 0, {}}, {"CTRL", "rw", "EN PHY_RESET PROMISC DHCP_EN - DHCP_RENEW", 4, {}}, {"STATUS", "ro", "", 8, {}}, {"IP_CFG", "ro", "", 0xC, {}}, {"IP_ADDR", "ro", "", 0x18, {}}, {"NETMASK", "ro", "", 0x1C, {}}, {"GATEWAY", "ro", "", 0x20, {}}, {"FALLBACK_IP", "rw", "", 0x2C, {}}, {"FALLBACK_MASK", "rw", "", 0x30, {}}, {"DHCP_TIMEOUT_MS", "rw", "", 0x34, {}}}, true});
    return out;
}

class RegistersPage : public Page {
public:
    explicit RegistersPage(Session *s) : Page(s, "Registers")
    {
        blocks_ = parseRegmap(QString::fromUtf8(kRegmapYaml));
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        auto *banner = new QFrame;
        banner->setProperty("role", "banner-err");
        auto *bh = new QHBoxLayout(banner);
        bh->addWidget(ui::roleLabel("EXPERT", "err", "Raw register / SPI / RPC access. Every write is logged"));
        bh->addWidget(ui::dim("raw access · writes are logged · no GUI validation"), 1);
        v->addWidget(banner);
        auto *h = new QHBoxLayout;
        tree_ = new QTreeWidget;
        tree_->setHeaderLabels({"Block", "Base"});
        tree_->setMinimumWidth(220);
        tree_->setMaximumWidth(280);
        for (int i = 0; i < blocks_.size(); i++) {
            auto *it = new QTreeWidgetItem(tree_, {blocks_[i].name, hex32(blocks_[i].base)});
            it->setData(0, Qt::UserRole, i);
            it->setToolTip(0, blocks_[i].desc);
            if (blocks_[i].contract) it->setForeground(0, QColor("#f5c542"));
        }
        new QTreeWidgetItem(tree_, {"Talise SPI (dev 0)", "SPI_READ"});
        new QTreeWidgetItem(tree_, {"AD9528 SPI (dev 1)", "SPI_READ"});
        tree_->resizeColumnToContents(0);
        h->addWidget(tree_);
        auto *mid = new QVBoxLayout;
        regs_ = ui::table({"Offset", "Name", "Acc", "Value", "Description"}, 0);
        regs_->horizontalHeader()->setSectionResizeMode(4, QHeaderView::Stretch);
        regs_->setMinimumHeight(360);
        auto *readB = ui::button("Read block", "Read every register of the selected block");
        autoRef_ = ui::check("Auto-refresh", false, "Re-read the selected block with the 1 s poll");
        auto *snap = ui::button("Snapshot", "Remember the current values");
        auto *cmp = ui::button("Compare", "Highlight registers that changed since the snapshot");
        auto *exp = ui::button("Export…", "Save the table as CSV");
        mid->addLayout(hbox({readB, autoRef_, snap, cmp, exp}));
        mid->addWidget(regs_, 1);
        fields_ = ui::table({"Bits", "Field", "Value", "Description"}, 0);
        fields_->horizontalHeader()->setSectionResizeMode(3, QHeaderView::Stretch);
        fields_->setMinimumHeight(140);
        mid->addWidget(fields_);
        h->addLayout(mid, 3);
        auto *right = new QVBoxLayout;
        right->addWidget(buildRaw());
        right->addWidget(buildRpc());
        auto *hg = ui::group("History", "All register / SPI / RPC writes of this session");
        auto *hl = new QVBoxLayout(hg);
        hist_ = new QPlainTextEdit;
        hist_->setReadOnly(true);
        hist_->setFont(ui::monoFont());
        hist_->setMinimumHeight(120);
        hl->addWidget(hist_);
        right->addWidget(hg, 1);
        h->addLayout(right, 2);
        v->addLayout(h, 1);
        connect(tree_, &QTreeWidget::currentItemChanged, this, [this](QTreeWidgetItem *it, QTreeWidgetItem *) { selectBlock(it); });
        connect(readB, &QPushButton::clicked, this, [this] { readBlock(); });
        connect(regs_, &QTableWidget::currentCellChanged, this, [this](int r, int, int, int) { showFields(r); });
        connect(snap, &QPushButton::clicked, this, [this] { snapshot_ = values_; });
        connect(cmp, &QPushButton::clicked, this, [this] { compare(); });
        connect(exp, &QPushButton::clicked, this, [this] {
            const QString f = QFileDialog::getSaveFileName(this, "Export", "registers.csv", "CSV (*.csv)");
            if (f.isEmpty()) return;
            QFile out(f);
            if (!out.open(QIODevice::WriteOnly | QIODevice::Text)) return;
            QTextStream o(&out);
            for (int r = 0; r < regs_->rowCount(); r++) o << regs_->item(r, 0)->text() << "," << regs_->item(r, 1)->text() << "," << regs_->item(r, 3)->text() << "\n";
        });
        tree_->setCurrentItem(tree_->topLevelItem(0));
    }

    QWidget *buildRaw()
    {
        auto *g = ui::group("Raw Access", "FPGA BAR / UDP register space, or Talise / AD9528 SPI (SPI_READ / SPI_WRITE, fw_features.SPI_RAW)");
        auto *grid = new QGridLayout(g);
        space_ = ui::combo({"FPGA regs", "Talise SPI", "AD9528 SPI"}, "Address space");
        addr_ = ui::edit("0x00000000", "0x00000000", "Address (hex)", false);
        val_ = ui::edit("0x00000000", "0x00000000", "Value (hex)", false);
        auto *rd = ui::button("Read", "Read");
        auto *wr = ui::button("Write", "Write (asks for confirmation, logged)", "warn");
        rawRes_ = ui::ro("—", "Result");
        gridRow(grid, 0, "Space", {space_});
        gridRow(grid, 1, "Addr", {addr_, rd});
        gridRow(grid, 2, "Value", {val_, wr});
        gridRow(grid, 3, "Result", {rawRes_});
        spiBadge_ = ui::pendingBadge("FW", "SPI_READ / SPI_WRITE (fw_features.SPI_RAW)");
        grid->addWidget(spiBadge_, 4, 1);
        connect(rd, &QPushButton::clicked, this, [this] {
            const uint32_t a = addr_->text().toUInt(nullptr, 0);
            const int sp = space_->currentIndex();
            run("raw read", [this, a, sp](DeviceApi &api) {
                uint32_t v = 0;
                if (sp == 0) v = api.dev().transport().read32(a);
                else v = api.spiRead(uint32_t(sp - 1), a, 1).at(0);
                QMetaObject::invokeMethod(this, [this, v, sp] { rawRes_->setFullText(sp ? hex32(v, 2) : hex32(v)); val_->setText(sp ? hex32(v, 2) : hex32(v)); });
            }, [this](const QString &e) { if (!e.isEmpty()) showResult(rawRes_, "read", e); });
        });
        connect(wr, &QPushButton::clicked, this, [this] {
            const uint32_t a = addr_->text().toUInt(nullptr, 0), v = val_->text().toUInt(nullptr, 0);
            const int sp = space_->currentIndex();
            const QString what = QString("%1 %2 ← %3").arg(space_->currentText(), hex32(a), hex32(v));
            if (!qApp->property("tcfgNoConfirm").toBool() && QMessageBox::warning(this, "Expert write", "Write " + what + "?", QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            hist_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss  ") + "WRITE " + what);
            run("raw write", [a, v, sp](DeviceApi &api) {
                if (sp == 0) api.dev().transport().write32(a, v);
                else api.spiWrite(uint32_t(sp - 1), a, v);
            }, [this](const QString &e) { showResult(rawRes_, "write", e); });
        });
        return g;
    }

    QWidget *buildRpc()
    {
        auto *g = ui::group("RPC Console", "Any opcode + hex arguments (asks for confirmation; logged)");
        auto *grid = new QGridLayout(g);
        op_ = ui::edit("0x0002", "0x0000", "Opcode (hex)", false);
        args_ = ui::edit("", "0x00000000 0x00000000 0x00000000", "Arguments: hex words separated by spaces or commas", false);
        job_ = ui::check("job", false, "Wait for the job (JOB_STARTED → JOB_STATUS)");
        auto *send = ui::button("Send", "Send the RPC");
        rpcRes_ = ui::ro("—", "Reply status + words");
        gridRow(grid, 0, "Opcode", {op_, job_, send});
        gridRow(grid, 1, "Args", {args_});
        gridRow(grid, 2, "Reply", {rpcRes_});
        connect(send, &QPushButton::clicked, this, [this] {
            const uint16_t op = uint16_t(op_->text().toUInt(nullptr, 0));
            std::vector<uint32_t> a;
            for (const QString &w : args_->text().split(QRegularExpression("[,\\s]+"), Qt::SkipEmptyParts)) a.push_back(w.toUInt(nullptr, 0));
            const bool job = job_->isChecked();
            const QString what = QString("RPC %1 [%2]").arg(hex32(op, 4), args_->text());
            if (!qApp->property("tcfgNoConfirm").toBool() && QMessageBox::warning(this, "RPC console", "Send " + what + "?\nSome opcodes change the radio or transmit.", QMessageBox::Yes | QMessageBox::Cancel, QMessageBox::Cancel) != QMessageBox::Yes) return;
            hist_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss  ") + what);
            run(what, [this, op, a, job](DeviceApi &api) {
                QString out;
                if (job) {
                    api.callJob(op, a, 120.0);
                    out = "job done";
                } else {
                    const auto r = api.call(op, a);
                    QStringList l;
                    for (auto x : r.words) l << hex32(x);
                    out = "OK · " + l.join(" ");
                }
                QMetaObject::invokeMethod(this, [this, out] { rpcRes_->setFullText(out); });
            }, [this](const QString &e) { if (!e.isEmpty()) showResult(rpcRes_, "RPC", e); });
        });
        return g;
    }

    void selectBlock(QTreeWidgetItem *it)
    {
        if (!it) return;
        const QVariant d = it->data(0, Qt::UserRole);
        cur_ = d.isValid() ? d.toInt() : -1;
        if (cur_ < 0) {
            space_->setCurrentIndex(it->text(0).startsWith("Talise") ? 1 : 2);
            regs_->setRowCount(0);
            return;
        }
        space_->setCurrentIndex(0);
        const auto &b = blocks_[cur_];
        regs_->setRowCount(int(b.regs.size()));
        for (int r = 0; r < b.regs.size(); r++) {
            const auto &g = b.regs[r];
            ui::setCell(regs_, r, 0, hex32(b.base + g.offset, 5), {}, true);
            ui::setCell(regs_, r, 1, g.name);
            ui::setCell(regs_, r, 2, g.access, QColor("#9aa3ae"));
            ui::setCell(regs_, r, 3, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
            ui::setCell(regs_, r, 4, g.desc, QColor("#9aa3ae"));
            regs_->item(r, 4)->setToolTip(g.desc);
        }
        values_.clear();
        fields_->setRowCount(0);
        if (connected_) readBlock();
    }

    void readBlock()
    {
        if (cur_ < 0) return;
        std::vector<uint32_t> addrs;
        for (const auto &g : blocks_[cur_].regs) addrs.push_back(blocks_[cur_].base + g.offset);
        const int blk = cur_;
        s_->post("register block", [this, addrs, blk](DeviceApi &api) {
            std::vector<uint32_t> vals;
            for (auto a : addrs) {
                try { vals.push_back(api.dev().transport().read32(a)); } catch (...) { vals.push_back(0xDEADBEEF); }
            }
            QMetaObject::invokeMethod(this, [this, vals, blk] {
                if (blk != cur_) return;
                values_ = vals;
                for (int r = 0; r < int(vals.size()) && r < regs_->rowCount(); r++) ui::setCell(regs_, r, 3, hex32(vals[size_t(r)]), {}, true, Qt::AlignRight | Qt::AlignVCenter);
                showFields(regs_->currentRow());
            });
        });
    }

    void showFields(int r)
    {
        if (cur_ < 0 || r < 0 || r >= blocks_[cur_].regs.size()) return;
        const auto &g = blocks_[cur_].regs[r];
        const uint32_t v = r < int(values_.size()) ? values_[size_t(r)] : 0;
        fields_->setRowCount(int(g.fields.size()));
        for (int i = 0; i < g.fields.size(); i++) {
            const auto &f = g.fields[i];
            const QStringList p = f.bits.split(':');
            const int hi = p[0].toInt(), lo = p.size() > 1 ? p[1].toInt() : hi;
            const uint32_t m = (hi - lo >= 31) ? 0xFFFFFFFFu : ((1u << (hi - lo + 1)) - 1u);
            ui::setCell(fields_, i, 0, f.bits, {}, true);
            ui::setCell(fields_, i, 1, f.name);
            ui::setCell(fields_, i, 2, r < int(values_.size()) ? hex32((v >> lo) & m, 1) : "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
            ui::setCell(fields_, i, 3, f.desc, QColor("#9aa3ae"));
        }
    }

    void compare()
    {
        for (int r = 0; r < int(values_.size()) && r < int(snapshot_.size()); r++)
            ui::setCell(regs_, r, 3, hex32(values_[size_t(r)]), values_[size_t(r)] != snapshot_[size_t(r)] ? QColor("#f5c542") : QColor(), true, Qt::AlignRight | Qt::AlignVCenter);
    }

    void onFeatures(const Features &f) override
    {
        Page::onFeatures(f);
        spiBadge_->setVisible(!f.hasFw(contract::FW_SPI_RAW));
    }
    void onConnected() override { readBlock(); }
    void onSnapshot(const Snapshot &s) override
    {
        if (s.valid && autoRef_->isChecked() && isVisible()) readBlock();
    }

private:
    QList<RmBlock> blocks_;
    QTreeWidget *tree_;
    QTableWidget *regs_, *fields_;
    QCheckBox *autoRef_, *job_;
    QComboBox *space_;
    QLineEdit *addr_, *val_, *op_, *args_;
    ui::ElideLabel *rawRes_, *rpcRes_;
    QPlainTextEdit *hist_;
    QLabel *spiBadge_;
    std::vector<uint32_t> values_, snapshot_;
    int cur_ = -1;
};

} // namespace

Page *makeDriversPage(Session *s) { return new DriversPage(s); }
Page *makeEepromPage(Session *s) { return new EepromPage(s); }
Page *makeRegistersPage(Session *s) { return new RegistersPage(s); }

Page *makeEth1gSettings(Session *s) { return new Eth1gSettings(s); }
