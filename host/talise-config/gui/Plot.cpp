// SPDX-License-Identifier: MIT
#include "Plot.hpp"

#include <QPainter>
#include <QPainterPath>
#include <QRegularExpression>
#include <algorithm>
#include <cstring>
#include <cmath>

PlotWidget::PlotWidget(const QString &title, QWidget *parent) : QWidget(parent), title_(title)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

int PlotWidget::addTrace(const QString &name, const QColor &c)
{
    traces_.push_back({name, c, {}, true, false});
    return traces_.size() - 1;
}

void PlotWidget::setTrace(int i, const QVector<QPointF> &pts)
{
    if (i >= 0 && i < traces_.size()) traces_[i].pts = pts;
    update();
}

void PlotWidget::setTraceY(int i, const std::vector<float> &y, double x0, double dx)
{
    QVector<QPointF> v;
    v.reserve(int(y.size()));
    for (size_t k = 0; k < y.size(); k++) v.push_back({x0 + dx * double(k), double(y[k])});
    setTrace(i, v);
}

void PlotWidget::setTraceVisible(int i, bool v)
{
    if (i >= 0 && i < traces_.size()) traces_[i].visible = v;
    update();
}

void PlotWidget::autoY(double pad)
{
    double lo = 1e300, hi = -1e300;
    for (const auto &t : traces_)
        if (t.visible)
            for (const auto &p : t.pts) {
                lo = std::min(lo, p.y());
                hi = std::max(hi, p.y());
            }
    if (lo > hi) return;
    if (hi - lo < 1e-9) {
        lo -= 1;
        hi += 1;
    }
    const double d = (hi - lo) * pad;
    setYRange(lo - d, hi + d);
}

QPointF PlotWidget::map(const QRectF &r, double x, double y) const
{
    double fy;
    if (logY_) {
        const double a = std::log10(std::max(y0_, 1e-12)), b = std::log10(std::max(y1_, 1e-12));
        fy = (std::log10(std::max(y, 1e-12)) - a) / (b - a);
    } else fy = (y - y0_) / (y1_ - y0_);
    const double fx = (x - x0_) / (x1_ - x0_);
    return {r.left() + fx * r.width(), r.bottom() - fy * r.height()};
}

static QString tick(double v)
{
    const double a = std::fabs(v);
    if (a >= 1000) return QString::number(v, 'f', 0);
    if (a >= 10) return QString::number(v, 'f', 1).remove(QRegularExpression("\\.0$"));
    return QString::number(v, 'g', 3);
}

void PlotWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    p.fillRect(rect(), QColor("#1b1e23"));
    QFont f = font();
    f.setPointSizeF(9.0);
    p.setFont(f);
    const QFontMetrics fm(f);
    const int top = title_.isEmpty() ? fm.height() / 2 + 4 : fm.height() + fm.height() / 2 + 8;
    const int left = fm.horizontalAdvance("-100.0") + 8;
    const int bottom = fm.height() + (xl_.isEmpty() ? 6 : fm.height() + 6);
    const QRectF r(left, top, width() - left - 8, height() - top - bottom);
    if (!title_.isEmpty()) {
        QFont tf = f;
        tf.setBold(true);
        tf.setPointSizeF(9.5);
        p.setFont(tf);
        p.setPen(QColor("#c9d3e3"));
        p.drawText(QRect(6, 2, width() - 12, fm.height() + 2), Qt::AlignLeft | Qt::AlignVCenter, title_);
        p.setFont(f);
    }
    p.fillRect(r, QColor("#111316"));
    // grid + ticks
    p.setPen(QPen(QColor("#2c3138"), 1, Qt::DotLine));
    const int nx = 8, ny = 6;
    for (int i = 0; i <= nx; i++) {
        const double x = x0_ + (x1_ - x0_) * i / nx;
        const QPointF a = map(r, x, y0_);
        p.setPen(QPen(QColor("#2c3138"), 1, Qt::DotLine));
        p.drawLine(QPointF(a.x(), r.top()), QPointF(a.x(), r.bottom()));
        p.setPen(QColor("#8a93a0"));
        p.drawText(QRectF(a.x() - 30, r.bottom() + 1, 60, fm.height()), Qt::AlignHCenter | Qt::AlignTop, tick(x));
    }
    for (int i = 0; i <= ny; i++) {
        double y;
        if (logY_) y = std::pow(10.0, std::log10(std::max(y0_, 1e-12)) + (std::log10(y1_) - std::log10(std::max(y0_, 1e-12))) * i / ny);
        else y = y0_ + (y1_ - y0_) * i / ny;
        const QPointF a = map(r, x0_, y);
        p.setPen(QPen(QColor("#2c3138"), 1, Qt::DotLine));
        p.drawLine(QPointF(r.left(), a.y()), QPointF(r.right(), a.y()));
        p.setPen(QColor("#8a93a0"));
        p.drawText(QRectF(0, a.y() - fm.height() / 2.0, left - 4, fm.height()), Qt::AlignRight | Qt::AlignVCenter,
                   logY_ ? QString("1e%1").arg(int(std::round(std::log10(y)))) : tick(y));
    }
    if (!xl_.isEmpty()) {
        p.setPen(QColor("#7d8794"));
        p.drawText(QRectF(r.left(), height() - fm.height() - 2, r.width(), fm.height()), Qt::AlignLeft, xl_);
    }
    p.save();
    p.setClipRect(r);
    p.setRenderHint(QPainter::Antialiasing, true);
    for (const auto &h : hl_) {
        p.setPen(QPen(h.color, 1, Qt::DashLine));
        const QPointF a = map(r, x0_, h.y);
        p.drawLine(QPointF(r.left(), a.y()), QPointF(r.right(), a.y()));
        if (!h.label.isEmpty()) p.drawText(QPointF(r.right() - fm.horizontalAdvance(h.label) - 4, a.y() - 2), h.label);
    }
    for (const auto &v : vl_) {
        p.setPen(QPen(v.color, 1, Qt::DashLine));
        const QPointF a = map(r, v.x, y0_);
        p.drawLine(QPointF(a.x(), r.top()), QPointF(a.x(), r.bottom()));
        if (!v.label.isEmpty()) p.drawText(QPointF(a.x() + 3, r.top() + fm.height()), v.label);
    }
    bool any = false;
    for (const auto &t : traces_) {
        if (!t.visible || t.pts.size() < 2) continue;
        any = true;
        p.setPen(QPen(t.color, 1.2));
        QPainterPath path;
        // decimate to ~2 points per pixel column (min/max) for long traces
        const int n = t.pts.size();
        if (n > 4 * r.width()) {
            const int cols = int(r.width());
            for (int c = 0; c < cols; c++) {
                const int a = int(qint64(c) * n / cols), b = std::max(a + 1, int(qint64(c + 1) * n / cols));
                double lo = 1e300, hi = -1e300;
                for (int k = a; k < b && k < n; k++) {
                    lo = std::min(lo, t.pts[k].y());
                    hi = std::max(hi, t.pts[k].y());
                }
                const QPointF pl = map(r, t.pts[a].x(), lo), ph = map(r, t.pts[a].x(), hi);
                if (c == 0) path.moveTo(pl);
                else path.lineTo(pl);
                path.lineTo(ph);
            }
        } else {
            path.moveTo(map(r, t.pts[0].x(), t.pts[0].y()));
            for (int k = 1; k < n; k++) path.lineTo(map(r, t.pts[k].x(), t.pts[k].y()));
        }
        p.drawPath(path);
    }
    for (const auto &m : mk_) {
        const QPointF a = map(r, m.x, m.y);
        p.setPen(Qt::NoPen);
        p.setBrush(m.color.isValid() ? m.color : QColor("#33ddff"));
        QPolygonF tri;
        tri << a << a + QPointF(-4, -7) << a + QPointF(4, -7);
        p.drawPolygon(tri);
        p.setPen(m.color.isValid() ? m.color : QColor("#33ddff"));
        p.drawText(a + QPointF(-8, -9), m.label);
    }
    p.restore();
    if (!any && !placeholder_.isEmpty()) {
        p.setPen(QColor("#6b7380"));
        p.drawText(r, Qt::AlignCenter | Qt::TextWordWrap, placeholder_);
    }
    p.setPen(QColor("#3a414b"));
    p.setBrush(Qt::NoBrush);
    p.drawRect(r);
}

WaterfallWidget::WaterfallWidget(QWidget *parent) : QWidget(parent)
{
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
}

static QRgb turbo(double t)
{
    t = std::clamp(t, 0.0, 1.0);
    // compact approximation of a dark-blue -> cyan -> yellow -> red palette
    const double r = std::clamp(1.5 * t * t + 0.1, 0.0, 1.0) * (t > 0.35 ? 1.0 : 0.3);
    const double g = std::clamp(std::sin(M_PI * t), 0.0, 1.0);
    const double b = std::clamp(0.35 + 0.65 * std::cos(M_PI * t * 0.9), 0.0, 1.0) * (t < 0.7 ? 1.0 : 0.4);
    return qRgb(int(r * 255), int(g * 255), int(b * 255));
}

void WaterfallWidget::resizeEvent(QResizeEvent *)
{
    if (img_.size() != size()) {
        QImage n(size(), QImage::Format_RGB32);
        n.fill(QColor("#0a1030"));
        img_ = n;
    }
}

void WaterfallWidget::clear()
{
    img_.fill(QColor("#0a1030"));
    update();
}

void WaterfallWidget::pushRow(const std::vector<float> &db, double lo, double hi)
{
    if (img_.isNull() || db.empty()) return;
    const int w = img_.width(), h = img_.height();
    memmove(img_.scanLine(1), img_.scanLine(0), size_t(img_.bytesPerLine()) * (h - 1));
    auto *row = reinterpret_cast<QRgb *>(img_.scanLine(0));
    for (int x = 0; x < w; x++) {
        const size_t a = size_t(x) * db.size() / w, b = std::max(a + 1, size_t(x + 1) * db.size() / w);
        float m = -400;
        for (size_t k = a; k < b && k < db.size(); k++) m = std::max(m, db[k]);
        row[x] = turbo((m - lo) / (hi - lo));
    }
    update();
}

void WaterfallWidget::paintEvent(QPaintEvent *)
{
    QPainter p(this);
    if (!img_.isNull()) p.drawImage(0, 0, img_);
    p.setPen(QColor("#3a414b"));
    p.drawRect(rect().adjusted(0, 0, -1, -1));
}
