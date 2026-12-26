// SPDX-License-Identifier: MIT
#include "FlowDiagram.hpp"

#include <QMouseEvent>
#include <QPainter>
#include <QPainterPath>

namespace {
struct Pal {
    QColor bg, border, title;
};
Pal pal(FlowNode::Kind k)
{
    switch (k) {
    case FlowNode::Talise: return {QColor("#232c3b"), QColor("#3d5a8a"), QColor("#cfe0ff")};
    case FlowNode::Fpga: return {QColor("#1f3329"), QColor("#2f7a54"), QColor("#c8f0d8")};
    case FlowNode::Source: return {QColor("#352c1e"), QColor("#8a6a3a"), QColor("#ffe2b0")};
    case FlowNode::Lo: return {QColor("#33213a"), QColor("#8a4a9a"), QColor("#f0d0ff")};
    case FlowNode::Mixer: return {QColor("#232c3b"), QColor("#7b8aa0"), QColor("#ffffff")};
    case FlowNode::Dac: return {QColor("#232c3b"), QColor("#3d5a8a"), QColor("#cfe0ff")};
    case FlowNode::Ext: return {QColor("#26292e"), QColor("#555c66"), QColor("#b0b6bf")};
    case FlowNode::Sink: return {QColor("#1f3329"), QColor("#2f7a54"), QColor("#c8f0d8")};
    }
    return {};
}
} // namespace

FlowNode::FlowNode(const QString &id, const QString &title, Kind kind, QWidget *parent)
    : QFrame(parent), id_(id), kind_(kind)
{
    auto *l = new QVBoxLayout(this);
    l->setContentsMargins(6, 4, kind == Dac ? 20 : 6, 5);
    l->setSpacing(2);
    title_ = new QLabel(title);
    QFont f = title_->font();
    f.setBold(true);
    title_->setFont(f);
    l->addWidget(title_);
    body_ = new QVBoxLayout;
    body_->setSpacing(2);
    body_->setContentsMargins(0, 0, 0, 0);
    l->addLayout(body_);
    l->addStretch(1);
    if (kind == Mixer) {
        title_->setText(QString());
        title_->hide();
        setFixedSize(36, 36);
    }
    setAttribute(Qt::WA_StyledBackground, false);
    restyle();
}

QSize FlowNode::minimumSizeHint() const
{
    if (kind_ == Mixer) return {36, 36};
    return QFrame::minimumSizeHint();
}

void FlowNode::restyle()
{
    const Pal p = pal(kind_);
    title_->setStyleSheet(QString("color:%1;background:transparent").arg((greyed_ ? QColor("#6b7380") : p.title).name()));
    update();
}

void FlowNode::setActive(bool on) { active_ = on; restyle(); }
void FlowNode::setStaged(bool on) { staged_ = on; restyle(); }
void FlowNode::setViolation(bool on) { violation_ = on; restyle(); }
void FlowNode::setDisabledLook(bool on) { greyed_ = on; restyle(); }

void FlowNode::mousePressEvent(QMouseEvent *e)
{
    emit clicked(id_, e->modifiers());
    QFrame::mousePressEvent(e);
}

void FlowNode::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    const Pal c = pal(kind_);
    QColor border = violation_ ? QColor("#ff4444") : staged_ ? QColor("#ffbb33") : active_ ? QColor("#4aa3ff") : c.border;
    QColor bg = greyed_ ? QColor("#25282d") : c.bg;
    if (greyed_ && !violation_ && !staged_) border = QColor("#444a52");
    p.setPen(QPen(border, active_ || staged_ || violation_ ? 2 : 1, kind_ == Ext ? Qt::DashLine : Qt::SolidLine));
    p.setBrush(bg);
    if (kind_ == Mixer) {
        const QRectF r = QRectF(rect()).adjusted(2, 2, -2, -2);
        p.drawEllipse(r);
        p.setPen(QPen(QColor("#d7dae0"), 1.5));
        const QPointF c0 = r.center();
        const double d = r.width() * 0.25;
        p.drawLine(c0 + QPointF(-d, -d), c0 + QPointF(d, d));
        p.drawLine(c0 + QPointF(-d, d), c0 + QPointF(d, -d));
        return;
    }
    if (kind_ == Dac) { // standard DAC symbol: tall input side, narrow output side
        const QRectF r = QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5);
        const double k = r.height() * 0.18;
        p.drawPolygon(QPolygonF({r.topLeft(), QPointF(r.right(), r.top() + k), QPointF(r.right(), r.bottom() - k), r.bottomLeft()}));
        return;
    }
    p.drawRoundedRect(QRectF(rect()).adjusted(0.5, 0.5, -0.5, -0.5), 4, 4);
}

FlowDiagram::FlowDiagram(QWidget *parent) : QWidget(parent)
{
    grid_ = new QGridLayout(this);
    grid_->setHorizontalSpacing(22);
    grid_->setVerticalSpacing(14);
    grid_->setContentsMargins(14, 22, 14, 12);
}

FlowNode *FlowDiagram::addNode(const QString &id, const QString &title, FlowNode::Kind kind, int row, int col, int rs, int cs)
{
    auto *n = new FlowNode(id, title, kind, this);
    grid_->addWidget(n, row, col, rs, cs, kind == FlowNode::Mixer ? Qt::AlignCenter : Qt::Alignment());
    nodes_[id] = n;
    return n;
}

void FlowDiagram::addLabel(const QString &text, int row, int col, int cs, const QString &tip)
{
    auto *l = new QLabel(text, this);
    l->setStyleSheet("color:#8fb7ff;font-size:8pt;background:transparent");
    if (!tip.isEmpty()) l->setToolTip(tip);
    grid_->addWidget(l, row, col, 1, cs, Qt::AlignLeft | Qt::AlignBottom);
}

void FlowDiagram::link(const QString &a, const QString &b, bool dashed, const QColor &c, const QString &label)
{
    edges_.push_back({a, b, dashed, c, label, false});
}
void FlowDiagram::linkV(const QString &a, const QString &b, bool dashed, const QColor &c)
{
    edges_.push_back({a, b, dashed, c, {}, true});
}
void FlowDiagram::region(const QString &t, const QStringList &ids, const QColor &c) { regions_.push_back({t, ids, c}); }

void FlowDiagram::setEdgeColor(const QString &a, const QString &b, const QColor &c, bool dashed)
{
    for (auto &e : edges_)
        if (e.from == a && e.to == b) {
            e.color = c;
            e.dashed = dashed;
        }
    update();
}

static void arrowHead(QPainter &p, QPointF tip, QPointF dir)
{
    const double len = std::hypot(dir.x(), dir.y());
    if (len < 1e-6) return;
    dir /= len;
    const QPointF n(-dir.y(), dir.x());
    QPolygonF h;
    h << tip << tip - dir * 7 + n * 3.5 << tip - dir * 7 - n * 3.5;
    p.setBrush(p.pen().color());
    p.drawPolygon(h);
}

void FlowDiagram::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing);
    for (const auto &r : regions_) {
        QRect u;
        for (const auto &id : r.ids)
            if (auto *n = nodes_.value(id)) u = u.isNull() ? n->geometry() : u.united(n->geometry());
        if (u.isNull()) continue;
        u.adjust(-8, -18, 8, 8);
        p.setPen(QPen(r.color, 1, Qt::DashLine));
        p.setBrush(Qt::NoBrush);
        p.drawRoundedRect(u, 5, 5);
        p.setPen(QColor("#8a93a0"));
        QFont f = font();
        f.setPointSizeF(7.5);
        p.setFont(f);
        p.drawText(u.adjusted(6, 2, -6, 0), Qt::AlignLeft | Qt::AlignTop, r.title);
    }
    for (const auto &e : edges_) {
        auto *a = nodes_.value(e.from);
        auto *b = nodes_.value(e.to);
        if (!a || !b || !a->isVisible() || !b->isVisible()) continue;
        const QRect ra = a->geometry(), rb = b->geometry();
        QColor c = e.color.isValid() ? e.color : QColor("#8a93a0");
        p.setPen(QPen(c, e.color.isValid() ? 2 : 1.2, e.dashed ? Qt::DashLine : Qt::SolidLine));
        p.setBrush(Qt::NoBrush);
        QPainterPath path;
        QPointF tip, dir;
        if (e.vertical) {
            const bool down = rb.top() >= ra.bottom();
            const double x = (std::max(ra.left(), rb.left()) + std::min(ra.right(), rb.right())) / 2.0;
            const bool overlap = std::max(ra.left(), rb.left()) < std::min(ra.right(), rb.right());
            QPointF s(overlap ? x : ra.center().x(), down ? ra.bottom() : ra.top());
            tip = QPointF(overlap ? x : rb.center().x(), down ? rb.top() : rb.bottom());
            path.moveTo(s);
            if (!overlap) {
                const double my = (s.y() + tip.y()) / 2;
                path.lineTo(s.x(), my);
                path.lineTo(tip.x(), my);
            }
            path.lineTo(tip);
            dir = QPointF(0, down ? 1 : -1);
        } else {
            const bool fwd = rb.left() >= ra.right();
            QPointF s(fwd ? ra.right() : ra.left(), ra.center().y());
            tip = QPointF(fwd ? rb.left() : rb.right(), rb.center().y());
            const double overlapTop = std::max(ra.top(), rb.top()), overlapBot = std::min(ra.bottom(), rb.bottom());
            if (overlapBot - overlapTop > 12) { // straight horizontal through the common band
                const double y = std::abs(ra.center().y() - rb.center().y()) < 4 ? ra.center().y() : (overlapTop + overlapBot) / 2;
                s.setY(y);
                tip.setY(y);
                path.moveTo(s);
                path.lineTo(tip);
            } else {
                const double mx = (s.x() + tip.x()) / 2;
                path.moveTo(s);
                path.lineTo(mx, s.y());
                path.lineTo(mx, tip.y());
                path.lineTo(tip);
            }
            dir = QPointF(fwd ? 1 : -1, 0);
        }
        p.drawPath(path);
        p.setPen(QPen(c, 1));
        arrowHead(p, tip, dir);
        if (!e.label.isEmpty()) {
            QFont f = font();
            f.setPointSizeF(7.5);
            p.setFont(f);
            p.setPen(QColor("#9aa3ae"));
            const QPointF m = path.pointAtPercent(0.5);
            p.drawText(QRectF(m.x() - 60, m.y() - 14, 120, 12), Qt::AlignCenter, e.label);
        }
    }
}
