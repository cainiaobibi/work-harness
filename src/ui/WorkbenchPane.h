#pragma once

#include "core/Models.h"
#include "ui/FileViewerPane.h"
#include "ui/InfiniteCanvasView.h"
#include "ui/InspectorPanel.h"
#include "ui/Theme.h"

#include <QHash>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QStackedWidget>
#include <QStringList>
#include <QTimer>
#include <QWidget>

namespace af {

class FloatingLogCard;

// On-demand Pure Right Visual Agent Canvas (hidden by default so app is pure 2-column Codex!).
// Zero extra tabs: clean 38px header (active agent switcher, export, close) + full-bleed InfiniteCanvasView
// + zero-jitter floating InspectorPanel overlay + on-demand floating Live Node Execution Log Dock.
class WorkbenchPane : public QWidget {
    Q_OBJECT
public:
    enum class Mode { Canvas, Files };

    explicit WorkbenchPane(QWidget* parent = nullptr);

    void setTheme(const ThemePalette& theme);
    void setActiveWorkflowName(const QString& name);
    void setMode(Mode mode);
    Mode mode() const { return mode_; }

    // Real-time Node Execution Monitor & Per-Node Log Dock (zero-clutter at rest, auto-opens on run!)
    void beginExecutionMonitor(const QString& runTitle);
    void setActiveExecutionNode(const QString& nodeId,
                                const QString& nodeLabel,
                                const QString& state,
                                int roundIdx,
                                const QString& detail = {});
    void appendNodeLog(const QString& nodeId,
                       const QString& nodeLabel,
                       const QString& line,
                       bool replaceStreamLine = false);
    void finishExecutionMonitor(const QString& status, const QString& summary = {});
    void inspectNodeLog(const QString& nodeId, const QString& nodeLabel);
    void clearExecutionMonitor();

    InfiniteCanvasView* canvas() const { return canvas_; }
    InspectorPanel* inspector() const { return inspector_; }
    FileViewerPane* fileViewer() const { return fileViewer_; }

signals:
    void workflowMenuRequested(QWidget* anchorBtn);
    void exportPluginRequested();
    void closeWorkbenchRequested();
    void focusExecutionNodeRequested(const QString& nodeId);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    void applyThemeStyles();
    void positionLoopOverlays();
    void buildLiveLogDock();
    void refreshLogDockHeader();
    void refreshLogDockText();
    void styleLiveLogDock();

    ThemePalette theme_ = lightTheme();

    QWidget* topBar_ = nullptr;
    QPushButton* wfSwitchBtn_ = nullptr;
    QLabel* filesModeTitle_ = nullptr;
    QPushButton* exportBtn_ = nullptr;
    QPushButton* closePaneBtn_ = nullptr;

    Mode mode_ = Mode::Canvas;
    QStackedWidget* modeStack_ = nullptr;
    QWidget* canvasHost_ = nullptr;
    InfiniteCanvasView* canvas_ = nullptr;
    InspectorPanel* inspector_ = nullptr;
    FileViewerPane* fileViewer_ = nullptr;

    // Floating Live Node Log Dock (hidden at rest, auto-visible during execution!)
    FloatingLogCard* logDock_ = nullptr;
    QPushButton* logReopenBtn_ = nullptr;
    QLabel* logPulseDot_ = nullptr;
    QPushButton* logActiveNodeBtn_ = nullptr;
    QPushButton* logScopeNodeBtn_ = nullptr;
    QPushButton* logScopeAllBtn_ = nullptr;
    QPushButton* logFollowBtn_ = nullptr;
    QPushButton* logExpandBtn_ = nullptr;
    QPushButton* logCloseBtn_ = nullptr;
    QPlainTextEdit* logTextEdit_ = nullptr;
    QTimer* pulseTimer_ = nullptr;

    bool logHasData_ = false;
    bool logUserHidden_ = false;
    bool logExpanded_ = false;
    bool logRunning_ = false;
    bool pulseOn_ = true;

    enum class LogScope { FollowActive, PinnedNode, AllTimeline };
    LogScope logScope_ = LogScope::FollowActive;

    QString runTitle_;
    QString runFinalState_;
    QString activeExecNodeId_;
    QString activeExecNodeLabel_;
    QString activeExecState_;
    int activeExecRound_ = 0;
    QString activeExecDetail_;

    QString pinnedNodeId_;
    QString pinnedNodeLabel_;

    QHash<QString, QStringList> logsByNode_;
    QHash<QString, bool> nodeHasStreamTail_;
    QStringList allLogs_;
    bool allHasStreamTail_ = false;
};

} // namespace af
