#pragma once

#include "core/Models.h"
#include "ui/CanvasItems.h"
#include "ui/Theme.h"

#include <QGraphicsPathItem>
#include <QGraphicsScene>
#include <QGraphicsView>
#include <QHash>
#include <QPushButton>
#include <QTimer>

namespace af {

class InfiniteCanvasView : public QGraphicsView {
    Q_OBJECT
public:
    explicit InfiniteCanvasView(QWidget* parent = nullptr);
    ~InfiniteCanvasView() override;

    void setTheme(const ThemePalette& theme);
    const ThemePalette& theme() const { return theme_; }

    void loadGraph(const WorkflowGraph& graph);
    WorkflowGraph exportGraph() const;

    void addNode(const NodeSpec& spec, bool selectIt = true);
    void updateNode(const NodeSpec& spec);
    void removeNode(const QString& nodeId);
    void updateWire(const WireSpec& spec);
    void removeWire(const QString& wireId);

    QString selectedNodeId() const;
    QString selectedWireId() const;
    int nodeCount() const { return nodeItems_.size(); }
    int wireCount() const { return wireItems_.size(); }

    void setRunVisualState(const QHash<QString, NodeRunBadge>& badges, const QString& activeWireId);
    void clearRunVisualState();
    void focusNode(const QString& nodeId);
    void fitAll();

    // Safe ID-keyed geometry lookup (ZERO dangling pointers!)
    QRectF nodeCardSceneRect(const QString& nodeId) const;
    void notifyNodeMoved(const QString& nodeId, const QPointF& newPos);

signals:
    void graphModified();
    void nodeSelected(const QString& nodeId);
    void wireSelected(const QString& wireId);
    void selectionCleared();
    void addMenuRequested(const QPoint& globalPos, const QPointF& scenePos);

protected:
    void drawBackground(QPainter* painter, const QRectF& rect) override;
    void wheelEvent(QWheelEvent* event) override;
    void mousePressEvent(QMouseEvent* event) override;
    void mouseMoveEvent(QMouseEvent* event) override;
    void mouseReleaseEvent(QMouseEvent* event) override;
    void contextMenuEvent(QContextMenuEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;
    void resizeEvent(QResizeEvent* event) override;
    void showEvent(QShowEvent* event) override;

private:
    void clearSceneItems();
    void updateTempWire(const QPointF& endScenePos);
    void cancelTempWire();
    void onSceneSelectionChanged();
    void buildFloatingControls();
    void styleFloatingControls();
    void positionFloatingControls();
    void updateZoomLabel();

    ThemePalette theme_ = lightTheme();
    QGraphicsScene* scene_ = nullptr; // owned by this
    QHash<QString, CanvasNodeItem*> nodeItems_;
    QHash<QString, CanvasWireItem*> wireItems_;

    // Minimal Floating Controls (ONLY top-left '+' circle & bottom-left '100%' pill!)
    QPushButton* addFabBtn_ = nullptr;
    QPushButton* zoomPillBtn_ = nullptr;

    // Pan state
    bool panning_ = false;
    QPoint lastPanPos_;

    // Interactive wire drag state
    bool draggingWire_ = false;
    QString dragSrcNodeId_;
    QString dragSrcPortId_;
    QPointF dragStartScenePos_;
    QGraphicsPathItem* tempWireItem_ = nullptr;

    // Active execution dash & pulse animation
    QTimer* animTimer_ = nullptr;
    QString activeWireId_;
    QStringList pulsingNodeIds_;
    qreal dashOffset_ = 0.0;
    qreal pulsePhase_ = 0.0;
    bool loadingGraph_ = false;
    bool pendingFitAll_ = false;
};

} // namespace af
