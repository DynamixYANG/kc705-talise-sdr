// SPDX-License-Identifier: MIT
// talise-config: Talise Config Tool for KC705 + ADRV9008-2 (design.md, interface_contract.md v1.0).
// Usage: talise-config [libkc705 args] [--connect] [--init] [--shots DIR] [--audit]
//   talise-config transport=pcie            (default)
//   talise-config transport=sfp,addr=192.168.10.2
//   talise-config transport=mock            (simulated board, no hardware)
//   --shots DIR: connect, run INIT, save one PNG per tab, run the overflow audit, quit (exit 0 = passed)
//   --txinj F[,F..] DIR: connect (never INIT), then on the Tx Injection tab open each file, click Load, Play,
//                        screenshot, Stop; exit 0 when every step succeeded. An item "click:LABEL" clicks that button
//   --attach-shots DIR: real board - connect only (never INIT, no capture), screenshot every tab, audit, quit
#include <QApplication>
#include <QLocale>
#include <QComboBox>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFileInfo>
#include <QLabel>
#include <QLayout>
#include <QLineEdit>
#include <QPushButton>
#include <QRegularExpression>
#include <QScrollArea>
#include <QScrollBar>
#include <QPlainTextEdit>
#include <QTabWidget>
#include <QThread>
#include <QTimer>

#include <clocale>
#include <cstdio>
#include <QCheckBox>

#include "MainWindow.hpp"
#include "Page.hpp"
#include "Style.hpp"
#include "Widgets.hpp"

// Overflow audit (design.md §1.5 rule 7): visible text widgets whose text needs more room than they have.
// ElideLabel elides by design (full text in its tooltip) and is skipped.
static QStringList auditOverflow(QWidget *root)
{
    QStringList bad;
    for (QWidget *w : root->findChildren<QWidget *>()) {
        if (!w->isVisible() || w->width() <= 0) continue;
        if (qobject_cast<ui::ElideLabel *>(w)) continue;
        int need = 0;
        const int have = w->contentsRect().width();
        QString text;
        if (auto *l = qobject_cast<QLabel *>(w)) {
            if (l->wordWrap() || l->text().isEmpty() || !l->pixmap().isNull()) continue;
            text = l->text();
            if (text.contains('<')) continue;
            for (const QString &line : text.split('\n')) need = std::max(need, l->fontMetrics().horizontalAdvance(line));
        } else if (auto *b = qobject_cast<QPushButton *>(w)) {
            text = b->text();
            if (text.isEmpty()) continue;
            need = b->fontMetrics().horizontalAdvance(text) + 8;
        } else if (auto *c = qobject_cast<QComboBox *>(w)) {
            text = c->currentText();
            need = c->fontMetrics().horizontalAdvance(text) + 22;
        } else if (auto *e = qobject_cast<QLineEdit *>(w)) {
            text = e->text();
            need = e->fontMetrics().horizontalAdvance(text) + 8;
        } else if (auto *sa = qobject_cast<QAbstractScrollArea *>(w)) {
            // tables / views must fit horizontally (page-level QScrollAreas are checked by the caller)
            if (qobject_cast<QScrollArea *>(w) || qobject_cast<QPlainTextEdit *>(w) || !sa->horizontalScrollBar()) continue;
            if (sa->horizontalScrollBar()->maximum() > 0)
                bad << QString("%1 horizontal scroll %2 px").arg(w->objectName().isEmpty() ? w->metaObject()->className() : w->objectName()).arg(sa->horizontalScrollBar()->maximum());
            continue;
        } else continue;
        if (need > have + 1) {
            const QString path = w->objectName().isEmpty() ? w->metaObject()->className() : w->objectName();
            bad << QString("%1 '%2' need %3 px > %4 px").arg(path, text.left(60)).arg(need).arg(have);
        }
    }
    return bad;
}

// pump the event loop until pred() or the timeout
template <class Pred> static bool pumpUntil(Pred pred, int ms)
{
    QElapsedTimer t;
    t.start();
    while (!pred()) {
        if (t.elapsed() > ms) return false;
        QApplication::processEvents();
        QThread::msleep(20);
    }
    return true;
}

static int runTxInj(QApplication &app, MainWindow &w, const QStringList &files, const QString &dir)
{
    QDir().mkpath(dir);
    auto say = [](const QString &s) { fprintf(stderr, "[txinj] %s\n", qPrintable(s)); };
    auto logHas = [&w](const QString &s, int from) { return w.logView()->toPlainText().mid(from).contains(s); };
    if (!pumpUntil([&] { return logHas("connected:", 0); }, 30000)) return say("no connection"), 1;
    auto *tabs = w.tabs();
    int tab = -1;
    for (int i = 0; i < tabs->count(); i++)
        if (tabs->tabText(i) == "Tx Injection") tab = i;
    if (tab < 0) return say("no Tx Injection tab"), 1;
    tabs->setCurrentIndex(tab);
    QWidget *page = tabs->widget(tab);
    auto button = [page](const QString &text) -> QPushButton * {
        for (auto *b : page->findChildren<QPushButton *>())
            if (b->text() == text) return b;
        return nullptr;
    };
    QPushButton *load = button("Load → DDR3"), *play = button("▶ Play"), *stop = nullptr;
    for (auto *b : page->findChildren<QPushButton *>())
        if (b->text() == "■ Stop" && b->parentWidget() == load->parentWidget()) stop = b;
    if (!load || !play || !stop) return say("buttons not found"), 1;
    pumpUntil([] { return false; }, 3000); // first status snapshots (device rate, DDR size)
    int failed = 0;
    auto tabIndex = [tabs](const QString &name) {
        for (int i = 0; i < tabs->count(); i++)
            if (tabs->tabText(i) == name) return i;
        return -1;
    };
    auto readPower = [&](const QString &tag) { // the Tx page labels after a pause for the auto-refresh, then back to Tx Injection
        const int tx = tabIndex("Tx");
        tabs->setCurrentIndex(tx);
        pumpUntil([] { return false; }, 2500);
        QStringList parts;
        for (int c = 1; c <= 2; c++) {
            auto *p = tabs->widget(tx)->findChild<QLabel *>(QString("txPower%1").arg(c));
            auto *m = tabs->widget(tx)->findChild<QLabel *>(QString("txMeter%1").arg(c));
            parts << QString("Tx%1 power '%2' meter '%3'").arg(c).arg(p ? p->text() : "?", m ? m->text() : "?");
        }
        say("power (" + tag + "): " + parts.join(" | "));
        w.grab().save(QString("%1/power_%2.png").arg(dir, tag));
        tabs->setCurrentIndex(tab);
    };
    for (const QString &f : files) {
        if (f.startsWith("src:")) { // "src:ddr+ext": Tx page Source of Tx1, Tx2 (ext, ddr, dds, nco), the way a click on the combo does it
            const QStringList kinds = f.mid(4).split('+');
            const QStringList names = {"ext", "ddr", "nco"}; // "dds" is the TPL ch box (txTpl1 / txTpl2)
            const int tx = tabIndex("Tx");
            if (tx < 0 || kinds.size() != 2) { say(f + ": no Tx tab or bad item"); failed++; continue; }
            tabs->setCurrentIndex(tx);
            for (int c = 0; c < 2; c++) {
                const bool dds = kinds[c] == "dds";
                auto *combo = tabs->widget(tx)->findChild<QComboBox *>(QString(dds ? "txTpl%1" : "txSource%1").arg(c + 1));
                const int idx = dds ? 1 : names.indexOf(kinds[c]);
                if (!combo || idx < 0 || !combo->isEnabled()) { say(f + ": source combo missing / disabled"); failed++; continue; }
                const int from = w.logView()->toPlainText().size();
                combo->setCurrentIndex(idx);
                QMetaObject::invokeMethod(combo, "activated", Q_ARG(int, idx));
                pumpUntil([] { return false; }, 1500);
                const QString out = w.logView()->toPlainText().mid(from).trimmed();
                say(QString("Tx%1 source %2: %3").arg(c + 1).arg(kinds[c], out));
                if (out.contains("[error]")) failed++;
            }
            tabs->setCurrentIndex(tab);
            continue;
        }
        if (f == "power") { readPower("idle"); continue; }
        if (f.startsWith("click:")) { // one button of the tab (the first with that text), screenshot
            QPushButton *b = button(f.mid(6));
            if (!b || !b->isEnabled()) {
                say(f + ": button missing or disabled");
                failed++;
                continue;
            }
            const int from = w.logView()->toPlainText().size();
            b->click();
            pumpUntil([] { return false; }, 2500);
            const QString out = w.logView()->toPlainText().mid(from).trimmed();
            say(f + ": " + out);
            if (out.contains("[error]")) failed++;
            QString shot = f.mid(6);
            shot.remove(QRegularExpression("[^A-Za-z]"));
            w.grab().save(QString("%1/click_%2.png").arg(dir, shot));
            continue;
        }
        const QString name = QFileInfo(f).completeBaseName();
        Page *p = qobject_cast<QWidget *>(page) ? dynamic_cast<Page *>(page) : nullptr;
        for (QWidget *c : page->findChildren<QWidget *>())
            if (!p) p = dynamic_cast<Page *>(c);
        if (!p) return say("Tx Injection page not found"), 1;
        p->openWaveFile(f);
        if (!pumpUntil([&] { return load->isEnabled(); }, 30000)) {
            w.grab().save(QString("%1/%2_refused.png").arg(dir, name));
            say(name + ": Load stays disabled");
            failed++;
            continue;
        }
        int mark = w.logView()->toPlainText().size();
        load->click();
        const bool loaded = pumpUntil([&] { return logHas("Load → DDR3", mark); }, 120000);
        pumpUntil([] { return false; }, 500);
        if (!loaded || logHas("[error]", mark)) {
            say(name + ": load failed\n" + w.logView()->toPlainText().mid(mark));
            failed++;
            continue;
        }
        mark = w.logView()->toPlainText().size();
        play->click();
        pumpUntil([] { return false; }, 3000);
        w.grab().save(QString("%1/%2_playing.png").arg(dir, name));
        readPower(name + "_playing");
        say(name + ": " + w.logView()->toPlainText().mid(mark).trimmed());
        if (logHas("[error]", mark)) failed++;
        stop->click();
        pumpUntil([] { return false; }, 1500);
        w.grab().save(QString("%1/%2_stopped.png").arg(dir, name));
    }
    fprintf(stderr, "%s\n", qPrintable(w.logView()->toPlainText()));
    say(QString("%1 of %2 files failed").arg(failed).arg(files.size()));
    Q_UNUSED(app);
    return failed ? 1 : 0;
}

int main(int argc, char **argv)
{
    QApplication app(argc, argv);
    std::setlocale(LC_NUMERIC, "C"); // Qt takes the host locale: printf / atof would use a decimal comma
    QLocale::setDefault(QLocale(QLocale::English, QLocale::UnitedStates)); // "61.44", not "61,44", whatever the host locale
    QApplication::setApplicationName("talise-config");
    ui::applyDarkPalette();
    app.setStyleSheet(ui::styleSheet());
    QString args, shots, txDir;
    QStringList txFiles;
    bool autoConnect = false, autoInit = false, audit = false, attach = false;
    QString capShots;
    for (int i = 1; i < argc; i++) {
        const QString a = argv[i];
        if (a == "--connect") autoConnect = true;
        else if (a == "--txinj" && i + 2 < argc) {
            txFiles = QString(argv[++i]).split(',', Qt::SkipEmptyParts);
            txDir = argv[++i];
            autoConnect = true;
        }
        else if (a == "--init") autoInit = autoConnect = true;
        else if (a == "--audit") audit = true;
        else if (a == "--attach-shots" && i + 1 < argc) { // real board: connect, NEVER init, no capture, screenshot every tab
            shots = argv[++i];
            autoConnect = autoInit = audit = attach = true;
        } else if (a == "--capture-shots" && i + 1 < argc) { // connect only, one ORx burst capture per source
            capShots = argv[++i];
            autoConnect = true;
        } else if (a == "--shots" && i + 1 < argc) {
            shots = argv[++i];
            autoConnect = autoInit = audit = true;
        } else args = a;
    }
    if (!shots.isEmpty() || !capShots.isEmpty() || !txFiles.isEmpty()) app.setProperty("tcfgNoConfirm", true);
    MainWindow w(args);
    w.resize(1600, 1000);
    w.show();
    if (autoConnect) QTimer::singleShot(0, &w, [&w] { w.connectDevice(); });
    if (!txFiles.isEmpty()) QTimer::singleShot(100, &w, [&] { app.exit(runTxInj(app, w, txFiles, txDir)); });
    if (!capShots.isEmpty()) {
        QTimer::singleShot(100, &w, [&w, &app, capShots] {
            auto pump = [](int ms) {
                for (int k = 0; k < ms / 20; k++) {
                    QApplication::processEvents();
                    QThread::msleep(20);
                }
            };
            for (int k = 0; k < 500 && !w.logView()->toPlainText().contains("connected:"); k++) pump(20);
            fprintf(stderr, "[cap] connected wait done\n");
            pump(3000);
            auto *tabs = w.tabs();
            fprintf(stderr, "[cap] %d tabs\n", tabs->count());
            for (int i = 0; i < tabs->count(); i++)
                if (tabs->tabText(i) == "Receive Capture") tabs->setCurrentIndex(i);
            auto *btn = w.findChild<QPushButton *>("orxCaptureSingle");
            auto *src = w.findChild<QComboBox *>("orxCaptureSource");
            auto *res = w.findChild<ui::ElideLabel *>("orxCaptureResult");
            QDir().mkpath(capShots);
            bool ok = btn && src && res;
            for (int s = 0; ok && s < src->count(); s++) {
                src->setCurrentIndex(s);
                for (int shot = 0; shot < 4; shot++) { // several rows in the waterfall
                    btn->click();
                    pump(700);
                }
                const QString r = res->fullText();
                fprintf(stderr, "capture source %s: %s\n", qPrintable(src->currentText()), qPrintable(r));
                ok = r.contains("Capture 65,536 samples");
                w.grab().save(QString("%1/orx_capture_%2.png").arg(capShots).arg(s));
            }
            fprintf(stderr, "%s\ncapture test %s\n", qPrintable(w.logView()->toPlainText()), ok ? "PASSED" : "FAILED");
            app.exit(ok ? 0 : 1);
        });
    }
    if (autoInit) {
        auto *timer = new QTimer(&w);
        auto *stage = new int(0);
        auto *elapsed = new int(0);
        QObject::connect(timer, &QTimer::timeout, &w, [&, timer, stage, elapsed] {
            *elapsed += 250;
            const QString log = w.logView()->toPlainText();
            static int tick = 0;
            if (++tick % 40 == 0) fprintf(stderr, "[shots] stage %d t=%d last: %s\n", *stage, tick / 4, qPrintable(log.section('\n', -3)));
            if (tick == 40) { auto *b = w.findChild<QPushButton *>("initButton"); fprintf(stderr, "[shots] initButton %p enabled=%d text=%s\n", (void*)b, b ? b->isEnabled() : -1, b ? qPrintable(b->text()) : ""); }
            auto *initBtn = w.findChild<QPushButton *>("initButton");
            auto *reBtn = w.findChild<QPushButton *>("reinitButton");
            if (attach) {
                if (*stage == 0 && log.contains("connected:") && *elapsed > 8000) *stage = 3;
                else if (log.contains("[error] connect") || *elapsed > 60000) *stage = 3;
            } else
            if (*stage == 0 && log.contains("connected:") && *elapsed > 2000 && initBtn && !initBtn->isEnabled() && reBtn && reBtn->isVisible())
                reBtn->click(); // mock boots initialized: exercise the Re-init -> Apply path
            if (!attach && *stage == 0 && log.contains("connected:") && initBtn && initBtn->isEnabled()) { // never auto-INIT in attach mode
                QTimer::singleShot(800, &w, [initBtn] { initBtn->click(); });
                *stage = 1;
            } else if (*stage == 1 && (log.contains("INIT: OK") || log.contains("Init: INIT: "))) {
                *stage = 2;
                *elapsed = 0;
            } else if (*stage == 2 && *elapsed > 3000) {
                *stage = 3;
            } else if (log.contains("[error] connect") || *elapsed > 240000) {
                *stage = 3;
            }
            if (*stage != 3) return;
            timer->stop();
            if (shots.isEmpty()) return;
            QDir().mkpath(shots);
            int offenders = 0;
            auto *tabs = w.tabs();
            if (!attach || qEnvironmentVariableIsSet("KC705_SHOTS_CAPTURE")) if (auto *cap = w.findChild<QPushButton *>("orxCaptureSingle")) { // exercise one burst capture on the mock
                cap->click();
                if (qEnvironmentVariableIsSet("KC705_SHOTS_RUN"))
                    for (auto *b : cap->parentWidget()->findChildren<QPushButton *>())
                        if (b->text().contains("Start")) { b->click(); break; }
                for (int k = 0; k < (qEnvironmentVariableIsSet("KC705_SHOTS_RUN") ? 160 : 40); k++) {
                    QApplication::processEvents();
                    QThread::msleep(50);
                }
            }
            if (true) { // Receive page: Rx on (ORx goes off), both off, ORx on again; shots + state check
                for (int i = 0; i < tabs->count(); i++) {
                    if (tabs->tabText(i) != "Receive") continue;
                    tabs->setCurrentIndex(i);
                    auto *rxs = w.findChild<QCheckBox *>("rxOnSwitch");
                    auto *orxs = w.findChild<QCheckBox *>("orxOnSwitch");
                    auto settle = [] { for (int k = 0; k < 30; k++) { QApplication::processEvents(); QThread::msleep(50); } };
                    if (rxs && orxs && rxs->isEnabled()) {
                        rxs->setChecked(true);
                        settle();
                        w.grab().save(QString("%1/02b_receive_rx_on.png").arg(shots));
                        std::printf("receive: Rx on -> rx=%d orx=%d\n", rxs->isChecked(), orxs->isChecked());
                        // two-slot capture in Rx mode with the ramp source (this card has no Rx link)
                        for (int j = 0; j < tabs->count(); j++)
                            if (tabs->tabText(j) == "Receive Capture") tabs->setCurrentIndex(j);
                        settle();
                        settle();
                        auto *chs = w.findChild<QComboBox *>("captureChannel");
                        auto *csrc = w.findChild<QComboBox *>("orxCaptureSource");
                        auto *cbtn = w.findChild<QPushButton *>("orxCaptureSingle");
                        auto *cres = w.findChild<ui::ElideLabel *>("orxCaptureResult");
                        if (chs && csrc && cbtn && cres) {
                            std::printf("receive capture: channels %d (%s)\n", chs->count(), qPrintable(chs->itemText(0)));
                            csrc->setCurrentIndex(1);
                            csrc->activated(1);
                            settle();
                            cbtn->click();
                            settle();
                            settle();
                            std::printf("receive capture both: %s\n", qPrintable(cres->fullText()));
                            w.grab().save(QString("%1/02d_receive_capture_rx.png").arg(shots));
                            if (chs->count() > 2) {
                                chs->setCurrentIndex(2);
                                cbtn->click();
                                settle();
                                settle();
                                std::printf("receive capture Rx2: %s\n", qPrintable(cres->fullText()));
                            }
                            csrc->setCurrentIndex(0);
                            csrc->activated(0);
                            settle();
                        }
                        for (int j = 0; j < tabs->count(); j++)
                            if (tabs->tabText(j) == "Receive") tabs->setCurrentIndex(j);
                        rxs->setChecked(false);
                        settle();
                        std::printf("receive: both off -> rx=%d orx=%d\n", rxs->isChecked(), orxs->isChecked());
                        orxs->setChecked(true);
                        settle();
                        w.grab().save(QString("%1/02c_receive_orx_on.png").arg(shots));
                        std::printf("receive: ORx on -> rx=%d orx=%d\n", rxs->isChecked(), orxs->isChecked());
                    } else {
                        std::printf("receive: switches not found or Rx disabled\n");
                    }
                }
            }
            for (int i = 0; i < tabs->count(); i++) {
                tabs->setCurrentIndex(i);
                for (int k = 0; k < (attach ? 30 : 8); k++) {
                    QApplication::processEvents();
                    QThread::msleep(50);
                }
                const QString name = tabs->tabText(i).toLower().replace(" / ", "_").replace(' ', '_');
                w.grab().save(QString("%1/%2_%3.png").arg(shots).arg(i + 1, 2, 10, QChar('0')).arg(name));
                if (audit) {
                    auto *sa = qobject_cast<QScrollArea *>(tabs->currentWidget());
                    if (sa && sa->widget() && sa->widget()->minimumSizeHint().width() > sa->viewport()->width()) {
                        offenders++;
                        fprintf(stderr, "AUDIT %s: page min width %d > viewport %d\n", qPrintable(tabs->tabText(i)), sa->widget()->minimumSizeHint().width(), sa->viewport()->width());
                    }
                    const QStringList bad = auditOverflow(tabs->currentWidget());
                    offenders += bad.size();
                    for (const QString &b : bad) fprintf(stderr, "AUDIT %s: %s\n", qPrintable(tabs->tabText(i)), qPrintable(b));
                }
            }
            if (audit) {
                const QStringList bad = auditOverflow(w.centralWidget());
                QStringList sb;
                for (const QString &b : bad) // tabs already counted; report devbar / status bar only once
                    if (!b.contains("QTabBar")) sb << b;
                fprintf(stderr, "AUDIT offenders (tabs): %d\n", offenders);
            }
            const QString l2 = w.logView()->toPlainText();
            fprintf(stderr, "%s\n", qPrintable(l2));
            const bool ok = l2.contains("connected:") && (attach || l2.contains("INIT: OK"));
            fprintf(stderr, "self-test %s\n", ok ? "PASSED" : "FAILED");
            app.exit(ok ? 0 : 1);
        });
        timer->start(250);
    }
    return app.exec();
}
