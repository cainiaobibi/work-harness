#include "ui/WorkbenchPane.h"
#include "ui/VectorIcons.h"

#include <QEvent>
#include <QHBoxLayout>
#include <QPainter>
#include <QPainterPath>
#include <QScrollBar>
#include <QTime>
#include <QVBoxLayout>

namespace af {

// Floating monochrome card with soft ambient shadow matching InspectorPanel 1:1 (ZERO canvas reflow!)
class FloatingLogCard : public QWidget {
public:
    explicit FloatingLogCard(QWidget* parent = nullptr) : QWidget(parent) {
        setAttribute(Qt::WA_StyledBackground, false);
    }
    void setTheme(const ThemePalette& th) {
        theme_ = th;
        update();
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);

        const QRectF cardRect = QRectF(rect()).adjusted(9.5, 6.5, -9.5, -9.5);
        constexpr qreal kRadius = 12.0;

        struct ShadowLayer { qreal expand; qreal offsetY; int alphaLight; int alphaDark; };
        static constexpr ShadowLayer kLayers[] = {
            { 6.5, 4.0,  3, 15 },
            { 4.2, 2.5,  5, 22 },
            { 2.2, 1.5,  8, 32 },
            { 0.8, 0.5, 11, 42 }
        };
        p.setPen(Qt::NoPen);
        for (const auto& l : kLayers) {
            p.setBrush(QColor(0, 0, 0, theme_.dark ? l.alphaDark : l.alphaLight));
            QRectF sr = cardRect.adjusted(-l.expand, -l.expand + l.offsetY, l.expand, l.expand + l.offsetY);
            p.drawRoundedRect(sr, kRadius + l.expand * 0.45, kRadius + l.expand * 0.45);
        }

        QPainterPath path;
        path.addRoundedRect(cardRect, kRadius, kRadius);
        p.fillPath(path, theme_.surface);
        p.setPen(QPen(theme_.border, 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawPath(path);
    }

private:
    ThemePalette theme_ = lightTheme();
};

WorkbenchPane::WorkbenchPane(QWidget* parent) : QWidget(parent) {
    setObjectName("codexWorkbench");
    setMinimumWidth(420);
    setAttribute(Qt::WA_StyledBackground, true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // Ultra-clean 38px header: [智能体切换 ⌄]  ···  [导出] [×]
    topBar_ = new QWidget(this);
    topBar_->setObjectName("wbTopBar");
    topBar_->setFixedHeight(38);
    auto* tl = new QHBoxLayout(topBar_);
    tl->setContentsMargins(12, 0, 10, 0);
    tl->setSpacing(6);

    wfSwitchBtn_ = new QPushButton("三角裁决闭环", topBar_);
    wfSwitchBtn_->setFixedHeight(28);
    wfSwitchBtn_->setCursor(Qt::PointingHandCursor);
    wfSwitchBtn_->setLayoutDirection(Qt::RightToLeft);
    wfSwitchBtn_->setToolTip("切换、新建、重命名或导入智能体");
    connect(wfSwitchBtn_, &QPushButton::clicked, this, [this]() { emit workflowMenuRequested(wfSwitchBtn_); });
    tl->addWidget(wfSwitchBtn_);

    filesModeTitle_ = new QLabel("文件查看器", topBar_);
    filesModeTitle_->setVisible(false);
    tl->addWidget(filesModeTitle_);

    tl->addStretch(1);

    exportBtn_ = new QPushButton(topBar_);
    exportBtn_->setFixedSize(26, 26);
    exportBtn_->setCursor(Qt::PointingHandCursor);
    exportBtn_->setToolTip("导出当前智能体为插件包…");
    connect(exportBtn_, &QPushButton::clicked, this, &WorkbenchPane::exportPluginRequested);
    tl->addWidget(exportBtn_);

    closePaneBtn_ = new QPushButton(topBar_);
    closePaneBtn_->setFixedSize(26, 26);
    closePaneBtn_->setCursor(Qt::PointingHandCursor);
    closePaneBtn_->setToolTip("收起右侧工作区");
    connect(closePaneBtn_, &QPushButton::clicked, this, &WorkbenchPane::closeWorkbenchRequested);
    tl->addWidget(closePaneBtn_);
    root->addWidget(topBar_);

    // Unified right-side surface: Page 0 = Infinite Agent Loop Canvas, Page 1 = Workspace File Viewer
    modeStack_ = new QStackedWidget(this);

    canvasHost_ = new QWidget(modeStack_);
    auto* cl = new QVBoxLayout(canvasHost_);
    cl->setContentsMargins(0, 0, 0, 0);
    cl->setSpacing(0);
    canvas_ = new InfiniteCanvasView(canvasHost_);
    cl->addWidget(canvas_, 1);

    inspector_ = new InspectorPanel(canvasHost_);
    buildLiveLogDock();

    canvasHost_->installEventFilter(this);
    inspector_->installEventFilter(this);
    modeStack_->addWidget(canvasHost_);

    fileViewer_ = new FileViewerPane(modeStack_);
    modeStack_->addWidget(fileViewer_);
    root->addWidget(modeStack_, 1);

    applyThemeStyles();
}

void WorkbenchPane::setMode(Mode mode) {
    mode_ = mode;
    const bool isCanvas = (mode_ == Mode::Canvas);
    if (modeStack_) modeStack_->setCurrentIndex(isCanvas ? 0 : 1);
    if (wfSwitchBtn_) wfSwitchBtn_->setVisible(isCanvas);
    if (exportBtn_) exportBtn_->setVisible(isCanvas);
    if (filesModeTitle_) filesModeTitle_->setVisible(!isCanvas);
    if (isCanvas) positionLoopOverlays();
}

void WorkbenchPane::buildLiveLogDock() {
    logDock_ = new FloatingLogCard(canvasHost_);
    logDock_->setVisible(false);

    auto* root = new QVBoxLayout(logDock_);
    root->setContentsMargins(16, 11, 15, 14);
    root->setSpacing(6);

    // Compact 30px monochrome header: [●] [当前执行：节点名 · 第N轮]  [当前节点][全部][跟随]  [展开][×]
    auto* hdr = new QWidget(logDock_);
    hdr->setObjectName("logDockHdr");
    auto* hl = new QHBoxLayout(hdr);
    hl->setContentsMargins(2, 0, 0, 5);
    hl->setSpacing(6);

    logPulseDot_ = new QLabel(hdr);
    logPulseDot_->setFixedSize(8, 8);
    hl->addWidget(logPulseDot_, 0, Qt::AlignVCenter);

    logActiveNodeBtn_ = new QPushButton("等待执行", hdr);
    logActiveNodeBtn_->setFixedHeight(24);
    logActiveNodeBtn_->setCursor(Qt::PointingHandCursor);
    logActiveNodeBtn_->setToolTip("点击在画布中定位当前执行节点");
    connect(logActiveNodeBtn_, &QPushButton::clicked, this, [this]() {
        const QString targetId = (logScope_ == LogScope::PinnedNode && !pinnedNodeId_.isEmpty())
                                     ? pinnedNodeId_
                                     : activeExecNodeId_;
        if (!targetId.isEmpty()) {
            if (canvas_) canvas_->focusNode(targetId);
            emit focusExecutionNodeRequested(targetId);
        }
    });
    hl->addWidget(logActiveNodeBtn_);

    hl->addStretch(1);

    logScopeNodeBtn_ = new QPushButton("当前节点", hdr);
    logScopeNodeBtn_->setFixedHeight(22);
    logScopeNodeBtn_->setCursor(Qt::PointingHandCursor);
    connect(logScopeNodeBtn_, &QPushButton::clicked, this, [this]() {
        logScope_ = LogScope::FollowActive;
        refreshLogDockHeader();
        refreshLogDockText();
    });
    hl->addWidget(logScopeNodeBtn_);

    logScopeAllBtn_ = new QPushButton("全部", hdr);
    logScopeAllBtn_->setFixedHeight(22);
    logScopeAllBtn_->setCursor(Qt::PointingHandCursor);
    connect(logScopeAllBtn_, &QPushButton::clicked, this, [this]() {
        logScope_ = LogScope::AllTimeline;
        refreshLogDockHeader();
        refreshLogDockText();
    });
    hl->addWidget(logScopeAllBtn_);

    logFollowBtn_ = new QPushButton("跟随执行", hdr);
    logFollowBtn_->setFixedHeight(22);
    logFollowBtn_->setCursor(Qt::PointingHandCursor);
    logFollowBtn_->setVisible(false);
    connect(logFollowBtn_, &QPushButton::clicked, this, [this]() {
        logScope_ = LogScope::FollowActive;
        refreshLogDockHeader();
        refreshLogDockText();
    });
    hl->addWidget(logFollowBtn_);

    logExpandBtn_ = new QPushButton(hdr);
    logExpandBtn_->setFixedSize(24, 24);
    logExpandBtn_->setCursor(Qt::PointingHandCursor);
    logExpandBtn_->setToolTip("展开 / 收起日志高度");
    connect(logExpandBtn_, &QPushButton::clicked, this, [this]() {
        logExpanded_ = !logExpanded_;
        styleLiveLogDock();
        positionLoopOverlays();
    });
    hl->addWidget(logExpandBtn_);

    logCloseBtn_ = new QPushButton(hdr);
    logCloseBtn_->setFixedSize(24, 24);
    logCloseBtn_->setCursor(Qt::PointingHandCursor);
    logCloseBtn_->setToolTip("收起实时节点日志（可随时从左下角重新打开）");
    connect(logCloseBtn_, &QPushButton::clicked, this, [this]() {
        logUserHidden_ = true;
        logDock_->setVisible(false);
        if (logReopenBtn_) logReopenBtn_->setVisible(logHasData_);
        positionLoopOverlays();
    });
    hl->addWidget(logCloseBtn_);

    root->addWidget(hdr);

    logTextEdit_ = new QPlainTextEdit(logDock_);
    logTextEdit_->setReadOnly(true);
    logTextEdit_->setFrameShape(QFrame::NoFrame);
    logTextEdit_->setPlaceholderText("执行开始后将在此实时输出当前节点的运行日志…");
    root->addWidget(logTextEdit_, 1);

    // Compact reopen pill sitting cleanly next to the 57% zoom pill if user minimizes the log dock
    logReopenBtn_ = new QPushButton("节点日志", canvasHost_);
    logReopenBtn_->setFixedHeight(32);
    logReopenBtn_->setCursor(Qt::PointingHandCursor);
    logReopenBtn_->setToolTip("展开实时节点执行日志");
    logReopenBtn_->setVisible(false);
    connect(logReopenBtn_, &QPushButton::clicked, this, [this]() {
        logUserHidden_ = false;
        logReopenBtn_->setVisible(false);
        logDock_->setVisible(true);
        positionLoopOverlays();
        refreshLogDockText();
    });

    pulseTimer_ = new QTimer(this);
    pulseTimer_->setInterval(520);
    connect(pulseTimer_, &QTimer::timeout, this, [this]() {
        if (!logRunning_) {
            pulseTimer_->stop();
            pulseOn_ = true;
            styleLiveLogDock();
            return;
        }
        pulseOn_ = !pulseOn_;
        styleLiveLogDock();
    });
}

void WorkbenchPane::beginExecutionMonitor(const QString& runTitle) {
    runTitle_ = runTitle;
    runFinalState_.clear();
    activeExecNodeId_.clear();
    activeExecNodeLabel_.clear();
    activeExecState_ = "running";
    activeExecRound_ = 0;
    activeExecDetail_.clear();
    pinnedNodeId_.clear();
    pinnedNodeLabel_.clear();
    logsByNode_.clear();
    nodeHasStreamTail_.clear();
    allLogs_.clear();
    allHasStreamTail_ = false;

    logHasData_ = true;
    logUserHidden_ = false;
    logRunning_ = true;
    logScope_ = LogScope::FollowActive;
    pulseOn_ = true;
    if (pulseTimer_ && !pulseTimer_->isActive()) pulseTimer_->start();

    if (inspector_) inspector_->clearNodeLogs();
    if (logReopenBtn_) logReopenBtn_->setVisible(false);
    if (logDock_) {
        logDock_->setVisible(true);
        logDock_->raise();
    }
    refreshLogDockHeader();
    refreshLogDockText();
    styleLiveLogDock();
    positionLoopOverlays();
}

void WorkbenchPane::setActiveExecutionNode(const QString& nodeId,
                                           const QString& nodeLabel,
                                           const QString& state,
                                           int roundIdx,
                                           const QString& detail) {
    activeExecNodeId_ = nodeId;
    activeExecNodeLabel_ = nodeLabel.trimmed().isEmpty() ? nodeId : nodeLabel.trimmed();
    activeExecState_ = state;
    if (roundIdx > 0) activeExecRound_ = roundIdx;
    activeExecDetail_ = detail.trimmed();
    logHasData_ = true;

    if (state == "running" || state == "waiting_human") {
        logRunning_ = true;
        if (pulseTimer_ && !pulseTimer_->isActive()) pulseTimer_->start();
    }

    if (!logUserHidden_ && logDock_ && !logDock_->isVisible()) {
        logDock_->setVisible(true);
        logDock_->raise();
        positionLoopOverlays();
    } else if (logUserHidden_ && logReopenBtn_) {
        logReopenBtn_->setVisible(true);
    }

    refreshLogDockHeader();
    if (logScope_ == LogScope::FollowActive) {
        refreshLogDockText();
    }
    styleLiveLogDock();
}

void WorkbenchPane::appendNodeLog(const QString& nodeId,
                                  const QString& nodeLabel,
                                  const QString& line,
                                  bool replaceStreamLine) {
    const QString cleaned = line.trimmed();
    if (nodeId.isEmpty() || cleaned.isEmpty()) return;

    const QString ts = QTime::currentTime().toString("HH:mm:ss");
    const QString lbl = nodeLabel.trimmed().isEmpty() ? nodeId : nodeLabel.trimmed();
    const QString formattedNodeLine = QString("[%1] %2").arg(ts, cleaned);
    const QString formattedAllLine = QString("[%1][%2] %3").arg(ts, lbl, cleaned);

    // 1. Per-node ring buffer (max 240 lines)
    auto& nList = logsByNode_[nodeId];
    bool& nStream = nodeHasStreamTail_[nodeId];
    if (replaceStreamLine && nStream && !nList.isEmpty()) {
        nList.last() = formattedNodeLine;
    } else {
        nList.append(formattedNodeLine);
        nStream = replaceStreamLine;
        if (nList.size() > 240) nList.removeFirst();
    }

    // 2. Full timeline ring buffer (max 600 lines)
    if (replaceStreamLine && allHasStreamTail_ && !allLogs_.isEmpty() && allLogs_.last().contains(QString("[%1]").arg(lbl))) {
        allLogs_.last() = formattedAllLine;
    } else {
        allLogs_.append(formattedAllLine);
        allHasStreamTail_ = replaceStreamLine;
        if (allLogs_.size() > 600) allLogs_.removeFirst();
    }

    logHasData_ = true;
    if (inspector_) {
        inspector_->appendNodeLog(nodeId, formattedNodeLine, replaceStreamLine);
    }

    // Refresh dock only when visible & displaying this node (or All timeline)
    if (logDock_ && logDock_->isVisible()) {
        const bool viewingAll = (logScope_ == LogScope::AllTimeline);
        const bool viewingThis =
            (logScope_ == LogScope::FollowActive && nodeId == activeExecNodeId_) ||
            (logScope_ == LogScope::PinnedNode && nodeId == pinnedNodeId_);
        if (viewingAll || viewingThis) {
            refreshLogDockText();
        }
    }
}

void WorkbenchPane::finishExecutionMonitor(const QString& status, const QString& summary) {
    logRunning_ = false;
    runFinalState_ = status;
    activeExecState_ = status;
    if (!summary.trimmed().isEmpty()) activeExecDetail_ = summary.trimmed();
    pulseOn_ = true;
    if (pulseTimer_) pulseTimer_->stop();

    refreshLogDockHeader();
    refreshLogDockText();
    styleLiveLogDock();
}

void WorkbenchPane::inspectNodeLog(const QString& nodeId, const QString& nodeLabel) {
    if (!logHasData_ || nodeId.isEmpty()) return;
    pinnedNodeId_ = nodeId;
    pinnedNodeLabel_ = nodeLabel.trimmed().isEmpty() ? nodeId : nodeLabel.trimmed();
    logScope_ = (nodeId == activeExecNodeId_ && logRunning_) ? LogScope::FollowActive : LogScope::PinnedNode;
    refreshLogDockHeader();
    refreshLogDockText();
    styleLiveLogDock();
}

void WorkbenchPane::clearExecutionMonitor() {
    logHasData_ = false;
    logRunning_ = false;
    logUserHidden_ = false;
    if (pulseTimer_) pulseTimer_->stop();
    logsByNode_.clear();
    nodeHasStreamTail_.clear();
    allLogs_.clear();
    allHasStreamTail_ = false;
    activeExecNodeId_.clear();
    activeExecNodeLabel_.clear();
    activeExecState_.clear();
    activeExecRound_ = 0;
    activeExecDetail_.clear();
    pinnedNodeId_.clear();
    pinnedNodeLabel_.clear();
    if (inspector_) inspector_->clearNodeLogs();
    if (logDock_) logDock_->setVisible(false);
    if (logReopenBtn_) logReopenBtn_->setVisible(false);
}

void WorkbenchPane::refreshLogDockHeader() {
    if (!logActiveNodeBtn_) return;

    QString statusVerb;
    if (activeExecState_ == "waiting_human") statusVerb = "待审批";
    else if (logRunning_) statusVerb = "执行中";
    else if (runFinalState_ == "completed") statusVerb = "已完成";
    else if (runFinalState_ == "stopped") statusVerb = "已停止";
    else if (runFinalState_ == "failed") statusVerb = "中断";
    else statusVerb = "就绪";

    const QString nodeName = activeExecNodeLabel_.isEmpty()
                                 ? (runTitle_.isEmpty() ? QString("智能体") : runTitle_)
                                 : activeExecNodeLabel_;
    QString title = QString("%1 · %2").arg(statusVerb, nodeName);
    if (activeExecRound_ > 0) title += QString(" · 第 %1 轮").arg(activeExecRound_);
    if (!activeExecDetail_.isEmpty() && logRunning_) {
        QString d = activeExecDetail_;
        if (d.size() > 26) d = d.left(25) + "…";
        title += QString(" · %1").arg(d);
    }
    logActiveNodeBtn_->setText(title);

    if (logScopeNodeBtn_) {
        if (logScope_ == LogScope::PinnedNode && !pinnedNodeLabel_.isEmpty()) {
            QString pl = pinnedNodeLabel_;
            if (pl.size() > 8) pl = pl.left(7) + "…";
            logScopeNodeBtn_->setText(QString("节点:%1").arg(pl));
        } else {
            logScopeNodeBtn_->setText("当前节点");
        }
    }

    if (logFollowBtn_) {
        const bool showFollow = (logScope_ == LogScope::PinnedNode && !activeExecNodeId_.isEmpty() && pinnedNodeId_ != activeExecNodeId_);
        logFollowBtn_->setVisible(showFollow);
    }

    if (logReopenBtn_) {
        logReopenBtn_->setText(activeExecNodeLabel_.isEmpty()
                                   ? QString("节点日志")
                                   : QString("日志 · %1").arg(activeExecNodeLabel_.left(8)));
        logReopenBtn_->adjustSize();
        logReopenBtn_->setFixedHeight(32);
    }
}

void WorkbenchPane::refreshLogDockText() {
    if (!logTextEdit_) return;
    QString text;
    if (logScope_ == LogScope::AllTimeline) {
        text = allLogs_.join("\n");
    } else if (logScope_ == LogScope::PinnedNode && !pinnedNodeId_.isEmpty()) {
        const QStringList lines = logsByNode_.value(pinnedNodeId_);
        text = lines.isEmpty()
                   ? QString("「%1」在本次运行中尚无日志输出。").arg(pinnedNodeLabel_)
                   : lines.join("\n");
    } else {
        const QStringList lines = logsByNode_.value(activeExecNodeId_);
        text = lines.isEmpty()
                   ? (activeExecNodeLabel_.isEmpty()
                          ? QString("等待节点启动…")
                          : QString("「%1」正在准备执行…").arg(activeExecNodeLabel_))
                   : lines.join("\n");
    }

    QScrollBar* sb = logTextEdit_->verticalScrollBar();
    const bool atBottom = !sb || (sb->value() >= sb->maximum() - 4);
    logTextEdit_->setPlainText(text);
    if (atBottom && sb) sb->setValue(sb->maximum());
}

void WorkbenchPane::styleLiveLogDock() {
    const auto& th = theme_;
    if (logDock_) logDock_->setTheme(th);

    if (logPulseDot_) {
        QColor dotCol = th.inkMuted;
        if (logRunning_) {
            dotCol = pulseOn_ ? th.inkPrimary : th.borderHover;
        } else if (runFinalState_ == "completed") {
            dotCol = th.inkSecondary;
        } else if (runFinalState_ == "failed") {
            dotCol = th.inkPrimary;
        }
        logPulseDot_->setStyleSheet(QString("background:%1; border-radius:4px; border:none;").arg(dotCol.name()));
    }

    if (logActiveNodeBtn_) {
        logActiveNodeBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:12px; padding:0 10px; font-size:11.5px; font-weight:600; }"
            "QPushButton:hover { border-color:%4; }"
        ).arg(logRunning_ ? th.inkPrimary.name() : th.surfaceSubtle.name(),
              logRunning_ ? th.surface.name() : th.inkPrimary.name(),
              logRunning_ ? th.inkPrimary.name() : th.border.name(),
              th.borderStrong.name()));
    }

    auto styleScopeBtn = [&](QPushButton* btn, bool active) {
        if (!btn) return;
        btn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:11px; padding:0 8px; font-size:11px; font-weight:%4; }"
            "QPushButton:hover { background:%5; color:%6; }"
        ).arg(active ? th.surfaceSubtle.name() : QString("transparent"),
              active ? th.inkPrimary.name() : th.inkSecondary.name(),
              active ? th.borderHover.name() : QString("transparent"),
              active ? "600" : "500",
              th.surfaceHover.name(),
              th.inkPrimary.name()));
    };
    styleScopeBtn(logScopeNodeBtn_, logScope_ == LogScope::FollowActive || logScope_ == LogScope::PinnedNode);
    styleScopeBtn(logScopeAllBtn_, logScope_ == LogScope::AllTimeline);
    if (logFollowBtn_) {
        logFollowBtn_->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:11px; padding:0 8px; font-size:11px; font-weight:500; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.inkPrimary.name(), th.borderHover.name(), th.surfaceHover.name()));
    }

    const QString ghostIcon = QString(
        "QPushButton { background:transparent; border:none; border-radius:6px; padding:0; }"
        "QPushButton:hover { background:%1; }"
    ).arg(th.surfaceHover.name());
    if (logExpandBtn_) {
        logExpandBtn_->setIcon(renderVectorIcon(logExpanded_ ? IconId::ChevronDown : IconId::ChevronUp, th.inkSecondary, 13));
        logExpandBtn_->setStyleSheet(ghostIcon);
    }
    if (logCloseBtn_) {
        logCloseBtn_->setIcon(renderVectorIcon(IconId::Close, th.inkMuted, 12));
        logCloseBtn_->setStyleSheet(ghostIcon);
    }

    if (logTextEdit_) {
        logTextEdit_->setStyleSheet(QString(
            "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:7px 9px; "
            "font-family:Consolas,'Cascadia Mono','Microsoft YaHei UI',monospace; font-size:11.2px; }"
        ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    }

    if (logReopenBtn_) {
        logReopenBtn_->setIcon(renderVectorIcon(IconId::Terminal, th.inkPrimary, 13));
        logReopenBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:16px; padding:0 12px; font-size:11.5px; font-weight:500; }"
            "QPushButton:hover { background:%4; border-color:%5; }"
        ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
    }
}

bool WorkbenchPane::eventFilter(QObject* watched, QEvent* event) {
    if (event && ((watched == canvasHost_ && event->type() == QEvent::Resize) ||
                  (watched == inspector_ && (event->type() == QEvent::Show || event->type() == QEvent::Hide)))) {
        positionLoopOverlays();
    }
    return QWidget::eventFilter(watched, event);
}

void WorkbenchPane::positionLoopOverlays() {
    if (!canvasHost_ || !inspector_) return;
    const int W = canvasHost_->width();
    const int H = canvasHost_->height();
    if (W <= 0 || H <= 0) return;

    const int iw = inspector_->width();
    inspector_->setGeometry(W - iw - 2, 6, iw, qMax(220, H - 10));
    if (inspector_->isVisible()) inspector_->raise();

    // Floating Live Node Log Dock: sits cleanly at bottom right of the 57% zoom pill, never overlapping InspectorPanel!
    if (logDock_ && logDock_->isVisible()) {
        const int dockH = qMin(logExpanded_ ? 290 : 162, qMax(120, H - 72));
        const int leftX = 92; // Leaves clean breathing gap beside the 20..82px zoom pill
        const int rightLimit = inspector_->isVisible() ? (W - iw - 6) : (W - 14);
        int dockW = rightLimit - leftX;
        int xPos = leftX;
        if (dockW < 260) {
            xPos = 14;
            dockW = qMax(220, rightLimit - xPos);
        }
        logDock_->setGeometry(xPos, H - dockH - 12, dockW, dockH);
        logDock_->raise();
    }

    if (logReopenBtn_ && logReopenBtn_->isVisible()) {
        logReopenBtn_->adjustSize();
        logReopenBtn_->setFixedHeight(32);
        logReopenBtn_->move(92, H - logReopenBtn_->height() - 20);
        logReopenBtn_->raise();
    }
}

void WorkbenchPane::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyThemeStyles();
    if (canvas_) canvas_->setTheme(theme_);
    if (inspector_) inspector_->setTheme(theme_);
    if (fileViewer_) fileViewer_->setTheme(theme_);
}

void WorkbenchPane::setActiveWorkflowName(const QString& name) {
    if (wfSwitchBtn_) wfSwitchBtn_->setText(name);
}

void WorkbenchPane::applyThemeStyles() {
    const auto& th = theme_;
    const QString bg = th.dark ? th.canvasBg.name() : th.surface.name();
    setStyleSheet(QString("#codexWorkbench { background:%1; }").arg(bg));
    topBar_->setStyleSheet(QString("#wbTopBar { background:%1; border-bottom:1px solid %2; }").arg(bg, th.border.name()));

    const QString ghostIcon = QString(
        "QPushButton { background:transparent; border:none; border-radius:6px; padding:0; }"
        "QPushButton:hover { background:%1; }"
    ).arg(th.surfaceHover.name());

    wfSwitchBtn_->setIcon(renderVectorIcon(IconId::ChevronDown, th.inkSecondary, 13));
    wfSwitchBtn_->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:none; border-radius:7px; padding:0 8px; font-size:12.5px; font-weight:600; }"
        "QPushButton:hover { background:%2; }"
    ).arg(th.inkPrimary.name(), th.surfaceHover.name()));

    if (filesModeTitle_) {
        filesModeTitle_->setStyleSheet(QString("font-size:12.5px; font-weight:600; color:%1; padding:0 4px; background:transparent;").arg(th.inkPrimary.name()));
    }

    exportBtn_->setIcon(renderVectorIcon(IconId::Package, th.inkSecondary, 14));
    exportBtn_->setStyleSheet(ghostIcon);
    closePaneBtn_->setIcon(renderVectorIcon(IconId::Close, th.inkMuted, 13));
    closePaneBtn_->setStyleSheet(ghostIcon);

    styleLiveLogDock();
}

} // namespace af
