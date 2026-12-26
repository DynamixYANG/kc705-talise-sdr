// SPDX-License-Identifier: MIT
#include "Widgets.hpp"

#include <QFontDatabase>
#include <QHeaderView>
#include <QScrollBar>
#include <QPainter>
#include <QStyle>

namespace ui {

QFont monoFont()
{
    QFont f("Ubuntu Mono");
    if (!QFontDatabase::families().contains("Ubuntu Mono")) f = QFontDatabase::systemFont(QFontDatabase::FixedFont);
    f.setPointSizeF(11.0);
    f.setStyleHint(QFont::TypeWriter);
    return f;
}

int textWidth(const QFont &f, const QString &s) { return QFontMetrics(f).horizontalAdvance(s); }

ElideLabel::ElideLabel(const QString &text, Qt::TextElideMode mode, QWidget *parent) : QLabel(parent), mode_(mode)
{
    setFullText(text);
    setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
}

void ElideLabel::setFullText(const QString &t)
{
    full_ = t;
    QLabel::setText(t);
    updateTip();
    update();
}

QSize ElideLabel::minimumSizeHint() const
{
    const QFontMetrics fm(font());
    const int w = sample_.isEmpty() ? fm.horizontalAdvance("…") : fm.horizontalAdvance(sample_);
    const QMargins m = contentsMargins();
    return {w + m.left() + m.right() + 12, fm.height() + m.top() + m.bottom() + 6};
}

QSize ElideLabel::sizeHint() const
{
    const QFontMetrics fm(font());
    const int w = std::max(fm.horizontalAdvance(full_), sample_.isEmpty() ? 0 : fm.horizontalAdvance(sample_));
    const QMargins m = contentsMargins();
    return {w + m.left() + m.right() + 12, fm.height() + m.top() + m.bottom() + 6};
}

void ElideLabel::updateTip()
{
    const QFontMetrics fm(font());
    const bool elided = fm.horizontalAdvance(full_) > contentsRect().width() - 10;
    QString tip = baseTip_;
    if (elided && !full_.isEmpty()) tip = tip.isEmpty() ? full_ : full_ + "\n" + tip;
    QLabel::setToolTip(tip);
}

void ElideLabel::resizeEvent(QResizeEvent *e)
{
    QLabel::resizeEvent(e);
    updateTip();
}

void ElideLabel::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    QStyleOption opt;
    opt.initFrom(this);
    style()->drawPrimitive(QStyle::PE_Widget, &opt, &p, this);
    QRect r = contentsRect().adjusted(5, 0, -5, 0);
    const QString t = fontMetrics().elidedText(full_, mode_, r.width());
    p.setPen(palette().color(isEnabled() ? QPalette::Active : QPalette::Disabled, foregroundRole()));
    p.setFont(font());
    p.drawText(r, int(alignment() | Qt::AlignVCenter), t);
}

static QLabel *styled(QLabel *l, const char *role, const QString &tip)
{
    l->setProperty("role", role);
    if (!tip.isEmpty()) l->setToolTip(tip);
    return l;
}

QLabel *dim(const QString &t, const QString &tip) { return styled(new QLabel(t), "dim", tip); }
QLabel *hint(const QString &t, const QString &tip) { return styled(new QLabel(t), "hint", tip); }
QLabel *roleLabel(const QString &t, const char *role, const QString &tip) { return styled(new QLabel(t), role, tip); }

QLabel *pendingBadge(const QString &what, const QString &tip)
{
    const QString shown = what == "NA" ? "Not on this board" : what == "FW" ? "Needs firmware" : what == "RTL" ? "Needs FPGA update" : "Needs " + what;
    auto *l = styled(new QLabel(shown), "pending",
                     tip.isEmpty() ? "Not available on this board image yet (" + what + "). Enabled automatically once the board reports it." : tip);
    l->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    l->setObjectName("pendingBadge");
    return l;
}

QLabel *newBadge(const QString &tip)
{
    auto *l = styled(new QLabel("NEW"), "new", tip.isEmpty() ? "New RPC / register from the interface contract" : tip);
    l->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return l;
}

ElideLabel *ro(const QString &sample, const QString &tip, bool right)
{
    auto *l = new ElideLabel("-", Qt::ElideMiddle);
    l->setProperty("role", "ro");
    l->setFont(monoFont());
    l->setSample(sample);
    l->setBaseTip(tip);
    l->setAlignment(right ? Qt::AlignRight : Qt::AlignLeft);
    l->setTextInteractionFlags(Qt::TextSelectableByMouse);
    return l;
}

QLineEdit *edit(const QString &text, const QString &sample, const QString &tip, bool right)
{
    auto *e = new QLineEdit(text);
    e->setFont(monoFont());
    e->setMinimumWidth(textWidth(e->font(), sample.isEmpty() ? text : sample) + 16);
    if (right) e->setAlignment(Qt::AlignRight);
    if (!tip.isEmpty()) e->setToolTip(tip);
    e->setSizePolicy(QSizePolicy::Preferred, QSizePolicy::Fixed);
    return e;
}

QComboBox *combo(const QStringList &items, const QString &tip)
{
    auto *c = new QComboBox;
    c->addItems(items);
    c->setSizeAdjustPolicy(QComboBox::AdjustToContents);
    if (!tip.isEmpty()) c->setToolTip(tip);
    return c;
}

QPushButton *button(const QString &text, const QString &tip, const char *kind)
{
    auto *b = new QPushButton(text);
    if (!tip.isEmpty()) b->setToolTip(tip);
    if (kind) b->setProperty("kind", kind);
    b->setSizePolicy(QSizePolicy::Fixed, QSizePolicy::Fixed);
    return b;
}

QCheckBox *check(const QString &text, bool on, const QString &tip)
{
    auto *c = new QCheckBox(text);
    c->setChecked(on);
    if (!tip.isEmpty()) c->setToolTip(tip);
    return c;
}

QCheckBox *toggle(const QString &text, bool on, const QString &tip)
{
    auto *c = check(text, on, tip);
    c->setProperty("toggle", true);
    return c;
}

QGroupBox *group(const QString &title, const QString &tip)
{
    auto *g = new QGroupBox(title);
    if (!tip.isEmpty()) g->setToolTip(tip);
    return g;
}

QFrame *hline()
{
    auto *f = new QFrame;
    f->setFrameShape(QFrame::HLine);
    f->setStyleSheet("color:#3a414b");
    return f;
}

Led::Led(State s, QWidget *parent) : QWidget(parent), s_(s) { setFixedSize(10, 10); }
void Led::setState(State s)
{
    if (s != s_) {
        s_ = s;
        update();
    }
}
void Led::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    QColor c = s_ == Green ? QColor("#33cc44") : s_ == Yellow ? QColor("#ffbb33") : s_ == Red ? QColor("#ff4444") : QColor("#555c66");
    p.setPen(Qt::NoPen);
    p.setBrush(c);
    p.drawEllipse(QRectF(1, 1, 8, 8));
}

QTableWidget *table(const QStringList &headers, int rows, const QString &tip)
{
    auto *t = new QTableWidget(rows, headers.size());
    t->setHorizontalHeaderLabels(headers);
    t->verticalHeader()->setVisible(false);
    t->verticalHeader()->setDefaultSectionSize(QFontMetrics(t->font()).height() + 6);
    t->setEditTriggers(QAbstractItemView::NoEditTriggers);
    t->setSelectionBehavior(QAbstractItemView::SelectRows);
    t->setAlternatingRowColors(true);
    t->horizontalHeader()->setStretchLastSection(true);
    t->horizontalHeader()->setSectionResizeMode(QHeaderView::ResizeToContents);
    t->horizontalHeader()->setHighlightSections(false);
    t->setWordWrap(false);
    t->setTextElideMode(Qt::ElideMiddle);
    if (!tip.isEmpty()) t->setToolTip(tip);
    return t;
}

void setCell(QTableWidget *t, int r, int c, const QString &text, const QColor &fg, bool mono, Qt::Alignment al)
{
    if (r >= t->rowCount()) t->setRowCount(r + 1);
    auto *it = t->item(r, c);
    if (!it) {
        it = new QTableWidgetItem;
        t->setItem(r, c, it);
    }
    it->setText(text);
    it->setToolTip(text);
    if (fg.isValid()) it->setForeground(fg);
    if (mono) it->setFont(monoFont());
    it->setTextAlignment(al);
}

void fitTableHeight(QTableWidget *t, int maxRows)
{
    const int rows = maxRows < 0 ? t->rowCount() : std::min(maxRows, t->rowCount());
    int h = std::max(t->horizontalHeader()->height(), t->horizontalHeader()->sizeHint().height()) + 4;
    for (int i = 0; i < rows; i++) h += t->rowHeight(i);
    if (t->horizontalScrollBar()->isVisible()) h += t->horizontalScrollBar()->height();
    t->setMinimumHeight(h);
    if (maxRows < 0) t->setMaximumHeight(h + 2);
}

void setFlag(QWidget *w, const char *prop, bool on)
{
    if (w->property(prop).toBool() == on) return;
    w->setProperty(prop, on);
    w->style()->unpolish(w);
    w->style()->polish(w);
}

} // namespace ui
