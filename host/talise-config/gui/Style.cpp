// SPDX-License-Identifier: MIT
#include "Style.hpp"

#include <QApplication>
#include <QDir>
#include <QImage>
#include <QPainter>
#include <QPen>
#include <QProxyStyle>
#include <QStandardPaths>
#include <QStyleOption>
#include <QPalette>
#include <QStyleFactory>

namespace ui {

// Check box indicators are drawn once into the temp dir (QSS needs image files; no SVG plugin dependency).
static QString indicatorDir()
{
    const QString dir = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath("talise-config-ui");
    QDir().mkpath(dir);
    auto draw = [&](const QString &name, bool checked, bool disabled) {
        QImage img(28, 28, QImage::Format_ARGB32);
        img.fill(Qt::transparent);
        QPainter p(&img);
        p.setRenderHint(QPainter::Antialiasing);
        const QColor edge = disabled ? QColor("#3a414b") : checked ? QColor("#4d8df0") : QColor("#7a8799");
        const QColor fill = disabled ? QColor("#20242a") : checked ? QColor("#2f63b5") : QColor("#181b20");
        p.setPen(QPen(edge, 2));
        p.setBrush(fill);
        p.drawRoundedRect(QRectF(2, 2, 24, 24), 5, 5);
        if (checked) {
            p.setPen(QPen(disabled ? QColor("#7b8491") : Qt::white, 3.4, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin));
            p.drawPolyline(QPolygonF({QPointF(7, 14.5), QPointF(12, 19.5), QPointF(21, 8.5)}));
        }
        img.save(QDir(dir).filePath(name));
    };
    draw("cb_off.png", false, false);
    draw("cb_on.png", true, false);
    draw("cb_off_dis.png", false, true);
    draw("cb_on_dis.png", true, true);
    return dir;
}

// Item-view check boxes (legend / test-suite tables) ignore QSS images on Fusion; draw them with the same pictures.
class ItemCheckStyle : public QProxyStyle {
public:
    using QProxyStyle::QProxyStyle;
    void drawPrimitive(PrimitiveElement e, const QStyleOption *o, QPainter *p, const QWidget *w) const override
    {
        if (e == PE_IndicatorItemViewItemCheck) {
            static const QString dir = QDir(QStandardPaths::writableLocation(QStandardPaths::TempLocation)).filePath("talise-config-ui");
            const bool on = o->state & State_On, dis = !(o->state & State_Enabled);
            const QPixmap px(QDir(dir).filePath(on ? (dis ? "cb_on_dis.png" : "cb_on.png") : (dis ? "cb_off_dis.png" : "cb_off.png")));
            const int s = 14;
            p->drawPixmap(QRect(o->rect.center().x() - s / 2, o->rect.center().y() - s / 2, s, s), px);
            return;
        }
        QProxyStyle::drawPrimitive(e, o, p, w);
    }
};

QString styleSheet()
{
    const QString dir = indicatorDir();
    return QString(R"QSS(
* { font-family: "Ubuntu", "Noto Sans", "DejaVu Sans"; }
QWidget { background: #23272e; color: #dde2ea; font-size: 10pt; }
QMainWindow, QDialog { background: #1d2025; }
QMenuBar { background: #262a31; color: #b4bbc7; padding: 2px; }
QMenuBar::item { padding: 4px 10px; background: transparent; }
QMenuBar::item:selected { background: #353c47; border-radius: 3px; }
QMenu { background: #2b3038; border: 1px solid #3a414b; padding: 4px; }
QMenu::item { padding: 5px 22px; border-radius: 3px; }
QMenu::item:selected { background: #2f63b5; }
QToolTip { background: #fffbe6; color: #222; border: 1px solid #c9b45a; padding: 4px; }
QTabWidget::pane { border: none; }

/* left navigation */
QListWidget#nav { background: #1d2025; border: none; border-right: 1px solid #343a43; outline: 0; padding: 6px 0; }
QListWidget#nav::item { padding: 7px 16px 7px 18px; border-left: 3px solid transparent; color: #c3cad5; }
QListWidget#nav::item:hover { background: #262b32; }
QListWidget#nav::item:selected { background: #2a3140; color: #ffffff; border-left: 3px solid #4d8df0; font-weight: 600; }
QListWidget#nav::item:disabled { color: #7f8896; font-size: 8pt; font-weight: 600; padding: 14px 16px 4px 16px; }

QGroupBox { border: 1px solid #343a44; border-radius: 6px; margin-top: 12px; padding: 12px 8px 8px 8px; background: #272c34; }
QGroupBox::title { subcontrol-origin: margin; left: 10px; padding: 0 5px; color: #c9d3e3; font-weight: 600; }
QGroupBox QWidget { background: transparent; }

/* editable fields: boxed, brighter border. Read-only values: plain text (see role="ro") */
QLineEdit, QSpinBox, QDoubleSpinBox, QComboBox, QPlainTextEdit, QTextEdit {
    background: #181b20; border: 1px solid #6f7c8f; border-radius: 4px; color: #f1f3f6; padding: 2px 6px; min-height: 20px;
    selection-background-color: #2f63b5; }
QLineEdit:hover, QComboBox:hover { border-color: #8d9bb0; }
QLineEdit:focus, QComboBox:focus, QPlainTextEdit:focus { border: 1px solid #4d8df0; }
QLineEdit:disabled, QComboBox:disabled { background: #20242a; color: #7b8491; border-color: #3a414b; }
QLineEdit[readOnly="true"] { background: transparent; border: 1px solid transparent; color: #c3cad5; }
QPlainTextEdit[readOnly="true"], QTextEdit[readOnly="true"] { background: #1b1e23; border: 1px solid #343a44; color: #cfd5de; }
QLineEdit[staged="true"], QComboBox[staged="true"] { border: 1px solid #ffbb33; }
QLineEdit[mismatch="true"] { border: 1px solid #ffbb33; }
QLineEdit[bad="true"] { border: 1px solid #ff5a5a; }
QComboBox::drop-down { border: none; width: 18px; }
QComboBox QAbstractItemView { background: #181b20; selection-background-color: #2f63b5; border: 1px solid #6f7c8f; }

QPushButton { background: #333a45; border: 1px solid #4a5361; border-radius: 4px; padding: 4px 12px; min-height: 20px; color: #eef1f5; }
QPushButton:hover { background: #3d4553; border-color: #5d6879; }
QPushButton:pressed { background: #2a3039; }
QPushButton:focus { border-color: #4d8df0; }
QPushButton:disabled { color: #727b88; background: #272b32; border-color: #343a44; }
QPushButton[kind="pri"] { background: #2f63b5; border-color: #4d8df0; color: #fff; font-weight: 600; }
QPushButton[kind="pri"]:hover { background: #3873cf; }
QPushButton[kind="pri"]:disabled { background: #28324a; border-color: #34405c; color: #7d8aa6; }
QPushButton[kind="warn"] { background: #7a3b1d; border-color: #b35a2b; }
QPushButton[kind="tx"] { background: #6b2a2a; border-color: #b04a4a; }
QPushButton:checked { background: #2f63b5; border-color: #4d8df0; }
QCheckBox { spacing: 7px; }
QCheckBox::indicator { width: 14px; height: 14px; image: url(@DIR@/cb_off.png); }
QCheckBox::indicator:checked { image: url(@DIR@/cb_on.png); }
QCheckBox::indicator:disabled { image: url(@DIR@/cb_off_dis.png); }
QCheckBox::indicator:checked:disabled { image: url(@DIR@/cb_on_dis.png); }
QTableView::indicator, QTableWidget::indicator, QListView::indicator, QListWidget::indicator, QTreeView::indicator { width: 14px; height: 14px; image: url(@DIR@/cb_off.png); }
QTableView::indicator:checked, QTableWidget::indicator:checked, QListView::indicator:checked, QListWidget::indicator:checked, QTreeView::indicator:checked { image: url(@DIR@/cb_on.png); }
QCheckBox[toggle="true"]::indicator { width: 28px; height: 14px; border-radius: 7px; background: #4a5361; image: none; }
QCheckBox[toggle="true"]::indicator:checked { background: #2fa84f; image: none; }

QHeaderView::section { background: #2b3038; color: #b4bdc9; border: none; border-right: 1px solid #343a44; padding: 4px 6px; font-weight: 600; }
QTableWidget, QTableView, QTreeWidget, QListWidget { background: #1f2227; alternate-background-color: #23272d; gridline-color: #2d333b; border: 1px solid #343a44; }
QTableWidget::item { padding: 2px 4px; }
QTableWidget::item:selected, QListWidget::item:selected, QTreeWidget::item:selected { background: #2f63b5; }
QProgressBar { background: #181b20; border: 1px solid #6f7c8f; border-radius: 4px; text-align: center; color: #f1f3f6; }
QProgressBar::chunk { background: #2fa84f; }
QScrollArea { border: none; }
QScrollBar:vertical { background: transparent; width: 12px; }
QScrollBar::handle:vertical { background: #404855; border-radius: 5px; min-height: 24px; margin: 2px; }
QScrollBar:horizontal { background: transparent; height: 12px; }
QScrollBar::handle:horizontal { background: #404855; border-radius: 5px; min-width: 24px; margin: 2px; }
QScrollBar::add-line, QScrollBar::sub-line { width: 0; height: 0; }

QLabel[role="dim"] { color: #a3acb9; }
QLabel[role="hint"] { color: #8a94a2; font-size: 9pt; }
QLabel[role="warn"] { color: #ffbb33; }
QLabel[role="err"] { color: #ff7777; }
QLabel[role="ok"] { color: #4fdc78; }
QLabel[role="new"] { color: #ffbb33; font-size: 8pt; }
QLabel[role="pending"] { color: #e8bf6a; background: #3a3322; border: none; border-radius: 9px; padding: 1px 9px; font-size: 8.5pt; }
QLabel[role="ro"] { background: transparent; border: none; color: #dfe4ec; padding: 1px 2px; }
QLabel[role="example"] { color: #ffcc44; background: #3a3216; border: 1px solid #ffcc44; border-radius: 4px; padding: 1px 8px; font-weight: 600; }
QFrame[role="banner-ok"] { background: #1f3a26; border: 1px solid #2f7a44; border-radius: 4px; }
QFrame[role="banner-warn"] { background: #3a3216; border: 1px solid #a08a2a; border-radius: 4px; }
QFrame[role="banner-err"] { background: #3e1f1f; border: 1px solid #a04040; border-radius: 4px; }
QFrame[role="statusbar"] { background: #181b1f; border-top: 1px solid #343a44; }
QFrame[role="statusbar"] QLabel { font-size: 9pt; color: #c3cad5; }
QFrame[role="devbar"] { background: #262a31; border-bottom: 1px solid #14161a; }
)QSS").replace("@DIR@", dir);
}

void applyDarkPalette()
{
    QApplication::setStyle(new ItemCheckStyle(QStyleFactory::create("Fusion")));
    QPalette p;
    p.setColor(QPalette::Window, kBg);
    p.setColor(QPalette::WindowText, kText);
    p.setColor(QPalette::Base, kField);
    p.setColor(QPalette::AlternateBase, QColor("#23272d"));
    p.setColor(QPalette::Text, kText);
    p.setColor(QPalette::Button, QColor("#353c47"));
    p.setColor(QPalette::ButtonText, kText);
    p.setColor(QPalette::Highlight, QColor("#2f63b5"));
    p.setColor(QPalette::HighlightedText, Qt::white);
    p.setColor(QPalette::ToolTipBase, QColor("#fffbe6"));
    p.setColor(QPalette::ToolTipText, QColor("#222222"));
    p.setColor(QPalette::Disabled, QPalette::Text, QColor("#6b7380"));
    p.setColor(QPalette::Disabled, QPalette::WindowText, QColor("#6b7380"));
    p.setColor(QPalette::Disabled, QPalette::ButtonText, QColor("#6b7380"));
    QApplication::setPalette(p);
}

} // namespace ui
