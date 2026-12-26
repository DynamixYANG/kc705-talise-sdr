// SPDX-License-Identifier: MIT
// Init tab (png/01_init.png, design.md §3.1): device identity, profile / use case, JESD config, coarse init cals,
// clocks; 9-step progress; locked after INIT, Re-init path.
#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QElapsedTimer>
#include <QMessageBox>
#include <QPlainTextEdit>

#include "Common.hpp"
#include "Pages.hpp"

using namespace tcfg;
using kc705::UseCaseInfo;
namespace {

const char *kStepNames[] = {"CLOCKS", "TALISE_INIT", "ARM_LOAD", "RF_PLL", "INIT_CALS", "JESD_LINK", "LINK_CHECK", "TRACK_CALS", "READY"};
const char *kStepTips[] = {
    "Si5324 (10GbE refclk) + AD9528 device clock / SYSREF, wait for PLL lock",
    "Reset ADRV9008, TALISE_openHw, TALISE_initialize (profile + ORx input), CLKPLL lock, MCS",
    "TALISE_initArm, stream processor, ARM firmware, checksum",
    "Set RF PLL, wait for lock",
    "TALISE_runInitCals (PAs off), TALISE_waitInitCals",
    "SYSREF to framer B / deframer A, FPGA links, SYSREF",
    "CGS / ILAS / DATA on both sides",
    "Enable tracking cals, radio on, pin mode, default gains",
    "Bring-up complete"};

class InitPage : public Page {
public:
    explicit InitPage(Session *s) : Page(s, "Init")
    {
        auto *v = new QVBoxLayout(this);
        v->setContentsMargins(8, 8, 8, 8);
        v->setSpacing(8);
        v->addWidget(buildBanner());
        auto *top = new QHBoxLayout;
        top->addWidget(buildDevice(), 3);
        top->addWidget(buildProgress(), 2);
        v->addLayout(top);
        auto *mid = new QHBoxLayout;
        mid->addWidget(buildProfile(), 3);
        mid->addWidget(buildJesd(), 3);
        mid->addWidget(buildCals(), 3);
        mid->addWidget(buildClocks(), 3);
        v->addLayout(mid);
        auto *lg = ui::group("Init Log", "Per-step log: INIT_LOG or GUI-side timestamps of the STATUS steps");
        auto *ll = new QVBoxLayout(lg);
        initLog_ = new QPlainTextEdit;
        initLog_->setReadOnly(true);
        initLog_->setFont(ui::monoFont());
        initLog_->setMinimumHeight(130);
        ll->addWidget(initLog_);
        v->addWidget(lg, 1);
        setLocked(false);
    }

    void onConnected() override
    {
        run("Init: read device info", [this](DeviceApi &api) {
            auto &rpc = api.rpc();
            const auto ucs = rpc.useCaseList();
            const auto profs = rpc.profileList();
            const auto rg = rpc.ranges();
            const auto st = rpc.status();
            UseCaseInfo uc;
            try { uc = rpc.useCaseInfo(""); } catch (...) {}
            const auto mask = rpc.call(KC705_OP_CAL_INIT_MASK_GET).words;
            const auto orxIn = rpc.orxInput();
            ChipInfo ci;
            bool haveChip = false;
            try { ci = api.chipInfo(); haveChip = true; } catch (...) {}
            JesdCfg jc;
            bool haveJesd = false;
            try { jc = api.jesdCfg(); haveJesd = true; } catch (...) {}
            const auto info = api.dev().info();
            QMetaObject::invokeMethod(this, [=] {
                fillLists(ucs, profs, uc, orxIn.first);
                ranges_ = rg;
                rgTx_->setFullText(QString("%1 – %2 dB · %3 dB").arg(rg.txAttenMinMdb / 1000.0).arg(rg.txAttenMaxMdb / 1000.0).arg(rg.txAttenStepMdb / 1000.0));
                rgOrx_->setFullText(QString("%1 – %2").arg(rg.orxIndexMin).arg(rg.orxIndexMax));
                rgLo_->setFullText(QString("%1 – %2 MHz").arg(rg.loMinHz / 1e6, 0, 'f', 0).arg(rg.loMaxHz / 1e6, 0, 'f', 0));
                serial_->setFullText(QString::fromStdString(info.serial));
                if (!mask.empty()) mask_->setFullText(hex32(mask[0]));
                if (haveChip) showChip(ci);
                if (haveJesd) showJesd(jc);
                updateState(st);
            });
        });
    }

    void onSnapshot(const Snapshot &s) override
    {
        if (!s.valid) return;
        updateState(s.st);
        if (s.deviceRate) rate_->setFullText(QString::fromStdString(fmtMsps(s.deviceRate)) + " MSPS");
        txInterp_->setFullText(QString("×%1").arg(1 << s.txLog2));
        orxDecim_->setFullText(QString("÷%1").arg(1 << s.orxLog2));
        wire_->setFullText(s.orxFormat == KC705_FORMAT_SC12 ? "sc12" : "sc16");
        if (!s.profile.isEmpty() && locked_) profile_->setCurrentText(s.profile);
    }

    void saveState(QJsonObject &o) const override
    {
        o["use_case"] = useCase_->currentText();
        o["profile"] = profile_->currentText();
        o["initial_lo_mhz"] = initLo_->text();
        o["orx_input"] = orxIn_->currentIndex();
    }
    void loadState(const QJsonObject &o) override
    {
        if (locked_) return;
        useCase_->setCurrentText(o["use_case"].toString());
        profile_->setCurrentText(o["profile"].toString());
        initLo_->setText(o["initial_lo_mhz"].toString());
        orxIn_->setCurrentIndex(o["orx_input"].toInt());
    }

private:
    QWidget *buildBanner()
    {
        banner_ = new QFrame;
        auto *h = new QHBoxLayout(banner_);
        h->setContentsMargins(8, 4, 8, 4);
        bannerLed_ = new ui::Led(ui::Led::Off);
        bannerText_ = new QLabel("NOT INITIALIZED");
        QFont f = bannerText_->font();
        f.setBold(true);
        bannerText_->setFont(f);
        bannerSub_ = ui::dim("");
        reinit_ = ui::button("⟲ Re-init…", "Re-init · RPC INIT (job)\nRF off → reset ADRV9008 → steps 1–8 with the edited "
                                            "settings. JESD links drop; any SoapySDR / capture session loses its stream. "
                                            "Unlocks this page for editing first.", "warn");
        rfOff_ = ui::button("RF off", "RADIO_OFF / RADIO_ON (fw_features.RADIO_ONOFF): toggle the Talise radio state "
                                        "(TALISE_radioOff / radioOn) without a reset");
        rfOffBadge_ = gate(fw(contract::FW_RADIO_ONOFF, contract::op::RADIO_OFF), {rfOff_}, "FW");
        auto *reset = ui::button("Reset (hold ADRV9008)", "RESET: hold the ADRV9008 in reset, links down");
        h->addWidget(bannerLed_);
        h->addWidget(bannerText_);
        h->addWidget(bannerSub_, 1);
        h->addWidget(reinit_);
        h->addWidget(rfOff_);
        h->addWidget(rfOffBadge_);
        h->addWidget(reset);
        reinit_->setObjectName("reinitButton");
        connect(reinit_, &QPushButton::clicked, this, [this] {
            if (qApp->property("tcfgNoConfirm").toBool() || QMessageBox::question(this, "Re-init", "Unlock the Init settings for editing?\n\nApplying them re-runs "
                                                        "steps 1–8: JESD links drop and SoapySDR / capture streams stop.") ==
                QMessageBox::Yes) {
                editing_ = true;
                setLocked(false);
            }
        });
        connect(rfOff_, &QPushButton::clicked, this, [this] {
            const bool off = rfOff_->text().contains("off");
            run(off ? "RADIO_OFF" : "RADIO_ON", [off](DeviceApi &api) { off ? api.radioOff() : api.radioOn(); }, [this, off](const QString &e) {
                if (e.isEmpty()) rfOff_->setText(off ? "RF on" : "RF off");
            });
        });
        connect(reset, &QPushButton::clicked, this, [this] {
            if (QMessageBox::question(this, "Reset", "Hold the ADRV9008 in reset? Links go down.") == QMessageBox::Yes)
                run("RESET", [](DeviceApi &api) { api.rpc().call(KC705_OP_RESET); });
        });
        return banner_;
    }

    QWidget *buildDevice()
    {
        auto *g = ui::group("Device", "Chip identity (CHIP_INFO), static model table, GET_RANGES (firmware ranges, display only)");
        auto *grid = new QGridLayout(g);
        grid->setHorizontalSpacing(8);
        grid->setVerticalSpacing(3);
        auto row = [&](int r, int c, const QString &label, QWidget *w, const QString &tip = {}) {
            grid->addWidget(ui::dim(label, tip), r, c * 2);
            grid->addWidget(w, r, c * 2 + 1);
        };
        productId_ = ui::ro("0x03 (TALISE_getProductId)", "TALISE_getProductId via CHIP_INFO (raw value; see the Talise API header for the product ID table)");
        model_ = ui::ro("Talise Tx/ORx device", "Device class from the product ID (static table)");
        variant_ = ui::combo({"(none)", "A (suffix)"}, "Variant suffix cannot be read from registers: choose manually. Only changes the displayed RF range (3.8 / 6 GHz)");
        variant_->setCurrentIndex(1);
        auto *chans = ui::ro("Rx 0 · Tx 2 · ORx 1 path (ORx1/ORx2)", "Channel count from the model table + SYS.CAPS NUM_TX / NUM_ORX");
        chans->setFullText("Rx 0 · Tx 2 · ORx 1 path (ORx1/ORx2)");
        rfRange_ = ui::ro("75 MHz – 6 GHz (variant A)", "RF range of the model (static, display only)");
        auto *bw = ui::ro("450 MHz / 450 MHz", "Max Tx / ORx bandwidth of the model (static)");
        bw->setFullText("450 MHz / 450 MHz");
        rgTx_ = ui::ro("0 – 41.95 dB · 0.05 dB", "GET_RANGES tx_atten_min/max/step (firmware validates, no GUI clamp)");
        rgOrx_ = ui::ro("195 – 255", "GET_RANGES orx_index_min/max");
        auto *map = ui::ro("1 TDD · 2 Rx only · 3 Tx/ORx", "Product ID classes (Talise API header comment)");
        map->setSample("1 TDD · 2 …");
        map->setFullText("1 TDD · 2 Rx only · 3 Tx/ORx");
        auto *jesd = ui::ro("Deframer A 4 lanes · Framer B 2 lanes", "JESD204B links of the Tx/ORx device (Rx framer A unused)");
        jesd->setFullText("Deframer A · Framer B");
        rev_ = ui::ro("0xC0 (getDeviceRev)", "TALISE_getDeviceRev via CHIP_INFO");
        auto *fam = ui::ro("Talise · API 3.6.2.1", "Family / API version (VERSION)");
        fam->setFullText("Talise");
        serial_ = ui::ro("50098a0a1b054", "SYS.DNA_LO/HI (FPGA device DNA)");
        auto *eq = ui::ro("Tx/ORx", "Device class");
        eq->setFullText("Tx/ORx");
        rgLo_ = ui::ro("205.000 – 6000.000 MHz", "GET_RANGES lo_min/max (firmware value)");
        rate_ = ui::ro("491.52 MSPS", "SYS.SAMPLE_RATE (profile)");
        auto *board = ui::ro("KC705 · Talise card · FMC HPC", "Board (bist-plan §5)");
        board->setFullText("KC705 · Talise card · FMC HPC");
        chipBadge_ = gate(fw(contract::FW_CHIP_INFO, contract::op::CHIP_INFO), {}, "FW", "CHIP_INFO (fw_features.CHIP_INFO)");
        productId_->setFullText("— (CHIP_INFO)");
        rev_->setFullText("—");
        model_->setFullText("Talise Tx/ORx device");
        rfRange_->setFullText("75 MHz – 6 GHz (variant A)");
        int r = 0;
        row(r, 0, "Product ID", wrap(hbox({productId_, chipBadge_}, false)));
        row(r++, 1, "Silicon rev", rev_);
        row(r, 0, "Model", model_);
        row(r++, 1, "Family / API", fam);
        row(r, 0, "Variant", variant_);
        row(r++, 1, "Serial (DNA)", serial_);
        row(r, 0, "Channels", chans);
        row(r++, 1, "Equivalent", eq);
        row(r, 0, "RF range", rfRange_);
        row(r++, 1, "LO range (FW)", rgLo_);
        row(r, 0, "Max Tx / ORx BW", bw);
        row(r++, 1, "Sample rate", rate_);
        row(r, 0, "Tx atten (FW)", rgTx_);
        row(r++, 1, "ORx gain idx (FW)", rgOrx_);
        row(r, 0, "Product ID map", map);
        row(r++, 1, "Board", board);
        row(r++, 0, "JESD204B", jesd);
        grid->setColumnStretch(1, 1);
        grid->setColumnStretch(3, 1);
        connect(variant_, qOverload<int>(&QComboBox::currentIndexChanged), this, [this](int i) {
            rfRange_->setFullText(i ? "75 MHz – 6 GHz (variant A)" : "75 MHz – 3.8 GHz");
        });
        return g;
    }

    QWidget *buildProgress()
    {
        auto *g = ui::group("Init Progress", "Steps from SYS.RADIO_STATE / STATUS (rpc.yaml:26-36); times: STEP_TIMES or GUI-side");
        auto *v = new QVBoxLayout(g);
        auto *steps = new QHBoxLayout;
        steps->setSpacing(3);
        for (int i = 0; i < 9; i++) {
            auto *b = new QLabel(QString("%1\n%2").arg(i + 1).arg(kStepNames[i]));
            b->setAlignment(Qt::AlignCenter);
            b->setToolTip(kStepTips[i]);
            b->setMinimumWidth(ui::textWidth(b->font(), "LINK_CHECK") + 8);
            b->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
            stepBox_[i] = b;
            steps->addWidget(b);
        }
        v->addLayout(steps);
        stepTable_ = ui::table({"#", "Step", "Detail", "t"}, 9);
        for (int i = 0; i < 9; i++) {
            ui::setCell(stepTable_, i, 0, QString::number(i + 1), {}, true);
            ui::setCell(stepTable_, i, 1, kStepNames[i]);
            ui::setCell(stepTable_, i, 2, kStepTips[i], QColor("#9aa3ae"));
            ui::setCell(stepTable_, i, 3, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
        }
        stepTable_->horizontalHeader()->setSectionResizeMode(2, QHeaderView::Stretch);
        stepTable_->horizontalHeader()->setStretchLastSection(false);
        ui::fitTableHeight(stepTable_);
        v->addWidget(stepTable_);
        initBtn_ = ui::button("▶ Init", "INIT (job): full bring-up steps 1–8 with the settings on this page", "pri");
        initBtn_->setObjectName("initButton");
        auto *copy = ui::button("Copy log", "Copy the Init Log to the clipboard");
        stopFirst_ = ui::check("Stop on first error", true, "Firmware stops at the first failing step (current behaviour; continue-on-error is not in the contract)");
        stopFirst_->setEnabled(false);
        verbose_ = ui::check("Verbose UART log", false, "Not in contract v1: the UART log level is a firmware build option");
        verbose_->setEnabled(false);
        v->addLayout(hbox({initBtn_, copy, stopFirst_, verbose_}));
        connect(copy, &QPushButton::clicked, this, [this] { QApplication::clipboard()->setText(initLog_->toPlainText()); });
        connect(initBtn_, &QPushButton::clicked, this, &InitPage::startInit);
        return g;
    }

    QWidget *buildProfile()
    {
        auto *g = ui::group("Profile / Use Case", "USE_CASE_LIST / USE_CASE_INFO / PROFILE_LIST / PROFILE_INFO; locked after INIT");
        auto *grid = new QGridLayout(g);
        grid->setVerticalSpacing(3);
        useCase_ = ui::combo({"dpd_2t1r"}, "USE_CASE_SET: channel enables, ORx LO source, cal masks, recommended profile (use_case.c)");
        ucDesc_ = ui::hint("");
        profile_ = ui::combo({"tx491_orx491"}, "PROFILE_LOAD / INIT profile. Board backend: tx491_orx491 only; tx245_orx245 in the simulator");
        bw_ = ui::ro("450 / 450 MHz", "PROFILE_INFO tx_bw / orx_bw");
        srate_ = ui::ro("491.52 MSPS", "PROFILE_INFO sample_rate");
        tx1_ = ui::check("Tx1", true, "Tx mask default from the use case (runtime on/off on the Tx tab)");
        tx2_ = ui::check("Tx2", true, "Tx mask default from the use case");
        orxEn_ = ui::check("enable", true, "ORx enable default from the use case (runtime on/off on the ORx tab)");
        for (auto *c : {tx1_, tx2_, orxEn_}) c->setEnabled(false);
        orxIn_ = ui::combo({"ORx1", "ORx2"}, "ORX_SELECT: before INIT only stores the choice");
        orxLo_ = ui::ro("AUX_LO", "ORx LO source from the use case (runtime switch on the ORx tab: ORX_LO_SRC_SET, pending FW)");
        initLo_ = ui::edit("2400.000000", "99999.999999", "Initial RF LO (MHz, Hz resolution). SET_LO before INIT stores the value. No GUI range check: firmware validates (GET_RANGES shown in Device)");
        int r = 0;
        gridRow(grid, r++, "Use case", {useCase_});
        grid->addWidget(ucDesc_, r++, 1);
        gridRow(grid, r++, "Profile", {profile_});
        gridRow(grid, r++, "Tx / ORx BW", {bw_});
        gridRow(grid, r++, "Sample rate", {srate_});
        gridRow(grid, r++, "Tx mask (default)", {tx1_, tx2_});
        gridRow(grid, r++, "ORx", {orxEn_, orxIn_});
        gridRow(grid, r++, "ORx LO src", {orxLo_});
        gridRow(grid, r++, "Initial LO", {initLo_, ui::dim("MHz")});
        grid->setRowStretch(r, 1);
        connect(useCase_, &QComboBox::currentTextChanged, this, [this](const QString &n) {
            if (n.isEmpty() || !connected_) return;
            const std::string name = n.toStdString();
            s_->post("USE_CASE_INFO", [this, name](DeviceApi &api) {
                const auto u = api.rpc().useCaseInfo(name);
                QMetaObject::invokeMethod(this, [this, u] { showUseCase(u); });
            });
        });
        connect(profile_, &QComboBox::currentTextChanged, this, [this](const QString &n) {
            if (n.isEmpty() || !connected_) return;
            const std::string name = n.toStdString();
            s_->post("PROFILE_INFO", [this, name](DeviceApi &api) {
                const auto p = api.rpc().profileInfo(name);
                QMetaObject::invokeMethod(this, [this, p] {
                    bw_->setFullText(QString("%1 / %2 MHz").arg(p.txBw / 1e6).arg(p.orxBw / 1e6));
                    srate_->setFullText(QString::fromStdString(fmtMsps(p.sampleRate)) + " MSPS");
                    lane_->setFullText(QString("%1 Mbps").arg(p.laneRateKhz / 1000.0, 0, 'f', 1));
                    laneO_->setFullText(QString("%1 Mbps").arg(p.laneRateKhz / 1000.0, 0, 'f', 1));
                });
            });
        });
        lockables_ << useCase_ << profile_ << orxIn_ << initLo_;
        return g;
    }

    QWidget *buildJesd()
    {
        auto *g = ui::group("JESD204B", "JESD_CFG (fw_features.JESD_CFG) — lane rate from PROFILE_INFO; read-only");
        auto *v = new QVBoxLayout(g);
        jesdTab_ = ui::table({"", "Tx (Defr A)", "ORx (Frm B)"}, 6);
        const char *rows[] = {"L / M / F", "K / S / Np", "Lane rate", "Lane xbar", "Scrambling", "SYSREF"};
        for (int i = 0; i < 6; i++) {
            ui::setCell(jesdTab_, i, 0, rows[i], QColor("#9aa3ae"));
            ui::setCell(jesdTab_, i, 1, "—", {}, true);
            ui::setCell(jesdTab_, i, 2, "—", {}, true);
        }
        ui::fitTableHeight(jesdTab_);
        v->addWidget(jesdTab_);
        lane_ = ui::ro("9830.4 Mbps");
        laneO_ = ui::ro("9830.4 Mbps");
        lane_->hide();
        laneO_->hide();
        jesdBadge_ = gate(fw(contract::FW_JESD_CFG, contract::op::JESD_CFG), {}, "FW", "JESD_CFG (fw_features.JESD_CFG)");
        diff_ = ui::edit("8", "88", "GTX TX diffctrl (GTX_DRIVE, pending FW). Applied on the JESD / Clocks tab");
        post_ = ui::edit("3", "88", "GTX TX postcursor (GTX_DRIVE, pending FW)");
        gate(fw(contract::FW_GTX_DRIVE, contract::op::GTX_DRIVE), {diff_, post_});
        v->addLayout(hbox({ui::dim("Tx diffctrl"), diff_, ui::dim("postcursor"), post_, jesdBadge_}));
        v->addStretch(1);
        return g;
    }

    QWidget *buildCals()
    {
        auto *g = ui::group("Init Cals (coarse)", "CAL_INIT_MASK_SET for the next INIT; per-bit control on the Calibration tab");
        auto *v = new QVBoxLayout(g);
        calTx_ = ui::check("Tx cals (BB filter, DAC, atten delay, QEC, LOL int)", true, "TX_INIT_CALS group (use_case.c:18)");
        calOrx_ = ui::check("ORx cals (ADC tuner, TIA, DC, QEC, stitching)", true, "ORX_INIT_CALS group (use_case.c:23)");
        calLb_ = ui::check("Loopback cals (LB LO delay, LB QEC)", true, "LOOPBACK_RX_LO_DELAY | LOOPBACK_RX_RX_QEC_INIT");
        calExt_ = ui::check("Tx LOL external (needs PA loop)", false, "TX_LO_LEAKAGE_EXTERNAL: needs Tx → coupler → ORx (current wiring)");
        calTrack_ = ui::check("Start tracking cals after init", true, "TRACK_CALS step enables the use-case tracking mask");
        calTrack_->setEnabled(false);
        for (auto *c : {calTx_, calOrx_, calLb_, calExt_}) {
            v->addWidget(c);
            lockables_ << c;
            connect(c, &QCheckBox::toggled, this, [this] { mask_->setFullText(hex32(coarseMask())); });
        }
        v->addWidget(calTrack_);
        mask_ = ui::ro("0x000E1DDF", "Resulting init cal mask (sent with CAL_INIT_MASK_SET before INIT)");
        auto *go = ui::button("→ Calibration tab", "Per-bit init cals, tracking cals, ORx-off windows");
        connect(go, &QPushButton::clicked, this, [this] { emit requestTab("Calibration"); });
        v->addLayout(hbox({ui::dim("Mask"), mask_, go}));
        v->addStretch(1);
        return g;
    }

    QWidget *buildClocks()
    {
        auto *g = ui::group("Clocks / FPGA", "CLK_SELECT / CLK_STATUS; TX.INTERP / ORX.DECIM / format are runtime (Tx / ORx tabs)");
        auto *grid = new QGridLayout(g);
        grid->setVerticalSpacing(3);
        ref_ = ui::combo({"INTERNAL", "EXTERNAL_10M"}, "CLK_SELECT: reference for the clock tree");
        auto *devclk = ui::ro("245.76 MHz", "AD9528 OUT13 device clock (ad9528.c, radio_talise.c:217)");
        devclk->setFullText("245.76 MHz");
        txInterp_ = ui::ro("×8", "TX.INTERP (runtime → Tx tab)");
        orxDecim_ = ui::ro("÷8", "ORX.DECIM (runtime → ORx tab)");
        wire_ = ui::ro("sc16", "Wire format TX/ORX.FORMAT (runtime)");
        auto *gt = ui::ro("default", "Gain table (fine adjust section on the ORx / Rx tabs)");
        gt->setFullText("default");
        auto *pin = ui::ro("TAL_ORX_USES_RX_PINS", "Pin mode set in TRACK_CALS step");
        pin->setFullText("TAL_ORX_USES_RX_PINS");
        auto lnk = [this](const QString &t, const QString &tab) {
            auto *b = ui::button(t, "Go to the " + tab + " tab");
            connect(b, &QPushButton::clicked, this, [this, tab] { emit requestTab(tab); });
            return b;
        };
        int r = 0;
        gridRow(grid, r++, "Ref clock", {ref_});
        gridRow(grid, r++, "DEVCLK", {devclk});
        gridRow(grid, r++, "TX.INTERP", {txInterp_, lnk("→ Tx", "Tx")});
        gridRow(grid, r++, "ORX.DECIM", {orxDecim_, lnk("→ Receive", "Receive")});
        gridRow(grid, r++, "Wire format", {wire_});
        gridRow(grid, r++, "Gain table", {gt});
        gridRow(grid, r++, "Pin mode", {pin});
        grid->setRowStretch(r, 1);
        lockables_ << ref_;
        return g;
    }

    uint32_t coarseMask() const
    {
        uint32_t m = 0;
        if (calTx_->isChecked()) m |= kTxInitCals;
        if (calOrx_->isChecked()) m |= kOrxInitCals;
        if (!calLb_->isChecked()) m &= ~kLoopbackCals;
        if (calExt_->isChecked()) m |= 0x200;
        m |= 0x80; // PATH_DELAY is in the firmware default (radio.h:49-53)
        return m;
    }

    void fillLists(const std::vector<std::string> &ucs, const std::vector<std::string> &profs, const UseCaseInfo &uc, uint32_t orxIn)
    {
        {
            QSignalBlocker b1(useCase_), b2(profile_);
            useCase_->clear();
            for (auto &u : ucs) useCase_->addItem(QString::fromStdString(u));
            profile_->clear();
            for (auto &p : profs) profile_->addItem(QString::fromStdString(p));
            if (!uc.name.empty()) {
                useCase_->setCurrentText(QString::fromStdString(uc.name));
                showUseCase(uc);
            }
            orxIn_->setCurrentIndex(int(orxIn));
        }
        emit profile_->currentTextChanged(profile_->currentText()); // blockers are gone: PROFILE_INFO fills BW / rate / lane
    }

    void showUseCase(const UseCaseInfo &u)
    {
        tx1_->setChecked(u.txMask & 1);
        tx2_->setChecked(u.txMask & 2);
        orxEn_->setChecked(u.orxEnable);
        orxLo_->setFullText(u.orxLo == KC705_LO_AUX_LO ? "AUX_LO" : "RF_PLL");
        ucDesc_->setText(u.txMask == 3 ? "2 Tx" : u.txMask ? "1 Tx" : "Tx off");
        ucDesc_->setText(ucDesc_->text() + (u.orxEnable ? " · ORx" : "") + " · profile " + QString::fromStdString(u.profile));
        if (!locked_ && !u.profile.empty() && profile_->findText(QString::fromStdString(u.profile)) >= 0)
            profile_->setCurrentText(QString::fromStdString(u.profile));
    }

    void showChip(const ChipInfo &c)
    {
        static const char *names[] = {"?", "Talise TDD device", "Talise Rx-only device", "Talise Tx/ORx device"};
        productId_->setFullText(QString("0x%1 (TALISE_getProductId)").arg(c.productId, 2, 16, QChar('0')));
        model_->setFullText(QString("%1 · Talise").arg(c.productId <= 3 ? names[c.productId] : "unknown"));
        rev_->setFullText(QString("0x%1").arg(c.deviceRev, 2, 16, QChar('0')));
    }

    void showJesd(const JesdCfg &j)
    {
        ui::setCell(jesdTab_, 0, 1, QString("%1 / %2 / %3").arg(j.txL).arg(j.txM).arg(j.txF), {}, true);
        ui::setCell(jesdTab_, 0, 2, QString("%1 / %2 / %3").arg(j.orxL).arg(j.orxM).arg(j.orxF), {}, true);
        ui::setCell(jesdTab_, 1, 1, QString("%1 / %2 / %3").arg(j.txK).arg(j.txS).arg(j.txNp), {}, true);
        ui::setCell(jesdTab_, 1, 2, QString("%1 / %2 / %3").arg(j.orxK).arg(j.orxS).arg(j.orxNp), {}, true);
        ui::setCell(jesdTab_, 2, 1, QString("%1 Mbps").arg(j.laneRateKhz / 1000.0, 0, 'f', 1), {}, true);
        ui::setCell(jesdTab_, 2, 2, QString("%1 Mbps").arg(j.laneRateKhz / 1000.0, 0, 'f', 1), {}, true);
        ui::setCell(jesdTab_, 3, 1, hex32(j.txXbar, 4), {}, true);
        ui::setCell(jesdTab_, 3, 2, hex32(j.orxXbar, 4), {}, true);
        ui::setCell(jesdTab_, 4, 1, j.scrambleMask & 1 ? "on" : "off");
        ui::setCell(jesdTab_, 4, 2, j.scrambleMask & 2 ? "on" : "off");
        ui::setCell(jesdTab_, 5, 1, QString("mode %1").arg(j.sysrefMode));
        ui::setCell(jesdTab_, 5, 2, QString("mode %1").arg(j.sysrefMode));
    }

    void paintSteps(uint32_t step, bool ready, uint32_t errStep)
    {
        for (int i = 0; i < 9; i++) {
            const int s = i + 1;
            QString bg = "#2a2e35", fg = "#9aa3ae", bd = "#3a414b";
            if (errStep && s == int(errStep)) bg = "#5a2020", fg = "#ffd0d0", bd = "#a04040";
            else if (ready || s < int(step)) bg = "#1f4a2c", fg = "#c8f0d8", bd = "#2f7a54";
            else if (s == int(step)) bg = "#4a4020", fg = "#ffe9a8", bd = "#a08a2a";
            stepBox_[i]->setStyleSheet(QString("background:%1;color:%2;border:1px solid %3;border-radius:3px;font-size:8pt;padding:2px").arg(bg, fg, bd));
        }
    }

    void updateState(const kc705::RadioStatus &st)
    {
        if (initRunning_) return;
        paintSteps(st.step, st.ready, st.errStep);
        if (st.ready && !editing_) setLocked(true);
        else if (!st.ready && !editing_) setLocked(false);
        if (st.errStep) {
            banner_->setProperty("role", "banner-err");
            bannerLed_->setState(ui::Led::Red);
            bannerText_->setText(QString("INIT FAILED at step %1 %2").arg(st.errStep).arg(kStepNames[std::min(8u, st.errStep - 1)]));
            bannerSub_->setText(QString("err_code %1 · page unlocked").arg(hex32(st.errCode)));
        }
        banner_->style()->unpolish(banner_);
        banner_->style()->polish(banner_);
    }

    void setLocked(bool lock)
    {
        locked_ = lock;
        for (auto *w : lockables_) w->setEnabled(!lock && connected_);
        initBtn_->setEnabled(!lock && connected_);
        initBtn_->setText(editing_ ? "▶ Apply + Re-init" : "▶ Init");
        reinit_->setVisible(lock);
        banner_->setProperty("role", lock ? "banner-ok" : "banner-warn");
        bannerLed_->setState(lock ? ui::Led::Green : ui::Led::Yellow);
        bannerText_->setText(lock ? "INITIALIZED — settings locked (read-only)" : editing_ ? "RE-INIT — editing, apply to re-run steps 1–8" : "NOT INITIALIZED — set profile / use case, then Init");
        if (lock && finishedAt_.isValid())
            bannerSub_->setText(QString("Init finished %1 · %2 s").arg(finishedAt_.toString("HH:mm:ss")).arg(lastInitS_, 0, 'f', 1));
        else if (!lock)
            bannerSub_->setText("");
        banner_->style()->unpolish(banner_);
        banner_->style()->polish(banner_);
    }

    void logLine(const QString &l)
    {
        initLog_->appendPlainText(QDateTime::currentDateTime().toString("HH:mm:ss.zzz  ") + l);
    }

    void startInit()
    {
        const std::string uc = useCase_->currentText().toStdString(), prof = profile_->currentText().toStdString();
        const uint32_t orxIn = uint32_t(orxIn_->currentIndex()), mask = coarseMask();
        uint64_t lo = 0;
        const bool loOk = mhzTextToHz(initLo_->text().toStdString(), lo);
        ui::setFlag(initLo_, "bad", !loOk);
        if (!loOk) {
            logLine("Initial LO: not a number (MHz)");
            return;
        }
        initRunning_ = true;
        initBtn_->setEnabled(false);
        stepTimer_.start();
        lastStep_ = 0;
        stepStart_ = 0;
        logLine(QString("INIT started · profile %1 · use case %2 · init cal mask %3 · LO %4 MHz")
                    .arg(QString::fromStdString(prof), QString::fromStdString(uc), hex32(mask), mhzText(lo)));
        for (int i = 0; i < 9; i++) ui::setCell(stepTable_, i, 3, "—", {}, true, Qt::AlignRight | Qt::AlignVCenter);
        auto progress = [this](uint32_t step) {
            QMetaObject::invokeMethod(this, [this, step] { onStep(step); });
        };
        run("INIT", [=](DeviceApi &api) {
            auto &rpc = api.rpc();
            const auto st = rpc.status();
            if (!st.ready) { // before INIT these only store the choice (rpc.yaml desc)
                rpc.useCaseSet(uc, prof, 120.0);
                rpc.orxSelect(orxIn, 120.0);
            }
            rpc.call(KC705_OP_CAL_INIT_MASK_SET, {mask});
            if (st.ready) rpc.useCaseSet(uc, prof, 180.0, progress); // re-runs steps 2-8 with the new settings
            else rpc.init(prof, 180.0, progress);
            rpc.setLo(KC705_LO_RF_PLL, lo);
        }, [this](const QString &err) {
            initRunning_ = false;
            onStep(err.isEmpty() ? 9 : lastStep_);
            lastInitS_ = stepTimer_.elapsed() / 1000.0;
            finishedAt_ = QDateTime::currentDateTime();
            if (err.isEmpty()) {
                logLine(QString("READY · Init page locked · %1 s").arg(lastInitS_, 0, 'f', 1));
                editing_ = false;
                fetchFwLog();
            } else {
                logLine("FAILED: " + err);
                ui::setCell(stepTable_, std::max(0, int(lastStep_) - 1), 3, "ERR", QColor("#ff6666"), true);
            }
            s_->poll();
            initBtn_->setEnabled(true);
        });
    }

    void onStep(uint32_t step)
    {
        const double t = stepTimer_.elapsed() / 1000.0;
        if (step != lastStep_) {
            if (lastStep_ >= 1 && lastStep_ <= 9)
                ui::setCell(stepTable_, int(lastStep_) - 1, 3, QString("%1 s").arg(t - stepStart_, 0, 'f', 1), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            if (step >= 1 && step <= 9) logLine(QString("[%1] %2").arg(step).arg(kStepNames[step - 1]));
            lastStep_ = step;
            stepStart_ = t;
        }
        paintSteps(step, step >= 9, 0);
    }

    void fetchFwLog()
    {
        s_->post("INIT_LOG", [this](DeviceApi &api) {
            if (!api.features().hasFw(contract::FW_INIT_LOG)) return;
            uint32_t next = 0;
            const auto lines = api.initLog(0, next);
            const auto times = api.stepTimesUs();
            QMetaObject::invokeMethod(this, [this, lines, times] {
                for (const auto &l : lines) logLine("fw: " + QString::fromStdString(l));
                for (size_t i = 0; i < times.size() && i < 9; i++)
                    ui::setCell(stepTable_, int(i), 3, QString("%1 s").arg(times[i] / 1e6, 0, 'f', 2), {}, true, Qt::AlignRight | Qt::AlignVCenter);
            });
        });
    }

    QFrame *banner_;
    ui::Led *bannerLed_;
    QLabel *bannerText_, *bannerSub_, *rfOffBadge_, *chipBadge_, *jesdBadge_, *ucDesc_;
    QPushButton *reinit_, *rfOff_, *initBtn_;
    ui::ElideLabel *productId_, *model_, *rfRange_, *rgTx_, *rgOrx_, *rev_, *serial_, *rgLo_, *rate_, *bw_, *srate_, *orxLo_,
        *mask_, *txInterp_, *orxDecim_, *wire_, *lane_, *laneO_;
    QComboBox *variant_, *useCase_, *profile_, *orxIn_, *ref_;
    QLineEdit *initLo_, *diff_, *post_;
    QCheckBox *tx1_, *tx2_, *orxEn_, *calTx_, *calOrx_, *calLb_, *calExt_, *calTrack_, *stopFirst_, *verbose_;
    QLabel *stepBox_[9];
    QTableWidget *stepTable_, *jesdTab_;
    QPlainTextEdit *initLog_;
    QList<QWidget *> lockables_;
    kc705::Ranges ranges_;
    bool locked_ = false, editing_ = false, initRunning_ = false;
    QElapsedTimer stepTimer_;
    uint32_t lastStep_ = 0;
    double stepStart_ = 0, lastInitS_ = 0;
    QDateTime finishedAt_;
};

} // namespace

Page *makeInitPage(Session *s) { return new InitPage(s); }
