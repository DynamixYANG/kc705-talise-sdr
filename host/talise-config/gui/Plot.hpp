// SPDX-License-Identifier: MIT
// Lightweight plot widgets (spectrum, envelope, CCDF, strip charts) and a waterfall.
#pragma once

#include <QImage>
#include <QVector>
#include <QWidget>

class PlotWidget : public QWidget {
    Q_OBJECT
public:
    struct Trace {
        QString name;
        QColor color;
        QVector<QPointF> pts;
        bool visible = true;
        bool step = false;
    };
    struct HLine {
        double y;
        QColor color;
        QString label;
    };
    struct VLine {
        double x;
        QColor color;
        QString label;
    };
    struct Marker {
        double x, y;
        QString label;
        QColor color;
    };
    explicit PlotWidget(const QString &title = {}, QWidget *parent = nullptr);
    void setTitle(const QString &t) { title_ = t; update(); }
    void setXRange(double a, double b) { x0_ = a; x1_ = b; update(); }
    void setYRange(double a, double b) { y0_ = a; y1_ = b; update(); }
    void setLogY(bool on) { logY_ = on; update(); }
    void setXLabel(const QString &s) { xl_ = s; update(); }
    void setYLabel(const QString &s) { yl_ = s; update(); }
    void setPlaceholder(const QString &s) { placeholder_ = s; update(); }
    int addTrace(const QString &name, const QColor &c);
    void setTrace(int i, const QVector<QPointF> &pts);
    void setTraceY(int i, const std::vector<float> &y, double x0, double dx);
    void setTraceVisible(int i, bool v);
    void clearTraces() { traces_.clear(); update(); }
    void setHLines(const QList<HLine> &l) { hl_ = l; update(); }
    void setVLines(const QList<VLine> &l) { vl_ = l; update(); }
    void setMarkers(const QList<Marker> &m) { mk_ = m; update(); }
    void autoY(double padFrac = 0.1);
    QSize minimumSizeHint() const override { return {200, 120}; }
    QSize sizeHint() const override { return {420, 240}; }

protected:
    void paintEvent(QPaintEvent *) override;

private:
    QPointF map(const QRectF &r, double x, double y) const;
    QString title_, xl_, yl_, placeholder_;
    double x0_ = 0, x1_ = 1, y0_ = 0, y1_ = 1;
    bool logY_ = false;
    QList<Trace> traces_;
    QList<HLine> hl_;
    QList<VLine> vl_;
    QList<Marker> mk_;
};

class WaterfallWidget : public QWidget {
    Q_OBJECT
public:
    explicit WaterfallWidget(QWidget *parent = nullptr);
    void pushRow(const std::vector<float> &db, double minDb, double maxDb);
    void clear();
    QSize minimumSizeHint() const override { return {200, 80}; }

protected:
    void paintEvent(QPaintEvent *) override;
    void resizeEvent(QResizeEvent *) override;

private:
    QImage img_;
};
