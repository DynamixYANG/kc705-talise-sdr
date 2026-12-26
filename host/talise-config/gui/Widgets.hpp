// SPDX-License-Identifier: MIT
// Layout-driven building blocks (design.md §1.5 sizing rules): every width comes from font metrics of the
// longest expected content; long text is elided with the full text in the tooltip; numbers are right-aligned
// monospace. No widget clamps a value: numeric fields are plain text edits parsed on Apply.
#pragma once

#include <QCheckBox>
#include <QComboBox>
#include <QFrame>
#include <QGroupBox>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QStringList>
#include <QTableWidget>

namespace ui {

QFont monoFont();
int textWidth(const QFont &f, const QString &sample);

// Label that elides to its width and shows the full text as tooltip when elided.
class ElideLabel : public QLabel {
    Q_OBJECT
public:
    explicit ElideLabel(const QString &text = {}, Qt::TextElideMode mode = Qt::ElideMiddle, QWidget *parent = nullptr);
    void setFullText(const QString &t);
    QString fullText() const { return full_; }
    void setBaseTip(const QString &t) { baseTip_ = t; updateTip(); }
    QSize minimumSizeHint() const override;
    QSize sizeHint() const override;
    void setSample(const QString &s) { sample_ = s; updateGeometry(); }

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;

private:
    void updateTip();
    QString full_, baseTip_, sample_;
    Qt::TextElideMode mode_;
};

QLabel *dim(const QString &text, const QString &tip = {});
QLabel *hint(const QString &text, const QString &tip = {});
QLabel *roleLabel(const QString &text, const char *role, const QString &tip = {});
QLabel *pendingBadge(const QString &what /* "RTL" or "FW" */, const QString &tip = {});
QLabel *newBadge(const QString &tip = {});

// Read-only value box (monospace, elided). sample = longest legal content for width.
ElideLabel *ro(const QString &sample, const QString &tip = {}, bool rightAlign = false);
// Editable field without validator / range (monospace). sample sets the min width.
QLineEdit *edit(const QString &text, const QString &sample, const QString &tip = {}, bool rightAlign = true);
QComboBox *combo(const QStringList &items, const QString &tip = {});
QPushButton *button(const QString &text, const QString &tip = {}, const char *kind = nullptr);
QCheckBox *check(const QString &text, bool on, const QString &tip = {});
QCheckBox *toggle(const QString &text, bool on, const QString &tip = {});
QGroupBox *group(const QString &title, const QString &tip = {});
QFrame *hline();

// Coloured status dot
class Led : public QWidget {
    Q_OBJECT
public:
    enum State { Off, Green, Yellow, Red };
    explicit Led(State s = Off, QWidget *parent = nullptr);
    void setState(State s);
    State state() const { return s_; }
    QSize sizeHint() const override { return {10, 10}; }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    State s_;
};

// Table helper: read-only items, monospace numeric columns, column widths from header + sample text.
QTableWidget *table(const QStringList &headers, int rows, const QString &tip = {});
void setCell(QTableWidget *t, int r, int c, const QString &text, const QColor &fg = QColor(), bool mono = false,
             Qt::Alignment al = Qt::AlignLeft | Qt::AlignVCenter);
void fitTableHeight(QTableWidget *t, int maxRows = -1);

// Flag a field (Qt dynamic property + re-polish)
void setFlag(QWidget *w, const char *prop, bool on);

} // namespace ui
