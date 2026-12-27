#include "ui/CanvasItems.h"
#include "ui/InfiniteCanvasView.h"
#include "ui/VectorIcons.h"

#include <QFontMetricsF>
#include <QGraphicsSceneHoverEvent>
#include <QPainter>
#include <QPainterPathStroker>
#include <QtMath>

namespace af {

// ==================== PortItem (Hidden at rest, crisp monochrome dot on hover) ====================
PortItem::PortItem(const QString& nodeId, const QString& portId, bool isOutput, InfiniteCanvasView* ownerView, QGraphicsItem* parent)
    : QGraphicsItem(parent), nodeId_(nodeId), portId_(portId), isOutput_(isOutput), ownerView_(ownerView) {
    setAcceptHoverEvents(true);
    setCursor(Qt::CrossCursor);
    setZValue(10);
}

void PortItem::setVisibleHint(bool v) {
    visibleHint_ = v;
    update();
}

void PortItem::paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) {
    if (!visibleHint_ && !hovered_) return;
    const auto& th = ownerView_ ? ownerView_->theme() : lightTheme();
    painter->setRenderHint(QPainter::Antialiasing, true);
    const qreal r = hovered_ ? 5.2 : 3.8;
    painter->setPen(QPen(th.surface, 1.8));
    painter->setBrush(hovered_ ? th.inkPrimary : th.inkSecondary);
    painter->drawEllipse(QPointF(0, 0), r, r);
}

void PortItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = true;
    update();
    QGraphicsItem::hoverEnterEvent(event);
}

void PortItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = false;
    update();
    QGraphicsItem::hoverLeaveEvent(event);
}

// ==================== CanvasNodeItem (1:1 Monochrome Codex Minimal Card) ====================
CanvasNodeItem::CanvasNodeItem(const NodeSpec& spec, InfiniteCanvasView* ownerView)
    : spec_(spec), ownerView_(ownerView) {
    setFlags(QGraphicsItem::ItemIsMovable | QGraphicsItem::ItemIsSelectable | QGraphicsItem::ItemSendsGeometryChanges);
    setAcceptHoverEvents(true);
    setZValue(2);
    setPos(spec.position);
    rebuildPorts();
}

void CanvasNodeItem::rebuildPorts() {
    for (auto* p : ports_) delete p;
    ports_.clear();

    const auto& meta = nodeMeta(spec_.type);
    if (meta.outputs.empty()) return;

    // Clean single right handle + bottom handle for effortless wiring on hover
    const QString primaryOut = meta.outputs.front().id;
    auto* rightPort = new PortItem(spec_.id, primaryOut, true, ownerView_, this);
    rightPort->setPos(kWidth, kHeight * 0.5);
    rightPort->setToolTip("拖动连线：" + meta.outputs.front().label);
    ports_.push_back(rightPort);

    if (meta.outputs.size() > 1) {
        auto* bottomPort = new PortItem(spec_.id, meta.outputs[1].id, true, ownerView_, this);
        bottomPort->setPos(kWidth * 0.5, kHeight);
        bottomPort->setToolTip("拖动连线：" + meta.outputs[1].label);
        ports_.push_back(bottomPort);
    }
}

void CanvasNodeItem::updateSpec(const NodeSpec& spec) {
    const bool typeChanged = (spec_.type != spec.type);
    spec_ = spec;
    if (pos() != spec.position) setPos(spec.position);
    if (typeChanged) rebuildPorts();
    update();
}

void CanvasNodeItem::setRunBadge(const NodeRunBadge& badge) {
    runBadge_ = badge;
    update();
}

void CanvasNodeItem::setPulsePhase(qreal phase) {
    pulsePhase_ = phase;
    update();
}

void CanvasNodeItem::setShowPorts(bool show) {
    forcePorts_ = show;
    const bool vis = hovered_ || forcePorts_ || isSelected();
    for (auto* p : ports_) p->setVisibleHint(vis);
}

void CanvasNodeItem::hoverEnterEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = true;
    for (auto* p : ports_) p->setVisibleHint(true);
    update();
    QGraphicsItem::hoverEnterEvent(event);
}

void CanvasNodeItem::hoverLeaveEvent(QGraphicsSceneHoverEvent* event) {
    hovered_ = false;
    const bool vis = forcePorts_ || isSelected();
    for (auto* p : ports_) p->setVisibleHint(vis);
    update();
    QGraphicsItem::hoverLeaveEvent(event);
}

QVariant CanvasNodeItem::itemChange(GraphicsItemChange change, const QVariant& value) {
    if (change == QGraphicsItem::ItemPositionHasChanged && ownerView_) {
        spec_.position = value.toPointF();
        ownerView_->notifyNodeMoved(spec_.id, spec_.position);
    } else if (change == QGraphicsItem::ItemSelectedHasChanged) {
        const bool vis = hovered_ || forcePorts_ || value.toBool();
        for (auto* p : ports_) p->setVisibleHint(vis);
    }
    return QGraphicsItem::itemChange(change, value);
}

void CanvasNodeItem::paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) {
    painter->setRenderHint(QPainter::Antialiasing, true);
    const auto& th = ownerView_ ? ownerView_->theme() : lightTheme();
    const QRectF card(0, 0, kWidth, kHeight);

    const bool isRun = (runBadge_.status == "running");
    const bool isWait = (runBadge_.status == "waiting_human");
    const bool isFail = (runBadge_.status == "failed");
    const bool activeBorder = isSelected() || isRun || isWait || isFail;

    // Breathing monochrome halo ring when this node is actively executing or awaiting approval!
    if (isRun || isWait) {
        const qreal wave = 0.5 + 0.5 * std::sin(pulsePhase_);
        const qreal spread = 3.0 + wave * 3.8;
        QColor halo = th.inkPrimary;
        halo.setAlpha(th.dark ? static_cast<int>(90 - wave * 52) : static_cast<int>(64 - wave * 38));
        painter->setBrush(Qt::NoBrush);
        painter->setPen(QPen(halo, 1.8));
        painter->drawRoundedRect(card.adjusted(-spread, -spread, spread, spread), 12.0 + spread * 0.55, 12.0 + spread * 0.55);

        QColor softFill = th.inkPrimary;
        softFill.setAlpha(th.dark ? 16 : 9);
        painter->setPen(Qt::NoPen);
        painter->setBrush(softFill);
        painter->drawRoundedRect(card.adjusted(-2.2, -2.2, 2.2, 2.2), 13.8, 13.8);
    }

    // Whisper-soft ambient card shadow
    painter->setPen(Qt::NoPen);
    painter->setBrush(th.shadow);
    painter->drawRoundedRect(card.translated(0, 2.5), 12.5, 12.5);

    // Pure monochrome card body
    painter->setBrush(th.surface);
    QPen borderPen(activeBorder ? th.borderStrong : (hovered_ ? th.borderHover : th.border),
                   (isRun || isWait) ? 2.15 : (activeBorder ? 1.65 : 1.0));
    if (isFail) borderPen.setStyle(Qt::DashLine);
    painter->setPen(borderPen);
    painter->drawRoundedRect(card, 12, 12);

    // Crisp thin monochrome vector icon on left (NO colored background box!)
    paintVectorIcon(painter, nodeTypeIconId(spec_.type), QRectF(20, (kHeight - 23) * 0.5, 23, 23), th.inkPrimary, 1.45);

    // Clean Title
    QFont titleFont = painter->font();
    titleFont.setPointSize(10.2);
    titleFont.setWeight(QFont::DemiBold);
    painter->setFont(titleFont);
    painter->setPen(th.inkPrimary);
    const QFontMetricsF tfm(titleFont);
    const qreal rightMargin = (isRun || isWait) ? 72.0 : (runBadge_.status.isEmpty() ? 16.0 : 48.0);
    const QString elidedTitle = tfm.elidedText(spec_.label, Qt::ElideRight, kWidth - 56.0 - rightMargin);
    painter->drawText(QRectF(56, 19, kWidth - 56.0 - rightMargin, 20), Qt::AlignLeft | Qt::AlignVCenter, elidedTitle);

    // Quiet Subtitle (live executing detail when running, otherwise 4-word role description)
    QFont subFont = painter->font();
    subFont.setPointSize(8.4);
    subFont.setWeight(QFont::Normal);
    painter->setFont(subFont);
    painter->setPen((isRun || isWait) && !runBadge_.liveDetail.trimmed().isEmpty() ? th.inkPrimary : th.inkSecondary);
    const QFontMetricsF sfm(subFont);
    QString sub = spec_.description.trimmed().isEmpty() ? nodeMeta(spec_.type).displayName : spec_.description.trimmed();
    if ((isRun || isWait) && !runBadge_.liveDetail.trimmed().isEmpty()) {
        sub = runBadge_.liveDetail.trimmed();
    }
    painter->drawText(QRectF(56, 41, kWidth - 72.0, 17), Qt::AlignLeft | Qt::AlignVCenter,
                      sfm.elidedText(sub, Qt::ElideRight, kWidth - 72.0));

    // Unmistakable high-contrast monochrome status pill during active execution / replay
    if (isRun || isWait) {
        const QString txt = isRun ? "执行中" : "待审批";
        QFont sf = painter->font();
        sf.setPointSize(7.6);
        sf.setWeight(QFont::DemiBold);
        painter->setFont(sf);
        const QRectF pill(kWidth - 66, 11, 55, 20);
        painter->setPen(Qt::NoPen);
        painter->setBrush(th.inkPrimary);
        painter->drawRoundedRect(pill, 10, 10);

        // Pulsing monochrome dot inside pill
        const qreal dotAlpha = 0.45 + 0.55 * (0.5 + 0.5 * std::sin(pulsePhase_ * 1.4));
        QColor dotCol = th.surface;
        dotCol.setAlphaF(dotAlpha);
        painter->setBrush(dotCol);
        painter->drawEllipse(QPointF(pill.left() + 9.5, pill.center().y()), 2.6, 2.6);

        painter->setPen(th.surface);
        painter->drawText(pill.adjusted(14, 0, -4, 0), Qt::AlignCenter, txt);
    } else if (!runBadge_.status.isEmpty()) {
        QString txt;
        if (isFail) txt = "中断";
        else if (runBadge_.iteration > 1) txt = QString("✓×%1").arg(runBadge_.iteration);
        else txt = "✓";

        QFont sf = painter->font();
        sf.setPointSize(7.8);
        sf.setWeight(QFont::Medium);
        painter->setFont(sf);
        painter->setPen(isFail ? th.inkPrimary : th.inkMuted);
        painter->drawText(QRectF(kWidth - 50, 14, 38, 16), Qt::AlignRight | Qt::AlignVCenter, txt);
    }
}

// ==================== CanvasWireItem (Smart Face-to-Face + Open Chevron + Knockout Label) ====================
CanvasWireItem::CanvasWireItem(const WireSpec& spec, InfiniteCanvasView* ownerView)
    : spec_(spec), ownerView_(ownerView) {
    setFlags(QGraphicsItem::ItemIsSelectable);
    setZValue(1);
    refreshGeometry();
}

void CanvasWireItem::updateSpec(const WireSpec& spec) {
    spec_ = spec;
    refreshGeometry();
}

void CanvasWireItem::setActiveFlow(bool active, qreal dashOffset) {
    activeFlow_ = active;
    dashOffset_ = dashOffset;
    update();
}

void CanvasWireItem::refreshGeometry() {
    if (!ownerView_) return;
    const QRectF sr = ownerView_->nodeCardSceneRect(spec_.sourceNodeId);
    const QRectF tr = ownerView_->nodeCardSceneRect(spec_.targetNodeId);
    if (sr.isEmpty() || tr.isEmpty()) return;

    prepareGeometryChange();
    QPainterPath p;
    QPointF p1, p2;
    const qreal dxCenter = tr.center().x() - sr.center().x();

    isFeedbackArc_ = (spec_.sourcePort == "verdict" || spec_.sourcePort == "retry" || spec_.sourcePort == "reject");

    // Smart face-to-face anchor selection matching monochrome_codex_workflow_ui_1798169231037.jpg!
    if (tr.top() > sr.bottom() + 24.0) {
        // Target is cleanly BELOW source (e.g. 总控裁决 -> 思考型 Agent)
        const qreal xOff = dxCenter < -20.0 ? -10.0 : (dxCenter > 20.0 ? 10.0 : 0.0);
        p1 = QPointF(sr.center().x() + xOff, sr.bottom() + 2.0);
        p2 = QPointF(tr.center().x(), tr.top() - 4.0);
        p.moveTo(p1);
        const qreal spanY = p2.y() - p1.y();
        p.cubicTo(QPointF(p1.x(), p1.y() + spanY * 0.55), QPointF(p2.x(), p2.y() - spanY * 0.55), p2);
    } else if (sr.top() > tr.bottom() + 24.0) {
        // Target is cleanly ABOVE source (e.g. 伴生红队 -> 总控裁决 return arc!)
        isFeedbackArc_ = true;
        const qreal xOff = dxCenter < -20.0 ? 10.0 : (dxCenter > 20.0 ? -10.0 : 0.0);
        p1 = QPointF(sr.center().x(), sr.top() - 2.0);
        p2 = QPointF(tr.center().x() + xOff, tr.bottom() + 4.0);
        p.moveTo(p1);
        const qreal spanY = p1.y() - p2.y();
        p.cubicTo(QPointF(p1.x(), p1.y() - spanY * 0.55), QPointF(p2.x(), p2.y() + spanY * 0.55), p2);
    } else if (tr.left() > sr.right() - 10.0) {
        // Target is cleanly to the RIGHT (e.g. 总控裁决 -> 终稿输出, 思考型 Agent -> 伴生红队)
        p1 = QPointF(sr.right() + 2.0, sr.center().y());
        p2 = QPointF(tr.left() - 4.0, tr.center().y());
        p.moveTo(p1);
        const qreal spanX = qMax(45.0, (p2.x() - p1.x()) * 0.45);
        p.cubicTo(QPointF(p1.x() + spanX, p1.y()), QPointF(p2.x() - spanX, p2.y()), p2);
    } else {
        // Same-row backward loop: graceful sweeping dashed bottom curve
        isFeedbackArc_ = true;
        p1 = QPointF(sr.center().x(), sr.bottom() + 2.0);
        p2 = QPointF(tr.center().x(), tr.bottom() + 4.0);
        p.moveTo(p1);
        const qreal bowY = qMax(sr.bottom(), tr.bottom()) + 88.0;
        p.cubicTo(QPointF(p1.x(), bowY), QPointF(p2.x(), bowY), p2);
    }

    labelPos_ = p.pointAtPercent(0.5);
    const QPointF nearEnd = p.pointAtPercent(0.95);
    arrowTip_ = p2;
    QPointF dir = p2 - nearEnd;
    const qreal len = qHypot(dir.x(), dir.y());
    arrowDir_ = (len > 1e-4) ? (dir / len) : QPointF(1, 0);

    setPath(p);
    labelRect_ = QRectF(labelPos_.x() - 75, labelPos_.y() - 14, 150, 28);
    update();
}

QRectF CanvasWireItem::boundingRect() const {
    return QGraphicsPathItem::boundingRect().united(labelRect_).adjusted(-16, -16, 16, 16);
}

QPainterPath CanvasWireItem::shape() const {
    QPainterPathStroker stroker;
    stroker.setWidth(18.0);
    QPainterPath s = stroker.createStroke(path());
    if (!labelRect_.isEmpty()) s.addRect(labelRect_);
    return s;
}

void CanvasWireItem::paint(QPainter* painter, const QStyleOptionGraphicsItem*, QWidget*) {
    painter->setRenderHint(QPainter::Antialiasing, true);
    const auto& th = ownerView_ ? ownerView_->theme() : lightTheme();

    const bool highlighted = isSelected() || activeFlow_;
    const QColor stroke = highlighted ? th.wireActive : th.wire;

    QPen pen(stroke, highlighted ? 1.85 : 1.35);
    pen.setCapStyle(Qt::RoundCap);
    if (isFeedbackArc_ || activeFlow_) {
        pen.setStyle(Qt::CustomDashLine);
        pen.setDashPattern({5.0, 4.5});
        pen.setDashOffset(dashOffset_);
    }
    painter->setPen(pen);
    painter->setBrush(Qt::NoBrush);
    painter->drawPath(path());

    // Delicate Open V-Chevron Arrowhead (matches Dieter Rams / Codex minimalism!)
    const qreal sz = 6.5;
    const QPointF perp(-arrowDir_.y(), arrowDir_.x());
    QPen arrowPen(stroke, highlighted ? 1.85 : 1.35, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    painter->setPen(arrowPen);
    painter->drawLine(arrowTip_, arrowTip_ - arrowDir_ * sz + perp * (sz * 0.65));
    painter->drawLine(arrowTip_, arrowTip_ - arrowDir_ * sz - perp * (sz * 0.65));

    // Plain Quiet Text Label on Clean Canvas-Color Knockout (ZERO heavy pill box!)
    const QString label = spec_.firewall.label.trimmed();
    if (!label.isEmpty()) {
        QFont f = painter->font();
        f.setPointSize(8.5);
        f.setWeight(highlighted ? QFont::DemiBold : QFont::Normal);
        painter->setFont(f);
        const QFontMetricsF fm(f);
        const qreal tw = fm.horizontalAdvance(label);
        const qreal pw = tw + 14.0;
        const qreal ph = 20.0;
        const QRectF kr(labelPos_.x() - pw * 0.5, labelPos_.y() - ph * 0.5, pw, ph);
        labelRect_ = kr;

        // Subtle knockout fill matching canvas background so line breaks cleanly around label
        painter->setPen(Qt::NoPen);
        painter->setBrush(th.canvasBg);
        painter->drawRoundedRect(kr, 6, 6);

        painter->setPen(highlighted ? th.inkPrimary : th.inkSecondary);
        painter->drawText(kr, Qt::AlignCenter, label);
    }
}

} // namespace af
