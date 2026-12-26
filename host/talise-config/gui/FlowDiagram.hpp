// SPDX-License-Identifier: MIT
// Self-drawn signal-flow diagram (not a copy of ADI artwork). Nodes are real widgets laid out by a QGridLayout
// (layout-driven sizing, no pixel coordinates); arrows and region frames are painted between them.
#pragma once

#include <QFrame>
#include <QGridLayout>
#include <QLabel>
#include <QMap>
#include <QVBoxLayout>
#include <QWidget>

class FlowNode : public QFrame {
    Q_OBJECT
public:
    enum Kind { Talise, Fpga, Source, Lo, Mixer, Ext, Sink, Dac };
    FlowNode(const QString &id, const QString &title, Kind kind, QWidget *parent = nullptr);
    QVBoxLayout *body() { return body_; }
    const QString &id() const { return id_; }
    void setTitle(const QString &t) { title_->setText(t); }
    void setActive(bool on);      // highlight (selected tap etc.)
    void setStaged(bool on);      // yellow border (AD9528 edit mode)
    void setViolation(bool on);   // red border (advisory limit)
    void setDisabledLook(bool on);// grey (powered down / not present)
    QSize minimumSizeHint() const override;
signals:
    void clicked(QString id, Qt::KeyboardModifiers mods);

protected:
    void mousePressEvent(QMouseEvent *e) override;
    void paintEvent(QPaintEvent *e) override;

private:
    void restyle();
    QString id_;
    Kind kind_;
    QLabel *title_;
    QVBoxLayout *body_;
    bool active_ = false, staged_ = false, violation_ = false, greyed_ = false;
};

class FlowDiagram : public QWidget {
    Q_OBJECT
public:
    struct Edge {
        QString from, to;
        bool dashed = false;
        QColor color;
        QString label;
        bool vertical = false; // bottom->top (or top->bottom) instead of right->left
    };
    struct Region {
        QString title;
        QStringList ids;
        QColor color;
    };
    explicit FlowDiagram(QWidget *parent = nullptr);
    FlowNode *addNode(const QString &id, const QString &title, FlowNode::Kind kind, int row, int col, int rowSpan = 1,
                      int colSpan = 1);
    void addLabel(const QString &text, int row, int col, int colSpan = 1, const QString &tip = {});
    void link(const QString &from, const QString &to, bool dashed = false, const QColor &c = QColor(), const QString &label = {});
    void linkV(const QString &from, const QString &to, bool dashed = false, const QColor &c = QColor());
    void region(const QString &title, const QStringList &ids, const QColor &c = QColor("#5a6270"));
    void setEdgeColor(const QString &from, const QString &to, const QColor &c, bool dashed);
    FlowNode *node(const QString &id) const { return nodes_.value(id); }
    QGridLayout *grid() { return grid_; }

protected:
    void paintEvent(QPaintEvent *e) override;

private:
    QGridLayout *grid_;
    QMap<QString, FlowNode *> nodes_;
    QList<Edge> edges_;
    QList<Region> regions_;
};
