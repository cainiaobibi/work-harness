#include "ui/InfiniteCanvasView.h"
#include "ui/VectorIcons.h"

#include <QContextMenuEvent>
#include <QGraphicsDropShadowEffect>
#include <QKeyEvent>
#include <QMouseEvent>
#include <QPainter>
#include <QResizeEvent>
#include <QScrollBar>
#include <QWheelEvent>
#include <QtMath>

namespace af {

InfiniteCanvasView::InfiniteCanvasView(QWidget* parent)
    : QGraphicsView(parent),
      scene_(new QGraphicsScene(this)),
      animTimer_(new QTimer(this)) {
    scene_->setSceneRect(-16000, -16000, 32000, 32000);
    scene_->setItemIndexMethod(QGraphicsScene::BspTreeIndex);
    setScene(scene_);

    setRenderHints(QPainter::Antialiasing | QPainter::TextAntialiasing | QPainter::SmoothPixmapTransform);
    setViewportUpdateMode(QGraphicsView::SmartViewportUpdate);
    setTransformationAnchor(QGraphicsView::AnchorUnderMouse);
    setResizeAnchor(QGraphicsView::NoAnchor);
    setDragMode(QGraphicsView::NoDrag);
    setFrameShape(QFrame::NoFrame);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    connect(scene_, &QGraphicsScene::selectionChanged, this, &InfiniteCanvasView::onSceneSelectionChanged);
    connect(animTimer_, &QTimer::timeout, this, [this]() {
        bool anyAnim = false;
        if (!activeWireId_.isEmpty()) {
            anyAnim = true;
            dashOffset_ -= 1.2;
            if (dashOffset_ < -100.0) dashOffset_ = 0.0;
            if (auto* w = wireItems_.value(activeWireId_, nullptr)) {
                w->setActiveFlow(true, dashOffset_);
            }
        }
        if (!pulsingNodeIds_.isEmpty()) {
            anyAnim = true;
            pulsePhase_ += 0.14;
            if (pulsePhase_ > 62.831853) pulsePhase_ = 0.0;
            for (const QString& nid : std::as_const(pulsingNodeIds_)) {
                if (auto* n = nodeItems_.value(nid, nullptr)) {
                    n->setPulsePhase(pulsePhase_);
                }
            }
        }
        if (!anyAnim) animTimer_->stop();
    });
    animTimer_->setInterval(33);

    buildFloatingControls();
    styleFloatingControls();
}

InfiniteCanvasView::~InfiniteCanvasView() {
    clearSceneItems();
}

void InfiniteCanvasView::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    styleFloatingControls();
    viewport()->update();
    for (auto* n : std::as_const(nodeItems_)) n->update();
    for (auto* w : std::as_const(wireItems_)) w->update();
}

void InfiniteCanvasView::buildFloatingControls() {
    // Parent directly to `this` (NOT viewport()) so QGraphicsView::scrollContentsBy never drifts them on pan/fitAll!
    addFabBtn_ = new QPushButton(this);
    addFabBtn_->setFixedSize(40, 40);
    addFabBtn_->setCursor(Qt::PointingHandCursor);
    addFabBtn_->setToolTip("添加节点（也可在画布空白处右键）");
    auto* fabShadow = new QGraphicsDropShadowEffect(addFabBtn_);
    fabShadow->setBlurRadius(14);
    fabShadow->setOffset(0, 2);
    fabShadow->setColor(QColor(0, 0, 0, 22));
    addFabBtn_->setGraphicsEffect(fabShadow);
    connect(addFabBtn_, &QPushButton::clicked, this, [this]() {
        const QPoint gp = addFabBtn_->mapToGlobal(QPoint(0, addFabBtn_->height() + 8));
        const QPointF sp = mapToScene(viewport()->rect().center()) - QPointF(113, 39);
        emit addMenuRequested(gp, sp);
    });

    // Bottom-left whisper-quiet '100%' pill (click to fit/center cleanly!)
    zoomPillBtn_ = new QPushButton("100%", this);
    zoomPillBtn_->setFixedSize(62, 32);
    zoomPillBtn_->setCursor(Qt::PointingHandCursor);
    zoomPillBtn_->setToolTip("点击居中重置缩放（滚轮可自由缩放）");
    connect(zoomPillBtn_, &QPushButton::clicked, this, &InfiniteCanvasView::fitAll);

    positionFloatingControls();
}

void InfiniteCanvasView::styleFloatingControls() {
    if (addFabBtn_) {
        addFabBtn_->setIcon(renderVectorIcon(IconId::Plus, theme_.inkPrimary, 17));
        addFabBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; border:1px solid %2; border-radius:20px; }"
            "QPushButton:hover { background:%3; border-color:%4; }"
        ).arg(theme_.surface.name(), theme_.border.name(), theme_.surfaceHover.name(), theme_.borderHover.name()));
    }
    if (zoomPillBtn_) {
        zoomPillBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:16px; font-size:12px; font-weight:500; }"
            "QPushButton:hover { background:%4; border-color:%5; }"
        ).arg(theme_.surface.name(), theme_.inkSecondary.name(), theme_.border.name(), theme_.surfaceHover.name(), theme_.borderHover.name()));
    }
}

void InfiniteCanvasView::positionFloatingControls() {
    if (addFabBtn_) {
        addFabBtn_->move(20, 18);
        addFabBtn_->raise();
    }
    if (zoomPillBtn_) {
        zoomPillBtn_->move(20, height() - zoomPillBtn_->height() - 20);
        zoomPillBtn_->raise();
    }
}

void InfiniteCanvasView::updateZoomLabel() {
    if (zoomPillBtn_) {
        zoomPillBtn_->setText(QString("%1%").arg(qRound(transform().m11() * 100.0)));
    }
}

void InfiniteCanvasView::resizeEvent(QResizeEvent* event) {
    QGraphicsView::resizeEvent(event);
    positionFloatingControls();
    if (pendingFitAll_ && viewport()->width() > 200 && viewport()->height() > 160) {
        pendingFitAll_ = false;
        fitAll();
    }
}

void InfiniteCanvasView::showEvent(QShowEvent* event) {
    QGraphicsView::showEvent(event);
    positionFloatingControls();
    if (pendingFitAll_) {
        QTimer::singleShot(0, this, [this]() {
            if (viewport()->width() > 200 && viewport()->height() > 160) {
                pendingFitAll_ = false;
                fitAll();
            }
        });
    }
}

void InfiniteCanvasView::clearSceneItems() {
    cancelTempWire();
    activeWireId_.clear();
    animTimer_->stop();
    for (auto* w : std::as_const(wireItems_)) {
        scene_->removeItem(w);
        delete w;
    }
    wireItems_.clear();
    for (auto* n : std::as_const(nodeItems_)) {
        scene_->removeItem(n);
        delete n;
    }
    nodeItems_.clear();
    scene_->clear();
}

void InfiniteCanvasView::loadGraph(const WorkflowGraph& graph) {
    loadingGraph_ = true;
    scene_->blockSignals(true);
    clearSceneItems();

    for (const auto& n : graph.nodes) {
        auto* item = new CanvasNodeItem(n, this);
        scene_->addItem(item);
        nodeItems_[n.id] = item;
    }
    for (const auto& w : graph.wires) {
        if (!nodeItems_.contains(w.sourceNodeId) || !nodeItems_.contains(w.targetNodeId)) continue;
        auto* item = new CanvasWireItem(w, this);
        scene_->addItem(item);
        wireItems_[w.id] = item;
    }
    scene_->blockSignals(false);
    loadingGraph_ = false;
    fitAll();
}

WorkflowGraph InfiniteCanvasView::exportGraph() const {
    WorkflowGraph g;
    g.nodes.reserve(nodeItems_.size());
    for (auto* n : std::as_const(nodeItems_)) g.nodes.push_back(n->spec());
    g.wires.reserve(wireItems_.size());
    for (auto* w : std::as_const(wireItems_)) g.wires.push_back(w->spec());
    return g;
}

void InfiniteCanvasView::addNode(const NodeSpec& spec, bool selectIt) {
    auto* item = new CanvasNodeItem(spec, this);
    scene_->addItem(item);
    nodeItems_[spec.id] = item;
    if (selectIt) {
        scene_->clearSelection();
        item->setSelected(true);
    }
    emit graphModified();
}

void InfiniteCanvasView::updateNode(const NodeSpec& spec) {
    if (auto* item = nodeItems_.value(spec.id, nullptr)) {
        item->updateSpec(spec);
        for (auto* w : std::as_const(wireItems_)) {
            if (w->spec().sourceNodeId == spec.id || w->spec().targetNodeId == spec.id) {
                w->refreshGeometry();
            }
        }
        emit graphModified();
    }
}

void InfiniteCanvasView::removeNode(const QString& nodeId) {
    auto* node = nodeItems_.take(nodeId);
    if (!node) return;

    QStringList deadWires;
    for (auto it = wireItems_.begin(); it != wireItems_.end(); ++it) {
        if (it.value()->spec().sourceNodeId == nodeId || it.value()->spec().targetNodeId == nodeId) {
            deadWires << it.key();
        }
    }
    for (const QString& wid : deadWires) {
        if (auto* w = wireItems_.take(wid)) {
            if (activeWireId_ == wid) activeWireId_.clear();
            scene_->removeItem(w);
            delete w;
        }
    }

    scene_->removeItem(node);
    delete node;
    emit selectionCleared();
    emit graphModified();
}

void InfiniteCanvasView::updateWire(const WireSpec& spec) {
    if (auto* w = wireItems_.value(spec.id, nullptr)) {
        w->updateSpec(spec);
        emit graphModified();
    }
}

void InfiniteCanvasView::removeWire(const QString& wireId) {
    auto* w = wireItems_.take(wireId);
    if (!w) return;
    if (activeWireId_ == wireId) activeWireId_.clear();
    scene_->removeItem(w);
    delete w;
    emit selectionCleared();
    emit graphModified();
}

QString InfiniteCanvasView::selectedNodeId() const {
    for (auto* item : scene_->selectedItems()) {
        if (item->type() == TypeNodeItem) return static_cast<CanvasNodeItem*>(item)->nodeId();
    }
    return {};
}

QString InfiniteCanvasView::selectedWireId() const {
    for (auto* item : scene_->selectedItems()) {
        if (item->type() == TypeWireItem) return static_cast<CanvasWireItem*>(item)->wireId();
    }
    return {};
}

void InfiniteCanvasView::setRunVisualState(const QHash<QString, NodeRunBadge>& badges, const QString& activeWireId) {
    pulsingNodeIds_.clear();
    for (auto it = nodeItems_.begin(); it != nodeItems_.end(); ++it) {
        const NodeRunBadge b = badges.value(it.key(), NodeRunBadge{});
        it.value()->setRunBadge(b);
        if (b.status == "running" || b.status == "waiting_human") {
            pulsingNodeIds_.append(it.key());
        }
    }
    activeWireId_ = activeWireId;
    for (auto it = wireItems_.begin(); it != wireItems_.end(); ++it) {
        it.value()->setActiveFlow(it.key() == activeWireId_, dashOffset_);
    }
    if (!activeWireId_.isEmpty() || !pulsingNodeIds_.isEmpty()) {
        if (!animTimer_->isActive()) animTimer_->start();
    } else {
        animTimer_->stop();
    }
}

void InfiniteCanvasView::clearRunVisualState() {
    setRunVisualState({}, {});
}

void InfiniteCanvasView::focusNode(const QString& nodeId) {
    if (auto* n = nodeItems_.value(nodeId, nullptr)) {
        centerOn(n->cardSceneRect().center());
    }
}

void InfiniteCanvasView::fitAll() {
    if (viewport()->width() < 200 || viewport()->height() < 160) {
        pendingFitAll_ = true;
        return;
    }
    pendingFitAll_ = false;
    resetTransform();
    if (nodeItems_.isEmpty()) {
        centerOn(450, 260);
        updateZoomLabel();
        return;
    }
    QRectF bounds;
    for (auto* n : std::as_const(nodeItems_)) {
        bounds = bounds.united(n->cardSceneRect());
    }
    bounds.adjust(-160, -130, 160, 130);
    fitInView(bounds, Qt::KeepAspectRatio);
    const qreal sc = transform().m11();
    if (sc > 1.0) {
        const qreal factor = 1.0 / sc;
        scale(factor, factor);
    } else if (sc < 0.45) {
        const qreal factor = 0.45 / sc;
        scale(factor, factor);
    }
    centerOn(bounds.center());
    updateZoomLabel();
}

QRectF InfiniteCanvasView::nodeCardSceneRect(const QString& nodeId) const {
    if (auto* n = nodeItems_.value(nodeId, nullptr)) return n->cardSceneRect();
    return {};
}

void InfiniteCanvasView::notifyNodeMoved(const QString& nodeId, const QPointF&) {
    if (loadingGraph_) return;
    for (auto* w : std::as_const(wireItems_)) {
        if (w->spec().sourceNodeId == nodeId || w->spec().targetNodeId == nodeId) {
            w->refreshGeometry();
        }
    }
    emit graphModified();
}

void InfiniteCanvasView::onSceneSelectionChanged() {
    const auto sel = scene_->selectedItems();
    for (auto* item : sel) {
        if (item->type() == TypeNodeItem) {
            emit nodeSelected(static_cast<CanvasNodeItem*>(item)->nodeId());
            return;
        }
    }
    for (auto* item : sel) {
        if (item->type() == TypeWireItem) {
            emit wireSelected(static_cast<CanvasWireItem*>(item)->wireId());
            return;
        }
    }
    emit selectionCleared();
}

void InfiniteCanvasView::drawBackground(QPainter* painter, const QRectF& rect) {
    painter->fillRect(rect, theme_.canvasBg);

    const qreal gridStep = 22.0;
    const qreal left = std::floor(rect.left() / gridStep) * gridStep;
    const qreal top = std::floor(rect.top() / gridStep) * gridStep;

    painter->setPen(QPen(theme_.canvasDot, 1.35));
    QVarLengthArray<QPointF, 512> points;
    for (qreal x = left; x < rect.right(); x += gridStep) {
        for (qreal y = top; y < rect.bottom(); y += gridStep) {
            points.append(QPointF(x, y));
        }
    }
    painter->drawPoints(points.data(), points.size());
}

void InfiniteCanvasView::wheelEvent(QWheelEvent* event) {
    const qreal curScale = transform().m11();
    const qreal factor = event->angleDelta().y() > 0 ? 1.12 : (1.0 / 1.12);
    const qreal nextScale = curScale * factor;
    if (nextScale < 0.25 || nextScale > 2.0) return;
    scale(factor, factor);
    updateZoomLabel();
    event->accept();
}

void InfiniteCanvasView::mousePressEvent(QMouseEvent* event) {
    const QPointF scenePos = mapToScene(event->pos());
    QGraphicsItem* hit = itemAt(event->pos());

    if (event->button() == Qt::LeftButton && hit && hit->type() == TypePortItem) {
        auto* port = static_cast<PortItem*>(hit);
        if (port->isOutput()) {
            draggingWire_ = true;
            dragSrcNodeId_ = port->nodeId();
            dragSrcPortId_ = port->portId();
            dragStartScenePos_ = port->scenePos();

            tempWireItem_ = new QGraphicsPathItem();
            tempWireItem_->setZValue(50);
            tempWireItem_->setPen(QPen(theme_.inkPrimary, 1.6, Qt::DashLine, Qt::RoundCap));
            scene_->addItem(tempWireItem_);
            updateTempWire(scenePos);
            event->accept();
            return;
        }
    }

    if (event->button() == Qt::MiddleButton || (event->button() == Qt::LeftButton && hit == nullptr)) {
        panning_ = true;
        lastPanPos_ = event->pos();
        setCursor(Qt::ClosedHandCursor);
        if (hit == nullptr) scene_->clearSelection();
        event->accept();
        return;
    }

    QGraphicsView::mousePressEvent(event);
}

void InfiniteCanvasView::mouseMoveEvent(QMouseEvent* event) {
    if (draggingWire_) {
        updateTempWire(mapToScene(event->pos()));
        event->accept();
        return;
    }
    if (panning_) {
        const QPoint delta = event->pos() - lastPanPos_;
        lastPanPos_ = event->pos();
        horizontalScrollBar()->setValue(horizontalScrollBar()->value() - delta.x());
        verticalScrollBar()->setValue(verticalScrollBar()->value() - delta.y());
        event->accept();
        return;
    }
    QGraphicsView::mouseMoveEvent(event);
}

void InfiniteCanvasView::mouseReleaseEvent(QMouseEvent* event) {
    if (draggingWire_) {
        const QPointF scenePos = mapToScene(event->pos());
        QString targetNodeId;
        for (auto* it : scene_->items(scenePos)) {
            if (it == tempWireItem_) continue;
            if (it->type() == TypeNodeItem) {
                auto* n = static_cast<CanvasNodeItem*>(it);
                if (nodeMeta(n->spec().type).hasInput) {
                    targetNodeId = n->nodeId();
                    break;
                }
            }
        }

        if (!targetNodeId.isEmpty() && targetNodeId != dragSrcNodeId_) {
            auto* srcNode = nodeItems_.value(dragSrcNodeId_, nullptr);
            auto* dstNode = nodeItems_.value(targetNodeId, nullptr);
            if (srcNode && dstNode) {
                WireSpec ws;
                ws.id = generateId("e");
                ws.sourceNodeId = dragSrcNodeId_;
                ws.sourcePort = dragSrcPortId_;
                ws.targetNodeId = targetNodeId;
                ws.targetPort = "in";
                ws.firewall.label = "流转";
                for (const auto& pm : nodeMeta(srcNode->spec().type).outputs) {
                    if (pm.id == dragSrcPortId_) { ws.firewall.label = pm.label; break; }
                }
                if (srcNode->spec().type == NodeType::Agent && dstNode->spec().type == NodeType::Critic) {
                    ws.firewall.label = "送审";
                    ws.firewall.stripThinking = true;
                    ws.firewall.delimiter = srcNode->spec().outputDelimiter.isEmpty() ? QString("===交付===") : srcNode->spec().outputDelimiter;
                    ws.firewall.zeroHistory = true;
                } else if (srcNode->spec().type == NodeType::Critic && dstNode->spec().type == NodeType::Orchestrator) {
                    ws.sourcePort = "verdict";
                    ws.firewall.label = "结果回主控";
                }

                auto* wItem = new CanvasWireItem(ws, this);
                scene_->addItem(wItem);
                wireItems_[ws.id] = wItem;
                scene_->clearSelection();
                wItem->setSelected(true);
                emit graphModified();
            }
        }
        cancelTempWire();
        event->accept();
        return;
    }

    if (panning_) {
        panning_ = false;
        setCursor(Qt::ArrowCursor);
        event->accept();
        return;
    }

    QGraphicsView::mouseReleaseEvent(event);
}

void InfiniteCanvasView::contextMenuEvent(QContextMenuEvent* event) {
    if (!itemAt(event->pos())) {
        emit addMenuRequested(event->globalPos(), mapToScene(event->pos()) - QPointF(113, 39));
        event->accept();
        return;
    }
    QGraphicsView::contextMenuEvent(event);
}

void InfiniteCanvasView::updateTempWire(const QPointF& endScenePos) {
    if (!tempWireItem_) return;
    QPainterPath p(dragStartScenePos_);
    const qreal dx = qMax(45.0, qAbs(endScenePos.x() - dragStartScenePos_.x()) * 0.45);
    p.cubicTo(QPointF(dragStartScenePos_.x() + dx, dragStartScenePos_.y()), QPointF(endScenePos.x() - dx, endScenePos.y()), endScenePos);
    tempWireItem_->setPath(p);
}

void InfiniteCanvasView::cancelTempWire() {
    draggingWire_ = false;
    if (tempWireItem_) {
        scene_->removeItem(tempWireItem_);
        delete tempWireItem_;
        tempWireItem_ = nullptr;
    }
}

void InfiniteCanvasView::keyPressEvent(QKeyEvent* event) {
    if (event->key() == Qt::Key_Delete || event->key() == Qt::Key_Backspace) {
        if (const QString nid = selectedNodeId(); !nid.isEmpty()) {
            removeNode(nid);
            event->accept();
            return;
        }
        if (const QString wid = selectedWireId(); !wid.isEmpty()) {
            removeWire(wid);
            event->accept();
            return;
        }
    }
    QGraphicsView::keyPressEvent(event);
}

} // namespace af
