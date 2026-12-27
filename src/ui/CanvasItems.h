#pragma once

#include "core/Models.h"
#include "ui/Theme.h"

#include <QGraphicsItem>
#include <QGraphicsPathItem>
#include <QPainterPath>

namespace af {

class InfiniteCanvasView;

enum CanvasItemType {
    TypeNodeItem = QGraphicsItem::UserType + 1,
    TypePortItem = QGraphicsItem::UserType + 2,
    TypeWireItem = QGraphicsItem::UserType + 3
};

struct NodeRunBadge {
    QString status;     // "" | "running" | "completed" | "waiting_human" | "failed"
    int iteration = 0;
    QString liveDetail; // optional live step hint while running (e.g. tool name / round phase)
};

// Hover-revealed minimal monochrome port handle (invisible at rest so cards stay 100% pure!)
class PortItem : public QGraphicsItem {
public:
    PortItem(const QString& nodeId, const QString& portId, bool isOutput, InfiniteCanvasView* ownerView, QGraphicsItem* parent);

    int type() const override { return TypePortItem; }
    QRectF boundingRect() const override { return QRectF(-8, -8, 16, 16); }
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

    QString nodeId() const { return nodeId_; }
    QString portId() const { return portId_; }
    bool isOutput() const { return isOutput_; }
    void setVisibleHint(bool v);

protected:
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;

private:
    QString nodeId_;
    QString portId_;
    bool isOutput_ = false;
    InfiniteCanvasView* ownerView_ = nullptr;
    bool hovered_ = false;
    bool visibleHint_ = false;
};

// Serene 226x78 Monochrome Editorial Card (1:1 match with Codex Quiet Light & Dark!)
class CanvasNodeItem : public QGraphicsItem {
public:
    static constexpr qreal kWidth = 226.0;
    static constexpr qreal kHeight = 78.0;

    explicit CanvasNodeItem(const NodeSpec& spec, InfiniteCanvasView* ownerView);

    int type() const override { return TypeNodeItem; }
    QRectF boundingRect() const override { return QRectF(-16, -16, kWidth + 32, kHeight + 32); }
    QRectF cardSceneRect() const { return mapRectToScene(QRectF(0, 0, kWidth, kHeight)); }
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

    const NodeSpec& spec() const { return spec_; }
    QString nodeId() const { return spec_.id; }
    void updateSpec(const NodeSpec& spec);
    void setRunBadge(const NodeRunBadge& badge);
    void setPulsePhase(qreal phase);
    void setShowPorts(bool show);

protected:
    QVariant itemChange(GraphicsItemChange change, const QVariant& value) override;
    void hoverEnterEvent(QGraphicsSceneHoverEvent* event) override;
    void hoverLeaveEvent(QGraphicsSceneHoverEvent* event) override;

private:
    void rebuildPorts();

    NodeSpec spec_;
    NodeRunBadge runBadge_;
    qreal pulsePhase_ = 0.0;
    InfiniteCanvasView* ownerView_ = nullptr;
    bool hovered_ = false;
    bool forcePorts_ = false;
    std::vector<PortItem*> ports_; // owned as QGraphicsItem children
};

// Smart Face-to-Face Minimalist Wire with Open-Chevron Arrow & Knockout Plain Text Label
class CanvasWireItem : public QGraphicsPathItem {
public:
    CanvasWireItem(const WireSpec& spec, InfiniteCanvasView* ownerView);

    int type() const override { return TypeWireItem; }
    QRectF boundingRect() const override;
    QPainterPath shape() const override;
    void paint(QPainter* painter, const QStyleOptionGraphicsItem* option, QWidget* widget) override;

    const WireSpec& spec() const { return spec_; }
    QString wireId() const { return spec_.id; }
    void updateSpec(const WireSpec& spec);
    void setActiveFlow(bool active, qreal dashOffset = 0.0);
    void refreshGeometry();

private:
    WireSpec spec_;
    InfiniteCanvasView* ownerView_ = nullptr;
    bool activeFlow_ = false;
    bool isFeedbackArc_ = false;
    qreal dashOffset_ = 0.0;
    QPointF labelPos_;
    QPointF arrowTip_;
    QPointF arrowDir_{1.0, 0.0};
    QRectF labelRect_;
};

} // namespace af
