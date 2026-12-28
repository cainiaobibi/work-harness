#include "ui/MainWindow.h"
#include "core/ExtensionInstaller.h"
#include "core/McpClient.h"
#include "core/PluginExporter.h"
#include "core/PluginManager.h"
#include "core/Templates.h"
#include "core/ToolLibrary.h"
#include "ui/CleanMenu.h"
#include "ui/Dialogs.h"
#include "ui/VectorIcons.h"

#include <cstring>

#include <QAbstractButton>
#include <QApplication>
#include <QCursor>
#include <QDir>
#include <QEvent>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QInputDialog>
#include <QJsonArray>
#include <QJsonDocument>
#include <QKeySequence>
#include <QMessageBox>
#include <QSet>
#include <QShortcut>
#include <QShowEvent>
#include <QUrlQuery>
#include <QVBoxLayout>

#ifdef Q_OS_WIN
#include <windows.h>
#include <windowsx.h>
#include <psapi.h>
#endif

namespace af {

MainWindow::MainWindow(const QString& dataDir, QWidget* parent)
    : QMainWindow(parent),
      dataDir_(dataDir),
      storage_(std::make_unique<Storage>(QDir(dataDir).filePath("harness.db"))),
      llmClient_(new LlmClient(this)),
      defaultAgent_(new DefaultAgentEngine(llmClient_, storage_.get(), this)),
      bridgeToolRunner_(new CodexToolRunner(llmClient_, storage_.get(), this)),
      engine_(new ExecutionEngine(storage_.get(), llmClient_, this)),
      architect_(new AiArchitect(storage_.get(), llmClient_, this)),
      bridge_(new LocalBridgeServer(this)) {
    setWindowTitle("AgentFlow");
    setWindowIcon(renderAppLogoIcon());
    resize(1460, 860);

    if (!storage_->init()) {
        QMessageBox::critical(this, "数据库初始化失败", storage_->lastError());
    }
    aiConfig_ = AiArchitectConfig::load(*storage_);
    toolApprovalPolicy_ = storage_->getSetting("default_agent_approval", "auto");
    if (toolApprovalPolicy_ != "auto" && toolApprovalPolicy_ != "ask" && toolApprovalPolicy_ != "readonly") {
        toolApprovalPolicy_ = "auto";
    }
    reloadDisabledToolsFromLibrary();
    contextWindowTokens_ = qBound(8192, storage_->getSetting("default_agent_context_window", "56000").toInt(), 1000000);
    maxToolRounds_ = qBound(0, storage_->getSetting("default_agent_max_rounds", "0").toInt(), 10000);
    enableSupervisor_ = (storage_->getSetting("default_agent_supervisor", "1") != "0");
    supervisorProviderId_ = storage_->getSetting("default_agent_supervisor_provider", "").trimmed();
    supervisorModelOverride_ = storage_->getSetting("default_agent_supervisor_model", "").trimmed();

    if (storage_->listWorkflows().empty()) {
        const auto tpls = starterTemplates();
        if (!tpls.empty()) {
            WorkflowRecord demo = tpls.front();
            demo.id = "wf_demo_triangular";
            storage_->saveWorkflow(demo);
        }
    }

    // Exact Codex Desktop Shell:
    //   Left: Full-height Projects & Threads Sidebar (from y=0)
    //   Right: Unified 42px Top Bar (with on-demand "画布" toggle + window controls)
    //          + Inner Splitter [Pure Centered Codex Chat | On-Demand Visual Workflow Canvas (HIDDEN by default!)]
    rootSplitter_ = new QSplitter(Qt::Horizontal, this);
    rootSplitter_->setHandleWidth(1);
    rootSplitter_->setChildrenCollapsible(false);

    sidebar_ = new SidebarPanel(rootSplitter_);
    rootSplitter_->addWidget(sidebar_);

    rightArea_ = new QWidget(rootSplitter_);
    auto* rl = new QVBoxLayout(rightArea_);
    rl->setContentsMargins(0, 0, 0, 0);
    rl->setSpacing(0);

    rightTopBar_ = buildRightTopBar(rightArea_);
    rl->addWidget(rightTopBar_);

    mainViewStack_ = new QStackedWidget(rightArea_);

    contentSplitter_ = new QSplitter(Qt::Horizontal, mainViewStack_);
    contentSplitter_->setHandleWidth(1);
    contentSplitter_->setChildrenCollapsible(false);

    threadPane_ = new AiCopilotPane(contentSplitter_);
    workbench_ = new WorkbenchPane(contentSplitter_);
    workbench_->setVisible(false); // Pure 2-Column Codex Desktop at startup! Click "画布" anytime to open!

    contentSplitter_->addWidget(threadPane_);
    contentSplitter_->addWidget(workbench_);
    contentSplitter_->setStretchFactor(0, 1);
    contentSplitter_->setStretchFactor(1, 1);
    mainViewStack_->addWidget(contentSplitter_);

    agentStore_ = new AgentStorePage(storage_.get(), dataDir_, mainViewStack_);
    mainViewStack_->addWidget(agentStore_);
    toolLibrary_ = new ToolLibraryPage(storage_.get(), llmClient_, dataDir_, mainViewStack_);
    mainViewStack_->addWidget(toolLibrary_);
    pluginsPage_ = new PluginsPage(storage_.get(), dataDir_, mainViewStack_);
    mainViewStack_->addWidget(pluginsPage_);
    mainViewStack_->setCurrentWidget(contentSplitter_);
    rl->addWidget(mainViewStack_, 1);

    rootSplitter_->addWidget(rightArea_);
    rootSplitter_->setStretchFactor(0, 0);
    rootSplitter_->setStretchFactor(1, 1);
    rootSplitter_->setSizes({232, 1228});
    setCentralWidget(rootSplitter_);

    wireAllSignals();
    wireLocalBridge();

    cloudSync_ = new CloudSyncClient(storage_.get(), dataDir_, this);
    autoSyncTimer_ = new QTimer(this);
    autoSyncTimer_->setSingleShot(true);
    autoSyncTimer_->setInterval(4500);
    connect(autoSyncTimer_, &QTimer::timeout, this, [this]() {
        if (!cloudSync_) return;
        const auto st = cloudSync_->accountState();
        if (!st.loggedIn || !st.autoSync) return;
        cloudSync_->syncNow("smart", [](CloudSyncResult) {});
    });
    auto updateSidebarCloud = [this](const CloudAccountState& st) {
        if (!sidebar_) return;
        const QString sub = st.loggedIn
                                ? (st.lastRevision > 0
                                       ? QString("云端 v%1 · 已同步").arg(st.lastRevision)
                                       : QString("@%1 · 点击同步").arg(st.username))
                                : QString("备份智能体、工具与配置");
        sidebar_->setCloudAccountSummary(st.loggedIn, st.displayName.isEmpty() ? st.username : st.displayName, sub);
    };
    connect(cloudSync_, &CloudSyncClient::accountStateChanged, this, updateSidebarCloud);
    connect(cloudSync_, &CloudSyncClient::syncCompleted, this, [this](const CloudSyncResult& r) {
        if (r.ok) applyCloudPulledStateToUi();
    });
    updateSidebarCloud(cloudSync_->accountState());
    if (cloudSync_->accountState().loggedIn && cloudSync_->accountState().autoSync) {
        QTimer::singleShot(2500, this, [this]() {
            if (cloudSync_ && cloudSync_->accountState().loggedIn && cloudSync_->accountState().autoSync) {
                cloudSync_->syncNow("smart", [](CloudSyncResult) {});
            }
        });
    }

    const bool savedDark = storage_->getSetting("dark_mode", "1") != "0";
    setDarkMode(savedDark);
    workbench_->inspector()->setProviders(storage_->listProviders());

    // Pre-load default workflow into hidden canvas so clicking "画布" opens instantly with zero lag
    const auto wfs = storage_->listWorkflows();
    if (!wfs.empty()) loadWorkflow(wfs.front().id);

    ensureDefaultProjectAndThread();
    restartLocalBridge();
    refreshSidebar();
    syncSummaries();

    auto* saveSc = new QShortcut(QKeySequence::Save, this);
    connect(saveSc, &QShortcut::activated, this, [this]() {
        if (workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Files) {
            workbench_->fileViewer()->saveCurrentFile();
        } else {
            saveCurrentWorkflow(false);
        }
    });
    auto* newThrSc = new QShortcut(QKeySequence("Ctrl+N"), this);
    connect(newThrSc, &QShortcut::activated, this, [this]() { createNewThread(activeProject_.id); });
    auto* filesSc = new QShortcut(QKeySequence("Ctrl+E"), this);
    connect(filesSc, &QShortcut::activated, this, [this]() {
        const bool alreadyFiles = workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Files;
        setFilesOpen(!alreadyFiles);
    });
    auto* canvasSc = new QShortcut(QKeySequence("Ctrl+\\"), this);
    connect(canvasSc, &QShortcut::activated, this, [this]() {
        const bool alreadyCanvas = workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Canvas;
        setCanvasOpen(!alreadyCanvas);
    });
    auto* undoSc = new QShortcut(QKeySequence::Undo, this);
    connect(undoSc, &QShortcut::activated, this, &MainWindow::performUndo);
    auto* redoSc = new QShortcut(QKeySequence::Redo, this);
    connect(redoSc, &QShortcut::activated, this, &MainWindow::performRedo);

    threadPane_->focusComposer();
}

MainWindow::~MainWindow() {
    cleanupDirectCli();
}

QWidget* MainWindow::buildRightTopBar(QWidget* parent) {
    auto* bar = new QWidget(parent);
    bar->setObjectName("codexTopBar");
    bar->setFixedHeight(42);
    bar->setAttribute(Qt::WA_StyledBackground, true);

    auto* tl = new QHBoxLayout(bar);
    tl->setContentsMargins(14, 0, 6, 0);
    tl->setSpacing(6);

    expandSidebarBtn_ = new QPushButton(bar);
    expandSidebarBtn_->setFixedSize(28, 28);
    expandSidebarBtn_->setCursor(Qt::PointingHandCursor);
    expandSidebarBtn_->setToolTip("展开左侧栏");
    expandSidebarBtn_->setVisible(false);
    connect(expandSidebarBtn_, &QPushButton::clicked, this, [this]() {
        sidebar_->setVisible(true);
        updateThreadBreadcrumb();
    });
    tl->addWidget(expandSidebarBtn_);

    breadcrumbLbl_ = new QLabel("默认项目  /  新对话", bar);
    tl->addWidget(breadcrumbLbl_);

    tl->addStretch(1);

    clearThreadBtn_ = new QPushButton(bar);
    clearThreadBtn_->setFixedSize(28, 28);
    clearThreadBtn_->setCursor(Qt::PointingHandCursor);
    clearThreadBtn_->setToolTip("清空当前对话");
    clearThreadBtn_->setVisible(false);
    connect(clearThreadBtn_, &QPushButton::clicked, this, [this]() {
        if (QMessageBox::question(this, "清空当前对话",
                                  "将清空当前对话的所有消息与工具上下文记录（不可撤销），确定继续？",
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        storage_->clearThreadMessages(activeThread_.id);
        threadPane_->loadThreadMessages({});
        clearThreadBtn_->setVisible(false);
    });
    tl->addWidget(clearThreadBtn_);

    // Quiet Codex-style "文件" + "画布" right-pane mode toggles
    toggleFilesBtn_ = new QPushButton("  文件", bar);
    toggleFilesBtn_->setFixedHeight(28);
    toggleFilesBtn_->setCursor(Qt::PointingHandCursor);
    toggleFilesBtn_->setToolTip("在右侧打开 / 收起工作区文件查看器 (Ctrl+E)");
    connect(toggleFilesBtn_, &QPushButton::clicked, this, [this]() {
        const bool alreadyFiles = workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Files;
        setFilesOpen(!alreadyFiles);
    });
    tl->addWidget(toggleFilesBtn_);

    toggleCanvasBtn_ = new QPushButton("  画布", bar);
    toggleCanvasBtn_->setFixedHeight(28);
    toggleCanvasBtn_->setCursor(Qt::PointingHandCursor);
    toggleCanvasBtn_->setToolTip("打开 / 收起智能体画布 (Ctrl+\\)");
    connect(toggleCanvasBtn_, &QPushButton::clicked, this, [this]() {
        const bool alreadyCanvas = workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Canvas;
        setCanvasOpen(!alreadyCanvas);
    });
    tl->addWidget(toggleCanvasBtn_);

    tl->addSpacing(4);
    winSep_ = new QWidget(bar);
    winSep_->setFixedSize(1, 16);
    tl->addWidget(winSep_);
    tl->addSpacing(2);

    minBtn_ = new QPushButton(bar);
    minBtn_->setFixedSize(32, 32);
    minBtn_->setCursor(Qt::PointingHandCursor);
    minBtn_->setToolTip("最小化");
    minBtn_->setIconSize(QSize(13, 13));
    connect(minBtn_, &QPushButton::clicked, this, &QWidget::showMinimized);

    maxBtn_ = new QPushButton(bar);
    maxBtn_->setFixedSize(32, 32);
    maxBtn_->setCursor(Qt::PointingHandCursor);
    maxBtn_->setToolTip("最大化");
    maxBtn_->setIconSize(QSize(13, 13));
    connect(maxBtn_, &QPushButton::clicked, this, [this]() {
        if (isMaximized()) showNormal();
        else showMaximized();
    });

    closeBtn_ = new QPushButton(bar);
    closeBtn_->setFixedSize(32, 32);
    closeBtn_->setCursor(Qt::PointingHandCursor);
    closeBtn_->setToolTip("关闭");
    closeBtn_->setIconSize(QSize(13, 13));
    connect(closeBtn_, &QPushButton::clicked, this, &QWidget::close);

    tl->addWidget(minBtn_);
    tl->addWidget(maxBtn_);
    tl->addWidget(closeBtn_);
    return bar;
}

void MainWindow::showEvent(QShowEvent* event) {
    QMainWindow::showEvent(event);
#ifdef Q_OS_WIN
    if (!winFrameInitialized_) {
        winFrameInitialized_ = true;
        const HWND hwnd = reinterpret_cast<HWND>(winId());
        if (hwnd) {
            LONG style = GetWindowLongW(hwnd, GWL_STYLE);
            style |= (WS_CAPTION | WS_THICKFRAME | WS_MINIMIZEBOX | WS_MAXIMIZEBOX | WS_SYSMENU);
            SetWindowLongW(hwnd, GWL_STYLE, style);

            HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
            if (!dwm) dwm = LoadLibraryW(L"dwmapi.dll");
            if (dwm) {
                struct DwmMargins { int l, r, t, b; };
                using ExtendFn = HRESULT(WINAPI*)(HWND, const DwmMargins*);
                const FARPROC rawE = GetProcAddress(dwm, "DwmExtendFrameIntoClientArea");
                ExtendFn extendFrame = nullptr;
                std::memcpy(&extendFrame, &rawE, sizeof(extendFrame));
                if (extendFrame) {
                    const DwmMargins m{0, 0, 1, 0};
                    extendFrame(hwnd, &m);
                }
                using SetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
                const FARPROC rawA = GetProcAddress(dwm, "DwmSetWindowAttribute");
                SetAttrFn setAttr = nullptr;
                std::memcpy(&setAttr, &rawA, sizeof(setAttr));
                if (setAttr) {
                    const DWORD roundPref = 2;
                    setAttr(hwnd, 33, &roundPref, sizeof(roundPref));
                }
            }
            SetWindowPos(hwnd, nullptr, 0, 0, 0, 0,
                         SWP_FRAMECHANGED | SWP_NOMOVE | SWP_NOSIZE | SWP_NOZORDER | SWP_NOACTIVATE);
        }
    }
#endif
    applyWinTitleBarTheme();
    updateWindowControlIcons();
}

void MainWindow::changeEvent(QEvent* event) {
    QMainWindow::changeEvent(event);
    if (event && event->type() == QEvent::WindowStateChange) updateWindowControlIcons();
}

bool MainWindow::nativeEvent(const QByteArray& eventType, void* message, qintptr* result) {
#ifdef Q_OS_WIN
    if (eventType == "windows_generic_MSG" || eventType == "windows_dispatcher_MSG") {
        auto* msg = static_cast<MSG*>(message);
        if (msg->message == WM_NCCALCSIZE) {
            if (msg->wParam == TRUE) {
                auto* params = reinterpret_cast<NCCALCSIZE_PARAMS*>(msg->lParam);
                if (IsZoomed(msg->hwnd)) {
                    HMONITOR mon = MonitorFromWindow(msg->hwnd, MONITOR_DEFAULTTONEAREST);
                    MONITORINFO mi{};
                    mi.cbSize = sizeof(mi);
                    if (GetMonitorInfoW(mon, &mi)) params->rgrc[0] = mi.rcWork;
                }
            }
            *result = 0;
            return true;
        }
        if (msg->message == WM_NCHITTEST) {
            const int physX = GET_X_LPARAM(msg->lParam);
            const int physY = GET_Y_LPARAM(msg->lParam);
            RECT wr{};
            GetWindowRect(msg->hwnd, &wr);

            const bool maximized = IsZoomed(msg->hwnd) != FALSE;
            if (!maximized) {
                const int border = qMax(6, qRound(6.0 * devicePixelRatioF()));
                const bool left   = (physX >= wr.left && physX < wr.left + border);
                const bool right  = (physX < wr.right && physX >= wr.right - border);
                const bool top    = (physY >= wr.top && physY < wr.top + border);
                const bool bottom = (physY < wr.bottom && physY >= wr.bottom - border);

                if (top && left)     { *result = HTTOPLEFT;     return true; }
                if (top && right)    { *result = HTTOPRIGHT;    return true; }
                if (bottom && left)  { *result = HTBOTTOMLEFT;  return true; }
                if (bottom && right) { *result = HTBOTTOMRIGHT; return true; }
                if (left)            { *result = HTLEFT;        return true; }
                if (right)           { *result = HTRIGHT;       return true; }
                if (top)             { *result = HTTOP;         return true; }
                if (bottom)          { *result = HTBOTTOM;      return true; }
            }

            const QPoint local = mapFromGlobal(QCursor::pos());
            if (local.y() >= 0 && local.y() < 42) {
                QWidget* w = childAt(local);
                bool interactive = false;
                while (w && w != this) {
                    if (qobject_cast<QAbstractButton*>(w) || qobject_cast<QSplitterHandle*>(w)) {
                        interactive = true;
                        break;
                    }
                    w = w->parentWidget();
                }
                if (!interactive) {
                    *result = HTCAPTION;
                    return true;
                }
            }
            *result = HTCLIENT;
            return true;
        }
    }
#endif
    return QMainWindow::nativeEvent(eventType, message, result);
}

void MainWindow::applyWinTitleBarTheme() {
#ifdef Q_OS_WIN
    const HWND hwnd = reinterpret_cast<HWND>(winId());
    if (!hwnd) return;
    HMODULE dwm = GetModuleHandleW(L"dwmapi.dll");
    if (!dwm) dwm = LoadLibraryW(L"dwmapi.dll");
    if (!dwm) return;

    using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
    const FARPROC rawFn = GetProcAddress(dwm, "DwmSetWindowAttribute");
    DwmSetAttrFn setAttr = nullptr;
    std::memcpy(&setAttr, &rawFn, sizeof(setAttr));
    if (!setAttr) return;

    const BOOL darkMode = theme_.dark ? TRUE : FALSE;
    setAttr(hwnd, 20, &darkMode, sizeof(darkMode));
    const COLORREF borderRef = RGB(theme_.border.red(), theme_.border.green(), theme_.border.blue());
    setAttr(hwnd, 34, &borderRef, sizeof(borderRef));
#endif
}

void MainWindow::updateWindowControlIcons() {
    const auto& th = theme_;
    if (minBtn_) minBtn_->setIcon(renderVectorIcon(IconId::WinMinimize, th.inkSecondary, 14));
    if (maxBtn_) {
        maxBtn_->setIcon(renderVectorIcon(isMaximized() ? IconId::WinRestore : IconId::WinMaximize, th.inkSecondary, 14));
        maxBtn_->setToolTip(isMaximized() ? "还原" : "最大化");
    }
    if (closeBtn_) closeBtn_->setIcon(renderVectorIcon(IconId::WinClose, th.inkSecondary, 14));
}

void MainWindow::applyChromeTheme() {
    const auto& th = theme_;
    const QString bg = th.dark ? "#111113" : "#FFFFFF";
    if (rightTopBar_) {
        rightTopBar_->setStyleSheet(QString("#codexTopBar { background:%1; border-bottom:1px solid %2; }").arg(bg, th.border.name()));
    }
    if (breadcrumbLbl_) {
        breadcrumbLbl_->setStyleSheet(QString("font-size:13px; font-weight:600; color:%1;").arg(th.inkPrimary.name()));
    }
    const QString ghost = QString(
        "QPushButton { background:transparent; border:none; border-radius:7px; padding:0; }"
        "QPushButton:hover { background:%1; }"
    ).arg(th.surfaceHover.name());

    if (expandSidebarBtn_) {
        expandSidebarBtn_->setIcon(renderVectorIcon(IconId::PanelLeft, th.inkSecondary, 15));
        expandSidebarBtn_->setStyleSheet(ghost);
    }
    if (clearThreadBtn_) {
        clearThreadBtn_->setIcon(renderVectorIcon(IconId::Trash, th.inkMuted, 13));
        clearThreadBtn_->setStyleSheet(ghost);
    }
    auto styleRightToggle = [&](QPushButton* btn, IconId icon, bool active) {
        if (!btn) return;
        btn->setIcon(renderVectorIcon(icon, active ? th.inkPrimary : th.inkSecondary, 14));
        btn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 10px; font-size:12px; font-weight:%4; }"
            "QPushButton:hover { background:%5; color:%6; border-color:%7; }"
        ).arg(active ? th.surfaceHover.name() : QString("transparent"),
              active ? th.inkPrimary.name() : th.inkSecondary.name(),
              active ? th.borderHover.name() : th.border.name(),
              active ? "600" : "500",
              th.surfaceHover.name(),
              th.inkPrimary.name(),
              th.borderHover.name()));
    };
    const bool paneOpen = workbench_ && !workbench_->isHidden();
    styleRightToggle(toggleFilesBtn_, IconId::Folder, paneOpen && workbench_->mode() == WorkbenchPane::Mode::Files);
    styleRightToggle(toggleCanvasBtn_, IconId::PanelRight, paneOpen && workbench_->mode() == WorkbenchPane::Mode::Canvas);
    if (winSep_) winSep_->setStyleSheet(QString("background:%1;").arg(th.border.name()));
    if (minBtn_) minBtn_->setStyleSheet(ghost);
    if (maxBtn_) maxBtn_->setStyleSheet(ghost);
    if (closeBtn_) {
        closeBtn_->setStyleSheet(QString(
            "QPushButton { background:transparent; border:none; border-radius:7px; padding:0; }"
            "QPushButton:hover { background:%1; }"
        ).arg(th.dark ? QString("#3A1F22") : QString("#F3E8E8")));
    }
    updateWindowControlIcons();
}

void MainWindow::setDarkMode(bool dark) {
    theme_ = dark ? darkTheme() : lightTheme();
    if (storage_) storage_->setSetting("dark_mode", dark ? "1" : "0");
    qApp->setStyleSheet(buildAppStyleSheet(theme_));
    applyWinTitleBarTheme();
    applyChromeTheme();
    if (sidebar_) sidebar_->setTheme(theme_);
    if (threadPane_) threadPane_->setTheme(theme_);
    if (workbench_) workbench_->setTheme(theme_);
    if (agentStore_) agentStore_->setTheme(theme_);
    if (toolLibrary_) toolLibrary_->setTheme(theme_);
    if (pluginsPage_) pluginsPage_->setTheme(theme_);
}

void MainWindow::setAgentStoreOpen(bool open) {
    if (!mainViewStack_ || !agentStore_ || !contentSplitter_) return;
    if (open) {
        if (dirty_) saveCurrentWorkflow(true);
        agentStore_->refreshStore(activeThread_.workflowId);
        mainViewStack_->setCurrentWidget(agentStore_);
        if (sidebar_) sidebar_->setActiveNavPage("agents");
    } else {
        mainViewStack_->setCurrentWidget(contentSplitter_);
        if (sidebar_) sidebar_->setActiveNavPage("chat");
    }
    updateThreadBreadcrumb();
    applyChromeTheme();
}

void MainWindow::setToolLibraryOpen(bool open) {
    if (!mainViewStack_ || !toolLibrary_ || !contentSplitter_) return;
    if (open) {
        if (dirty_) saveCurrentWorkflow(true);
        toolLibrary_->setWorkspaceRoot(resolveEffectiveWorkspace());
        toolLibrary_->setGlobalApprovalPolicy(toolApprovalPolicy_);
        toolLibrary_->refreshLibrary();
        mainViewStack_->setCurrentWidget(toolLibrary_);
        if (sidebar_) sidebar_->setActiveNavPage("tools");
    } else {
        mainViewStack_->setCurrentWidget(contentSplitter_);
        if (sidebar_) sidebar_->setActiveNavPage("chat");
    }
    updateThreadBreadcrumb();
    applyChromeTheme();
}

void MainWindow::setPluginsPageOpen(bool open, const QString& focusPluginId) {
    if (!mainViewStack_ || !pluginsPage_ || !contentSplitter_) return;
    if (open) {
        if (dirty_) saveCurrentWorkflow(true);
        pluginsPage_->setWorkspaceRoot(resolveEffectiveWorkspace());
        pluginsPage_->refreshPlugins();
        mainViewStack_->setCurrentWidget(pluginsPage_);
        if (sidebar_) sidebar_->setActiveNavPage("plugins");
        if (!focusPluginId.trimmed().isEmpty()) {
            pluginsPage_->openPluginDetailById(focusPluginId);
        }
    } else {
        mainViewStack_->setCurrentWidget(contentSplitter_);
        if (sidebar_) sidebar_->setActiveNavPage("chat");
    }
    updateThreadBreadcrumb();
    applyChromeTheme();
}

void MainWindow::reloadDisabledToolsFromLibrary() {
    disabledTools_.clear();
    const auto policies = ToolLibrary::loadBuiltInPolicies(storage_.get());
    for (auto it = policies.begin(); it != policies.end(); ++it) {
        if (!it.value().enabled || it.value().approvalOverride == "deny") {
            disabledTools_.insert(it.key());
        }
    }
}

void MainWindow::setCanvasOpen(bool open) {
    if (!workbench_) return;
    if (open) {
        if (mainViewStack_ && mainViewStack_->currentWidget() != contentSplitter_) {
            mainViewStack_->setCurrentWidget(contentSplitter_);
            if (sidebar_) sidebar_->setActiveNavPage("chat");
        }
        const bool wasHidden = workbench_->isHidden();
        workbench_->setMode(WorkbenchPane::Mode::Canvas);
        workbench_->setVisible(true);
        if (wasHidden && contentSplitter_) {
            const int totalW = qMax(900, rightArea_->width());
            const int chatW = qBound(380, static_cast<int>(totalW * 0.42), 540);
            contentSplitter_->setSizes({chatW, qMax(440, totalW - chatW)});
        }
        QTimer::singleShot(16, workbench_->canvas(), &InfiniteCanvasView::fitAll);
    } else {
        workbench_->setVisible(false);
    }
    applyChromeTheme();
}

void MainWindow::setFilesOpen(bool open) {
    if (!workbench_) return;
    if (open) {
        if (mainViewStack_ && mainViewStack_->currentWidget() != contentSplitter_) {
            mainViewStack_->setCurrentWidget(contentSplitter_);
            if (sidebar_) sidebar_->setActiveNavPage("chat");
        }
        const bool wasHidden = workbench_->isHidden();
        workbench_->fileViewer()->setWorkspaceRoot(resolveEffectiveWorkspace());
        workbench_->setMode(WorkbenchPane::Mode::Files);
        workbench_->setVisible(true);
        if (wasHidden && contentSplitter_) {
            const int totalW = qMax(900, rightArea_->width());
            const int chatW = qBound(360, static_cast<int>(totalW * 0.40), 500);
            contentSplitter_->setSizes({chatW, qMax(480, totalW - chatW)});
        }
    } else {
        workbench_->setVisible(false);
    }
    applyChromeTheme();
}

void MainWindow::openFileInRightPane(const QString& pathOrRel, int lineNumber) {
    if (!workbench_) return;
    workbench_->fileViewer()->setWorkspaceRoot(resolveEffectiveWorkspace());
    if (workbench_->fileViewer()->openFile(pathOrRel, lineNumber)) {
        setFilesOpen(true);
    } else {
        threadPane_->appendSystemNotice("未找到文件", QString("无法在当前工作区定位：%1").arg(pathOrRel));
    }
}

void MainWindow::updateThreadBreadcrumb() {
    if (expandSidebarBtn_) expandSidebarBtn_->setVisible(sidebar_ && sidebar_->isHidden());
    if (breadcrumbLbl_) {
        const bool inStore = (mainViewStack_ && mainViewStack_->currentWidget() == agentStore_);
        const bool inToolLib = (mainViewStack_ && mainViewStack_->currentWidget() == toolLibrary_);
        const bool inPlugins = (mainViewStack_ && mainViewStack_->currentWidget() == pluginsPage_);
        if (inStore) {
            breadcrumbLbl_->setText("智能体库  /  专家商店与个人智能体");
            breadcrumbLbl_->setToolTip("挑选、管理、新建或召唤专家智能体");
        } else if (inToolLib) {
            breadcrumbLbl_->setText("工具库");
            breadcrumbLbl_->setToolTip("集中管理内置工具、自定义 CLI/HTTP 工具、MCP 与 Skill（无需装载，智能体运行时自主查询激活）");
        } else if (inPlugins) {
            breadcrumbLbl_->setText("插件");
            breadcrumbLbl_->setToolTip("安装、配置、信任与管理领域插件套装（包含本地知识库 MCP、Skill 与专属智能体画布）");
        } else {
            breadcrumbLbl_->setText(QString("%1  /  %2").arg(activeProject_.name, activeThread_.title));
            const QString ws = resolveEffectiveWorkspace();
            const QString branch = DefaultAgentEngine::detectGitBranch(ws);
            breadcrumbLbl_->setToolTip(branch.isEmpty()
                                           ? QString("工作目录：%1").arg(ws)
                                           : QString("工作目录：%1\nGit 分支：%2").arg(ws, branch));
        }
    }
    const bool inSubPage = (mainViewStack_ && mainViewStack_->currentWidget() != contentSplitter_);
    if (clearThreadBtn_) clearThreadBtn_->setVisible(!inSubPage && threadPane_ && threadPane_->hasMessages());
}

void MainWindow::inspectNodeById(const QString& nodeId) {
    setCanvasOpen(true);
    const WorkflowGraph g = workbench_->canvas()->exportGraph();
    if (const auto* n = g.findNode(nodeId)) {
        selectedNodeId_ = n->id;
        workbench_->inspector()->inspectNode(*n);
        threadPane_->setSelectedNode(n->id, n->label);
    }
}

void MainWindow::runDemoTaskForQa(const QString& taskText) {
    if (activeThread_.workflowId.isEmpty() && !currentWorkflow_.id.isEmpty() && currentWorkflow_.id != "builtin_default_agent") {
        activeThread_.workflowId = currentWorkflow_.id;
        storage_->saveThread(activeThread_);
        syncSummaries();
    }
    setCanvasOpen(true);
    threadPane_->appendUserMessage(taskText);
    handleUserTask(taskText, {});
}

void MainWindow::simulateLiveNodeLogForQa() {
    setCanvasOpen(true);
    if (currentWorkflow_.id != "builtin_default_agent") {
        loadDefaultAgentCanvas();
    }
    workbench_->beginExecutionMonitor("默认智能体 · 核心循环");

    defaultAgentBadges_.clear();
    defaultAgentBadges_["da_ctx"]   = NodeRunBadge{"completed", 2, ""};
    defaultAgentBadges_["da_brain"] = NodeRunBadge{"completed", 2, ""};
    defaultAgentBadges_["da_tools"] = NodeRunBadge{"running",   2, "browser_inspect · 渲染自查"};
    workbench_->canvas()->setRunVisualState(defaultAgentBadges_, "w_da_brain_tools");

    workbench_->setActiveExecutionNode("da_ctx", "上下文装配", "completed", 1);
    workbench_->appendNodeLog("da_ctx", "上下文装配", "第 1 轮装配完成：消息 6 条 · ~4.2K/56.0K tokens (8%) · 工作图 3 节点 · 项目记忆 2 条");
    workbench_->setActiveExecutionNode("da_brain", "主模型推理", "completed", 2);
    workbench_->appendNodeLog("da_brain", "主模型推理", "第 2 轮请求模型：Qwen4-35B-A3B · 上下文 ~6.8K/56.0K (12%)");
    workbench_->appendNodeLog("da_brain", "主模型推理", "决策派发 2 个工具：apply_patch, browser_inspect（in 6820 / out 412）");
    workbench_->setActiveExecutionNode("da_tools", "工具执行沙盒", "running", 2, "browser_inspect · 渲染自查");
    workbench_->appendNodeLog("da_tools", "工具执行沙盒", "▶ 开始调用：apply_patch · src/ui/hud.js");
    workbench_->appendNodeLog("da_tools", "工具执行沙盒", "✓ apply_patch · src/ui/hud.js（18ms） → Updated 1 file cleanly (0 warnings)");
    workbench_->appendNodeLog("da_tools", "工具执行沙盒", "▶ 开始调用：browser_inspect · http://localhost:8080/（点击放置防御塔 + 画面验图）");
    workbench_->appendNodeLog("da_tools", "工具执行沙盒", "热池 CDP 已复连（304ms）· 正在采集 1280×800 Canvas 截图与控制台错误…", true);

    // Also populate a 26-step live execution trace in the thread pane for scrollbar visual QA
    setCanvasOpen(false);
    threadPane_->appendUserMessage("设备已经通过 USB 连接，帮我检查并安装驱动，验证 fastboot 状态。");
    threadPane_->beginLiveRun("默认智能体", "tool_agent");
    std::vector<StepRecord> qaSteps;
    for (int i = 1; i <= 26; ++i) {
        StepRecord s;
        s.stepIndex = i - 1;
        s.nodeId = QString("call_%1").arg(i);
        s.nodeType = NodeType::Tool;
        s.iteration = i;
        s.status = (i == 5 || i == 9 || i == 15) ? "failed" : "completed";
        s.routedPort = (s.status == "failed") ? "失败" : "完成";
        s.nodeLabel = QString("shell_command · Step #%1 Get-PnpDevice -PresentOnly | Select-String android_winusb").arg(i);
        qaSteps.push_back(s);
    }
    threadPane_->updateLiveRunSteps(qaSteps, "第 27 轮 · 正在执行 shell_command · fastboot devices");
}

namespace {

bool isInvalidWorkspacePath(const QString& raw) {
    const QString t = QDir::cleanPath(raw.trimmed());
    if (t.isEmpty()) return true;
    // Catch broken drive-parent paths like "E:/.." or relative ".."
    if (t == ".." || t.endsWith("/..") || t.endsWith("\\..") || t.contains("/../")) return true;
    const QFileInfo fi(t);
    return !fi.exists() || !fi.isDir();
}

QString ensureSafeDefaultWorkspace(const QString& dataDir) {
    const QString base = dataDir.trimmed().isEmpty()
                             ? QDir(QCoreApplication::applicationDirPath()).filePath("data")
                             : dataDir;
    const QString ws = QDir::cleanPath(QDir(base).filePath("workspaces/default"));
    QDir().mkpath(ws);
    return ws;
}

} // namespace

// ==================== Projects & Threads ====================

void MainWindow::ensureDefaultProjectAndThread() {
    auto projs = storage_->listProjects();
    if (projs.empty()) {
        ProjectRecord p;
        p.id = "proj_default";
        p.name = "默认项目";
        p.workspacePath = ensureSafeDefaultWorkspace(dataDir_);
        projs.push_back(storage_->saveProject(p));
    } else {
        // Auto-heal any corrupted workspace path (e.g. legacy "E:/.." bug!)
        for (auto& p : projs) {
            if (isInvalidWorkspacePath(p.workspacePath)) {
                p.workspacePath = ensureSafeDefaultWorkspace(dataDir_);
                p = storage_->saveProject(p);
            }
        }
    }
    auto threads = storage_->listThreads();
    if (threads.empty()) {
        ThreadRecord t;
        t.id = "thr_welcome";
        t.projectId = projs.front().id;
        t.title = "新对话";
        t.workflowId = ""; // Default: pure Codex direct chat! Attach any workflow loop whenever you want!
        t.runMode = "sandbox";
        threads.push_back(storage_->saveThread(t));
    }
    loadThread(threads.front().id);
}

void MainWindow::refreshSidebar() {
    if (!sidebar_) return;
    sidebar_->setData(storage_->listProjects(), storage_->listThreads(), activeThread_.id);
    sidebar_->setBridgeStatus(bridge_ && bridge_->isListening(), bridge_ ? bridge_->port() : aiConfig_.bridgePort);
}

void MainWindow::loadThread(const QString& threadId) {
    const auto tOpt = storage_->getThread(threadId);
    if (!tOpt) return;
    if (dirty_) saveCurrentWorkflow(true);

    activeThread_ = *tOpt;
    if (activeThread_.workflowId == "builtin_default_agent") {
        activeThread_.workflowId.clear();
        storage_->saveThread(activeThread_);
    }
    activeProject_ = {};
    for (const auto& p : storage_->listProjects()) {
        if (p.id == activeThread_.projectId) { activeProject_ = p; break; }
    }
    if (activeProject_.name.isEmpty()) activeProject_.name = "默认项目";

    if (!activeThread_.workflowId.isEmpty() && storage_->getWorkflow(activeThread_.workflowId).has_value()) {
        loadWorkflow(activeThread_.workflowId);
    } else {
        loadDefaultAgentCanvas();
    }

    threadPane_->loadThreadMessages(storage_->listThreadMessages(activeThread_.id));
    const QString effWs = resolveEffectiveWorkspace();
    threadPane_->setTempDirForClipboard(QDir(effWs).filePath(".agentflow_tmp"));
    if (workbench_ && workbench_->fileViewer()) {
        workbench_->fileViewer()->setWorkspaceRoot(effWs);
    }
    updateThreadBreadcrumb();
    refreshSidebar();
    syncSummaries();
}

void MainWindow::createNewThread(const QString& projectId) {
    QString pid = projectId.isEmpty() ? activeProject_.id : projectId;
    if (pid.isEmpty()) {
        const auto projs = storage_->listProjects();
        if (!projs.empty()) pid = projs.front().id;
    }
    ThreadRecord t;
    t.id = generateId("thr");
    t.projectId = pid;
    t.title = "新对话";
    t.workflowId = ""; // Pure Codex direct chat by default
    t.runMode = "sandbox";
    t = storage_->saveThread(t);
    loadThread(t.id);
    threadPane_->focusComposer();
}

void MainWindow::createThreadForAgent(const QString& workflowId, const QString& title, const QString& runMode, bool openCanvas) {
    QString pid = activeProject_.id;
    if (pid.isEmpty()) {
        const auto projs = storage_->listProjects();
        if (!projs.empty()) pid = projs.front().id;
    }
    ThreadRecord t;
    t.id = generateId("thr");
    t.projectId = pid;
    t.title = title.trimmed().isEmpty() ? QString("新对话") : title.trimmed();
    t.workflowId = workflowId;
    t.runMode = runMode.isEmpty() ? QString("sandbox") : runMode;
    t = storage_->saveThread(t);
    loadThread(t.id);
    if (openCanvas) setCanvasOpen(true);
    threadPane_->focusComposer();
}

void MainWindow::switchAgentWithContextPrompt(const QString& targetWorkflowId, const QString& targetLabel, bool openCanvasIfCustom) {
    if (activeThread_.workflowId == targetWorkflowId) {
        if (targetWorkflowId.isEmpty()) loadDefaultAgentCanvas();
        else loadWorkflow(targetWorkflowId);
        return;
    }

    if (dirty_) saveCurrentWorkflow(true);

    if (threadPane_ && threadPane_->hasMessages()) {
        AgentContextChoiceDialog dlg(
            theme_,
            QString("切换到「%1」").arg(targetLabel),
            "当前对话已有历史消息。是否开启独立上下文（原对话保留不动），还是沿用当前上下文继续？",
            targetLabel,
            false,
            this
        );
        dlg.exec();
        if (dlg.choice() == AgentContextChoiceDialog::Choice::Cancel) return;
        if (dlg.choice() == AgentContextChoiceDialog::Choice::NewIndependentThread) {
            createThreadForAgent(targetWorkflowId, targetLabel,
                                 targetWorkflowId.isEmpty() ? QString("sandbox") : activeThread_.runMode,
                                 openCanvasIfCustom && !targetWorkflowId.isEmpty());
            return;
        }
    }

    activeThread_.workflowId = targetWorkflowId;
    storage_->saveThread(activeThread_);
    if (targetWorkflowId.isEmpty()) loadDefaultAgentCanvas();
    else loadWorkflow(targetWorkflowId);
}

void MainWindow::createNewProject() {
    const QString chosenDir = QFileDialog::getExistingDirectory(
        this,
        "选择项目工作目录（取消则创建无绑定目录的空白项目）",
        resolveEffectiveWorkspace());

    QString defaultName;
    if (!chosenDir.isEmpty()) {
        defaultName = QFileInfo(chosenDir).fileName();
        if (defaultName.isEmpty()) defaultName = chosenDir;
    }

    bool ok = false;
    const QString name = QInputDialog::getText(this, "新建项目", "项目名称：", QLineEdit::Normal, defaultName, &ok);
    if (!ok || name.trimmed().isEmpty()) return;
    ProjectRecord p;
    p.id = generateId("proj");
    p.name = name.trimmed();
    p.workspacePath = chosenDir.isEmpty() ? QString() : QDir::cleanPath(chosenDir);
    p = storage_->saveProject(p);
    createNewThread(p.id);
}

void MainWindow::chooseProjectWorkspace(const QString& projectId) {
    for (auto p : storage_->listProjects()) {
        if (p.id != projectId) continue;
        const QString startDir = p.workspacePath.trimmed().isEmpty() ? resolveEffectiveWorkspace() : p.workspacePath;
        const QString nextDir = QFileDialog::getExistingDirectory(this, QString("设置「%1」的工作目录").arg(p.name), startDir);
        if (nextDir.isEmpty()) return;
        p.workspacePath = QDir::cleanPath(nextDir);
        storage_->saveProject(p);
        if (p.id == activeProject_.id) {
            activeProject_.workspacePath = p.workspacePath;
            const QString effWs = resolveEffectiveWorkspace();
            threadPane_->setTempDirForClipboard(QDir(effWs).filePath(".agentflow_tmp"));
            if (workbench_ && workbench_->fileViewer()) {
                workbench_->fileViewer()->setWorkspaceRoot(effWs);
            }
            updateThreadBreadcrumb();
        }
        refreshSidebar();
        syncSummaries();
        threadPane_->appendSystemNotice(QString("已绑定工作目录：%1").arg(p.workspacePath),
                                        "默认智能体与基础工具（读写、搜索、补丁、终端）将在该目录运行。");
        return;
    }
}

QString MainWindow::resolveEffectiveWorkspace() const {
    if (!isInvalidWorkspacePath(activeProject_.workspacePath)) {
        return QDir::cleanPath(activeProject_.workspacePath);
    }
    return ensureSafeDefaultWorkspace(dataDir_);
}

std::optional<ProviderConfig> MainWindow::resolveEffectiveProvider() const {
    if (!aiConfig_.providerId.isEmpty()) {
        if (auto p = storage_->getProvider(aiConfig_.providerId)) return p;
    }
    const auto all = storage_->listProviders();
    for (const auto& p : all) {
        if (p.isDefault) return p;
    }
    if (!all.empty()) return all.front();
    return std::nullopt;
}

void MainWindow::saveDefaultAgentSettings() {
    storage_->setSetting("default_agent_approval", toolApprovalPolicy_);
    storage_->setSetting("default_agent_context_window", QString::number(contextWindowTokens_));
    storage_->setSetting("default_agent_max_rounds", QString::number(maxToolRounds_));
    storage_->setSetting("default_agent_supervisor", enableSupervisor_ ? "1" : "0");
    storage_->setSetting("default_agent_supervisor_provider", supervisorProviderId_);
    storage_->setSetting("default_agent_supervisor_model", supervisorModelOverride_);
    QStringList dis(disabledTools_.begin(), disabledTools_.end());
    dis.sort();
    storage_->setSetting("default_agent_disabled_tools", dis.join(','));
    scheduleCloudAutoSync();
}

void MainWindow::showToolsStatusCard() {
    const QString ws = resolveEffectiveWorkspace();
    const QString branch = DefaultAgentEngine::detectGitBranch(ws);
    const QString policyName = (toolApprovalPolicy_ == "ask")
                                   ? "严格审批（修改与命令前确认）"
                                   : (toolApprovalPolicy_ == "readonly" ? "只读探索（禁止写入）"
                                                                        : "自动放行（工作区内读写 + 高风险审批）");
    const auto sum = ToolLibrary::summarize(storage_.get(), ws, dataDir_);
    const auto items = ToolLibrary::listAllItems(storage_.get(), ws, dataDir_);

    QStringList lines;
    lines << QString("工作目录：%1%2").arg(ws, branch.isEmpty() ? QString() : QString("  (git: %1)").arg(branch));
    lines << QString("全局权限：%1").arg(policyName);
    lines << QString("独立工具库：已启用 %1 项可执行工具（按需自查 %2 · 常驻直连 %3）· 自定义 %4 · MCP %5 · Skill %6")
                 .arg(sum.enabledExecutable).arg(sum.onDemandExecutable).arg(sum.alwaysLoadedExecutable)
                 .arg(sum.totalCustom).arg(sum.totalMcp).arg(sum.totalSkills);
    lines << "供给机制：无需手动装载到单个智能体，智能体运行时调用 `search_tools` 按需查询并自动激活。";
    lines << QString("上下文预算：%1 tokens（内置 Self-Context 可逆折叠 + REMORY 风格残差补漏 + 隔离子智能体）").arg(contextWindowTokens_);
    const QString instr = DefaultAgentEngine::discoverProjectInstructions(ws);
    lines << QString("项目规则：%1").arg(instr.isEmpty() ? "未检测到 AGENTS.md" : "已自动加载工作区 AGENTS.md");
    lines << "";
    lines << "工具库清单（点击左侧「工具库」可开关、切换按需/常驻或新建自定义工具）：";
    for (const auto& it : items) {
        if (!it.schema.has_value()) continue;
        const QString modeTag = it.alwaysLoaded ? "常驻" : "按需";
        const QString srcTag = it.customRecord.has_value() ? " · 自定义" : "";
        lines << QString("%1 %2 [%3%4] — %5（%6）")
                     .arg(it.enabled && it.approvalOverride != "deny" ? "✓" : "○",
                          it.name, modeTag, srcTag, it.titleZh, it.description);
    }
    lines << "";
    lines << "快捷指令：`/context` 查看工作图与残差记忆 · `/compact` 手动执行两阶段残差压缩 · `/forget` 清空本项目经验记忆";
    threadPane_->appendAssistantMessage(lines.join('\n'), "独立工具库 · 智能体按需自查总览");
}

void MainWindow::showContextStatusCard() {
    const auto history = storage_->listThreadMessages(activeThread_.id);
    const QString report = DefaultAgentEngine::buildThreadContextReport(
        storage_.get(), activeProject_.id, activeThread_.id, history, contextWindowTokens_);
    threadPane_->appendAssistantMessage(report, "通用上下文自管理引擎 · 状态总览");
}

void MainWindow::runManualContextCompaction() {
    const auto provOpt = resolveEffectiveProvider();
    if (!provOpt.has_value()) {
        threadPane_->appendAssistantMessage("尚未配置大模型 API，无法执行两阶段残差压缩。", "提示");
        return;
    }
    DefaultAgentTurnConfig cfg;
    cfg.provider = *provOpt;
    cfg.modelOverride = aiConfig_.modelOverride;
    cfg.workspacePath = resolveEffectiveWorkspace();
    cfg.projectId = activeProject_.id;
    cfg.threadId = activeThread_.id;
    cfg.contextWindowTokens = contextWindowTokens_;

    const auto history = storage_->listThreadMessages(activeThread_.id);
    threadPane_->setArchitectBusy(true, "正在执行两阶段残差压缩（阶段 1 摘要 + 阶段 2 REMORY 残差补漏）…");
    defaultAgent_->runManualCompaction(cfg, history, [this](ManualCompactionResult res) {
        threadPane_->setArchitectBusy(false);
        if (!res.ok) {
            threadPane_->appendAssistantMessage(res.error, "残差压缩 · 提示");
            return;
        }
        QStringList lines;
        lines << QString("已完成第 1..%1 轮的两阶段残差压缩（原始记录 100% 保留于 SQLite，随时可 `unfold_turn` 无损还原）。").arg(res.compactedThroughTurn);
        lines << QString("上下文估算：~%1 → ~%2 tokens").arg(res.tokensBefore).arg(res.tokensAfter);
        if (!res.summary.isEmpty()) {
            lines << "" << "【阶段 1 · 骨架摘要】" << res.summary;
        }
        if (!res.residualDiff.isEmpty()) {
            lines << "" << "【阶段 2 · REMORY 风格残差补漏（Full − Summary）】" << res.residualDiff;
        }
        threadPane_->appendAssistantMessage(lines.join('\n'), "残差压缩完成");
    });
}

void MainWindow::clearActiveProjectMemories() {
    if (activeProject_.id.isEmpty()) return;
    storage_->clearProjectMemories(activeProject_.id);
    threadPane_->appendSystemNotice("已清空当前项目的跨会话经验记忆",
                                    QString("项目：%1（对话历史与工作图未受影响）").arg(activeProject_.name));
}

// ==================== Workflows ====================

void MainWindow::loadWorkflow(const QString& workflowId) {
    const auto wfOpt = storage_->getWorkflow(workflowId);
    if (!wfOpt) return;
    currentWorkflow_ = *wfOpt;
    undoStack_.clear();
    redoStack_.clear();
    selectedNodeId_.clear();
    workbench_->canvas()->loadGraph(currentWorkflow_.graph);
    workbench_->inspector()->clearSelection();
    workbench_->clearExecutionMonitor();
    workbench_->setActiveWorkflowName(currentWorkflow_.name);
    threadPane_->setSelectedNode({}, {});

    activeSteps_.clear();
    activeRunId_.clear();
    const auto runs = storage_->listRuns(currentWorkflow_.id, 1);
    if (!runs.empty()) {
        if (const auto last = storage_->getRun(runs.front().id)) {
            activeRunId_ = last->id;
            activeSteps_ = last->steps;
            workbench_->inspector()->setRunSteps(activeSteps_);
        }
    } else {
        workbench_->inspector()->setRunSteps({});
    }
    dirty_ = false;
    syncSummaries();
}

void MainWindow::loadDefaultAgentCanvas() {
    currentWorkflow_ = defaultAgentLoopBlueprint();
    undoStack_.clear();
    redoStack_.clear();
    selectedNodeId_.clear();
    defaultAgentBadges_.clear();
    workbench_->canvas()->loadGraph(currentWorkflow_.graph);
    workbench_->canvas()->clearRunVisualState();
    workbench_->inspector()->clearSelection();
    workbench_->clearExecutionMonitor();
    workbench_->setActiveWorkflowName(currentWorkflow_.name);
    workbench_->inspector()->setRunSteps(activeSteps_);
    threadPane_->setSelectedNode({}, {});
    dirty_ = false;
    syncSummaries();
}

void MainWindow::saveCurrentWorkflow(bool) {
    if (currentWorkflow_.id.isEmpty()) return;
    if (currentWorkflow_.id == "builtin_default_agent") {
        // Fork built-in Default Agent visualization into a user-owned editable custom workflow on save!
        currentWorkflow_.id = generateId("wf");
        currentWorkflow_.name = uniqueAgentName("自定义默认智能体");
    }
    if (currentWorkflow_.name.trimmed().isEmpty()) currentWorkflow_.name = "未命名智能体";
    currentWorkflow_.graph = workbench_->canvas()->exportGraph();
    currentWorkflow_ = storage_->saveWorkflow(currentWorkflow_);
    dirty_ = false;
    workbench_->setActiveWorkflowName(currentWorkflow_.name);
    syncSummaries();
}

QString MainWindow::uniqueAgentName(const QString& baseName) const {
    const QString trimmed = baseName.trimmed().isEmpty() ? QString("未命名智能体") : baseName.trimmed();
    QSet<QString> existing;
    for (const auto& wf : storage_->listWorkflows()) {
        existing.insert(wf.name.trimmed());
    }
    if (!existing.contains(trimmed)) return trimmed;
    for (int idx = 2; idx < 9999; ++idx) {
        const QString candidate = QString("%1 %2").arg(trimmed).arg(idx);
        if (!existing.contains(candidate)) return candidate;
    }
    return trimmed + " 副本";
}

void MainWindow::populateNewAgentSubmenu(CleanMenu* sub, bool bindToActiveThread, bool openCanvas) {
    if (!sub) return;
    sub->setMinCardWidth(226);

    const auto templates = starterTemplates();
    std::optional<WorkflowRecord> blankTpl;
    std::vector<WorkflowRecord> presetTpls;
    for (const auto& t : templates) {
        if (t.id == "tpl_blank") {
            blankTpl = t;
        } else {
            presetTpls.push_back(t);
        }
    }

    auto createFromTemplate = [this, bindToActiveThread, openCanvas](const WorkflowRecord& tpl, const QString& baseName) {
        if (dirty_) saveCurrentWorkflow(true);
        const QString suggestedName = uniqueAgentName(baseName);
        QString finalName = suggestedName;
        bool openNewThread = false;

        if (threadPane_ && threadPane_->hasMessages()) {
            AgentContextChoiceDialog dlg(
                theme_,
                "新建智能体",
                "当前对话已有历史消息。建议为新智能体开启独立上下文，避免与当前项目记录混在一起。",
                suggestedName,
                true,
                this
            );
            dlg.exec();
            if (dlg.choice() == AgentContextChoiceDialog::Choice::Cancel) return;
            finalName = uniqueAgentName(dlg.agentName());
            openNewThread = (dlg.choice() == AgentContextChoiceDialog::Choice::NewIndependentThread);
        }

        WorkflowRecord copy = tpl;
        copy.id = generateId("wf");
        copy.name = finalName;
        const auto saved = storage_->saveWorkflow(copy);

        if (openNewThread) {
            createThreadForAgent(saved.id, saved.name, "sandbox", true);
            return;
        }

        if (bindToActiveThread || !threadPane_->hasMessages()) {
            activeThread_.workflowId = saved.id;
            if (!threadPane_->hasMessages() && activeThread_.title == "新对话") {
                activeThread_.title = saved.name;
            }
            storage_->saveThread(activeThread_);
            updateThreadBreadcrumb();
            refreshSidebar();
        }
        loadWorkflow(saved.id);
        if (openCanvas) setCanvasOpen(true);
    };

    // 1. Blank Agent first — unambiguous fresh start
    if (blankTpl.has_value()) {
        QAction* blankAct = sub->addAction(renderVectorIcon(IconId::Plus, theme_.inkSecondary, 14), "空白智能体");
        CleanMenu::setShortcutHint(blankAct, "空白");
        connect(blankAct, &QAction::triggered, this, [createFromTemplate, tpl = *blankTpl]() {
            createFromTemplate(tpl, "未命名智能体");
        });
    }

    // 2. Preset Templates section — clearly distinguished from existing saved agents
    if (!presetTpls.empty()) {
        sub->addSeparator();
        sub->addSectionTitle("从预设模板创建");
        for (const auto& t : presetTpls) {
            QString menuLabel = t.name;
            if (t.id == "tpl_triangular_critic") menuLabel = "三角裁决模板";
            else if (t.id == "tpl_loop_pipeline") menuLabel = "循环审批模板";
            else if (!menuLabel.endsWith("模板")) menuLabel += "模板";

            QAction* act = sub->addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14), menuLabel);
            CleanMenu::setShortcutHint(act, QString("%1 节点").arg(t.graph.nodes.size()));
            connect(act, &QAction::triggered, this, [createFromTemplate, tpl = t]() {
                createFromTemplate(tpl, tpl.name);
            });
        }
    }
}

// ==================== Menus ====================

void MainWindow::showComposerPlusMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(236);
    menu.addSectionTitle("添加上下文");

    const QString ws = resolveEffectiveWorkspace();
    const QString openFile = (workbench_ && workbench_->fileViewer()) ? workbench_->fileViewer()->currentFilePath() : QString();

    // 1. 文件 (local files / images / open right-pane file / clipboard screenshot)
    auto* fileSub = menu.addCleanMenu("文件", renderVectorIcon(IconId::Paperclip, theme_.inkSecondary, 14));
    fileSub->setMinCardWidth(236);
    QAction* pickFilesAct = fileSub->addAction(renderVectorIcon(IconId::Paperclip, theme_.inkSecondary, 14), "选择本地文件或图片…");
    connect(pickFilesAct, &QAction::triggered, this, [this, ws]() {
        const QStringList files = QFileDialog::getOpenFileNames(this, "选择要附加的文件或图片", ws);
        for (const QString& fp : files) {
            const QString clean = QDir::cleanPath(fp);
            threadPane_->attachContextItem(ComposerContextItem{"file", QFileInfo(clean).fileName(), clean, "本地文件"});
        }
    });
    if (!openFile.isEmpty() && QFileInfo::exists(openFile)) {
        QAction* curFileAct = fileSub->addAction(renderVectorIcon(IconId::FileCheck, theme_.inkPrimary, 14),
                                                 QString("引用右侧当前文件"));
        CleanMenu::setShortcutHint(curFileAct, QFileInfo(openFile).fileName().left(14));
        connect(curFileAct, &QAction::triggered, this, [this, openFile]() {
            threadPane_->attachContextItem(ComposerContextItem{"file", QFileInfo(openFile).fileName(), openFile, "右侧当前打开"});
        });
    }
    QAction* pasteImgAct = fileSub->addAction(renderVectorIcon(IconId::Eye, theme_.inkSecondary, 14), "粘贴剪贴板截图");
    CleanMenu::setShortcutHint(pasteImgAct, "Ctrl+V");
    connect(pasteImgAct, &QAction::triggered, this, [this]() {
        if (!threadPane_->pasteClipboardImageToContext()) {
            threadPane_->appendSystemNotice("剪贴板暂无图片", "请先截图后再粘贴，或直接按 Ctrl+V 贴入输入框。");
        }
    });

    // 2. 文件夹 (attach directory tree context)
    QAction* folderAct = menu.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "文件夹");
    connect(folderAct, &QAction::triggered, this, [this, ws]() {
        const QString dirPath = QFileDialog::getExistingDirectory(this, "选择要加入上下文的文件夹", ws);
        if (dirPath.isEmpty()) return;
        const QString clean = QDir::cleanPath(dirPath);
        QString label = QDir(ws).relativeFilePath(clean);
        if (label.startsWith("..") || label == ".") label = QFileInfo(clean).fileName();
        threadPane_->attachContextItem(ComposerContextItem{"folder", label + "/", clean, "目录上下文"});
    });

    // 3. @ 提及 (searchable picker + active open file + canvas nodes)
    auto* mentionSub = menu.addCleanMenu("提及", renderVectorIcon(IconId::AtSign, theme_.inkSecondary, 14));
    mentionSub->setMinCardWidth(240);
    QAction* searchMentionAct = mentionSub->addAction(renderVectorIcon(IconId::AtSign, theme_.inkPrimary, 14), "搜索文件、文件夹或节点…");
    connect(searchMentionAct, &QAction::triggered, this, [this, ws, openFile]() {
        MentionPickerDialog dlg(theme_, ws, openFile, workbench_->canvas()->exportGraph(), this);
        if (dlg.exec() == QDialog::Accepted && dlg.pickedItem().has_value()) {
            threadPane_->attachContextItem(*dlg.pickedItem());
        }
    });
    const WorkflowGraph curG = workbench_->canvas()->exportGraph();
    if (!curG.nodes.empty()) {
        mentionSub->addSeparator();
        mentionSub->addSectionTitle("当前画布节点");
        for (const auto& n : curG.nodes) {
            QAction* na = mentionSub->addAction(renderVectorIcon(nodeTypeIconId(n.type), theme_.inkSecondary, 13), n.label);
            CleanMenu::setShortcutHint(na, n.description.left(8));
            connect(na, &QAction::triggered, this, [this, nid = n.id, nlbl = n.label]() {
                threadPane_->attachContextItem(ComposerContextItem{"node", nlbl, nid, "画布节点"});
            });
        }
    }

    // 4. Skill 技能 (discover real SKILL.md files + import external SKILL.md)
    const auto skills = discoverAvailableSkills(ws, dataDir_);
    auto* skillSub = menu.addCleanMenu("Skill 技能", renderVectorIcon(IconId::Zap, theme_.inkSecondary, 14));
    skillSub->setMinCardWidth(262);
    if (!skills.empty()) {
        CleanMenu::setShortcutHint(skillSub->menuAction(), QString("%1 个").arg(skills.size()));
        skillSub->addSectionTitle("挂载技能（注入 SKILL.md 指令）");
        for (const auto& sk : skills) {
            QAction* sa = skillSub->addAction(renderVectorIcon(IconId::Zap, theme_.inkSecondary, 13), sk.name);
            sa->setCheckable(true);
            sa->setChecked(threadPane_->hasContextItem("skill", sk.filePath));
            CleanMenu::setShortcutHint(sa, sk.source);
            connect(sa, &QAction::triggered, this, [this, sk](bool checked) {
                if (checked) {
                    threadPane_->attachContextItem(ComposerContextItem{"skill", sk.name, sk.filePath, sk.description});
                } else {
                    threadPane_->removeContextItem("skill", sk.filePath);
                }
            });
        }
        skillSub->addSeparator();
    }
    QAction* installExtFromSkillAct = skillSub->addAction(renderVectorIcon(IconId::Package, theme_.inkPrimary, 13), "从 GitHub / 本地安装 Skill & MCP…");
    connect(installExtFromSkillAct, &QAction::triggered, this, [this]() {
        ExtensionInstallDialog dlg(theme_, storage_.get(), dataDir_, 0, this);
        if (dlg.exec() == QDialog::Accepted || dlg.installedAnything()) {
            if (toolLibrary_) toolLibrary_->refreshLibrary();
            syncSummaries();
        }
    });
    QAction* importSkillAct = skillSub->addAction(renderVectorIcon(IconId::Plus, theme_.inkSecondary, 13), "临时挂载外部 SKILL.md…");
    connect(importSkillAct, &QAction::triggered, this, [this, ws]() {
        const QString fp = QFileDialog::getOpenFileName(this, "选择 Skill Markdown 文件", ws, "Markdown (*.md);;All (*.*)");
        if (fp.isEmpty()) return;
        const QString clean = QDir::cleanPath(fp);
        const QFileInfo fi(clean);
        const QString skName = (fi.fileName().compare("SKILL.md", Qt::CaseInsensitive) == 0) ? fi.dir().dirName() : fi.completeBaseName();
        threadPane_->attachContextItem(ComposerContextItem{"skill", skName, clean, "外部导入 Skill"});
    });

    // 5. 独立工具库 (no per-chat mounting — agents query & activate on demand; open Tool Library to manage!)
    const auto tlSummary = ToolLibrary::summarize(storage_.get(), ws, dataDir_);
    QAction* openToolLibAct = menu.addAction(renderVectorIcon(IconId::Wrench, theme_.inkSecondary, 14), "工具库…");
    CleanMenu::setShortcutHint(openToolLibAct, QString("%1 项").arg(tlSummary.enabledExecutable));
    connect(openToolLibAct, &QAction::triggered, this, &MainWindow::openToolLibrary);

    // 6. 浏览器与连接 (live browser URL, web URL, MCP servers, local bridge)
    const auto mcpServers = loadMcpServers(storage_.get());
    int enabledMcp = 0;
    for (const auto& s : mcpServers) if (s.enabled) ++enabledMcp;
    auto* connSub = menu.addCleanMenu("浏览器与连接", renderVectorIcon(IconId::Globe, theme_.inkSecondary, 14));
    if (enabledMcp > 0) CleanMenu::setShortcutHint(connSub->menuAction(), QString("MCP %1").arg(enabledMcp));
    connSub->setMinCardWidth(254);

    QAction* brCtxAct = connSub->addAction(renderVectorIcon(IconId::Globe, theme_.inkPrimary, 14), "附加浏览器页面上下文…");
    CleanMenu::setShortcutHint(brCtxAct, "browser");
    connect(brCtxAct, &QAction::triggered, this, [this]() {
        bool ok = false;
        const QString url = QInputDialog::getText(this, "附加实时浏览器页面",
                                                  "输入要让智能体实机检查/截图的网页地址：",
                                                  QLineEdit::Normal, "http://localhost:8080/", &ok).trimmed();
        if (!ok || url.isEmpty()) return;
        const QUrl u(url);
        const QString lbl = u.host().isEmpty() ? url.left(24) : (u.port() > 0 ? QString("%1:%2").arg(u.host()).arg(u.port()) : u.host());
        threadPane_->attachContextItem(ComposerContextItem{"browser", lbl, url, "实时浏览器上下文"});
    });

    QAction* urlCtxAct = connSub->addAction(renderVectorIcon(IconId::Paperclip, theme_.inkSecondary, 14), "附加网页链接 (URL)…");
    CleanMenu::setShortcutHint(urlCtxAct, "fetch");
    connect(urlCtxAct, &QAction::triggered, this, [this]() {
        bool ok = false;
        const QString url = QInputDialog::getText(this, "附加网页链接",
                                                  "输入 http:// 或 https:// 文档/网页地址：",
                                                  QLineEdit::Normal, "https://", &ok).trimmed();
        if (!ok || url.size() <= 8) return;
        const QUrl u(url);
        const QString lbl = u.host().isEmpty() ? url.left(24) : u.host();
        threadPane_->attachContextItem(ComposerContextItem{"url", lbl, url, "网页链接"});
    });

    connSub->addSeparator();
    connSub->addSectionTitle("MCP 与外部桥接");
    for (const auto& s : mcpServers) {
        QAction* ma = connSub->addAction(renderVectorIcon(IconId::Plug, theme_.inkSecondary, 13), s.name);
        ma->setCheckable(true);
        ma->setChecked(s.enabled);
        CleanMenu::setShortcutHint(ma, s.transport);
        connect(ma, &QAction::triggered, this, [this, sid = s.id](bool checked) {
            auto list = loadMcpServers(storage_.get());
            for (auto& item : list) {
                if (item.id == sid) { item.enabled = checked; break; }
            }
            saveMcpServers(storage_.get(), list);
        });
    }
    QAction* mcpMgrAct = connSub->addAction(renderVectorIcon(IconId::Plug, theme_.inkPrimary, 13), "管理 MCP 服务器连接…");
    connect(mcpMgrAct, &QAction::triggered, this, [this]() {
        McpManagerDialog dlg(theme_, storage_.get(), this);
        dlg.exec();
    });
    QAction* bridgeAct = connSub->addAction(renderVectorIcon(IconId::Sliders, theme_.inkSecondary, 13), "本地 API / 外部 CLI 桥接…");
    CleanMenu::setShortcutHint(bridgeAct, QString(":%1").arg(aiConfig_.bridgePort));
    connect(bridgeAct, &QAction::triggered, this, &MainWindow::openAiEngineDialog);

    // 7. 操作 (clean slash actions: context management + workflow AI architect)
    auto* opsSub = menu.addCleanMenu("操作", renderVectorIcon(IconId::SlashSquare, theme_.inkSecondary, 14));
    opsSub->setMinCardWidth(248);
    opsSub->addSectionTitle("上下文与记忆");
    QAction* ctxAct = opsSub->addAction(renderVectorIcon(IconId::Cpu, theme_.inkSecondary, 13), "查看上下文与记忆状态");
    CleanMenu::setShortcutHint(ctxAct, "/context");
    connect(ctxAct, &QAction::triggered, this, &MainWindow::showContextStatusCard);
    QAction* cmpAct = opsSub->addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 13), "两阶段残差压缩");
    CleanMenu::setShortcutHint(cmpAct, "/compact");
    connect(cmpAct, &QAction::triggered, this, &MainWindow::runManualContextCompaction);
    QAction* fgtAct = opsSub->addAction(renderVectorIcon(IconId::Trash, theme_.inkSecondary, 13), "清空本项目经验记忆");
    CleanMenu::setShortcutHint(fgtAct, "/forget");
    connect(fgtAct, &QAction::triggered, this, &MainWindow::clearActiveProjectMemories);

    opsSub->addSeparator();
    opsSub->addSectionTitle("AI 编排画布");
    QAction* audAct = opsSub->addAction(renderVectorIcon(IconId::Shield, theme_.inkSecondary, 13), "静态体检当前流程与防火墙");
    CleanMenu::setShortcutHint(audAct, "/audit");
    connect(audAct, &QAction::triggered, this, [this]() {
        setCanvasOpen(true);
        const WorkflowGraph g = workbench_->canvas()->exportGraph();
        threadPane_->appendStaticAudit(AiArchitect::runStaticAudit(g), AiArchitect::buildStaticAutoFixPatch(g));
    });
    QAction* polAct = opsSub->addAction(renderVectorIcon(IconId::Sparkles, theme_.inkSecondary, 13), "多轮深度打磨提示词");
    CleanMenu::setShortcutHint(polAct, "/polish");
    connect(polAct, &QAction::triggered, this, [this]() {
        setCanvasOpen(true);
        threadPane_->appendUserMessage("/polish 自动多轮扫描并把当前智能体提示词磨到完美");
        std::optional<RunRecord> latest = getLatestWorkflowRun();
        architect_->runQuality(workbench_->canvas()->exportGraph(), "", latest, true, aiConfig_);
    });
    QAction* loopAct = opsSub->addAction(renderVectorIcon(IconId::Plus, theme_.inkSecondary, 13), "一句话创建/重构流程");
    CleanMenu::setShortcutHint(loopAct, "/loop");
    connect(loopAct, &QAction::triggered, this, [this]() { threadPane_->setComposerDraftText("/loop "); });
    QAction* layAct = opsSub->addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 13), "自动排版画布");
    connect(layAct, &QAction::triggered, this, [this]() {
        setCanvasOpen(true);
        pushUndoSnapshot();
        WorkflowGraph g = workbench_->canvas()->exportGraph();
        AiArchitect::autoLayoutGraph(g);
        workbench_->canvas()->loadGraph(g);
        dirty_ = true;
        threadPane_->appendSystemNotice("已完成画布自动排版", "支持 Ctrl+Z 撤销。", true);
    });

    menu.execAlignedAbove(anchor, false, 6);
}

void MainWindow::showComposerLoopMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(252);

    // 1. Default Codex Agent (with 9 built-in foundational tools)
    QAction* directAct = menu.addAction(renderVectorIcon(IconId::MessageSquare, theme_.inkSecondary, 14), "默认智能体");
    directAct->setCheckable(true);
    directAct->setChecked(activeThread_.workflowId.isEmpty());
    const auto tlSum = ToolLibrary::summarize(storage_.get(), resolveEffectiveWorkspace(), dataDir_);
    CleanMenu::setShortcutHint(directAct, QString("工具库 %1 项").arg(tlSum.enabledExecutable));
    connect(directAct, &QAction::triggered, this, [this]() {
        switchAgentWithContextPrompt({}, "默认智能体", false);
    });

    // 2. Custom Multi-Agent Workflows
    const auto wfs = storage_->listWorkflows();
    if (!wfs.empty()) {
        menu.addSeparator();
        menu.addSectionTitle("我的智能体");
        for (const auto& wf : wfs) {
            QAction* act = menu.addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14), wf.name);
            act->setCheckable(true);
            act->setChecked(activeThread_.workflowId == wf.id);
            CleanMenu::setShortcutHint(act, QString("%1 节点").arg(wf.graph.nodes.size()));
            connect(act, &QAction::triggered, this, [this, id = wf.id, name = wf.name]() {
                switchAgentWithContextPrompt(id, name, true);
            });
        }
    }

    // 3. Actions
    menu.addSeparator();
    auto* newSub = menu.addCleanMenu("新建智能体", renderVectorIcon(IconId::Plus, theme_.inkSecondary, 14));
    populateNewAgentSubmenu(newSub, true, true);

    QAction* libAct = menu.addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14), "管理智能体库…");
    connect(libAct, &QAction::triggered, this, &MainWindow::openAgentLibrary);

    QAction* openCanvasAct = menu.addAction(renderVectorIcon(IconId::PanelRight, theme_.inkSecondary, 14),
                                            workbench_->isHidden() ? "打开智能体画布" : "收起智能体画布");
    connect(openCanvasAct, &QAction::triggered, this, [this]() { setCanvasOpen(workbench_->isHidden()); });

    menu.execAlignedAbove(anchor, false, 6);
}

void MainWindow::showWorkflowManageMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(240);

    menu.addSectionTitle("内置与自定义智能体");
    QAction* defCanvasAct = menu.addAction(renderVectorIcon(IconId::MessageSquare, theme_.inkSecondary, 14), "默认智能体 · 核心循环");
    defCanvasAct->setCheckable(true);
    defCanvasAct->setChecked(currentWorkflow_.id == "builtin_default_agent");
    CleanMenu::setShortcutHint(defCanvasAct, "7 节点");
    connect(defCanvasAct, &QAction::triggered, this, [this]() {
        if (dirty_) saveCurrentWorkflow(true);
        activeThread_.workflowId.clear();
        storage_->saveThread(activeThread_);
        loadDefaultAgentCanvas();
    });
    menu.addSeparator();
    for (const auto& wf : storage_->listWorkflows()) {
        QAction* act = menu.addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14), wf.name);
        act->setCheckable(true);
        act->setChecked(wf.id == currentWorkflow_.id);
        CleanMenu::setShortcutHint(act, QString("%1 节点").arg(wf.graph.nodes.size()));
        connect(act, &QAction::triggered, this, [this, id = wf.id]() {
            if (id != currentWorkflow_.id) {
                if (dirty_) saveCurrentWorkflow(true);
                loadWorkflow(id);
            }
            if (!activeThread_.workflowId.isEmpty()) {
                activeThread_.workflowId = id;
                storage_->saveThread(activeThread_);
            }
            syncSummaries();
        });
    }

    menu.addSeparator();
    auto* tplSub = menu.addCleanMenu("新建智能体", renderVectorIcon(IconId::Plus, theme_.inkSecondary, 14));
    populateNewAgentSubmenu(tplSub, true, true);
    QAction* impAct = menu.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "导入智能体 JSON…");
    connect(impAct, &QAction::triggered, this, [this]() {
        const QString fp = QFileDialog::getOpenFileName(this, "导入智能体 JSON", dataDir_, "JSON (*.json)");
        if (fp.isEmpty()) return;
        QFile f(fp);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject gObj = obj.contains("graph") ? obj.value("graph").toObject() : obj;
        WorkflowRecord rec;
        rec.id = generateId("wf");
        rec.name = uniqueAgentName(obj.value("name").toString(QFileInfo(fp).baseName()));
        rec.description = obj.value("description").toString();
        rec.graph = WorkflowGraph::fromJson(gObj);
        const auto saved = storage_->saveWorkflow(rec);
        loadWorkflow(saved.id);
    });

    menu.addSeparator();
    QAction* renAct = menu.addAction(renderVectorIcon(IconId::Sliders, theme_.inkSecondary, 14), "重命名当前智能体…");
    connect(renAct, &QAction::triggered, this, [this]() {
        bool ok = false;
        const QString next = QInputDialog::getText(this, "重命名", "新名称：", QLineEdit::Normal, currentWorkflow_.name, &ok);
        if (ok && !next.trimmed().isEmpty()) {
            currentWorkflow_.name = next.trimmed();
            saveCurrentWorkflow(true);
        }
    });
    QAction* saveAct = menu.addAction(renderVectorIcon(IconId::Save, theme_.inkSecondary, 14), "保存智能体");
    CleanMenu::setShortcutHint(saveAct, "Ctrl+S");
    connect(saveAct, &QAction::triggered, this, [this]() { saveCurrentWorkflow(false); });

    menu.execAlignedBelow(anchor, false, 4);
}

void MainWindow::showRunModeMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(264);

    // Unified Codex Harness Execution Environment for BOTH Default Agent & Custom Workflows!
    const QString curMode = activeThread_.runMode.trimmed().toLower();
    const bool isLocal = (curMode == "local" || curMode == "live");
    const bool isDryRun = (!activeThread_.workflowId.isEmpty() && curMode == "dry_run");
    const bool isSandbox = (!isLocal && !isDryRun);

    menu.addSectionTitle("执行环境");
    QAction* sbAct = menu.addAction(renderVectorIcon(IconId::Shield, theme_.inkSecondary, 14), "沙盒环境");
    sbAct->setCheckable(true);
    sbAct->setChecked(isSandbox);
    CleanMenu::setShortcutHint(sbAct, "工作区隔离");
    connect(sbAct, &QAction::triggered, this, [this]() {
        activeThread_.runMode = "sandbox";
        storage_->saveThread(activeThread_);
        syncSummaries();
    });

    QAction* locAct = menu.addAction(renderVectorIcon(IconId::Terminal, theme_.inkSecondary, 14), "本机环境");
    locAct->setCheckable(true);
    locAct->setChecked(isLocal);
    CleanMenu::setShortcutHint(locAct, "真实本机直跑");
    connect(locAct, &QAction::triggered, this, [this]() {
        activeThread_.runMode = "local";
        storage_->saveThread(activeThread_);
        syncSummaries();
    });

    if (!activeThread_.workflowId.isEmpty()) {
        menu.addSeparator();
        menu.addSectionTitle("画布调试");
        QAction* dryAct = menu.addAction(renderVectorIcon(IconId::Play, theme_.inkSecondary, 14), "拓扑空跑");
        dryAct->setCheckable(true);
        dryAct->setChecked(isDryRun);
        CleanMenu::setShortcutHint(dryAct, "模拟 · 0 费用");
        connect(dryAct, &QAction::triggered, this, [this]() {
            activeThread_.runMode = "dry_run";
            storage_->saveThread(activeThread_);
            syncSummaries();
        });
    }
    menu.addSeparator();
    // Permissions, workspace & tool library (available for BOTH Default Agent and custom workflows!)
    menu.addSectionTitle("工具权限");
    auto addPolicy = [&](const QString& key, const QString& label, const QString& hint) {
        QAction* act = menu.addAction(renderVectorIcon(IconId::Shield, theme_.inkSecondary, 14), label);
        act->setCheckable(true);
        act->setChecked(toolApprovalPolicy_ == key);
        CleanMenu::setShortcutHint(act, hint);
        connect(act, &QAction::triggered, this, [this, key]() {
            toolApprovalPolicy_ = key;
            saveDefaultAgentSettings();
            syncSummaries();
        });
    };
    addPolicy("auto", "自动放行", "区内读写");
    addPolicy("ask", "严格审批", "写前确认");
    addPolicy("readonly", "只读探索", "仅读搜");

    menu.addSeparator();
    const QString ws = resolveEffectiveWorkspace();
    QString wsShort = QFileInfo(ws).fileName();
    if (wsShort.isEmpty()) wsShort = ws;
    if (wsShort.size() > 14) wsShort = wsShort.left(14) + "…";
    QAction* wsAct = menu.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "工作目录…");
    CleanMenu::setShortcutHint(wsAct, wsShort);
    connect(wsAct, &QAction::triggered, this, [this]() { chooseProjectWorkspace(activeProject_.id); });

    const auto tlSum = ToolLibrary::summarize(storage_.get(), ws, dataDir_);
    QAction* tlAct = menu.addAction(renderVectorIcon(IconId::Wrench, theme_.inkSecondary, 14), "工具库与插件…");
    CleanMenu::setShortcutHint(tlAct, QString("%1 可用·按需自查").arg(tlSum.enabledExecutable));
    connect(tlAct, &QAction::triggered, this, &MainWindow::openToolLibrary);

    if (activeThread_.workflowId.isEmpty()) {
        auto* ctxSub = menu.addCleanMenu("上下文预算", renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14));
        CleanMenu::setShortcutHint(ctxSub->menuAction(), QString("%1K").arg(contextWindowTokens_ / 1000));
        ctxSub->setMinCardWidth(240);
        ctxSub->addSectionTitle("自动残差压缩阈值（80% 触发）");
        auto addBudget = [&](int tokens, const QString& label, const QString& hint) {
            QAction* ba = ctxSub->addAction(label);
            ba->setCheckable(true);
            ba->setChecked(contextWindowTokens_ == tokens);
            CleanMenu::setShortcutHint(ba, hint);
            connect(ba, &QAction::triggered, this, [this, tokens]() {
                contextWindowTokens_ = tokens;
                saveDefaultAgentSettings();
            });
        };
        addBudget(28000, "32K 窗口（28K 安全线）", "极轻省");
        addBudget(56000, "64K 窗口（56K 安全线）", "本地 3090 推荐");
        addBudget(112000, "128K 窗口（112K 安全线）", "宽窗");
        addBudget(220000, "256K 窗口（220K 安全线）", "超长");

        QAction* supAct = menu.addAction(renderVectorIcon(IconId::Eye, theme_.inkSecondary, 14), "旁侧监工（拦截空转）");
        supAct->setCheckable(true);
        supAct->setChecked(enableSupervisor_);
        CleanMenu::setShortcutHint(supAct, enableSupervisor_ ? "已开启" : "已关闭");
        connect(supAct, &QAction::triggered, this, [this](bool checked) {
            enableSupervisor_ = checked;
            saveDefaultAgentSettings();
        });

        auto* supModelSub = menu.addCleanMenu("旁侧监工模型", renderVectorIcon(IconId::Cpu, theme_.inkSecondary, 14));
        QString supHint = "跟随主模型";
        if (!supervisorProviderId_.isEmpty()) {
            if (const auto sp = storage_->getProvider(supervisorProviderId_)) supHint = sp->name.left(12);
        }
        CleanMenu::setShortcutHint(supModelSub->menuAction(), supHint);
        supModelSub->setMinCardWidth(252);
        supModelSub->addSectionTitle("为监工指定独立更强模型（消除同脑盲区）");
        QAction* followMainAct = supModelSub->addAction("跟随主模型（默认）");
        followMainAct->setCheckable(true);
        followMainAct->setChecked(supervisorProviderId_.isEmpty());
        connect(followMainAct, &QAction::triggered, this, [this]() {
            supervisorProviderId_.clear();
            supervisorModelOverride_.clear();
            saveDefaultAgentSettings();
        });
        const auto allProvs = storage_->listProviders();
        if (!allProvs.empty()) {
            supModelSub->addSeparator();
            for (const auto& p : allProvs) {
                QAction* pa = supModelSub->addAction(p.name);
                pa->setCheckable(true);
                pa->setChecked(supervisorProviderId_ == p.id);
                CleanMenu::setShortcutHint(pa, p.defaultModel.left(16));
                connect(pa, &QAction::triggered, this, [this, pid = p.id]() {
                    supervisorProviderId_ = pid;
                    supervisorModelOverride_.clear();
                    saveDefaultAgentSettings();
                });
            }
        }

        auto* rndSub = menu.addCleanMenu("单轮工具轮数上限", renderVectorIcon(IconId::Repeat, theme_.inkSecondary, 14));
        CleanMenu::setShortcutHint(rndSub->menuAction(), maxToolRounds_ == 0 ? QString("无限") : QString("%1 轮").arg(maxToolRounds_));
        rndSub->setMinCardWidth(256);
        rndSub->addSectionTitle("长任务续航策略（旁侧监工判空转 + 自动残差压缩）");
        auto addRounds = [&](int lim, const QString& label, const QString& hint) {
            QAction* ra = rndSub->addAction(label);
            ra->setCheckable(true);
            ra->setChecked(maxToolRounds_ == lim);
            CleanMenu::setShortcutHint(ra, hint);
            connect(ra, &QAction::triggered, this, [this, lim]() {
                maxToolRounds_ = lim;
                saveDefaultAgentSettings();
            });
        };
        addRounds(0,   "无限续航（直到任务完成）", "长任务推荐");
        addRounds(100, "100 轮（到达后询问续跑）", "分段确认");
        addRounds(300, "300 轮（到达后询问续跑）", "超长分段");
        addRounds(50,  "50 轮（到达后询问续跑）",  "轻量护栏");
        menu.addSeparator();
    }

    QAction* provAct = menu.addAction(renderVectorIcon(IconId::Cpu, theme_.inkSecondary, 14), "管理大模型 API…");
    connect(provAct, &QAction::triggered, this, [this]() {
        ProvidersDialog dlg(storage_.get(), llmClient_, this);
        dlg.exec();
        workbench_->inspector()->setProviders(storage_->listProviders());
        syncSummaries();
    });

    QAction* engAct = menu.addAction(renderVectorIcon(IconId::Sliders, theme_.inkSecondary, 14), "切换 API / 外部 CLI 引擎…");
    connect(engAct, &QAction::triggered, this, &MainWindow::openAiEngineDialog);

    menu.execAlignedAbove(anchor, false, 6);
}

void MainWindow::showSettingsMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(214);

    QAction* cloudAct = menu.addAction(renderVectorIcon(IconId::Globe, theme_.inkPrimary, 14),
                                       (cloudSync_ && cloudSync_->accountState().loggedIn)
                                           ? QString("云端账号与同步（%1）…").arg(cloudSync_->accountState().username)
                                           : QString("登录 / 云端同步…"));
    connect(cloudAct, &QAction::triggered, this, &MainWindow::openCloudAccountDialog);
    menu.addSeparator();

    const auto provCount = storage_->listProviders().size();
    QAction* provAct = menu.addAction(provCount > 0 ? QString("大模型 API 配置 (%1)…").arg(provCount) : QString("大模型 API 配置…"));
    connect(provAct, &QAction::triggered, this, [this]() {
        ProvidersDialog dlg(storage_.get(), llmClient_, this);
        dlg.exec();
        workbench_->inspector()->setProviders(storage_->listProviders());
        syncSummaries();
    });

    QAction* engAct = menu.addAction("AI 引擎与本地桥接…");
    connect(engAct, &QAction::triggered, this, &MainWindow::openAiEngineDialog);

    QAction* expAct = menu.addAction("导出智能体为插件包…");
    connect(expAct, &QAction::triggered, this, [this]() {
        if (dirty_) saveCurrentWorkflow(true);
        currentWorkflow_.graph = workbench_->canvas()->exportGraph();
        ExportDialog dlg(currentWorkflow_, QDir(dataDir_).filePath("exports"), this);
        dlg.exec();
    });

    menu.addSeparator();
    QAction* themeAct = menu.addAction(theme_.dark ? "切换为浅色主题" : "切换为深色主题");
    connect(themeAct, &QAction::triggered, this, [this]() { setDarkMode(!theme_.dark); });

    menu.addSeparator();
    QAction* memAct = menu.addAction(currentMemorySummary());
    memAct->setEnabled(false);

    menu.execAlignedBelow(anchor, false, 6);
}

void MainWindow::showAddNodeMenu(const QPoint& globalPos, const QPointF& scenePos) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(196);
    const std::vector<std::pair<QString, QString>> cats = {
        {"agents", "智能体"}, {"control", "流程控制"}, {"tools", "工具"}
    };
    for (size_t c = 0; c < cats.size(); ++c) {
        if (c > 0) menu.addSeparator();
        for (const auto& meta : allNodeMetas()) {
            if (meta.category != cats[c].first) continue;
            QAction* act = menu.addAction(renderVectorIcon(nodeTypeIconId(meta.type), theme_.inkPrimary, 15), meta.displayName);
            connect(act, &QAction::triggered, this, [this, t = meta.type, scenePos]() {
                pushUndoSnapshot();
                NodeSpec spec = createDefaultNode(t, scenePos);
                spec.description = nodeMeta(t).shortDesc.left(6);
                workbench_->canvas()->addNode(spec, true);
                workbench_->inspector()->inspectNode(spec);
            });
        }
    }
    const auto bps = storage_->listBlueprints();
    if (!bps.empty()) {
        menu.addSeparator();
        auto* bpMenu = menu.addCleanMenu("我的复用积木");
        bpMenu->setMinCardWidth(186);
        for (const auto& bp : bps) {
            QAction* act = bpMenu->addAction(renderVectorIcon(nodeTypeIconId(bp.nodeType), theme_.inkPrimary, 15), bp.name);
            connect(act, &QAction::triggered, this, [this, bp, scenePos]() {
                pushUndoSnapshot();
                NodeSpec spec = bp.nodeTemplate;
                spec.id = generateId("n");
                spec.position = scenePos;
                spec.label = bp.name;
                workbench_->canvas()->addNode(spec, true);
                workbench_->inspector()->inspectNode(spec);
            });
        }
    }
    menu.execAtPoint(globalPos);
}

// ==================== Direct Codex Chat vs Workflow Loop ====================

static QString buildFolderTreeContext(const QString& dirPath) {
    static const QSet<QString> kSkip = {".git", ".agentflow_tmp", "node_modules", "__pycache__", ".vs", ".idea", "CMakeFiles", ".venv", "venv"};
    const QDir rootDir(dirPath);
    if (!rootDir.exists()) return {};
    QStringList lines;
    QStringList queue{dirPath};
    int count = 0;
    while (!queue.isEmpty() && count < 160) {
        const QString cur = queue.takeFirst();
        QDir d(cur);
        for (const QFileInfo& fi : d.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::DirsFirst | QDir::Name | QDir::IgnoreCase)) {
            if (fi.isDir() && kSkip.contains(fi.fileName())) continue;
            const QString rel = QDir::cleanPath(rootDir.relativeFilePath(fi.absoluteFilePath()));
            lines << (fi.isDir() ? (rel + "/") : QString("%1 (%2 B)").arg(rel).arg(fi.size()));
            if (fi.isDir()) queue.append(fi.absoluteFilePath());
            if (++count >= 160) { lines << "... (truncated)"; break; }
        }
    }
    return lines.join('\n');
}

void MainWindow::handleUserTask(const QString& taskText, const std::vector<ComposerContextItem>& contextItems) {
    // If a prior run was still in progress when the user sent a new follow-up, finalize & commit it BEFORE reading priorHistory!
    if (defaultAgent_->isRunning() || engine_->isRunning()) {
        stopAllExecution();
    }

    if (activeThread_.title == "新对话" && !taskText.trimmed().isEmpty()) {
        QString t = taskText.trimmed().simplified();
        if (t.size() > 18) t = t.left(18) + "…";
        activeThread_.title = t;
        storage_->saveThread(activeThread_);
        updateThreadBreadcrumb();
        refreshSidebar();
    }

    // Grab exact prior thread history BEFORE appending the current user turn (zero race / zero duplicate guessing)
    const auto priorHistory = storage_->listThreadMessages(activeThread_.id);

    QStringList attachedFiles;
    QStringList persistedTags;
    QString extraContext;

    for (const auto& item : contextItems) {
        if (item.kind == "file") {
            attachedFiles << item.value;
            persistedTags << item.label;
        } else if (item.kind == "folder") {
            persistedTags << item.label;
            const QString tree = buildFolderTreeContext(item.value);
            extraContext += QString("\n\n--- Attached Folder Context: %1 ---\n%2").arg(item.value, tree.isEmpty() ? QString("(empty directory)") : tree);
        } else if (item.kind == "skill") {
            persistedTags << ("Skill:" + item.label);
            QFile sf(item.value);
            if (sf.open(QIODevice::ReadOnly)) {
                extraContext += QString("\n\n--- Active Skill: %1 (%2) ---\nFollow these skill instructions carefully for this task:\n%3")
                                    .arg(item.label, item.value, QString::fromUtf8(sf.read(24576)));
            }
        } else if (item.kind == "url") {
            persistedTags << ("URL:" + item.label);
            extraContext += QString("\n\n--- Attached Web URL ---\nPlease fetch and reference this URL via web_fetch: %1").arg(item.value);
        } else if (item.kind == "browser") {
            persistedTags << ("浏览器:" + item.label);
            extraContext += QString("\n\n--- Attached Live Browser Page ---\nPlease inspect this live web page via browser_inspect (check DOM, console errors, and visual screenshot): %1").arg(item.value);
        }
    }

    ThreadMessage uMsg;
    uMsg.threadId = activeThread_.id;
    uMsg.role = "user";
    uMsg.kind = "text";
    uMsg.content = taskText;
    if (!persistedTags.isEmpty()) uMsg.meta.insert("attachments", QJsonArray::fromStringList(persistedTags));
    storage_->appendThreadMessage(uMsg);
    if (clearThreadBtn_) clearThreadBtn_->setVisible(true);

    if (activeThread_.workflowId.isEmpty() || activeThread_.workflowId == "builtin_default_agent") {
        if (activeThread_.workflowId == "builtin_default_agent") {
            activeThread_.workflowId.clear();
            storage_->saveThread(activeThread_);
            syncSummaries();
        }
        executeDirectChat(taskText, attachedFiles, priorHistory, extraContext);
        return;
    }

    QString fullInput = taskText + extraContext;
    for (const QString& fp : attachedFiles) {
        QFile f(fp);
        if (f.open(QIODevice::ReadOnly)) {
            fullInput += QString("\n\n--- 附加文件：%1 ---\n%2").arg(QFileInfo(fp).fileName(), QString::fromUtf8(f.read(24576)));
        }
    }
    // Build concise multi-turn history transcript for custom workflows too (never discard prior thread context!)
    QString historyTranscript;
    if (!priorHistory.empty()) {
        QStringList histLines;
        const int startIdx = qMax(0, static_cast<int>(priorHistory.size()) - 10);
        for (int i = startIdx; i < static_cast<int>(priorHistory.size()); ++i) {
            const auto& m = priorHistory[static_cast<size_t>(i)];
            if (m.role != "user" && m.role != "assistant") continue;
            const QString body = m.content.trimmed().left(1800);
            if (body.isEmpty()) continue;
            histLines << QString("[%1]\n%2").arg(m.role == "user" ? "用户" : "助手", body);
        }
        historyTranscript = histLines.join("\n\n");
    }
    executeWorkflowLoop(fullInput, historyTranscript);
}

void MainWindow::cleanupDirectCli() {
    if (directCliTimer_) {
        directCliTimer_->stop();
        directCliTimer_->deleteLater();
        directCliTimer_ = nullptr;
    }
    if (directCliProc_) {
        if (directCliProc_->state() != QProcess::NotRunning) {
            directCliProc_->kill();
            directCliProc_->waitForFinished(400);
        }
        directCliProc_->deleteLater();
        directCliProc_ = nullptr;
    }
}

void MainWindow::executeDirectChat(const QString& taskText,
                                   const QStringList& attachedFiles,
                                   const std::vector<ThreadMessage>& priorHistory,
                                   const QString& extraPromptContext) {
    const quint64 token = ++directChatToken_;
    const QString workspace = resolveEffectiveWorkspace();
    const QString effectiveTaskText = extraPromptContext.isEmpty() ? taskText : (taskText + extraPromptContext);
    const auto& history = priorHistory;

    if (aiConfig_.driver == "cli") {
        const QString cmdLine = aiConfig_.cliCommand.trimmed();
        if (cmdLine.isEmpty()) {
            threadPane_->appendAssistantMessage("尚未配置外部 CLI 命令，请点击左侧「模型与引擎」填写（如 `codex exec` 或 `claude -p`），或切换为内置大模型 API。", "提示");
            return;
        }
        cleanupDirectCli();
        threadPane_->setArchitectBusy(true, QString("正在通过 %1 回复…").arg(cmdLine.section(' ', 0, 0)));

        QString transcript;
        const int startIdx = qMax(0, static_cast<int>(history.size()) - 14);
        for (int i = startIdx; i < static_cast<int>(history.size()); ++i) {
            const auto& m = history[i];
            transcript += QString("[%1]\n%2\n\n").arg(m.role == "user" ? "用户" : "助手", m.content.left(2000));
        }
        QString fullInput = effectiveTaskText;
        for (const QString& fp : attachedFiles) {
            QFile f(fp);
            if (f.open(QIODevice::ReadOnly)) {
                fullInput += QString("\n\n--- 附加文件：%1 ---\n%2").arg(QFileInfo(fp).fileName(), QString::fromUtf8(f.read(24576)));
            }
        }
        transcript += QString("[用户]\n%1").arg(fullInput);

        auto* proc = new QProcess(this);
        directCliProc_ = proc;
        if (QFileInfo::exists(workspace) && QFileInfo(workspace).isDir()) {
            proc->setWorkingDirectory(workspace);
        }
        auto* timer = new QTimer(this);
        timer->setSingleShot(true);
        directCliTimer_ = timer;
        auto doneFlag = std::make_shared<bool>(false);

        auto finishCli = [this, token, proc, timer, doneFlag, cmdLine](const QString& out, const QString& err) {
            if (*doneFlag) return;
            *doneFlag = true;
            if (timer) { timer->stop(); timer->deleteLater(); }
            if (proc) proc->deleteLater();
            if (token != directChatToken_) return;
            threadPane_->setArchitectBusy(false);
            const QString reply = !out.trimmed().isEmpty() ? out.trimmed() : QString("CLI 执行失败：%1").arg(err);
            const QString meta = QString("CLI · %1").arg(cmdLine.section(' ', 0, 0));
            ThreadMessage am; am.threadId = activeThread_.id; am.role = "assistant"; am.kind = "text"; am.content = reply;
            am.meta = QJsonObject{{"metaLine", meta}};
            storage_->appendThreadMessage(am);
            threadPane_->appendAssistantMessage(reply, meta);
            refreshSidebar();
        };

        connect(timer, &QTimer::timeout, this, [proc, finishCli]() {
            if (proc && proc->state() != QProcess::NotRunning) proc->kill();
            finishCli("", "请求超时（120 秒）");
        });
        connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, [proc, finishCli](int, QProcess::ExitStatus) {
            finishCli(proc ? QString::fromUtf8(proc->readAllStandardOutput()) : QString(),
                      proc ? QString::fromUtf8(proc->readAllStandardError()) : QString());
        });
        connect(proc, &QProcess::errorOccurred, this, [proc, finishCli](QProcess::ProcessError e) {
            if (e == QProcess::FailedToStart) finishCli("", proc ? proc->errorString() : QString("无法启动 CLI"));
        });
#ifdef Q_OS_WIN
        proc->start("cmd.exe", {"/C", cmdLine});
#else
        proc->start("/bin/sh", {"-c", cmdLine});
#endif
        timer->start(120000);
        proc->write(transcript.toUtf8());
        proc->closeWriteChannel();
        return;
    }

    // Native Codex Default Agent Engine (multi-turn tool loop + 9 foundational tools!)
    const auto provOpt = resolveEffectiveProvider();
    if (!provOpt.has_value()) {
        threadPane_->appendAssistantMessage(
            QString("默认智能体（Codex 原生工具引擎）已就绪，但尚未配置大模型 API。\n\n"
                    "• 当前工作目录：%1\n"
                    "• 已内置 15 项基础、联网、上下文与视控工具：shell_command、read_file、list_dir、grep_files、apply_patch、write_file、update_plan、web_search、web_fetch、view_image、unfold_turn、spawn_subagent、save_project_memory、browser_inspect、computer_use（输入 `/tools` 或 `/context` 查看）。\n"
                    "• 点击左下角模型按钮或左侧「模型与引擎」填入任意 OpenAI / DeepSeek / Claude / Gemini / Ollama Key 即可立即开始自主执行任务。")
                .arg(workspace),
            "未配置模型");
        return;
    }

    DefaultAgentTurnConfig cfg;
    cfg.provider = *provOpt;
    cfg.modelOverride = aiConfig_.modelOverride;
    cfg.workspacePath = workspace;
    cfg.dataDir = dataDir_;
    cfg.projectId = activeProject_.id;
    cfg.threadId = activeThread_.id;
    cfg.executionEnv = (activeThread_.runMode == "local" || activeThread_.runMode == "live") ? "local" : "sandbox";
    cfg.approvalPolicy = toolApprovalPolicy_;
    cfg.maxToolRounds = maxToolRounds_;
    cfg.enableSupervisor = enableSupervisor_;
    if (!supervisorProviderId_.isEmpty()) {
        if (const auto supOpt = storage_->getProvider(supervisorProviderId_)) {
            cfg.supervisorProvider = *supOpt;
        }
    }
    cfg.supervisorModelOverride = supervisorModelOverride_;
    cfg.contextWindowTokens = contextWindowTokens_;
    reloadDisabledToolsFromLibrary();
    cfg.disabledTools = disabledTools_;
    {
        QStringList mcpLines;
        for (const auto& s : loadMcpServers(storage_.get())) {
            if (!s.enabled) continue;
            mcpLines << QString("- %1 (%2): %3 %4").arg(s.name, s.transport, s.commandOrUrl, s.args).trimmed();
        }
        cfg.mcpSummary = mcpLines.join('\n');
    }

    activeSteps_.clear();
    defaultAgentBadges_.clear();
    if (currentWorkflow_.id != "builtin_default_agent") {
        loadDefaultAgentCanvas();
    } else {
        workbench_->canvas()->clearRunVisualState();
    }
    workbench_->beginExecutionMonitor("默认智能体 · 核心循环");
    threadPane_->beginLiveRun("默认智能体", "tool_agent");
    defaultAgent_->startTurn(cfg, history, effectiveTaskText, attachedFiles);
}

void MainWindow::executeWorkflowLoop(const QString& fullInput, const QString& priorHistoryTranscript) {
    if (engine_->isRunning()) engine_->stopRun();
    if (dirty_) saveCurrentWorkflow(true);
    currentWorkflow_.graph = workbench_->canvas()->exportGraph();

    const QString mode = activeThread_.runMode.isEmpty() ? "sandbox" : activeThread_.runMode;
    activeSteps_.clear();
    workbench_->canvas()->clearRunVisualState();
    workbench_->inspector()->setRunSteps({});
    workbench_->beginExecutionMonitor(currentWorkflow_.name);
    threadPane_->beginLiveRun(currentWorkflow_.name, mode);

    const QString contextualText = priorHistoryTranscript.trimmed().isEmpty()
                                       ? fullInput
                                       : QString("【本会话前序对话历史】\n%1\n\n【当前用户新指令】\n%2").arg(priorHistoryTranscript, fullInput);
    QJsonObject inp{{"text", contextualText}, {"latest_user_message", fullInput}};
    if (!priorHistoryTranscript.trimmed().isEmpty()) inp.insert("history", priorHistoryTranscript);
    ExecutionRunEnv runEnv;
    runEnv.workspacePath = resolveEffectiveWorkspace();
    runEnv.dataDir = dataDir_;
    runEnv.approvalPolicy = toolApprovalPolicy_;
    runEnv.threadId = activeThread_.id;
    engine_->startRun(currentWorkflow_, mode, inp, 200, runEnv);
}

void MainWindow::stopAllExecution() {
    ++directChatToken_;
    pendingGatePayload_.reset();
    pendingGateSince_ = {};
    cleanupDirectCli();
    if (defaultAgent_->isRunning()) defaultAgent_->stop();
    if (engine_->isRunning()) engine_->stopRun();
    if (architect_->isBusy()) architect_->cancel();
    threadPane_->clearInlineHumanGate();
    threadPane_->setArchitectBusy(false);
}

// ==================== Signal Wiring ====================

void MainWindow::wireAllSignals() {
    connect(sidebar_, &SidebarPanel::collapseRequested, this, [this]() {
        sidebar_->setVisible(false);
        updateThreadBreadcrumb();
    });
    connect(sidebar_, &SidebarPanel::toggleThemeRequested, this, [this]() { setDarkMode(!theme_.dark); });
    connect(sidebar_, &SidebarPanel::settingsMenuRequested, this, &MainWindow::showSettingsMenu);
    connect(sidebar_, &SidebarPanel::newThreadRequested, this, [this](const QString& pid) {
        setAgentStoreOpen(false);
        createNewThread(pid);
    });
    connect(sidebar_, &SidebarPanel::newProjectRequested, this, &MainWindow::createNewProject);
    connect(sidebar_, &SidebarPanel::workflowsMenuRequested, this, [this](QWidget*) {
        // Left sidebar "智能体库" opens the full Agent Library Manager
        openAgentLibrary();
    });
    connect(sidebar_, &SidebarPanel::openToolLibraryRequested, this, &MainWindow::openToolLibrary);
    connect(sidebar_, &SidebarPanel::openPluginsRequested, this, [this]() { openPluginsPage(); });
    connect(sidebar_, &SidebarPanel::openEngineDialogRequested, this, &MainWindow::openAiEngineDialog);
    connect(sidebar_, &SidebarPanel::openCloudAccountRequested, this, &MainWindow::openCloudAccountDialog);
    connect(sidebar_, &SidebarPanel::threadSelected, this, [this](const QString& tid) {
        setAgentStoreOpen(false);
        if (tid != activeThread_.id) loadThread(tid);
    });
    connect(sidebar_, &SidebarPanel::threadRenameRequested, this, [this](const QString& tid) {
        const auto opt = storage_->getThread(tid);
        if (!opt) return;
        bool ok = false;
        const QString next = QInputDialog::getText(this, "重命名对话", "新标题：", QLineEdit::Normal, opt->title, &ok);
        if (ok && !next.trimmed().isEmpty()) {
            ThreadRecord r = *opt;
            r.title = next.trimmed();
            storage_->saveThread(r);
            if (tid == activeThread_.id) {
                activeThread_.title = r.title;
                updateThreadBreadcrumb();
            }
            refreshSidebar();
        }
    });
    connect(sidebar_, &SidebarPanel::threadDeleteRequested, this, [this](const QString& tid) {
        if (QMessageBox::question(this, "删除对话",
                                  "将永久删除该对话的聊天记录与工具上下文，确定继续？",
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        storage_->deleteThread(tid);
        const auto rest = storage_->listThreads();
        if (rest.empty()) ensureDefaultProjectAndThread();
        else if (tid == activeThread_.id) loadThread(rest.front().id);
        else refreshSidebar();
    });
    connect(sidebar_, &SidebarPanel::projectWorkspaceChangeRequested, this, &MainWindow::chooseProjectWorkspace);
    connect(sidebar_, &SidebarPanel::projectRenameRequested, this, [this](const QString& pid) {
        for (auto p : storage_->listProjects()) {
            if (p.id != pid) continue;
            bool ok = false;
            const QString next = QInputDialog::getText(this, "重命名项目", "新名称：", QLineEdit::Normal, p.name, &ok);
            if (ok && !next.trimmed().isEmpty()) {
                p.name = next.trimmed();
                storage_->saveProject(p);
                if (pid == activeProject_.id) {
                    activeProject_.name = p.name;
                    updateThreadBreadcrumb();
                }
                refreshSidebar();
            }
            break;
        }
    });
    connect(sidebar_, &SidebarPanel::projectDeleteRequested, this, [this](const QString& pid) {
        if (QMessageBox::question(this, "删除项目", "将同时删除该项目下的对话历史，确定继续？") != QMessageBox::Yes) return;
        storage_->deleteProject(pid);
        ensureDefaultProjectAndThread();
        refreshSidebar();
    });

    // Thread Pane
    connect(threadPane_, &AiCopilotPane::runTaskRequested, this, &MainWindow::handleUserTask);
    connect(threadPane_, &AiCopilotPane::stopExecutionRequested, this, &MainWindow::stopAllExecution);
    connect(threadPane_, &AiCopilotPane::humanDecisionSubmitted, this, [this](const HumanDecision& dec) {
        pendingGatePayload_.reset();
        pendingGateSince_ = {};
        if (defaultAgent_->isWaitingApproval()) {
            defaultAgent_->submitApproval(dec.approved, dec.feedback);
        } else {
            engine_->submitHumanDecision(dec);
        }
    });
    connect(threadPane_, &AiCopilotPane::focusStepNodeRequested, this, &MainWindow::inspectNodeById);
    connect(threadPane_, &AiCopilotPane::openFileRequested, this, &MainWindow::openFileInRightPane);
    connect(threadPane_, &AiCopilotPane::plusMenuRequested, this, &MainWindow::showComposerPlusMenu);
    connect(threadPane_, &AiCopilotPane::loopPickerRequested, this, &MainWindow::showComposerLoopMenu);
    connect(threadPane_, &AiCopilotPane::runModePickerRequested, this, &MainWindow::showRunModeMenu);
    connect(threadPane_, &AiCopilotPane::openEngineSettingsRequested, this, &MainWindow::openAiEngineDialog);
    connect(threadPane_, &AiCopilotPane::inspectToolsRequested, this, &MainWindow::showToolsStatusCard);
    connect(threadPane_, &AiCopilotPane::inspectContextRequested, this, &MainWindow::showContextStatusCard);
    connect(threadPane_, &AiCopilotPane::compactContextRequested, this, &MainWindow::runManualContextCompaction);
    connect(threadPane_, &AiCopilotPane::forgetProjectMemoryRequested, this, &MainWindow::clearActiveProjectMemories);
    connect(threadPane_, &AiCopilotPane::undoRequested, this, &MainWindow::performUndo);
    connect(threadPane_, &AiCopilotPane::focusNodeRequested, this, &MainWindow::inspectNodeById);

    // Default Codex Agent Engine callbacks
    connect(defaultAgent_, &DefaultAgentEngine::statusUpdated, this, [this](const QString& txt) {
        threadPane_->updateLiveStatusText(txt);
    });
    connect(defaultAgent_, &DefaultAgentEngine::streamDeltaUpdated, this, [this](const QString& status, const QString& phase, const QString& preview) {
        threadPane_->updateLiveStream(status, phase, preview);
    });
    connect(defaultAgent_, &DefaultAgentEngine::loopNodeActivated, this, [this](const QString& nodeId, const QString& wireId, const QString& state, int roundIdx, const QString& detail) {
        if (currentWorkflow_.id != "builtin_default_agent") return;
        // Mark previously running nodes completed while lighting the newly active node & incoming wire!
        for (auto it = defaultAgentBadges_.begin(); it != defaultAgentBadges_.end(); ++it) {
            if (it.value().status == "running" || it.value().status == "waiting_human") {
                it.value().status = "completed";
                it.value().liveDetail.clear();
            }
        }
        defaultAgentBadges_[nodeId] = NodeRunBadge{state, qMax(1, roundIdx), detail};
        workbench_->canvas()->setRunVisualState(defaultAgentBadges_, wireId);

        QString nodeLabel = nodeId;
        if (const auto* n = currentWorkflow_.graph.findNode(nodeId)) nodeLabel = n->label;
        workbench_->setActiveExecutionNode(nodeId, nodeLabel, state, roundIdx, detail);
    });
    connect(defaultAgent_, &DefaultAgentEngine::nodeLogAppended, this, [this](const QString& nodeId, const QString& nodeLabel, const QString& line, bool replaceStream) {
        if (currentWorkflow_.id != "builtin_default_agent") return;
        workbench_->appendNodeLog(nodeId, nodeLabel, line, replaceStream);
    });
    connect(defaultAgent_, &DefaultAgentEngine::toolStepStarted, this, [this](const QString& summary, int) {
        threadPane_->updateLiveRunSteps(activeSteps_, summary);
    });
    connect(defaultAgent_, &DefaultAgentEngine::toolStepCompleted, this, [this](const StepRecord& st, const std::vector<StepRecord>& allSteps) {
        activeSteps_ = allSteps;
        if (currentWorkflow_.id == "builtin_default_agent") {
            workbench_->inspector()->setRunSteps(activeSteps_);
        }
        if (workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Files &&
            (st.nodeLabel.contains("write_file") || st.nodeLabel.contains("apply_patch"))) {
            workbench_->fileViewer()->refreshWorkspace();
        }
        threadPane_->updateLiveRunSteps(activeSteps_);
    });
    connect(defaultAgent_, &DefaultAgentEngine::planUpdated, this, [this](const QString& exp, const std::vector<PlanStepItem>& items) {
        threadPane_->updateLivePlan(exp, items);
    });
    connect(defaultAgent_, &DefaultAgentEngine::approvalRequested, this, [this](const HumanWaitPayload& wp) {
        pendingGatePayload_ = wp;
        pendingGateSince_ = QDateTime::currentDateTimeUtc();
        threadPane_->showInlineHumanGate(wp);
    });
    connect(defaultAgent_, &DefaultAgentEngine::milestoneReached, this, [this](const QString& threadId, const QString& title, const QString& detail) {
        const QString targetTid = threadId.isEmpty() ? activeThread_.id : threadId;
        if (!targetTid.isEmpty()) {
            ThreadMessage ms;
            ms.threadId = targetTid;
            ms.role = "assistant";
            ms.kind = "system";
            ms.content = detail.isEmpty() ? title : QString("%1 — %2").arg(title, detail);
            ms.meta = QJsonObject{{"milestone", true}, {"title", title}, {"detail", detail}};
            storage_->appendThreadMessage(ms);
        }
        if (targetTid == activeThread_.id) {
            threadPane_->appendSystemNotice(title, detail);
        }
    });
    connect(defaultAgent_, &DefaultAgentEngine::turnFinished, this, [this](const DefaultAgentFinishedPayload& res) {
        pendingGatePayload_.reset();
        pendingGateSince_ = {};
        QJsonArray stepsMeta;
        for (const auto& s : res.toolSteps) {
            QJsonObject so{
                {"stepIndex", s.stepIndex}, {"nodeId", s.nodeId}, {"nodeLabel", s.nodeLabel},
                {"iteration", s.iteration}, {"status", s.status}, {"routedPort", s.routedPort},
                {"rawOutput", s.rawOutput.left(1800)}
            };
            if (!s.imagePath.isEmpty()) so.insert("imagePath", s.imagePath);
            stepsMeta.append(so);
        }
        const QString stTxt = (res.status == "completed") ? "已完成" : (res.status == "stopped" ? "已停止" : "运行中断");
        const QString metaLine = res.toolSteps.empty()
                                     ? QString("默认智能体 · %1").arg(res.modelUsed.isEmpty() ? stTxt : res.modelUsed)
                                     : QString("默认智能体 · %1 次工具 · %2").arg(res.toolSteps.size()).arg(stTxt);
        const QString targetThreadId = res.threadId.isEmpty() ? activeThread_.id : res.threadId;
        ThreadMessage aMsg;
        aMsg.threadId = targetThreadId;
        aMsg.role = "assistant";
        aMsg.kind = res.toolSteps.empty() ? "text" : "run";
        aMsg.content = res.error.isEmpty() ? res.finalText : res.error;
        aMsg.meta = QJsonObject{
            {"metaLine", metaLine},
            {"isToolRun", true},
            {"steps", stepsMeta}
        };
        storage_->appendThreadMessage(aMsg);
        if (currentWorkflow_.id == "builtin_default_agent") {
            for (auto it = defaultAgentBadges_.begin(); it != defaultAgentBadges_.end(); ++it) {
                if (it.value().status == "running" || it.value().status == "waiting_human") {
                    it.value().status = (res.status == "completed") ? "completed" : res.status;
                    it.value().liveDetail.clear();
                }
            }
            workbench_->canvas()->setRunVisualState(defaultAgentBadges_, {});
            workbench_->finishExecutionMonitor(res.status, res.error.isEmpty() ? stTxt : res.error);
        }
        if (targetThreadId == activeThread_.id) {
            threadPane_->finishLiveRun(res.status, res.finalText, res.error, res.toolSteps);
        }
        refreshSidebar();
    });

    // Loop Architect / Prompt Quality
    connect(threadPane_, &AiCopilotPane::macroRequested, this, [this](const QString& instruction) {
        setCanvasOpen(true);
        architect_->runMacro(workbench_->canvas()->exportGraph(), currentWorkflow_.name, instruction, aiConfig_);
    });
    connect(threadPane_, &AiCopilotPane::autoLayoutRequested, this, [this]() {
        setCanvasOpen(true);
        pushUndoSnapshot();
        WorkflowGraph g = workbench_->canvas()->exportGraph();
        AiArchitect::autoLayoutGraph(g);
        workbench_->canvas()->loadGraph(g);
        dirty_ = true;
        threadPane_->appendSystemNotice("已完成画布自动排版", "支持 Ctrl+Z 撤销。", true);
    });
    connect(threadPane_, &AiCopilotPane::microRequested, this, [this](const QString& nodeId, const QString& instruction, bool challengeMode) {
        setCanvasOpen(true);
        architect_->runMicro(workbench_->canvas()->exportGraph(), nodeId, instruction, challengeMode, aiConfig_);
    });
    connect(threadPane_, &AiCopilotPane::qualityStaticAuditRequested, this, [this]() {
        setCanvasOpen(true);
        const WorkflowGraph g = workbench_->canvas()->exportGraph();
        threadPane_->appendStaticAudit(AiArchitect::runStaticAudit(g), AiArchitect::buildStaticAutoFixPatch(g));
    });
    connect(threadPane_, &AiCopilotPane::qualityScanRequested, this, [this](const QString& instruction, bool includeRun, bool autoPolishLoop) {
        setCanvasOpen(true);
        std::optional<RunRecord> latest = includeRun ? getLatestWorkflowRun() : std::nullopt;
        architect_->runQuality(workbench_->canvas()->exportGraph(), instruction, latest, autoPolishLoop, aiConfig_);
    });
    connect(threadPane_, &AiCopilotPane::applyPendingPatchRequested, this, [this](const GraphPatch& patch) {
        applyPatchToCanvas(patch, true, selectedNodeId_);
    });

    connect(architect_, &AiArchitect::statusUpdated, this, [this](const QString& txt) { threadPane_->setArchitectBusy(true, txt); });
    connect(architect_, &AiArchitect::roundPatchReady, this, [this](const ArchitectResult& res) {
        if (res.ok && res.patch.hasGraphChanges()) {
            applyPatchToCanvas(res.patch, true, selectedNodeId_);
            threadPane_->appendArchitectResult(res, true);
        }
    });
    connect(architect_, &AiArchitect::finished, this, [this](const ArchitectResult& res) {
        threadPane_->setArchitectBusy(false);
        bool applied = false;
        if (res.ok && res.autoApply && res.patch.hasGraphChanges()) {
            applyPatchToCanvas(res.patch, true, res.layer == AiLayer::Micro ? selectedNodeId_ : QString());
            applied = true;
        }
        threadPane_->appendArchitectResult(res, applied);
    });

    // Full-Page WorkBuddy-Style Agent Storefront signals
    connect(agentStore_, &AgentStorePage::backToChatRequested, this, [this]() { setAgentStoreOpen(false); });
    connect(agentStore_, &AgentStorePage::libraryChanged, this, [this]() {
        if (const auto freshThr = storage_->getThread(activeThread_.id)) {
            activeThread_ = *freshThr;
        }
        if (currentWorkflow_.id != "builtin_default_agent" && !storage_->getWorkflow(currentWorkflow_.id).has_value()) {
            loadDefaultAgentCanvas();
        } else if (currentWorkflow_.id != "builtin_default_agent") {
            loadWorkflow(currentWorkflow_.id);
        }
        refreshSidebar();
        syncSummaries();
    });
    connect(agentStore_, &AgentStorePage::openAgentCanvasRequested, this, [this](const QString& wfId) {
        setAgentStoreOpen(false);
        if (wfId.isEmpty() || wfId == "builtin_default_agent") {
            loadDefaultAgentCanvas();
        } else {
            loadWorkflow(wfId);
        }
        setCanvasOpen(true);
    });
    connect(agentStore_, &AgentStorePage::summonAgentRequested, this, [this](const QString& wfId, const QString& prefillPrompt) {
        setAgentStoreOpen(false);
        if (wfId.isEmpty() || wfId == "builtin_default_agent") {
            createThreadForAgent({}, "新对话", "sandbox", false);
        } else if (const auto wfOpt = storage_->getWorkflow(wfId)) {
            createThreadForAgent(wfOpt->id, wfOpt->name, "sandbox", true);
        }
        if (!prefillPrompt.trimmed().isEmpty()) {
            threadPane_->setComposerDraftText(prefillPrompt);
        }
    });

    // Standalone Tool Library page signals
    connect(toolLibrary_, &ToolLibraryPage::backToChatRequested, this, [this]() { setToolLibraryOpen(false); });
    connect(toolLibrary_, &ToolLibraryPage::openPluginsPageRequested, this, [this](const QString& pluginId) {
        setPluginsPageOpen(true, pluginId);
    });
    connect(toolLibrary_, &ToolLibraryPage::libraryPolicyChanged, this, [this]() {
        reloadDisabledToolsFromLibrary();
        if (pluginsPage_) pluginsPage_->refreshPlugins();
        syncSummaries();
        scheduleCloudAutoSync();
    });
    connect(toolLibrary_, &ToolLibraryPage::globalApprovalPolicyChanged, this, [this](const QString& policy) {
        toolApprovalPolicy_ = policy;
        saveDefaultAgentSettings();
        syncSummaries();
    });

    // Standalone Plugins Directory page signals
    connect(pluginsPage_, &PluginsPage::backToChatRequested, this, [this]() { setPluginsPageOpen(false); });
    connect(pluginsPage_, &PluginsPage::pluginsChanged, this, [this]() {
        reloadDisabledToolsFromLibrary();
        if (toolLibrary_) toolLibrary_->refreshLibrary();
        if (agentStore_) agentStore_->refreshStore(activeThread_.workflowId);
        syncSummaries();
        scheduleCloudAutoSync();
    });
    connect(pluginsPage_, &PluginsPage::openWorkflowCanvasRequested, this, [this](const QString& wfId) {
        setPluginsPageOpen(false);
        if (wfId.isEmpty() || wfId == "builtin_default_agent") {
            loadDefaultAgentCanvas();
        } else {
            loadWorkflow(wfId);
        }
        setCanvasOpen(true);
    });
    connect(pluginsPage_, &PluginsPage::summonWorkflowRequested, this, [this](const QString& wfId, const QString& prefillPrompt) {
        setPluginsPageOpen(false);
        if (wfId.isEmpty() || wfId == "builtin_default_agent") {
            createThreadForAgent({}, "新对话", "sandbox", false);
        } else if (const auto wfOpt = storage_->getWorkflow(wfId)) {
            createThreadForAgent(wfOpt->id, wfOpt->name, "sandbox", true);
        }
        if (!prefillPrompt.trimmed().isEmpty()) {
            threadPane_->setComposerDraftText(prefillPrompt);
        }
    });

    // Workbench Pane (Pure Visual Agent Canvas)
    connect(workbench_, &WorkbenchPane::workflowMenuRequested, this, &MainWindow::showWorkflowManageMenu);
    connect(workbench_, &WorkbenchPane::closeWorkbenchRequested, this, [this]() { setCanvasOpen(false); });
    connect(workbench_, &WorkbenchPane::exportPluginRequested, this, [this]() {
        if (dirty_) saveCurrentWorkflow(true);
        currentWorkflow_.graph = workbench_->canvas()->exportGraph();
        ExportDialog dlg(currentWorkflow_, QDir(dataDir_).filePath("exports"), this);
        dlg.exec();
    });

    auto* canvas = workbench_->canvas();
    auto* inspector = workbench_->inspector();
    connect(canvas, &InfiniteCanvasView::addMenuRequested, this, &MainWindow::showAddNodeMenu);
    connect(canvas, &InfiniteCanvasView::nodeSelected, this, [this](const QString& nodeId) {
        selectedNodeId_ = nodeId;
        const WorkflowGraph g = workbench_->canvas()->exportGraph();
        if (const auto* n = g.findNode(nodeId)) {
            workbench_->inspector()->inspectNode(*n);
            workbench_->inspectNodeLog(n->id, n->label);
            threadPane_->setSelectedNode(n->id, n->label);
        }
    });
    connect(canvas, &InfiniteCanvasView::wireSelected, this, [this](const QString& wireId) {
        selectedNodeId_.clear();
        threadPane_->setSelectedNode({}, {});
        const WorkflowGraph g = workbench_->canvas()->exportGraph();
        if (const auto* w = g.findWire(wireId)) workbench_->inspector()->inspectWire(*w, g.findNode(w->sourceNodeId));
    });
    connect(canvas, &InfiniteCanvasView::selectionCleared, this, [this]() {
        selectedNodeId_.clear();
        threadPane_->setSelectedNode({}, {});
        workbench_->inspector()->clearSelection();
    });
    connect(canvas, &InfiniteCanvasView::graphModified, this, [this]() { dirty_ = true; syncSummaries(); });

    connect(inspector, &InspectorPanel::closeRequested, this, [this]() {
        selectedNodeId_.clear();
        threadPane_->setSelectedNode({}, {});
        workbench_->inspector()->clearSelection();
    });
    connect(inspector, &InspectorPanel::nodeChanged, this, [this](const NodeSpec& n) {
        workbench_->canvas()->updateNode(n);
        if (n.id == selectedNodeId_) threadPane_->setSelectedNode(n.id, n.label);
    });
    connect(inspector, &InspectorPanel::aiMicroRequested, this, [this](const QString& nodeId) {
        const WorkflowGraph g = workbench_->canvas()->exportGraph();
        if (const auto* n = g.findNode(nodeId)) {
            selectedNodeId_ = n->id;
            threadPane_->setSelectedNode(n->id, n->label);
        }
        threadPane_->focusComposer();
    });
    connect(inspector, &InspectorPanel::deleteNodeRequested, canvas, &InfiniteCanvasView::removeNode);
    connect(inspector, &InspectorPanel::duplicateNodeRequested, this, [this](const NodeSpec& src) {
        pushUndoSnapshot();
        NodeSpec copy = src;
        copy.id = generateId("n");
        copy.position += QPointF(36, 36);
        copy.label += " 副本";
        workbench_->canvas()->addNode(copy, true);
        workbench_->inspector()->inspectNode(copy);
    });
    connect(inspector, &InspectorPanel::saveBlueprintRequested, this, [this](const NodeSpec& node) {
        BlueprintSpec bp;
        bp.id = generateId("bp");
        bp.name = node.label.isEmpty() ? "自定义积木" : node.label;
        bp.description = node.description;
        bp.nodeType = node.type;
        bp.nodeTemplate = node;
        storage_->saveBlueprint(bp);
        threadPane_->appendSystemNotice(QString("已收藏复用积木「%1」").arg(bp.name), "可在画布左上「+ → 我的复用积木」中调用。");
    });
    connect(inspector, &InspectorPanel::wireChanged, canvas, &InfiniteCanvasView::updateWire);
    connect(inspector, &InspectorPanel::deleteWireRequested, canvas, &InfiniteCanvasView::removeWire);

    // Live ExecutionEngine callbacks
    connect(engine_, &ExecutionEngine::runStarted, this, [this](const QString& rid) { activeRunId_ = rid; });
    connect(engine_, &ExecutionEngine::stepStarted, this, [this](int stepIdx, const QString& nodeId, const QString& label, int iter, const QString& wireId) {
        updateCanvasRunVisuals(static_cast<int>(activeSteps_.size()) - 1, nodeId, iter, wireId, {});
        workbench_->setActiveExecutionNode(nodeId, label, "running", iter, QString("步骤 #%1").arg(stepIdx));
        threadPane_->updateLiveRunSteps(activeSteps_, QString("%1（第 %2 轮）").arg(label).arg(iter));
    });
    connect(engine_, &ExecutionEngine::nodeLogAppended, this, [this](const QString& nodeId, const QString& nodeLabel, const QString& line, bool replaceStream) {
        workbench_->appendNodeLog(nodeId, nodeLabel, line, replaceStream);
    });
    connect(engine_, &ExecutionEngine::stepCompleted, this, [this](const StepRecord& step) {
        activeSteps_.push_back(step);
        const int lastIdx = static_cast<int>(activeSteps_.size()) - 1;
        workbench_->inspector()->setRunSteps(activeSteps_);
        updateCanvasRunVisuals(lastIdx);
        threadPane_->updateLiveRunSteps(activeSteps_);
    });
    connect(engine_, &ExecutionEngine::humanWaitRequested, this, [this](const HumanWaitPayload& wp) {
        pendingGatePayload_ = wp;
        pendingGateSince_ = QDateTime::currentDateTimeUtc();
        updateCanvasRunVisuals(static_cast<int>(activeSteps_.size()) - 1, {}, 0, {}, wp.nodeId);
        workbench_->setActiveExecutionNode(wp.nodeId, wp.nodeLabel, "waiting_human", 0, "等待人工审批");
        threadPane_->showInlineHumanGate(wp);
    });
    connect(engine_, &ExecutionEngine::runFinished, this, [this](const QString& rid, const QString& status, const QString& err, const QJsonObject& finalOut) {
        pendingGatePayload_.reset();
        pendingGateSince_ = {};
        QString deliverable = finalOut.value("final_deliverable").toString();
        if (deliverable.trimmed().isEmpty()) deliverable = finalOut.value("deliverable").toString();
        if (deliverable.trimmed().isEmpty()) deliverable = finalOut.value("text").toString();
        if (deliverable.trimmed().isEmpty() && !activeSteps_.empty()) {
            for (int i = static_cast<int>(activeSteps_.size()) - 1; i >= 0; --i) {
                const QString d = activeSteps_[i].parsedOutput.value("deliverable").toString();
                if (!d.trimmed().isEmpty()) { deliverable = d; break; }
                if (!activeSteps_[i].rawOutput.trimmed().isEmpty()) { deliverable = activeSteps_[i].rawOutput; break; }
            }
        }
        QJsonArray stepsMeta;
        for (const auto& s : activeSteps_) {
            stepsMeta.append(QJsonObject{
                {"stepIndex", s.stepIndex}, {"nodeId", s.nodeId}, {"nodeLabel", s.nodeLabel},
                {"iteration", s.iteration}, {"status", s.status}, {"routedPort", s.routedPort},
                {"firewallLog", QJsonArray::fromStringList(s.firewallLog)}, {"rawOutput", s.rawOutput.left(1200)}
            });
        }
        ThreadMessage aMsg;
        const QString boundTid = engine_->runThreadId().trimmed().isEmpty() ? activeThread_.id : engine_->runThreadId();
        aMsg.threadId = boundTid;
        aMsg.role = "assistant";
        aMsg.kind = "run";
        aMsg.content = err.isEmpty() ? deliverable : err;
        const QString envTag = (activeThread_.runMode == "dry_run")
                                   ? QString("空跑")
                                   : ((activeThread_.runMode == "local" || activeThread_.runMode == "live") ? QString("本机") : QString("沙盒"));
        aMsg.meta = QJsonObject{
            {"runId", rid},
            {"metaLine", QString("%1 · %2 · %3 步").arg(currentWorkflow_.name, envTag).arg(activeSteps_.size())},
            {"steps", stepsMeta}
        };
        storage_->appendThreadMessage(aMsg);

        threadPane_->finishLiveRun(status, deliverable, err, activeSteps_);
        updateCanvasRunVisuals(static_cast<int>(activeSteps_.size()) - 1);
        workbench_->finishExecutionMonitor(status, err);
        refreshSidebar();
    });
}

// ==================== Local Bridge (Full-Surface MCP Control Plane) ====================

void MainWindow::wireLocalBridge() {
    bridge_->setRouteHandler([this](const QString& method,
                                    const QString& path,
                                    const QUrlQuery& query,
                                    const QJsonObject& body,
                                    LocalBridgeServer::RespondFn respond) {
        auto resolveThreadId = [this](const QString& raw) -> QString {
            const QString t = raw.trimmed();
            return (t.isEmpty() || t == "active") ? activeThread_.id : t;
        };

        // 1. Health & live desktop state
        if (method == "GET" && path == "/api/health") {
            const bool isDefRun = defaultAgent_ && defaultAgent_->isRunning();
            const bool isWfRun = engine_ && engine_->isRunning();
            QString viewName = "chat";
            if (mainViewStack_) {
                if (mainViewStack_->currentWidget() == agentStore_) viewName = "agent_store";
                else if (mainViewStack_->currentWidget() == toolLibrary_) viewName = "tool_library";
            }
            const bool wbVisible = workbench_ && !workbench_->isHidden();
            const bool filesOpen = wbVisible && workbench_->mode() == WorkbenchPane::Mode::Files;
            const bool canvasOpen = wbVisible && workbench_->mode() == WorkbenchPane::Mode::Canvas;
            respond(200, {
                {"ok", true}, {"app", "AgentFlowHarness"}, {"version", "2.2.0"},
                {"port", static_cast<int>(bridge_->port())},
                {"darkMode", theme_.dark},
                {"activeView", viewName},
                {"canvasOpen", canvasOpen},
                {"filesOpen", filesOpen},
                {"openFilePath", (workbench_ && workbench_->fileViewer()) ? workbench_->fileViewer()->currentFilePath() : QString()},
                {"projectId", activeProject_.id}, {"projectName", activeProject_.name},
                {"workspacePath", resolveEffectiveWorkspace()},
                {"threadId", activeThread_.id}, {"threadTitle", activeThread_.title},
                {"threadWorkflowId", activeThread_.workflowId}, {"runMode", activeThread_.runMode},
                {"workflowId", currentWorkflow_.id}, {"workflowName", currentWorkflow_.name},
                {"nodeCount", workbench_->canvas()->nodeCount()}, {"wireCount", workbench_->canvas()->wireCount()},
                {"running", isDefRun || isWfRun},
                {"engine", isDefRun ? "default_agent" : (isWfRun ? "workflow" : "idle")},
                {"waitingApproval", pendingGatePayload_.has_value() || (defaultAgent_ && defaultAgent_->isWaitingApproval())},
                {"enableSupervisor", enableSupervisor_},
                {"memorySummary", currentMemorySummary()}
            });
            return;
        }

        // 2. UI Control (theme, canvas, file viewer, open file, switch view, select node)
        if (method == "POST" && path == "/api/ui") {
            if (body.contains("darkMode")) setDarkMode(body.value("darkMode").toBool());
            if (body.contains("view")) {
                const QString v = body.value("view").toString().trimmed().toLower();
                if (v == "agent_store") { setToolLibraryOpen(false); setPluginsPageOpen(false); setAgentStoreOpen(true); }
                else if (v == "tool_library") { setAgentStoreOpen(false); setPluginsPageOpen(false); setToolLibraryOpen(true); }
                else if (v == "plugins") { setAgentStoreOpen(false); setToolLibraryOpen(false); setPluginsPageOpen(true, body.value("pluginId").toString()); }
                else if (v == "chat") { setAgentStoreOpen(false); setToolLibraryOpen(false); setPluginsPageOpen(false); }
            }
            if (body.contains("canvasOpen")) setCanvasOpen(body.value("canvasOpen").toBool());
            if (body.contains("filesOpen")) setFilesOpen(body.value("filesOpen").toBool());
            if (body.contains("openFile")) {
                const QString fp = body.value("openFile").toString().trimmed();
                const int line = body.value("line").toInt(0);
                if (!fp.isEmpty()) openFileInRightPane(fp, line);
            }
            if (body.contains("selectNode")) {
                const QString nid = body.value("selectNode").toString().trimmed();
                if (!nid.isEmpty()) {
                    setCanvasOpen(true);
                    inspectNodeById(nid);
                }
            }
            respond(200, {
                {"ok", true},
                {"darkMode", theme_.dark},
                {"canvasOpen", workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Canvas},
                {"filesOpen", workbench_ && !workbench_->isHidden() && workbench_->mode() == WorkbenchPane::Mode::Files},
                {"selectedNodeId", selectedNodeId_}
            });
            return;
        }

        // 3. Settings (read / update — secrets are NEVER returned in plaintext)
        if (method == "GET" && path == "/api/settings") {
            respond(200, {
                {"ok", true},
                {"approvalPolicy", toolApprovalPolicy_},
                {"contextWindowTokens", contextWindowTokens_},
                {"maxToolRounds", maxToolRounds_},
                {"enableSupervisor", enableSupervisor_},
                {"supervisorProviderId", supervisorProviderId_},
                {"supervisorModelOverride", supervisorModelOverride_},
                {"darkMode", theme_.dark},
                {"aiDriver", aiConfig_.driver},
                {"providerId", aiConfig_.providerId},
                {"modelOverride", aiConfig_.modelOverride},
                {"cliCommand", aiConfig_.cliCommand},
                {"bridgeEnabled", aiConfig_.bridgeEnabled},
                {"bridgePort", aiConfig_.bridgePort},
                {"webProxyUrl", storage_->getSetting("web_proxy_url")},
                {"webSearchSearxngUrl", storage_->getSetting("web_search_searxng_url")},
                {"hasTavilyKey", !storage_->getSecretSetting("web_search_tavily_key").isEmpty()},
                {"hasSerperKey", !storage_->getSecretSetting("web_search_serper_key").isEmpty()},
                {"hasBraveKey", !storage_->getSecretSetting("web_search_brave_key").isEmpty()}
            });
            return;
        }
        if (method == "POST" && path == "/api/settings") {
            if (body.contains("approvalPolicy")) {
                const QString p = body.value("approvalPolicy").toString().trimmed();
                if (p == "auto" || p == "ask" || p == "readonly") toolApprovalPolicy_ = p;
            }
            if (body.contains("contextWindowTokens")) {
                contextWindowTokens_ = qBound(8192, body.value("contextWindowTokens").toInt(contextWindowTokens_), 1000000);
            }
            if (body.contains("maxToolRounds")) {
                maxToolRounds_ = qBound(0, body.value("maxToolRounds").toInt(maxToolRounds_), 10000);
            }
            if (body.contains("enableSupervisor")) {
                enableSupervisor_ = body.value("enableSupervisor").toBool(enableSupervisor_);
            }
            if (body.contains("supervisorProviderId")) {
                supervisorProviderId_ = body.value("supervisorProviderId").toString().trimmed();
            }
            if (body.contains("supervisorModelOverride")) {
                supervisorModelOverride_ = body.value("supervisorModelOverride").toString().trimmed();
            }
            if (body.contains("darkMode")) {
                setDarkMode(body.value("darkMode").toBool(theme_.dark));
            }
            bool aiCfgChanged = false;
            if (body.contains("aiDriver")) {
                const QString d = body.value("aiDriver").toString().trimmed();
                if (d == "api" || d == "cli") { aiConfig_.driver = d; aiCfgChanged = true; }
            }
            if (body.contains("providerId")) { aiConfig_.providerId = body.value("providerId").toString().trimmed(); aiCfgChanged = true; }
            if (body.contains("modelOverride")) { aiConfig_.modelOverride = body.value("modelOverride").toString().trimmed(); aiCfgChanged = true; }
            if (body.contains("cliCommand")) { aiConfig_.cliCommand = body.value("cliCommand").toString().trimmed(); aiCfgChanged = true; }
            if (aiCfgChanged) aiConfig_.save(*storage_);
            if (body.contains("webProxyUrl")) storage_->setSetting("web_proxy_url", body.value("webProxyUrl").toString().trimmed());
            if (body.contains("webSearchSearxngUrl")) storage_->setSetting("web_search_searxng_url", body.value("webSearchSearxngUrl").toString().trimmed());
            if (body.contains("webSearchTavilyKey")) storage_->setSecretSetting("web_search_tavily_key", body.value("webSearchTavilyKey").toString().trimmed());
            if (body.contains("webSearchSerperKey")) storage_->setSecretSetting("web_search_serper_key", body.value("webSearchSerperKey").toString().trimmed());
            if (body.contains("webSearchBraveKey")) storage_->setSecretSetting("web_search_brave_key", body.value("webSearchBraveKey").toString().trimmed());
            saveDefaultAgentSettings();
            syncSummaries();
            respond(200, {
                {"ok", true},
                {"approvalPolicy", toolApprovalPolicy_},
                {"contextWindowTokens", contextWindowTokens_},
                {"maxToolRounds", maxToolRounds_},
                {"enableSupervisor", enableSupervisor_}
            });
            return;
        }

        // 4. Projects CRUD
        if (method == "GET" && path == "/api/projects") {
            QJsonArray arr;
            for (const auto& p : storage_->listProjects()) {
                arr.append(QJsonObject{
                    {"id", p.id}, {"name", p.name}, {"workspacePath", p.workspacePath},
                    {"active", p.id == activeProject_.id},
                    {"createdAt", p.createdAt}, {"updatedAt", p.updatedAt}
                });
            }
            respond(200, {{"ok", true}, {"activeProjectId", activeProject_.id}, {"effectiveWorkspace", resolveEffectiveWorkspace()}, {"projects", arr}});
            return;
        }
        if (method == "POST" && path == "/api/projects") {
            const QString act = body.value("action").toString().trimmed().toLower();
            if (act == "create") {
                const QString name = body.value("name").toString().trimmed();
                if (name.isEmpty()) { respond(400, {{"ok", false}, {"error", "name is required"}}); return; }
                ProjectRecord p;
                p.id = generateId("proj");
                p.name = name;
                const QString ws = body.value("workspacePath").toString().trimmed();
                p.workspacePath = ws.isEmpty() ? QString() : QDir::cleanPath(ws);
                p = storage_->saveProject(p);
                if (body.value("switchTo").toBool(false)) createNewThread(p.id);
                else refreshSidebar();
                respond(200, {{"ok", true}, {"project", QJsonObject{{"id", p.id}, {"name", p.name}, {"workspacePath", p.workspacePath}}}});
                return;
            }
            if (act == "rename" || act == "set_workspace") {
                const QString pid = body.value("id").toString(activeProject_.id).trimmed();
                for (auto p : storage_->listProjects()) {
                    if (p.id != pid) continue;
                    if (act == "rename") {
                        const QString name = body.value("name").toString().trimmed();
                        if (name.isEmpty()) { respond(400, {{"ok", false}, {"error", "name is required"}}); return; }
                        p.name = name;
                    } else {
                        const QString ws = body.value("workspacePath").toString().trimmed();
                        if (ws.isEmpty() || !QFileInfo::exists(ws) || !QFileInfo(ws).isDir()) {
                            respond(400, {{"ok", false}, {"error", "workspacePath must be an existing directory"}});
                            return;
                        }
                        p.workspacePath = QDir::cleanPath(ws);
                    }
                    p = storage_->saveProject(p);
                    if (p.id == activeProject_.id) {
                        activeProject_ = p;
                        const QString effWs = resolveEffectiveWorkspace();
                        threadPane_->setTempDirForClipboard(QDir(effWs).filePath(".agentflow_tmp"));
                        if (workbench_ && workbench_->fileViewer()) workbench_->fileViewer()->setWorkspaceRoot(effWs);
                        updateThreadBreadcrumb();
                    }
                    refreshSidebar();
                    syncSummaries();
                    respond(200, {{"ok", true}, {"project", QJsonObject{{"id", p.id}, {"name", p.name}, {"workspacePath", p.workspacePath}}}});
                    return;
                }
                respond(404, {{"ok", false}, {"error", QString("Project not found: %1").arg(pid)}});
                return;
            }
            if (act == "delete") {
                const QString pid = body.value("id").toString().trimmed();
                if (pid.isEmpty()) { respond(400, {{"ok", false}, {"error", "id is required"}}); return; }
                const bool deleted = storage_->deleteProject(pid);
                ensureDefaultProjectAndThread();
                refreshSidebar();
                respond(deleted ? 200 : 404, {{"ok", deleted}, {"deletedId", pid}});
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be create|rename|set_workspace|delete"}});
            return;
        }

        // 5. Threads CRUD & Lifecycle
        if (method == "GET" && path == "/api/threads") {
            const QString pid = query.queryItemValue("projectId").trimmed();
            QJsonArray arr;
            for (const auto& t : storage_->listThreads(pid)) {
                arr.append(QJsonObject{
                    {"id", t.id}, {"projectId", t.projectId}, {"title", t.title},
                    {"workflowId", t.workflowId}, {"runMode", t.runMode},
                    {"active", t.id == activeThread_.id},
                    {"createdAt", t.createdAt}, {"updatedAt", t.updatedAt}
                });
            }
            respond(200, {{"ok", true}, {"activeThreadId", activeThread_.id}, {"threads", arr}});
            return;
        }
        if (method == "POST" && path == "/api/threads") {
            const QString act = body.value("action").toString().trimmed().toLower();
            if (act == "create") {
                const QString pid = body.value("projectId").toString(activeProject_.id).trimmed();
                const QString wfId = body.value("workflowId").toString().trimmed();
                const QString title = body.value("title").toString("新对话").trimmed();
                const QString runMode = body.value("runMode").toString("sandbox").trimmed();
                ThreadRecord tr;
                tr.id = generateId("thr");
                tr.projectId = pid.isEmpty() ? activeProject_.id : pid;
                tr.title = title.isEmpty() ? QString("新对话") : title;
                tr.workflowId = (wfId == "builtin_default_agent") ? QString() : wfId;
                tr.runMode = runMode.isEmpty() ? QString("sandbox") : runMode;
                tr = storage_->saveThread(tr);
                if (body.value("switchTo").toBool(true)) loadThread(tr.id);
                else refreshSidebar();
                respond(200, {{"ok", true}, {"thread", QJsonObject{
                    {"id", tr.id}, {"projectId", tr.projectId}, {"title", tr.title},
                    {"workflowId", tr.workflowId}, {"runMode", tr.runMode}
                }}});
                return;
            }
            const QString tid = resolveThreadId(body.value("id").toString());
            if (act == "switch") {
                if (!storage_->getThread(tid).has_value()) { respond(404, {{"ok", false}, {"error", "Thread not found"}}); return; }
                setAgentStoreOpen(false);
                setToolLibraryOpen(false);
                loadThread(tid);
                respond(200, {{"ok", true}, {"activeThreadId", activeThread_.id}, {"title", activeThread_.title}});
                return;
            }
            if (act == "rename" || act == "set_agent" || act == "set_run_mode") {
                auto opt = storage_->getThread(tid);
                if (!opt) { respond(404, {{"ok", false}, {"error", "Thread not found"}}); return; }
                ThreadRecord r = *opt;
                if (act == "rename") {
                    const QString next = body.value("title").toString().trimmed();
                    if (next.isEmpty()) { respond(400, {{"ok", false}, {"error", "title is required"}}); return; }
                    r.title = next;
                } else if (act == "set_agent") {
                    const QString wfId = body.value("workflowId").toString().trimmed();
                    r.workflowId = (wfId == "builtin_default_agent") ? QString() : wfId;
                } else if (act == "set_run_mode") {
                    const QString rm = body.value("runMode").toString().trimmed().toLower();
                    if (rm != "sandbox" && rm != "local" && rm != "live" && rm != "dry_run") {
                        respond(400, {{"ok", false}, {"error", "runMode must be sandbox|local|dry_run"}});
                        return;
                    }
                    r.runMode = (rm == "live") ? QString("local") : rm;
                }
                r = storage_->saveThread(r);
                if (r.id == activeThread_.id) {
                    activeThread_ = r;
                    if (act == "set_agent") {
                        if (r.workflowId.isEmpty()) loadDefaultAgentCanvas();
                        else loadWorkflow(r.workflowId);
                    }
                    updateThreadBreadcrumb();
                    syncSummaries();
                }
                refreshSidebar();
                respond(200, {{"ok", true}, {"thread", QJsonObject{
                    {"id", r.id}, {"title", r.title}, {"workflowId", r.workflowId}, {"runMode", r.runMode}
                }}});
                return;
            }
            if (act == "clear_messages") {
                storage_->clearThreadMessages(tid);
                if (tid == activeThread_.id) {
                    threadPane_->loadThreadMessages({});
                    if (clearThreadBtn_) clearThreadBtn_->setVisible(false);
                }
                respond(200, {{"ok", true}, {"clearedThreadId", tid}});
                return;
            }
            if (act == "delete") {
                storage_->deleteThread(tid);
                const auto rest = storage_->listThreads();
                if (rest.empty()) ensureDefaultProjectAndThread();
                else if (tid == activeThread_.id) loadThread(rest.front().id);
                else refreshSidebar();
                respond(200, {{"ok", true}, {"deletedThreadId", tid}, {"activeThreadId", activeThread_.id}});
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be create|switch|rename|set_agent|set_run_mode|clear_messages|delete"}});
            return;
        }

        // 6. Active Thread Telemetry + Pending Human Gate
        if (method == "GET" && path == "/api/threads/active") {
            const bool isDefRun = defaultAgent_ && defaultAgent_->isRunning();
            const bool isWfRun = engine_ && engine_->isRunning();
            const auto& tel = defaultAgent_->lastTelemetry();
            QJsonArray recent;
            const auto& steps = isDefRun ? defaultAgent_->activeToolSteps() : activeSteps_;
            const size_t start = (steps.size() > 15) ? (steps.size() - 15) : 0;
            for (size_t i = start; i < steps.size(); ++i) {
                const auto& s = steps[i];
                recent.append(QJsonObject{
                    {"stepIndex", s.stepIndex}, {"iteration", s.iteration},
                    {"status", s.status}, {"durationMs", s.durationMs},
                    {"label", s.nodeLabel}, {"routedPort", s.routedPort},
                    {"outputPreview", s.rawOutput.left(320)}
                });
            }
            QJsonObject gateObj;
            if (pendingGatePayload_.has_value()) {
                const qint64 waitSec = pendingGateSince_.isValid()
                                           ? qMax<qint64>(0, pendingGateSince_.secsTo(QDateTime::currentDateTimeUtc()))
                                           : 0;
                gateObj = QJsonObject{
                    {"kind", pendingGatePayload_->kind},
                    {"nodeId", pendingGatePayload_->nodeId},
                    {"nodeLabel", pendingGatePayload_->nodeLabel},
                    {"prompt", pendingGatePayload_->prompt},
                    {"preview", pendingGatePayload_->preview},
                    {"options", QJsonArray::fromStringList(pendingGatePayload_->options)},
                    {"createdAt", pendingGateSince_.isValid() ? pendingGateSince_.toString(Qt::ISODate) : QString()},
                    {"waitingSeconds", waitSec}
                };
            }
            respond(200, {
                {"ok", true},
                {"running", isDefRun || isWfRun},
                {"engine", isDefRun ? "default_agent" : (isWfRun ? "workflow" : "idle")},
                {"waitingApproval", pendingGatePayload_.has_value() || (defaultAgent_ && defaultAgent_->isWaitingApproval())},
                {"pendingGate", gateObj},
                {"enableSupervisor", enableSupervisor_},
                {"roundCount", isDefRun ? defaultAgent_->currentRoundCount() : 0},
                {"elapsedSeconds", isDefRun ? static_cast<qint64>(defaultAgent_->elapsedSeconds()) : 0},
                {"toolStepCount", static_cast<int>(steps.size())},
                {"workspacePath", resolveEffectiveWorkspace()},
                {"thread", QJsonObject{
                    {"id", activeThread_.id}, {"projectId", activeThread_.projectId},
                    {"title", activeThread_.title}, {"workflowId", activeThread_.workflowId},
                    {"runMode", activeThread_.runMode}
                }},
                {"telemetry", QJsonObject{
                    {"estimatedTokens", tel.estimatedTokens},
                    {"windowBudgetTokens", tel.windowBudgetTokens},
                    {"usageRatio", tel.usageRatio},
                    {"graphNodeCount", tel.graphNodeCount},
                    {"compactedThroughTurn", tel.compactedThroughTurn},
                    {"compactionCount", tel.compactionCount}
                }},
                {"recentSteps", recent}
            });
            return;
        }

        // 7. Thread-Scoped Endpoints: /api/threads/<id>/(messages|send|gate|stop|turns|context-state|compact)
        if (path.startsWith("/api/threads/")) {
            const QString tail = path.mid(QString("/api/threads/").size());
            const QStringList segs = tail.split('/', Qt::SkipEmptyParts);
            if (segs.size() == 2) {
                const QString rawId = QUrl::fromPercentEncoding(segs[0].toUtf8());
                const QString tid = resolveThreadId(rawId);
                const QString sub = segs[1];

                if (method == "GET" && sub == "messages") {
                    const auto allMsgs = storage_->listThreadMessages(tid);
                    bool limOk = false;
                    const int parsedLim = query.queryItemValue("limit").toInt(&limOk);
                    const int limit = limOk ? qBound(1, parsedLim, 500) : 100;
                    const size_t start = (allMsgs.size() > static_cast<size_t>(limit)) ? (allMsgs.size() - static_cast<size_t>(limit)) : 0;
                    QJsonArray arr;
                    for (size_t i = start; i < allMsgs.size(); ++i) {
                        const auto& m = allMsgs[i];
                        arr.append(QJsonObject{
                            {"id", m.id}, {"role", m.role}, {"kind", m.kind},
                            {"content", m.content}, {"meta", m.meta}, {"createdAt", m.createdAt}
                        });
                    }
                    respond(200, {{"ok", true}, {"threadId", tid}, {"totalCount", static_cast<int>(allMsgs.size())}, {"messages", arr}});
                    return;
                }

                if (method == "POST" && sub == "send") {
                    const QString text = body.value("text").toString().trimmed();
                    if (text.isEmpty()) { respond(400, {{"ok", false}, {"error", "text is required"}}); return; }
                    if (tid != activeThread_.id) {
                        if (!storage_->getThread(tid).has_value()) { respond(404, {{"ok", false}, {"error", "Thread not found"}}); return; }
                        loadThread(tid);
                    }
                    if (body.contains("runMode")) {
                        const QString rm = body.value("runMode").toString().trimmed().toLower();
                        if (rm == "sandbox" || rm == "local" || rm == "live" || rm == "dry_run") {
                            activeThread_.runMode = (rm == "live") ? QString("local") : rm;
                            storage_->saveThread(activeThread_);
                            syncSummaries();
                        }
                    }
                    std::vector<ComposerContextItem> items;
                    QStringList attachedTags;
                    for (const auto& fv : body.value("attachedFiles").toArray()) {
                        const QString fp = QDir::cleanPath(fv.toString().trimmed());
                        if (!fp.isEmpty()) {
                            items.push_back(ComposerContextItem{"file", QFileInfo(fp).fileName(), fp, "MCP 附加"});
                            attachedTags << QFileInfo(fp).fileName();
                        }
                    }
                    for (const auto& iv : body.value("contextItems").toArray()) {
                        const QJsonObject io = iv.toObject();
                        ComposerContextItem ci;
                        ci.kind = io.value("kind").toString("file");
                        ci.value = io.value("value").toString();
                        ci.label = io.value("label").toString(QFileInfo(ci.value).fileName());
                        ci.extra = io.value("extra").toString("MCP 附加");
                        if (!ci.value.isEmpty()) {
                            items.push_back(ci);
                            attachedTags << ci.label;
                        }
                    }
                    setAgentStoreOpen(false);
                    setToolLibraryOpen(false);
                    threadPane_->appendUserMessage(text, attachedTags);
                    handleUserTask(text, items);
                    respond(200, {
                        {"ok", true}, {"status", "started"},
                        {"threadId", activeThread_.id},
                        {"engine", activeThread_.workflowId.isEmpty() ? "default_agent" : "workflow"},
                        {"workflowId", activeThread_.workflowId},
                        {"runMode", activeThread_.runMode}
                    });
                    return;
                }

                if (method == "POST" && sub == "gate") {
                    const bool approved = body.value("approved").toBool(true);
                    const QString feedback = body.value("feedback").toString();
                    const QString editedText = body.value("editedText").toString();
                    if (defaultAgent_->isWaitingApproval()) {
                        pendingGatePayload_.reset();
                        pendingGateSince_ = {};
                        threadPane_->clearInlineHumanGate();
                        defaultAgent_->submitApproval(approved, feedback);
                        respond(200, {{"ok", true}, {"engine", "default_agent"}, {"approved", approved}, {"feedback", feedback}});
                        return;
                    }
                    if (engine_->isRunning() && pendingGatePayload_.has_value()) {
                        pendingGatePayload_.reset();
                        pendingGateSince_ = {};
                        threadPane_->clearInlineHumanGate();
                        engine_->submitHumanDecision(HumanDecision{approved, feedback, editedText});
                        respond(200, {{"ok", true}, {"engine", "workflow"}, {"approved", approved}, {"feedback", feedback}});
                        return;
                    }
                    respond(409, {{"ok", false}, {"error", "No pending approval / ask_user / supervisor gate right now"}});
                    return;
                }

                if (method == "POST" && sub == "stop") {
                    const bool wasRunning = (defaultAgent_ && defaultAgent_->isRunning()) || (engine_ && engine_->isRunning()) || (architect_ && architect_->isBusy());
                    if (tid == activeThread_.id || (defaultAgent_ && defaultAgent_->activeThreadId() == tid) || rawId == "active") {
                        stopAllExecution();
                        respond(200, {{"ok", true}, {"threadId", tid}, {"stopped", wasRunning}});
                        return;
                    }
                    respond(400, {{"ok", false}, {"error", QString("Thread '%1' is not the active running thread").arg(tid)}});
                    return;
                }

                if (method == "GET" && sub == "turns") {
                    const QString sumRaw = query.queryItemValue("summaryOnly").trimmed().toLower();
                    const bool summaryOnly = (sumRaw == "1" || sumRaw == "true" || sumRaw == "yes");
                    auto compactTurnPayload = [summaryOnly](const QJsonObject& raw) -> QJsonObject {
                        if (!summaryOnly) return raw;
                        QJsonObject out;
                        const QString at = raw.value("assistantText").toString();
                        out.insert("assistantText", at.size() > 300 ? (at.left(300) + "…") : at);
                        QJsonArray tcArr;
                        for (const auto& v : raw.value("toolCalls").toArray()) {
                            QJsonObject o = v.toObject();
                            const QString ra = o.value("rawArguments").toString();
                            if (ra.size() > 300) o["rawArguments"] = ra.left(300) + "…";
                            o.remove("args");
                            tcArr.append(o);
                        }
                        out.insert("toolCalls", tcArr);
                        QJsonArray trArr;
                        for (const auto& v : raw.value("toolResults").toArray()) {
                            QJsonObject o = v.toObject();
                            const QString c = o.value("content").toString();
                            if (c.size() > 300) o["content"] = c.left(300) + "…";
                            trArr.append(o);
                        }
                        out.insert("toolResults", trArr);
                        return out;
                    };

                    if (query.hasQueryItem("turnNo")) {
                        const int tno = query.queryItemValue("turnNo").toInt();
                        const auto tOpt = storage_->getContextTurn(tid, tno);
                        if (!tOpt) { respond(404, {{"ok", false}, {"error", QString("Turn #%1 not found").arg(tno)}}); return; }
                        respond(200, {{"ok", true}, {"threadId", tid}, {"summaryOnly", summaryOnly}, {"turn", QJsonObject{
                            {"turnNo", tOpt->turnNo}, {"folded", tOpt->folded}, {"foldNote", tOpt->foldNote},
                            {"rawChars", tOpt->rawChars}, {"createdAt", tOpt->createdAt},
                            {"payload", compactTurnPayload(tOpt->rawJson)}
                        }}});
                        return;
                    }

                    const auto turns = storage_->listContextTurns(tid);
                    const int total = static_cast<int>(turns.size());
                    int startIdx = 0;
                    int endIdx = total;
                    if (query.hasQueryItem("tail")) {
                        bool ok = false;
                        const int tailN = query.queryItemValue("tail").toInt(&ok);
                        if (ok && tailN > 0) startIdx = qMax(0, total - tailN);
                    } else {
                        if (query.hasQueryItem("offset")) {
                            bool ok = false;
                            const int off = query.queryItemValue("offset").toInt(&ok);
                            if (ok && off > 0) startIdx = qMin(total, off);
                        }
                        if (query.hasQueryItem("limit")) {
                            bool ok = false;
                            const int lim = query.queryItemValue("limit").toInt(&ok);
                            if (ok && lim > 0) endIdx = qMin(total, startIdx + lim);
                        }
                    }

                    QJsonArray arr;
                    for (int i = startIdx; i < endIdx; ++i) {
                        const auto& t = turns[static_cast<size_t>(i)];
                        arr.append(QJsonObject{
                            {"turnNo", t.turnNo}, {"folded", t.folded}, {"foldNote", t.foldNote},
                            {"rawChars", t.rawChars}, {"createdAt", t.createdAt},
                            {"payload", compactTurnPayload(t.rawJson)}
                        });
                    }
                    respond(200, {
                        {"ok", true}, {"threadId", tid},
                        {"totalTurns", total}, {"turnCount", arr.size()},
                        {"offset", startIdx}, {"summaryOnly", summaryOnly},
                        {"turns", arr}
                    });
                    return;
                }

                if (method == "GET" && sub == "context-state") {
                    const auto stOpt = storage_->getContextState(tid);
                    QString projId = activeProject_.id;
                    if (const auto thrOpt = storage_->getThread(tid)) projId = thrOpt->projectId;
                    QJsonArray mems;
                    for (const auto& m : storage_->listProjectMemories(projId)) {
                        mems.append(QJsonObject{
                            {"id", m.id}, {"category", m.category}, {"content", m.content},
                            {"pinned", m.pinned}, {"updatedAt", m.updatedAt}
                        });
                    }
                    QJsonObject stateObj;
                    if (stOpt.has_value()) {
                        stateObj = QJsonObject{
                            {"threadId", stOpt->threadId},
                            {"compactedThroughTurn", stOpt->compactedThroughTurn},
                            {"compactionCount", stOpt->compactionCount},
                            {"compactionSummary", stOpt->compactionSummary},
                            {"residualDiff", stOpt->residualDiff},
                            {"graphJson", stOpt->graphJson},
                            {"updatedAt", stOpt->updatedAt}
                        };
                    }
                    const auto hist = storage_->listThreadMessages(tid);
                    const QString report = DefaultAgentEngine::buildThreadContextReport(
                        storage_.get(), projId, tid, hist, contextWindowTokens_);
                    respond(200, {
                        {"ok", true}, {"threadId", tid}, {"projectId", projId},
                        {"hasState", stOpt.has_value()}, {"state", stateObj},
                        {"projectMemories", mems}, {"report", report}
                    });
                    return;
                }

                if (method == "POST" && sub == "compact") {
                    const auto provOpt = resolveEffectiveProvider();
                    if (!provOpt.has_value()) {
                        respond(400, {{"ok", false}, {"error", "No LLM provider configured"}});
                        return;
                    }
                    QString projId = activeProject_.id;
                    if (const auto thrOpt = storage_->getThread(tid)) projId = thrOpt->projectId;
                    DefaultAgentTurnConfig cfg;
                    cfg.provider = *provOpt;
                    cfg.modelOverride = aiConfig_.modelOverride;
                    cfg.workspacePath = resolveEffectiveWorkspace();
                    cfg.projectId = projId;
                    cfg.threadId = tid;
                    cfg.contextWindowTokens = contextWindowTokens_;
                    const auto hist = storage_->listThreadMessages(tid);
                    defaultAgent_->runManualCompaction(cfg, hist, [respond](ManualCompactionResult res) {
                        respond(res.ok ? 200 : 400, {
                            {"ok", res.ok}, {"error", res.error},
                            {"compactedThroughTurn", res.compactedThroughTurn},
                            {"tokensBefore", res.tokensBefore}, {"tokensAfter", res.tokensAfter},
                            {"summary", res.summary}, {"residualDiff", res.residualDiff}
                        });
                    });
                    return;
                }
            }
        }

        // 8. Project Experience Memories CRUD
        if (method == "POST" && path == "/api/memories") {
            const QString act = body.value("action").toString("list").trimmed().toLower();
            const QString pid = body.value("projectId").toString(activeProject_.id).trimmed();
            if (act == "list") {
                QJsonArray arr;
                for (const auto& m : storage_->listProjectMemories(pid, qBound(1, body.value("limit").toInt(50), 200))) {
                    arr.append(QJsonObject{
                        {"id", m.id}, {"projectId", m.projectId}, {"category", m.category},
                        {"content", m.content}, {"pinned", m.pinned}, {"updatedAt", m.updatedAt}
                    });
                }
                respond(200, {{"ok", true}, {"projectId", pid}, {"memories", arr}});
                return;
            }
            if (act == "save") {
                const QString content = body.value("content").toString().trimmed();
                if (content.isEmpty()) { respond(400, {{"ok", false}, {"error", "content is required"}}); return; }
                ProjectMemoryRecord rec;
                rec.id = body.value("id").toString().trimmed();
                rec.projectId = pid;
                rec.category = body.value("category").toString("pitfall").trimmed();
                rec.content = content;
                rec.sourceThreadId = activeThread_.id;
                rec.pinned = body.value("pinned").toBool(false);
                rec = storage_->saveProjectMemory(rec);
                respond(200, {{"ok", true}, {"memory", QJsonObject{
                    {"id", rec.id}, {"projectId", rec.projectId}, {"category", rec.category},
                    {"content", rec.content}, {"pinned", rec.pinned}
                }}});
                return;
            }
            if (act == "delete") {
                const QString id = body.value("id").toString().trimmed();
                if (id.isEmpty()) { respond(400, {{"ok", false}, {"error", "id is required"}}); return; }
                const bool ok = storage_->deleteProjectMemory(id);
                respond(ok ? 200 : 404, {{"ok", ok}, {"deletedId", id}});
                return;
            }
            if (act == "clear_project") {
                storage_->clearProjectMemories(pid);
                respond(200, {{"ok", true}, {"clearedProjectId", pid}});
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be list|save|delete|clear_project"}});
            return;
        }

        // 9. Workflows / Agents / Templates / Blueprints / Canvas Studio
        if (method == "GET" && path == "/api/workflows") {
            QJsonArray wfArr;
            const auto defBp = defaultAgentLoopBlueprint();
            wfArr.append(QJsonObject{
                {"id", defBp.id}, {"name", defBp.name}, {"description", defBp.description},
                {"isBuiltIn", true}, {"active", currentWorkflow_.id == defBp.id},
                {"nodeCount", static_cast<int>(defBp.graph.nodes.size())},
                {"wireCount", static_cast<int>(defBp.graph.wires.size())}
            });
            for (const auto& wf : storage_->listWorkflows()) {
                wfArr.append(QJsonObject{
                    {"id", wf.id}, {"name", wf.name}, {"description", wf.description},
                    {"isBuiltIn", false}, {"active", currentWorkflow_.id == wf.id},
                    {"nodeCount", static_cast<int>(wf.graph.nodes.size())},
                    {"wireCount", static_cast<int>(wf.graph.wires.size())},
                    {"updatedAt", wf.updatedAt}
                });
            }
            QJsonArray tplArr;
            for (const auto& t : starterTemplates()) {
                tplArr.append(QJsonObject{
                    {"id", t.id}, {"name", t.name}, {"description", t.description},
                    {"nodeCount", static_cast<int>(t.graph.nodes.size())}
                });
            }
            QJsonArray bpArr;
            for (const auto& bp : storage_->listBlueprints()) {
                bpArr.append(QJsonObject{
                    {"id", bp.id}, {"name", bp.name}, {"description", bp.description},
                    {"nodeType", nodeTypeToString(bp.nodeType)}
                });
            }
            respond(200, {
                {"ok", true}, {"activeWorkflowId", currentWorkflow_.id},
                {"workflows", wfArr}, {"templates", tplArr}, {"blueprints", bpArr}
            });
            return;
        }

        if (method == "GET" && path == "/api/workflow") {
            const QString reqId = query.queryItemValue("id").trimmed();
            WorkflowRecord rec = currentWorkflow_;
            if (reqId.isEmpty() || reqId == currentWorkflow_.id) {
                rec.graph = workbench_->canvas()->exportGraph();
            } else if (reqId == "builtin_default_agent") {
                rec = defaultAgentLoopBlueprint();
            } else if (const auto wfOpt = storage_->getWorkflow(reqId)) {
                rec = *wfOpt;
            } else {
                respond(404, {{"ok", false}, {"error", QString("Workflow not found: %1").arg(reqId)}});
                return;
            }
            respond(200, {
                {"ok", true}, {"selectedNodeId", selectedNodeId_},
                {"workflow", QJsonObject{
                    {"id", rec.id}, {"name", rec.name}, {"description", rec.description},
                    {"graph", rec.graph.toJson()}
                }}
            });
            return;
        }

        if (method == "POST" && path == "/api/workflows") {
            const QString act = body.value("action").toString().trimmed().toLower();
            if (act == "load") {
                const QString id = body.value("id").toString().trimmed();
                if (id.isEmpty() || id == "builtin_default_agent") {
                    loadDefaultAgentCanvas();
                } else if (storage_->getWorkflow(id).has_value()) {
                    loadWorkflow(id);
                } else {
                    respond(404, {{"ok", false}, {"error", QString("Workflow not found: %1").arg(id)}});
                    return;
                }
                if (body.value("openCanvas").toBool(false)) setCanvasOpen(true);
                respond(200, {{"ok", true}, {"workflowId", currentWorkflow_.id}, {"workflowName", currentWorkflow_.name}});
                return;
            }
            if (act == "create") {
                WorkflowRecord rec;
                const QString tplId = body.value("templateId").toString().trimmed();
                if (!tplId.isEmpty()) {
                    for (const auto& t : starterTemplates()) {
                        if (t.id == tplId) { rec = t; break; }
                    }
                }
                rec.id = generateId("wf");
                const QString rawName = body.value("name").toString(rec.name.isEmpty() ? QString("未命名智能体") : rec.name).trimmed();
                rec.name = uniqueAgentName(rawName);
                if (body.contains("description")) rec.description = body.value("description").toString();
                if (body.contains("graph") && body.value("graph").isObject()) {
                    rec.graph = WorkflowGraph::fromJson(body.value("graph").toObject());
                } else if (rec.graph.nodes.empty()) {
                    const auto tpls = starterTemplates();
                    for (const auto& t : tpls) {
                        if (t.id == "tpl_blank") { rec.graph = t.graph; break; }
                    }
                }
                rec = storage_->saveWorkflow(rec);
                if (body.value("bindToActiveThread").toBool(false)) {
                    activeThread_.workflowId = rec.id;
                    storage_->saveThread(activeThread_);
                }
                loadWorkflow(rec.id);
                if (body.value("openCanvas").toBool(false)) setCanvasOpen(true);
                respond(200, {{"ok", true}, {"workflowId", rec.id}, {"workflowName", rec.name}, {"nodeCount", static_cast<int>(rec.graph.nodes.size())}});
                return;
            }
            if (act == "save") {
                saveCurrentWorkflow(true);
                respond(200, {{"ok", true}, {"workflowId", currentWorkflow_.id}, {"workflowName", currentWorkflow_.name}});
                return;
            }
            if (act == "rename") {
                const QString id = body.value("id").toString(currentWorkflow_.id).trimmed();
                const QString name = body.value("name").toString().trimmed();
                if (name.isEmpty()) { respond(400, {{"ok", false}, {"error", "name is required"}}); return; }
                if (id == currentWorkflow_.id) {
                    currentWorkflow_.name = name;
                    saveCurrentWorkflow(true);
                    respond(200, {{"ok", true}, {"workflowId", currentWorkflow_.id}, {"workflowName", currentWorkflow_.name}});
                    return;
                }
                auto opt = storage_->getWorkflow(id);
                if (!opt) { respond(404, {{"ok", false}, {"error", "Workflow not found"}}); return; }
                opt->name = name;
                const auto saved = storage_->saveWorkflow(*opt);
                respond(200, {{"ok", true}, {"workflowId", saved.id}, {"workflowName", saved.name}});
                return;
            }
            if (act == "duplicate") {
                const QString id = body.value("id").toString(currentWorkflow_.id).trimmed();
                WorkflowRecord src = (id == "builtin_default_agent") ? defaultAgentLoopBlueprint()
                                   : (id == currentWorkflow_.id ? currentWorkflow_ : WorkflowRecord{});
                if (src.id.isEmpty()) {
                    auto opt = storage_->getWorkflow(id);
                    if (!opt) { respond(404, {{"ok", false}, {"error", "Workflow not found"}}); return; }
                    src = *opt;
                }
                src.id = generateId("wf");
                src.name = uniqueAgentName(body.value("name").toString(src.name + " 副本"));
                const auto saved = storage_->saveWorkflow(src);
                respond(200, {{"ok", true}, {"workflowId", saved.id}, {"workflowName", saved.name}});
                return;
            }
            if (act == "delete") {
                const QString id = body.value("id").toString().trimmed();
                if (id.isEmpty() || id == "builtin_default_agent") {
                    respond(400, {{"ok", false}, {"error", "Cannot delete built-in default agent"}});
                    return;
                }
                const bool ok = storage_->deleteWorkflow(id);
                if (activeThread_.workflowId == id) {
                    activeThread_.workflowId.clear();
                    storage_->saveThread(activeThread_);
                }
                if (currentWorkflow_.id == id) loadDefaultAgentCanvas();
                syncSummaries();
                respond(ok ? 200 : 404, {{"ok", ok}, {"deletedId", id}});
                return;
            }
            if (act == "auto_layout") {
                pushUndoSnapshot();
                WorkflowGraph g = workbench_->canvas()->exportGraph();
                AiArchitect::autoLayoutGraph(g);
                workbench_->canvas()->loadGraph(g);
                dirty_ = true;
                respond(200, {{"ok", true}, {"nodeCount", static_cast<int>(g.nodes.size())}});
                return;
            }
            if (act == "undo") {
                performUndo();
                respond(200, {{"ok", true}, {"undoDepth", static_cast<int>(undoStack_.size())}});
                return;
            }
            if (act == "redo") {
                performRedo();
                respond(200, {{"ok", true}, {"redoDepth", static_cast<int>(redoStack_.size())}});
                return;
            }
            if (act == "export_plugin") {
                const QString id = body.value("id").toString(currentWorkflow_.id).trimmed();
                WorkflowRecord rec = currentWorkflow_;
                if (id == currentWorkflow_.id) rec.graph = workbench_->canvas()->exportGraph();
                else if (id == "builtin_default_agent") rec = defaultAgentLoopBlueprint();
                else if (auto opt = storage_->getWorkflow(id)) rec = *opt;
                else { respond(404, {{"ok", false}, {"error", "Workflow not found"}}); return; }

                const QString targetDir = body.value("targetDir").toString().trimmed().isEmpty()
                                              ? QDir(dataDir_).filePath("exports/" + rec.id)
                                              : QDir::cleanPath(body.value("targetDir").toString().trimmed());
                QString err;
                const QStringList files = exportPluginToDirectory(rec, targetDir, &err);
                if (!err.isEmpty()) { respond(500, {{"ok", false}, {"error", err}}); return; }
                respond(200, {{"ok", true}, {"targetDir", targetDir}, {"files", QJsonArray::fromStringList(files)}});
                return;
            }
            respond(400, {{"ok", false}, {"error", "Unknown workflow action"}});
            return;
        }

        if (method == "POST" && path == "/api/workflow/apply") {
            const GraphPatch patch = GraphPatch::fromJson(body, workbench_->canvas()->exportGraph());
            if (!patch.hasGraphChanges() && patch.workflowName.trimmed().isEmpty()) {
                respond(400, {{"ok", false}, {"error", "Empty patch (provide graph, upsertNodes, upsertWires, removeNodeIds, removeWireIds, or workflowName)"}});
                return;
            }
            setCanvasOpen(true);
            applyPatchToCanvas(patch, true, selectedNodeId_);
            const QString msg = patch.summary.isEmpty() ? QString("外部助手已更新工作流画布") : (QString("外部桥接：") + patch.summary);
            threadPane_->appendSystemNotice(msg, "Ctrl+Z 可撤销。", true);
            respond(200, {{"ok", true}, {"workflowName", currentWorkflow_.name}, {"nodeCount", workbench_->canvas()->nodeCount()}, {"wireCount", workbench_->canvas()->wireCount()}});
            return;
        }

        // 10. Static Audit & Auto-Fix
        if (method == "GET" && path == "/api/audit") {
            QJsonObject out = AiArchitect::runStaticAudit(workbench_->canvas()->exportGraph()).toJson();
            out.insert("ok", true);
            respond(200, out);
            return;
        }
        if (method == "POST" && path == "/api/audit/autofix") {
            const WorkflowGraph beforeG = workbench_->canvas()->exportGraph();
            const StaticAuditReport beforeRep = AiArchitect::runStaticAudit(beforeG);
            const GraphPatch fix = AiArchitect::buildStaticAutoFixPatch(beforeG);
            bool applied = false;
            if (fix.hasGraphChanges()) {
                setCanvasOpen(true);
                applyPatchToCanvas(fix, true, selectedNodeId_);
                applied = true;
            }
            const StaticAuditReport afterRep = AiArchitect::runStaticAudit(workbench_->canvas()->exportGraph());
            respond(200, {
                {"ok", true}, {"applied", applied},
                {"scoreBefore", beforeRep.score}, {"scoreAfter", afterRep.score},
                {"issuesRemaining", static_cast<int>(afterRep.issues.size())},
                {"audit", afterRep.toJson()}
            });
            return;
        }

        // 11. Workflow Runs
        if (method == "GET" && (path == "/api/runs/latest" || path == "/api/runs")) {
            if (path == "/api/runs" && !query.hasQueryItem("id")) {
                const QString wfId = query.queryItemValue("workflowId").trimmed();
                bool limOk = false;
                const int parsedLim = query.queryItemValue("limit").toInt(&limOk);
                const int limit = limOk ? qBound(1, parsedLim, 100) : 20;
                QJsonArray arr;
                for (const auto& r : storage_->listRuns(wfId, limit)) {
                    arr.append(QJsonObject{
                        {"id", r.id}, {"workflowId", r.workflowId}, {"workflowName", r.workflowName},
                        {"mode", r.mode}, {"status", r.status}, {"totalSteps", r.totalSteps},
                        {"tokensIn", r.tokensIn}, {"tokensOut", r.tokensOut},
                        {"startedAt", r.startedAt}, {"finishedAt", r.finishedAt}, {"error", r.error}
                    });
                }
                respond(200, {{"ok", true}, {"runs", arr}});
                return;
            }
            const auto runOpt = query.hasQueryItem("id")
                                    ? storage_->getRun(query.queryItemValue("id").trimmed())
                                    : getLatestWorkflowRun();
            if (!runOpt) { respond(200, {{"ok", true}, {"hasRun", false}}); return; }
            QJsonArray arr;
            for (const auto& s : runOpt->steps) {
                arr.append(QJsonObject{
                    {"stepIndex", s.stepIndex}, {"nodeId", s.nodeId}, {"nodeLabel", s.nodeLabel},
                    {"iteration", s.iteration}, {"status", s.status}, {"routedPort", s.routedPort},
                    {"firewallLog", QJsonArray::fromStringList(s.firewallLog)},
                    {"rawOutput", s.rawOutput}, {"durationMs", s.durationMs}
                });
            }
            respond(200, {
                {"ok", true}, {"hasRun", true},
                {"run", QJsonObject{
                    {"id", runOpt->id}, {"workflowId", runOpt->workflowId}, {"workflowName", runOpt->workflowName},
                    {"mode", runOpt->mode}, {"status", runOpt->status}, {"error", runOpt->error},
                    {"finalOutput", runOpt->finalOutput}, {"steps", arr}
                }}
            });
            return;
        }

        if (method == "POST" && path == "/api/workflow/run") {
            if (engine_->isRunning() || defaultAgent_->isRunning()) {
                respond(409, {{"ok", false}, {"error", "An agent or workflow is already running"}});
                return;
            }
            const QString wfId = body.value("workflowId").toString().trimmed();
            if (wfId == "builtin_default_agent") {
                activeThread_.workflowId.clear();
                storage_->saveThread(activeThread_);
                loadDefaultAgentCanvas();
            } else if (!wfId.isEmpty() && wfId != currentWorkflow_.id) {
                if (storage_->getWorkflow(wfId).has_value()) {
                    loadWorkflow(wfId);
                    activeThread_.workflowId = wfId;
                    storage_->saveThread(activeThread_);
                }
            }
            const QString mode = body.value("mode").toString().trimmed().toLower();
            if (!mode.isEmpty()) {
                activeThread_.runMode = (mode == "live") ? QString("local") : mode;
                storage_->saveThread(activeThread_);
            }
            const QString inp = body.value("input").toString("外部触发执行任务");
            if (activeThread_.workflowId == "builtin_default_agent") {
                activeThread_.workflowId.clear();
                storage_->saveThread(activeThread_);
            } else if (activeThread_.workflowId.isEmpty() && !currentWorkflow_.id.isEmpty() && currentWorkflow_.id != "builtin_default_agent") {
                activeThread_.workflowId = currentWorkflow_.id;
                storage_->saveThread(activeThread_);
            }
            const bool isDefaultAgent = activeThread_.workflowId.isEmpty();
            syncSummaries();
            setAgentStoreOpen(false);
            setToolLibraryOpen(false);
            if (!isDefaultAgent) setCanvasOpen(true);
            threadPane_->appendUserMessage(inp);
            handleUserTask(inp, {});
            respond(200, {
                {"ok", true}, {"status", "started"},
                {"engine", isDefaultAgent ? "default_agent" : "workflow"},
                {"workflowId", isDefaultAgent ? QString("builtin_default_agent") : currentWorkflow_.id},
                {"mode", activeThread_.runMode}
            });
            return;
        }

        // 12. Standalone Tool Library (list, policy, custom tool CRUD, direct async test execution, export/import)
        if (method == "GET" && path == "/api/tools") {
            const QString ws = resolveEffectiveWorkspace();
            const bool includeMcpTools = (query.queryItemValue("includeMcpTools") == "1" || query.queryItemValue("includeMcpTools") == "true");
            const auto sum = ToolLibrary::summarize(storage_.get(), ws, dataDir_);
            const auto items = ToolLibrary::listAllItems(storage_.get(), ws, dataDir_);
            QJsonArray arr;
            for (const auto& it : items) {
                if (it.sourceKind == "mcp_tool" && !includeMcpTools) continue;
                QJsonObject o{
                    {"id", it.id}, {"name", it.name}, {"titleZh", it.titleZh},
                    {"description", it.description}, {"sourceKind", it.sourceKind},
                    {"category", it.category}, {"tags", QJsonArray::fromStringList(it.tags)},
                    {"safetyLevel", it.safetyLevel}, {"enabled", it.enabled},
                    {"alwaysLoaded", it.alwaysLoaded}, {"approvalOverride", it.approvalOverride},
                    {"callCount", it.callCount}, {"lastUsedAt", it.lastUsedAt},
                    {"detailTarget", it.detailPathOrTarget}
                };
                if (it.schema.has_value()) o.insert("parametersSchema", it.schema->parametersSchema);
                arr.append(o);
            }
            respond(200, {
                {"ok", true},
                {"summary", QJsonObject{
                    {"totalBuiltin", sum.totalBuiltin}, {"totalCustom", sum.totalCustom},
                    {"totalMcp", sum.totalMcp}, {"totalMcpTools", sum.totalMcpTools},
                    {"totalSkills", sum.totalSkills},
                    {"enabledExecutable", sum.enabledExecutable},
                    {"onDemandExecutable", sum.onDemandExecutable},
                    {"alwaysLoadedExecutable", sum.alwaysLoadedExecutable}
                }},
                {"tools", arr}
            });
            return;
        }

        if (method == "POST" && path == "/api/tools") {
            const QString act = body.value("action").toString().trimmed().toLower();
            if (act == "set_policy") {
                const QString name = body.value("name").toString().trimmed();
                if (name.isEmpty()) { respond(400, {{"ok", false}, {"error", "name is required"}}); return; }
                if (ToolLibrary::isBuiltInToolName(name)) {
                    auto policies = ToolLibrary::loadBuiltInPolicies(storage_.get());
                    ToolPolicyRecord pol = policies.value(name);
                    if (body.contains("enabled")) pol.enabled = body.value("enabled").toBool(pol.enabled);
                    if (body.contains("alwaysLoaded")) pol.alwaysLoaded = body.value("alwaysLoaded").toBool(pol.alwaysLoaded);
                    if (body.contains("approvalOverride")) pol.approvalOverride = body.value("approvalOverride").toString(pol.approvalOverride);
                    ToolLibrary::setBuiltInPolicy(storage_.get(), name, pol);
                    reloadDisabledToolsFromLibrary();
                    if (toolLibrary_) toolLibrary_->refreshLibrary();
                    respond(200, {{"ok", true}, {"name", name}, {"enabled", pol.enabled}, {"alwaysLoaded", pol.alwaysLoaded}, {"approvalOverride", pol.approvalOverride}});
                    return;
                }
                if (auto ctOpt = storage_->getCustomToolByName(name)) {
                    if (body.contains("enabled")) ctOpt->enabled = body.value("enabled").toBool(ctOpt->enabled);
                    if (body.contains("alwaysLoaded")) ctOpt->alwaysLoaded = body.value("alwaysLoaded").toBool(ctOpt->alwaysLoaded);
                    if (body.contains("approvalOverride")) ctOpt->approvalOverride = body.value("approvalOverride").toString(ctOpt->approvalOverride);
                    storage_->saveCustomTool(*ctOpt);
                    reloadDisabledToolsFromLibrary();
                    if (toolLibrary_) toolLibrary_->refreshLibrary();
                    respond(200, {{"ok", true}, {"name", ctOpt->name}, {"enabled", ctOpt->enabled}, {"alwaysLoaded", ctOpt->alwaysLoaded}, {"approvalOverride", ctOpt->approvalOverride}});
                    return;
                }
                respond(404, {{"ok", false}, {"error", QString("Tool not found: %1").arg(name)}});
                return;
            }
            if (act == "save_custom") {
                CustomToolRecord rec;
                const QString existingId = body.value("id").toString().trimmed();
                if (!existingId.isEmpty()) {
                    if (auto ex = storage_->getCustomTool(existingId)) rec = *ex;
                }
                rec.name = body.value("name").toString(rec.name).trimmed();
                QString nameErr;
                if (!ToolLibrary::isValidCustomToolName(rec.name, &nameErr)) {
                    respond(400, {{"ok", false}, {"error", nameErr}});
                    return;
                }
                rec.titleZh = body.value("titleZh").toString(rec.titleZh.isEmpty() ? rec.name : rec.titleZh);
                rec.description = body.value("description").toString(rec.description);
                rec.category = body.value("category").toString(rec.category.isEmpty() ? QString("custom") : rec.category);
                if (body.contains("tags") && body.value("tags").isArray()) {
                    rec.tags.clear();
                    for (const auto& tv : body.value("tags").toArray()) rec.tags << tv.toString();
                }
                rec.kind = body.value("kind").toString(rec.kind.isEmpty() ? QString("shell") : rec.kind);
                rec.commandTemplate = body.value("commandTemplate").toString(rec.commandTemplate);
                rec.httpMethod = body.value("httpMethod").toString(rec.httpMethod.isEmpty() ? QString("GET") : rec.httpMethod);
                rec.httpUrlTemplate = body.value("httpUrlTemplate").toString(rec.httpUrlTemplate);
                rec.httpHeadersJson = body.value("httpHeadersJson").toString(rec.httpHeadersJson);
                rec.httpBodyTemplate = body.value("httpBodyTemplate").toString(rec.httpBodyTemplate);
                if (body.contains("paramsSchema")) {
                    rec.paramsSchemaJson = body.value("paramsSchema").isString()
                                               ? body.value("paramsSchema").toString()
                                               : QString::fromUtf8(QJsonDocument(body.value("paramsSchema").toObject()).toJson(QJsonDocument::Compact));
                }
                rec.safetyLevel = body.value("safetyLevel").toString(rec.safetyLevel.isEmpty() ? QString("readonly") : rec.safetyLevel);
                rec.timeoutMs = body.value("timeoutMs").toInt(rec.timeoutMs > 0 ? rec.timeoutMs : 30000);
                rec.enabled = body.value("enabled").toBool(rec.enabled);
                rec.alwaysLoaded = body.value("alwaysLoaded").toBool(false);
                rec.approvalOverride = body.value("approvalOverride").toString(rec.approvalOverride.isEmpty() ? QString("inherit") : rec.approvalOverride);
                rec = storage_->saveCustomTool(rec);
                reloadDisabledToolsFromLibrary();
                if (toolLibrary_) toolLibrary_->refreshLibrary();
                respond(200, {{"ok", true}, {"id", rec.id}, {"name", rec.name}});
                return;
            }
            if (act == "delete_custom") {
                QString id = body.value("id").toString().trimmed();
                if (id.isEmpty() && body.contains("name")) {
                    if (auto ct = storage_->getCustomToolByName(body.value("name").toString().trimmed())) id = ct->id;
                }
                const bool ok = !id.isEmpty() && storage_->deleteCustomTool(id);
                if (ok && toolLibrary_) toolLibrary_->refreshLibrary();
                respond(ok ? 200 : 404, {{"ok", ok}, {"deletedId", id}});
                return;
            }
            if (act == "export_custom") {
                const QByteArray bytes = ToolLibrary::exportCustomToolsJson(storage_.get());
                respond(200, {{"ok", true}, {"export", QJsonDocument::fromJson(bytes).object()}});
                return;
            }
            if (act == "import_custom") {
                const QByteArray payload = body.value("json").isString()
                                               ? body.value("json").toString().toUtf8()
                                               : QJsonDocument(body.value("json").toObject()).toJson(QJsonDocument::Compact);
                QString err;
                const int cnt = ToolLibrary::importCustomToolsJson(storage_.get(), payload, &err);
                if (!err.isEmpty()) { respond(400, {{"ok", false}, {"error", err}}); return; }
                reloadDisabledToolsFromLibrary();
                if (toolLibrary_) toolLibrary_->refreshLibrary();
                respond(200, {{"ok", true}, {"importedCount", cnt}});
                return;
            }
            if (act == "test_tool") {
                const QString name = body.value("name").toString().trimmed();
                const QJsonObject args = body.value("args").toObject();
                const QString env = body.value("executionEnv").toString(
                    (activeThread_.runMode == "local" || activeThread_.runMode == "live") ? "local" : "sandbox");
                if (name.isEmpty()) { respond(400, {{"ok", false}, {"error", "name is required"}}); return; }
                const QString ws = resolveEffectiveWorkspace();
                if (name == "search_tools") {
                    const auto sr = ToolLibrary::searchForAgent(storage_.get(), ws, dataDir_,
                                                                args.value("query").toString(),
                                                                args.value("category").toString("all"),
                                                                args.value("list_all").toBool(false));
                    respond(200, {{"ok", true}, {"output", sr.formattedOutput}, {"matchedCount", static_cast<int>(sr.matchedItems.size())}});
                    return;
                }
                const auto resolved = ToolLibrary::resolveExecutableTool(storage_.get(), name, disabledTools_, false);
                if (!resolved.has_value()) {
                    respond(404, {{"ok", false}, {"error", QString("Tool '%1' is disabled or not found").arg(name)}});
                    return;
                }
                ToolCallRequest tc{generateId("mcp_tc"), name, args, QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact))};
                ToolSafetyAssessment safety;
                if (resolved->mcpTool.has_value()) {
                    safety = CodexToolRunner::assessMcpToolSafety(*resolved->mcpTool, resolved->approvalOverride, tc, toolApprovalPolicy_, env);
                } else if (resolved->customRecord.has_value()) {
                    safety = CodexToolRunner::assessCustomToolSafety(*resolved->customRecord, tc, toolApprovalPolicy_, env);
                } else {
                    safety = CodexToolRunner::assessSafety(tc, ws, toolApprovalPolicy_, env,
                                                           {QDir(dataDir_).filePath("skills"), QDir(dataDir_).filePath("extensions")});
                }
                if (safety.decision == ApprovalDecision::Deny || safety.level == ToolSafetyLevel::HighRisk) {
                    respond(403, {
                        {"ok", false},
                        {"error", QString("Blocked direct MCP tool execution (%1): %2").arg(safety.level == ToolSafetyLevel::HighRisk ? "L2 HighRisk requires interactive approval in desktop UI" : "Denied by policy", safety.reason)}
                    });
                    return;
                }
                auto onDone = [respond](ToolExecResult r) {
                    respond(r.ok ? 200 : 400, {
                        {"ok", r.ok}, {"output", r.output}, {"error", r.error},
                        {"durationMs", r.durationMs}, {"savedImagePath", r.savedImagePath},
                        {"imageCount", r.imageDataUrls.size()}
                    });
                };
                if (resolved->mcpTool.has_value()) {
                    McpClientManager::instance().callTool(
                        storage_.get(), resolved->mcpTool->serverId, resolved->mcpTool->toolName,
                        args, ws, dataDir_, onDone, 90000);
                } else if (resolved->customRecord.has_value()) {
                    bridgeToolRunner_->executeCustomTool(*resolved->customRecord, args, ws, onDone, env);
                } else {
                    bridgeToolRunner_->execute(tc, ws, onDone, env);
                }
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be set_policy|save_custom|delete_custom|test_tool|export_custom|import_custom"}});
            return;
        }

        // 13. External MCP Server Connections & Skill/Extension Installer
        if (method == "POST" && path == "/api/mcp-servers") {
            const QString act = body.value("action").toString("list").trimmed().toLower();
            auto servers = McpClientManager::loadServers(storage_.get());
            if (act == "list") {
                QJsonArray arr;
                for (const auto& s : servers) {
                    const auto cached = McpClientManager::loadCachedTools(storage_.get(), s.id);
                    const auto rt = McpClientManager::instance().runtimeState(s.id);
                    arr.append(QJsonObject{
                        {"id", s.id}, {"name", s.name}, {"transport", s.transport},
                        {"commandOrUrl", s.commandOrUrl}, {"args", s.args}, {"cwd", s.cwd},
                        {"hasEnv", !s.envJson.trimmed().isEmpty()},
                        {"hasHeaders", !s.headersJson.trimmed().isEmpty()},
                        {"sourceUrl", s.sourceUrl}, {"approvalOverride", s.approvalOverride},
                        {"enabled", s.enabled},
                        {"cachedToolCount", static_cast<int>(cached.size())},
                        {"runtimeStatus", rt.status}, {"lastError", rt.lastError}
                    });
                }
                respond(200, {{"ok", true}, {"servers", arr}});
                return;
            }
            if (act == "list_tools") {
                const QString idOrName = body.value("id").toString(body.value("name").toString()).trimmed();
                const QString kw = body.value("query").toString().trimmed().toLower();
                QString targetId = idOrName;
                for (const auto& s : servers) {
                    if (s.id == idOrName || s.name.compare(idOrName, Qt::CaseInsensitive) == 0) {
                        targetId = s.id;
                        break;
                    }
                }
                const auto cached = McpClientManager::loadCachedTools(storage_.get(), targetId);
                QJsonArray arr;
                for (const auto& t : cached) {
                    if (!kw.isEmpty() && !(t.toolName + " " + t.description + " " + t.qualifiedName).toLower().contains(kw)) continue;
                    arr.append(QJsonObject{
                        {"serverId", t.serverId}, {"serverName", t.serverName},
                        {"toolName", t.toolName}, {"qualifiedName", t.qualifiedName},
                        {"description", t.description}, {"safetyLevel", t.safetyLevel},
                        {"inputSchema", t.inputSchema}
                    });
                }
                respond(200, {{"ok", true}, {"count", arr.size()}, {"tools", arr}});
                return;
            }
            if (act == "save") {
                McpServerConfig cfg;
                cfg.id = body.value("id").toString().trimmed();
                if (cfg.id.isEmpty()) cfg.id = generateId("mcp");
                cfg.name = body.value("name").toString().trimmed();
                cfg.transport = body.value("transport").toString("stdio").trimmed().toLower();
                cfg.commandOrUrl = body.value("commandOrUrl").toString().trimmed();
                cfg.args = body.value("args").toString().trimmed();
                cfg.argsList = McpClientManager::splitShellArgs(cfg.args);
                cfg.cwd = body.value("cwd").toString().trimmed();
                cfg.envJson = body.value("envJson").toString().trimmed();
                cfg.headersJson = body.value("headersJson").toString().trimmed();
                cfg.approvalOverride = body.value("approvalOverride").toString("inherit").trimmed().toLower();
                cfg.enabled = body.value("enabled").toBool(true);
                if (cfg.name.isEmpty() || cfg.commandOrUrl.isEmpty()) {
                    respond(400, {{"ok", false}, {"error", "name and commandOrUrl are required"}});
                    return;
                }
                bool updated = false;
                for (auto& ex : servers) {
                    if (ex.id == cfg.id) {
                        if (!body.contains("envJson")) cfg.envJson = ex.envJson;
                        if (!body.contains("headersJson")) cfg.headersJson = ex.headersJson;
                        if (!body.contains("sourceUrl")) cfg.sourceUrl = ex.sourceUrl;
                        ex = cfg;
                        updated = true;
                        break;
                    }
                }
                if (!updated) servers.push_back(cfg);
                McpClientManager::saveServers(storage_.get(), servers);
                if (toolLibrary_) toolLibrary_->refreshLibrary();
                respond(200, {{"ok", true}, {"id", cfg.id}, {"name", cfg.name}});
                return;
            }
            if (act == "toggle") {
                const QString id = body.value("id").toString().trimmed();
                bool found = false;
                bool nextEnabled = true;
                for (auto& ex : servers) {
                    if (ex.id == id) {
                        nextEnabled = body.value("enabled").toBool(!ex.enabled);
                        ex.enabled = nextEnabled;
                        found = true;
                        break;
                    }
                }
                if (!found) { respond(404, {{"ok", false}, {"error", "MCP server not found"}}); return; }
                if (!nextEnabled) McpClientManager::instance().disconnectServer(id);
                McpClientManager::saveServers(storage_.get(), servers);
                if (toolLibrary_) toolLibrary_->refreshLibrary();
                respond(200, {{"ok", true}, {"id", id}, {"enabled", nextEnabled}});
                return;
            }
            if (act == "delete") {
                const QString id = body.value("id").toString().trimmed();
                const size_t before = servers.size();
                McpClientManager::instance().disconnectServer(id);
                McpClientManager::removeCachedToolsForServer(storage_.get(), id);
                servers.erase(std::remove_if(servers.begin(), servers.end(), [&](const McpServerConfig& s) { return s.id == id; }), servers.end());
                McpClientManager::saveServers(storage_.get(), servers);
                if (toolLibrary_) toolLibrary_->refreshLibrary();
                respond(servers.size() < before ? 200 : 404, {{"ok", servers.size() < before}, {"deletedId", id}});
                return;
            }
            if (act == "sync_tools") {
                const QString idOrName = body.value("id").toString(body.value("name").toString()).trimmed();
                std::optional<McpServerConfig> target;
                for (const auto& s : servers) {
                    if (s.id == idOrName || s.name.compare(idOrName, Qt::CaseInsensitive) == 0) { target = s; break; }
                }
                if (!target.has_value()) { respond(404, {{"ok", false}, {"error", "MCP server not found"}}); return; }
                McpClientManager::instance().syncServerTools(storage_.get(), *target, [this, respond](McpSyncResult r) {
                    if (toolLibrary_) toolLibrary_->refreshLibrary();
                    respond(r.ok ? 200 : 500, {
                        {"ok", r.ok}, {"serverId", r.serverId}, {"serverName", r.serverName},
                        {"serverVersion", r.serverVersion}, {"toolCount", r.toolCount}, {"error", r.error}
                    });
                });
                return;
            }
            if (act == "install_json" || act == "install_local") {
                const bool doSync = body.value("syncTools").toBool(true);
                ExtensionInspectionResult insp;
                if (act == "install_json") {
                    const QJsonValue jv = body.value("json");
                    const QString raw = jv.isString()
                                            ? jv.toString()
                                            : QString::fromUtf8(QJsonDocument(jv.toObject()).toJson(QJsonDocument::Compact));
                    insp = ExtensionInstaller::parseMcpJsonText(raw, {}, "json");
                } else {
                    const QString p = body.value("path").toString().trimmed();
                    if (QFileInfo(p).isFile() && p.endsWith(".md", Qt::CaseInsensitive)) {
                        insp.ok = true;
                        insp.sourceLabel = p;
                        insp.localDir = QFileInfo(p).absolutePath();
                        insp.skills.push_back(ExtensionInstaller::parseSkillEntry(p, "待安装"));
                    } else if (QFileInfo(p).isFile() && p.endsWith(".json", Qt::CaseInsensitive)) {
                        QFile f(p);
                        if (f.open(QIODevice::ReadOnly)) {
                            insp = ExtensionInstaller::parseMcpJsonText(QString::fromUtf8(f.readAll()), QFileInfo(p).absolutePath(), p);
                        }
                    } else {
                        insp = ExtensionInstaller::inspectLocalDirectory(p, p);
                    }
                }
                if (!insp.ok) { respond(400, {{"ok", false}, {"error", insp.error}}); return; }
                const auto sum = ExtensionInstaller::installSelected(storage_.get(), dataDir_, insp.mcpServers, insp.skills, insp.sourceLabel);
                if (toolLibrary_) toolLibrary_->refreshLibrary();
                if (!sum.ok || !doSync || sum.installedMcpIds.isEmpty()) {
                    respond(sum.ok ? 200 : 400, {
                        {"ok", sum.ok}, {"error", sum.error},
                        {"installedMcpCount", sum.installedMcpCount},
                        {"installedSkillCount", sum.installedSkillCount},
                        {"installedMcpIds", QJsonArray::fromStringList(sum.installedMcpIds)},
                        {"installedMcpNames", QJsonArray::fromStringList(sum.installedMcpNames)},
                        {"installedSkillNames", QJsonArray::fromStringList(sum.installedSkillNames)},
                        {"warnings", QJsonArray::fromStringList(insp.warnings)}
                    });
                    return;
                }
                // Sync first installed MCP server (or all sequentially/in-parallel) and return full telemetry
                auto rem = std::make_shared<int>(sum.installedMcpIds.size());
                auto syncResults = std::make_shared<QJsonArray>();
                const auto latestServers = McpClientManager::loadServers(storage_.get());
                for (const QString& sid : sum.installedMcpIds) {
                    std::optional<McpServerConfig> cOpt;
                    for (const auto& s : latestServers) if (s.id == sid) { cOpt = s; break; }
                    if (!cOpt.has_value()) { --(*rem); continue; }
                    McpClientManager::instance().syncServerTools(storage_.get(), *cOpt, [this, respond, rem, syncResults, sum, insp](McpSyncResult r) {
                        syncResults->append(QJsonObject{
                            {"serverId", r.serverId}, {"serverName", r.serverName},
                            {"ok", r.ok}, {"toolCount", r.toolCount}, {"error", r.error}
                        });
                        --(*rem);
                        if (*rem <= 0) {
                            if (toolLibrary_) toolLibrary_->refreshLibrary();
                            respond(200, {
                                {"ok", true},
                                {"installedMcpCount", sum.installedMcpCount},
                                {"installedSkillCount", sum.installedSkillCount},
                                {"installedMcpIds", QJsonArray::fromStringList(sum.installedMcpIds)},
                                {"installedSkillNames", QJsonArray::fromStringList(sum.installedSkillNames)},
                                {"syncResults", *syncResults},
                                {"warnings", QJsonArray::fromStringList(insp.warnings)}
                            });
                        }
                    });
                }
                return;
            }
            if (act == "install_github") {
                const QString repo = body.value("repo").toString().trimmed();
                const bool doSync = body.value("syncTools").toBool(true);
                if (repo.isEmpty()) { respond(400, {{"ok", false}, {"error", "repo is required"}}); return; }
                ExtensionInstaller::fetchGitHubAndInspectAsync(storage_.get(), dataDir_, repo, this, [this, respond, doSync](ExtensionInspectionResult insp) {
                    if (!insp.ok) { respond(400, {{"ok", false}, {"error", insp.error}}); return; }
                    const auto sum = ExtensionInstaller::installSelected(storage_.get(), dataDir_, insp.mcpServers, insp.skills, insp.sourceLabel);
                    if (toolLibrary_) toolLibrary_->refreshLibrary();
                    if (!sum.ok || !doSync || sum.installedMcpIds.isEmpty()) {
                        respond(sum.ok ? 200 : 400, {
                            {"ok", sum.ok}, {"repoName", insp.repoName}, {"error", sum.error},
                            {"installedMcpCount", sum.installedMcpCount},
                            {"installedSkillCount", sum.installedSkillCount},
                            {"installedMcpIds", QJsonArray::fromStringList(sum.installedMcpIds)},
                            {"installedSkillNames", QJsonArray::fromStringList(sum.installedSkillNames)},
                            {"warnings", QJsonArray::fromStringList(insp.warnings)}
                        });
                        return;
                    }
                    auto rem = std::make_shared<int>(sum.installedMcpIds.size());
                    auto syncResults = std::make_shared<QJsonArray>();
                    const auto latestServers = McpClientManager::loadServers(storage_.get());
                    for (const QString& sid : sum.installedMcpIds) {
                        std::optional<McpServerConfig> cOpt;
                        for (const auto& s : latestServers) if (s.id == sid) { cOpt = s; break; }
                        if (!cOpt.has_value()) { --(*rem); continue; }
                        McpClientManager::instance().syncServerTools(storage_.get(), *cOpt, [this, respond, rem, syncResults, sum, insp](McpSyncResult r) {
                            syncResults->append(QJsonObject{
                                {"serverId", r.serverId}, {"serverName", r.serverName},
                                {"ok", r.ok}, {"toolCount", r.toolCount}, {"error", r.error}
                            });
                            --(*rem);
                            if (*rem <= 0) {
                                if (toolLibrary_) toolLibrary_->refreshLibrary();
                                respond(200, {
                                    {"ok", true}, {"repoName", insp.repoName},
                                    {"installedMcpCount", sum.installedMcpCount},
                                    {"installedSkillCount", sum.installedSkillCount},
                                    {"installedMcpIds", QJsonArray::fromStringList(sum.installedMcpIds)},
                                    {"installedSkillNames", QJsonArray::fromStringList(sum.installedSkillNames)},
                                    {"syncResults", *syncResults},
                                    {"warnings", QJsonArray::fromStringList(insp.warnings)}
                                });
                            }
                        });
                    }
                });
                return;
            }
            if (act == "uninstall_skill") {
                const QString p = body.value("path").toString().trimmed();
                QString err;
                const bool ok = ExtensionInstaller::uninstallSkill(dataDir_, p, &err);
                if (ok && toolLibrary_) toolLibrary_->refreshLibrary();
                if (ok && pluginsPage_) pluginsPage_->refreshPlugins();
                respond(ok ? 200 : 400, {{"ok", ok}, {"error", err}});
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be list|list_tools|save|toggle|delete|sync_tools|install_github|install_json|install_local|uninstall_skill"}});
            return;
        }

        // 13b. First-Class Plugin Manager (list | inspect | install_local | toggle | trust | configure | reload | uninstall)
        if (method == "GET" && path == "/api/plugins") {
            QJsonArray arr;
            for (const auto& p : storage_->listPlugins()) {
                const auto st = PluginManager::computeStats(storage_.get(), p, dataDir_);
                arr.append(QJsonObject{
                    {"id", p.id}, {"slug", p.slug}, {"name", p.name}, {"version", p.version},
                    {"description", p.description}, {"author", p.author}, {"category", p.category},
                    {"installMode", p.installMode}, {"trustTier", p.trustTier},
                    {"installDir", p.installDir}, {"sourceUrl", p.sourceUrl},
                    {"enabled", p.enabled}, {"hasSecrets", !p.secretConfigJson.trimmed().isEmpty()},
                    {"mcpCount", st.mcpCount}, {"mcpToolCount", st.mcpToolCount},
                    {"skillCount", st.skillCount}, {"workflowCount", st.workflowCount},
                    {"installedAt", p.installedAt}, {"updatedAt", p.updatedAt}
                });
            }
            respond(200, {{"ok", true}, {"plugins", arr}});
            return;
        }
        if (method == "POST" && path == "/api/plugins") {
            const QString act = body.value("action").toString("list").trimmed().toLower();
            if (act == "list") {
                QJsonArray arr;
                for (const auto& p : storage_->listPlugins()) {
                    const auto st = PluginManager::computeStats(storage_.get(), p, dataDir_);
                    arr.append(QJsonObject{
                        {"id", p.id}, {"slug", p.slug}, {"name", p.name}, {"version", p.version},
                        {"installMode", p.installMode}, {"trustTier", p.trustTier}, {"enabled", p.enabled},
                        {"mcpCount", st.mcpCount}, {"mcpToolCount", st.mcpToolCount},
                        {"skillCount", st.skillCount}, {"workflowCount", st.workflowCount}
                    });
                }
                respond(200, {{"ok", true}, {"plugins", arr}});
                return;
            }
            if (act == "inspect") {
                const QString dir = body.value("path").toString().trimmed();
                const auto insp = PluginManager::inspectDirectory(dir, dir);
                respond(insp.ok ? 200 : 400, {
                    {"ok", insp.ok}, {"error", insp.error}, {"slug", insp.slug}, {"displayName", insp.displayName},
                    {"version", insp.version}, {"requiresWorkspaceCode", insp.requiresWorkspaceCode},
                    {"mcpCount", static_cast<int>(insp.mcpServers.size())},
                    {"skillCount", static_cast<int>(insp.skills.size())},
                    {"workflowCount", static_cast<int>(insp.workflows.size())},
                    {"warnings", QJsonArray::fromStringList(insp.warnings)}
                });
                return;
            }
            if (act == "install_local") {
                const QString dir = body.value("path").toString().trimmed();
                const QString mode = body.value("installMode").toString("linked").trimmed().toLower();
                const QString trust = body.value("trustTier").toString("untrusted").trimmed().toLower();
                const QString cfgJson = body.value("configJson").toString("{}");
                const auto insp = PluginManager::inspectDirectory(dir, dir);
                if (!insp.ok) { respond(400, {{"ok", false}, {"error", insp.error}}); return; }
                const auto res = PluginManager::installPlugin(storage_.get(), dataDir_, insp, mode, trust, cfgJson);
                if (!res.ok) { respond(400, {{"ok", false}, {"error", res.error}}); return; }
                if (toolLibrary_) toolLibrary_->refreshLibrary();
                if (pluginsPage_) pluginsPage_->refreshPlugins();
                if (agentStore_) agentStore_->refreshStore(activeThread_.workflowId);
                const bool doSync = body.value("syncTools").toBool(true);
                const auto srvs = storage_->listMcpServers(res.plugin.id);
                if (!doSync || srvs.empty()) {
                    respond(200, {
                        {"ok", true}, {"pluginId", res.plugin.id}, {"slug", res.plugin.slug}, {"name", res.plugin.name},
                        {"installedMcpCount", res.installedMcpCount}, {"installedSkillCount", res.installedSkillCount},
                        {"installedWorkflowCount", res.installedWorkflowCount}, {"warnings", QJsonArray::fromStringList(res.warnings)}
                    });
                    return;
                }
                auto rem = std::make_shared<int>(static_cast<int>(srvs.size()));
                auto syncResults = std::make_shared<QJsonArray>();
                const QString ws = resolveEffectiveWorkspace();
                for (const auto& s : srvs) {
                    McpClientManager::instance().syncServerTools(storage_.get(), s, [this, respond, rem, syncResults, res](McpSyncResult r) {
                        syncResults->append(QJsonObject{{"serverId", r.serverId}, {"serverName", r.serverName}, {"ok", r.ok}, {"toolCount", r.toolCount}, {"error", r.error}});
                        --(*rem);
                        if (*rem <= 0) {
                            if (toolLibrary_) toolLibrary_->refreshLibrary();
                            respond(200, {
                                {"ok", true}, {"pluginId", res.plugin.id}, {"slug", res.plugin.slug}, {"name", res.plugin.name},
                                {"installedMcpCount", res.installedMcpCount}, {"installedSkillCount", res.installedSkillCount},
                                {"installedWorkflowCount", res.installedWorkflowCount}, {"syncResults", *syncResults},
                                {"warnings", QJsonArray::fromStringList(res.warnings)}
                            });
                        }
                    }, 45000, ws, dataDir_);
                }
                return;
            }
            if (act == "toggle") {
                const QString pid = body.value("id").toString().trimmed();
                const bool en = body.value("enabled").toBool(true);
                QString err;
                const bool ok = PluginManager::togglePlugin(storage_.get(), pid, en, &err);
                if (ok && toolLibrary_) toolLibrary_->refreshLibrary();
                if (ok && pluginsPage_) pluginsPage_->refreshPlugins();
                respond(ok ? 200 : 400, {{"ok", ok}, {"error", err}});
                return;
            }
            if (act == "trust") {
                const QString pid = body.value("id").toString().trimmed();
                QString err;
                const bool ok = PluginManager::trustPlugin(storage_.get(), pid, &err);
                if (ok && toolLibrary_) toolLibrary_->refreshLibrary();
                if (ok && pluginsPage_) pluginsPage_->refreshPlugins();
                respond(ok ? 200 : 400, {{"ok", ok}, {"error", err}});
                return;
            }
            if (act == "reload") {
                const QString pid = body.value("id").toString().trimmed();
                const bool approve = body.value("approveNewFingerprint").toBool(false);
                const auto res = PluginManager::reloadPlugin(storage_.get(), dataDir_, pid, approve);
                if (res.ok && toolLibrary_) toolLibrary_->refreshLibrary();
                if (res.ok && pluginsPage_) pluginsPage_->refreshPlugins();
                if (res.ok && agentStore_) agentStore_->refreshStore(activeThread_.workflowId);
                respond(res.ok ? 200 : 400, {{"ok", res.ok}, {"error", res.error}, {"warnings", QJsonArray::fromStringList(res.warnings)}});
                return;
            }
            if (act == "configure") {
                const QString pid = body.value("id").toString().trimmed();
                const QString cfgJson = body.value("configJson").toString("{}");
                const QString secJson = body.value("secretConfigJson").toString();
                if (body.value("runtimeOverrideCommand").isString()) {
                    const QString scopeKey = body.value("runtimeScopeKey").toString().trimmed();
                    if (!scopeKey.isEmpty()) {
                        storage_->saveLocalRuntimeOverride(LocalRuntimeOverride{scopeKey, body.value("runtimeOverrideCommand").toString().trimmed(), {}, {}});
                    }
                }
                QString err;
                const bool ok = PluginManager::updatePluginConfiguration(storage_.get(), pid, cfgJson, secJson, &err);
                if (ok && toolLibrary_) toolLibrary_->refreshLibrary();
                if (ok && pluginsPage_) pluginsPage_->refreshPlugins();
                respond(ok ? 200 : 400, {{"ok", ok}, {"error", err}});
                return;
            }
            if (act == "uninstall") {
                const QString pid = body.value("id").toString().trimmed();
                const bool rmData = body.value("removePluginData").toBool(false);
                QString err;
                const bool ok = PluginManager::uninstallPlugin(storage_.get(), dataDir_, pid, rmData, &err);
                if (ok && toolLibrary_) toolLibrary_->refreshLibrary();
                if (ok && pluginsPage_) pluginsPage_->refreshPlugins();
                if (ok && agentStore_) agentStore_->refreshStore(activeThread_.workflowId);
                respond(ok ? 200 : 400, {{"ok", ok}, {"error", err}});
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be list|inspect|install_local|toggle|trust|reload|configure|uninstall"}});
            return;
        }

        // 14. Model Providers (list redacted, save with DPAPI encryption, delete, set_default, live async connectivity test)
        if (method == "GET" && path == "/api/providers") {
            QJsonArray arr;
            for (const auto& p : storage_->listProviders()) {
                arr.append(QJsonObject{
                    {"id", p.id}, {"name", p.name}, {"providerType", p.providerType},
                    {"baseUrl", p.baseUrl}, {"defaultModel", p.defaultModel},
                    {"isDefault", p.isDefault}, {"hasApiKey", !p.apiKey.trimmed().isEmpty()},
                    {"updatedAt", p.updatedAt}
                });
            }
            respond(200, {{"ok", true}, {"providers", arr}});
            return;
        }
        if (method == "POST" && path == "/api/providers") {
            const QString act = body.value("action").toString().trimmed().toLower();
            if (act == "save") {
                ProviderConfig p;
                p.id = body.value("id").toString().trimmed();
                if (!p.id.isEmpty()) {
                    if (auto ex = storage_->getProvider(p.id)) p = *ex;
                }
                p.name = body.value("name").toString(p.name).trimmed();
                p.providerType = body.value("providerType").toString(p.providerType.isEmpty() ? QString("openai_compat") : p.providerType).trimmed();
                p.baseUrl = body.value("baseUrl").toString(p.baseUrl).trimmed();
                p.defaultModel = body.value("defaultModel").toString(p.defaultModel).trimmed();
                if (body.contains("apiKey")) p.apiKey = body.value("apiKey").toString().trimmed();
                p.isDefault = body.value("isDefault").toBool(p.isDefault);
                if (p.name.isEmpty() || p.baseUrl.isEmpty() || p.defaultModel.isEmpty()) {
                    respond(400, {{"ok", false}, {"error", "name, baseUrl, and defaultModel are required"}});
                    return;
                }
                p = storage_->saveProvider(p);
                workbench_->inspector()->setProviders(storage_->listProviders());
                syncSummaries();
                respond(200, {{"ok", true}, {"id", p.id}, {"name", p.name}, {"isDefault", p.isDefault}});
                return;
            }
            if (act == "delete") {
                const QString id = body.value("id").toString().trimmed();
                const bool ok = !id.isEmpty() && storage_->deleteProvider(id);
                if (ok) {
                    workbench_->inspector()->setProviders(storage_->listProviders());
                    syncSummaries();
                }
                respond(ok ? 200 : 404, {{"ok", ok}, {"deletedId", id}});
                return;
            }
            if (act == "set_default") {
                const QString id = body.value("id").toString().trimmed();
                auto opt = storage_->getProvider(id);
                if (!opt) { respond(404, {{"ok", false}, {"error", "Provider not found"}}); return; }
                opt->isDefault = true;
                storage_->saveProvider(*opt);
                aiConfig_.providerId = opt->id;
                aiConfig_.save(*storage_);
                syncSummaries();
                respond(200, {{"ok", true}, {"defaultProviderId", opt->id}});
                return;
            }
            if (act == "test") {
                const QString id = body.value("id").toString().trimmed();
                const auto opt = id.isEmpty() ? resolveEffectiveProvider() : storage_->getProvider(id);
                if (!opt) { respond(404, {{"ok", false}, {"error", "Provider not found"}}); return; }
                llmClient_->testProvider(*opt, [respond, name = opt->name, model = opt->defaultModel](LlmResponse r) {
                    respond(r.ok ? 200 : 502, {
                        {"ok", r.ok}, {"providerName", name}, {"model", model},
                        {"reply", r.text.left(200)}, {"error", r.error},
                        {"durationMs", r.durationMs}, {"tokensIn", r.tokensIn}, {"tokensOut", r.tokensOut}
                    });
                });
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be save|delete|set_default|test"}});
            return;
        }

        // 15. Cloud Account Auth & Zero-Secret Sync Control Plane
        if (method == "POST" && path == "/api/cloud") {
            const QString act = body.value("action").toString("status").trimmed().toLower();
            if (!cloudSync_) { respond(500, {{"ok", false}, {"error", "CloudSyncClient not initialized"}}); return; }
            if (act == "status") {
                const auto st = cloudSync_->accountState();
                const QJsonObject snap = CloudSyncClient::exportSanitizedSnapshot(storage_.get(), dataDir_);
                respond(200, {
                    {"ok", true},
                    {"serverUrl", st.serverUrl},
                    {"loggedIn", st.loggedIn},
                    {"userId", st.userId},
                    {"username", st.username},
                    {"email", st.email},
                    {"displayName", st.displayName},
                    {"lastRevision", st.lastRevision},
                    {"lastSyncAt", st.lastSyncAt},
                    {"autoSync", st.autoSync},
                    {"zeroSecretPolicy", true},
                    {"localCounts", QJsonObject{
                        {"workflows", snap.value("workflows").toArray().size()},
                        {"blueprints", snap.value("blueprints").toArray().size()},
                        {"customTools", snap.value("customTools").toArray().size()},
                        {"mcpServers", snap.value("mcpServers").toArray().size()},
                        {"skills", snap.value("skills").toArray().size()},
                        {"providers", snap.value("providers").toArray().size()},
                        {"settings", snap.value("settings").toObject().size()},
                        {"projectMemories", snap.value("projectMemories").toArray().size()}
                    }}
                });
                return;
            }
            if (act == "health") {
                const QString u = body.value("serverUrl").toString();
                cloudSync_->checkHealth(u, [respond](bool ok, const QString& info) {
                    respond(ok ? 200 : 502, {{"ok", ok}, {"info", info}});
                });
                return;
            }
            if (act == "register") {
                cloudSync_->registerAccount(
                    body.value("serverUrl").toString(),
                    body.value("username").toString(),
                    body.value("email").toString(),
                    body.value("password").toString(),
                    body.value("displayName").toString(),
                    [respond](CloudAuthResult r) {
                        respond(r.ok ? 200 : 400, {
                            {"ok", r.ok}, {"error", r.error},
                            {"username", r.account.username}, {"displayName", r.account.displayName}
                        });
                    });
                return;
            }
            if (act == "login") {
                cloudSync_->login(
                    body.value("serverUrl").toString(),
                    body.value("account").toString(body.value("username").toString()),
                    body.value("password").toString(),
                    [respond](CloudAuthResult r) {
                        respond(r.ok ? 200 : 401, {
                            {"ok", r.ok}, {"error", r.error},
                            {"username", r.account.username}, {"displayName", r.account.displayName},
                            {"serverRevision", r.serverRevision}, {"serverHasData", r.serverHasData}
                        });
                    });
                return;
            }
            if (act == "logout") {
                cloudSync_->logout([respond](bool ok) { respond(200, {{"ok", ok}}); });
                return;
            }
            if (act == "sync") {
                const QString mode = body.value("mode").toString("smart");
                const bool force = body.value("force").toBool(false);
                cloudSync_->syncNow(mode, [respond](CloudSyncResult r) {
                    respond(r.ok ? 200 : 400, {
                        {"ok", r.ok}, {"mode", r.mode}, {"error", r.error},
                        {"revision", r.revision}, {"updatedAt", r.updatedAt},
                        {"strippedSecretCount", r.strippedSecretCount},
                        {"pulled", QJsonObject{
                            {"workflowsMerged", r.pulled.workflowsMerged},
                            {"blueprintsMerged", r.pulled.blueprintsMerged},
                            {"customToolsMerged", r.pulled.customToolsMerged},
                            {"mcpServersMerged", r.pulled.mcpServersMerged},
                            {"skillsRestored", r.pulled.skillsRestored},
                            {"providersMerged", r.pulled.providersMerged},
                            {"settingsApplied", r.pulled.settingsApplied},
                            {"memoriesMerged", r.pulled.memoriesMerged},
                            {"localSecretsPreserved", r.pulled.localSecretsPreserved}
                        }},
                        {"cloudCounts", r.cloudCounts}
                    });
                }, force);
                return;
            }
            respond(400, {{"ok", false}, {"error", "action must be status|health|register|login|logout|sync"}});
            return;
        }

        respond(404, {
            {"ok", false},
            {"error", QString("Unknown endpoint: %1 %2").arg(method, path)},
            {"endpoints", QJsonArray{
                "GET /api/health", "POST /api/ui", "GET/POST /api/settings",
                "GET/POST /api/projects", "GET/POST /api/threads",
                "GET /api/threads/active", "GET /api/threads/<id>/messages",
                "POST /api/threads/<id>/send", "POST /api/threads/<id>/gate",
                "POST /api/threads/<id>/stop", "GET /api/threads/<id>/turns",
                "GET /api/threads/<id>/context-state", "POST /api/threads/<id>/compact",
                "POST /api/memories", "GET/POST /api/workflows", "GET /api/workflow",
                "POST /api/workflow/apply", "GET /api/audit", "POST /api/audit/autofix",
                "GET /api/runs", "GET /api/runs/latest", "POST /api/workflow/run",
                "GET/POST /api/tools", "POST /api/mcp-servers", "GET/POST /api/providers",
                "POST /api/cloud"
            }}
        });
    });
}

void MainWindow::restartLocalBridge() {
    if (!bridge_) return;
    if (aiConfig_.bridgeEnabled) bridge_->start(static_cast<quint16>(aiConfig_.bridgePort));
    else bridge_->stop();
    refreshSidebar();
}

void MainWindow::openAiEngineDialog() {
    QString scriptPath = QDir(QCoreApplication::applicationDirPath()).filePath("bridge/agentflow_bridge.py");
    if (!QFileInfo::exists(scriptPath)) {
        scriptPath = QDir::cleanPath(QDir(QCoreApplication::applicationDirPath()).filePath("../bridge/agentflow_bridge.py"));
    }
    AiEngineDialog dlg(storage_.get(), llmClient_, aiConfig_, bridge_->isListening(), scriptPath, this);
    if (dlg.exec() == QDialog::Accepted) {
        aiConfig_ = dlg.config();
        aiConfig_.save(*storage_);
        supervisorProviderId_ = dlg.supervisorProviderId();
        supervisorModelOverride_ = dlg.supervisorModelOverride();
        saveDefaultAgentSettings();
        workbench_->inspector()->setProviders(storage_->listProviders());
        restartLocalBridge();
        syncSummaries();
    }
}

void MainWindow::openCloudAccountDialog() {
    if (!cloudSync_) return;
    CloudAccountDialog dlg(theme_, storage_.get(), dataDir_, cloudSync_, this);
    dlg.exec();
    if (dlg.syncedOrChanged()) {
        applyCloudPulledStateToUi();
    }
}

void MainWindow::applyCloudPulledStateToUi() {
    if (!storage_) return;
    aiConfig_ = AiArchitectConfig::load(*storage_);
    toolApprovalPolicy_ = storage_->getSetting("default_agent_approval", toolApprovalPolicy_);
    contextWindowTokens_ = qBound(8192, storage_->getSetting("default_agent_context_window", QString::number(contextWindowTokens_)).toInt(), 1000000);
    maxToolRounds_ = qBound(0, storage_->getSetting("default_agent_max_rounds", QString::number(maxToolRounds_)).toInt(), 10000);
    enableSupervisor_ = (storage_->getSetting("default_agent_supervisor", enableSupervisor_ ? "1" : "0") != "0");
    supervisorProviderId_ = storage_->getSetting("default_agent_supervisor_provider", supervisorProviderId_).trimmed();
    supervisorModelOverride_ = storage_->getSetting("default_agent_supervisor_model", supervisorModelOverride_).trimmed();
    reloadDisabledToolsFromLibrary();

    const bool wantDark = (storage_->getSetting("dark_mode", theme_.dark ? "1" : "0") != "0");
    if (wantDark != theme_.dark) {
        setDarkMode(wantDark);
    }
    if (workbench_ && workbench_->inspector()) {
        workbench_->inspector()->setProviders(storage_->listProviders());
    }
    if (toolLibrary_) {
        toolLibrary_->setGlobalApprovalPolicy(toolApprovalPolicy_);
        toolLibrary_->refreshLibrary();
    }
    if (pluginsPage_) {
        pluginsPage_->setWorkspaceRoot(resolveEffectiveWorkspace());
        pluginsPage_->refreshPlugins();
    }
    if (agentStore_ && agentStore_->isVisible()) {
        agentStore_->refreshStore(activeThread_.workflowId);
    }
    refreshSidebar();
    syncSummaries();
}

void MainWindow::scheduleCloudAutoSync() {
    if (!cloudSync_ || !autoSyncTimer_) return;
    const auto st = cloudSync_->accountState();
    if (!st.loggedIn || !st.autoSync) return;
    autoSyncTimer_->start();
}

void MainWindow::openAgentLibrary() {
    const bool alreadyOpen = (mainViewStack_ && mainViewStack_->currentWidget() == agentStore_);
    setAgentStoreOpen(!alreadyOpen);
}

void MainWindow::openToolLibrary() {
    const bool alreadyOpen = (mainViewStack_ && mainViewStack_->currentWidget() == toolLibrary_);
    setToolLibraryOpen(!alreadyOpen);
}

void MainWindow::openPluginsPage(const QString& focusPluginId) {
    const bool alreadyOpen = (mainViewStack_ && mainViewStack_->currentWidget() == pluginsPage_ && focusPluginId.isEmpty());
    setPluginsPageOpen(!alreadyOpen, focusPluginId);
}

void MainWindow::pushUndoSnapshot() {
    undoStack_.push_back(workbench_->canvas()->exportGraph());
    if (undoStack_.size() > 50) undoStack_.erase(undoStack_.begin());
    redoStack_.clear();
}

void MainWindow::performUndo() {
    if (undoStack_.empty()) return;
    redoStack_.push_back(workbench_->canvas()->exportGraph());
    WorkflowGraph prev = std::move(undoStack_.back());
    undoStack_.pop_back();
    workbench_->canvas()->loadGraph(prev);
    workbench_->inspector()->clearSelection();
    selectedNodeId_.clear();
    threadPane_->setSelectedNode({}, {});
    dirty_ = true;
    syncSummaries();
    threadPane_->appendSystemNotice("已撤销上一步画布变更", "Ctrl+Y 可重做。");
}

void MainWindow::performRedo() {
    if (redoStack_.empty()) return;
    undoStack_.push_back(workbench_->canvas()->exportGraph());
    WorkflowGraph next = std::move(redoStack_.back());
    redoStack_.pop_back();
    workbench_->canvas()->loadGraph(next);
    workbench_->inspector()->clearSelection();
    selectedNodeId_.clear();
    dirty_ = true;
    syncSummaries();
}

void MainWindow::applyPatchToCanvas(const GraphPatch& patch, bool pushUndo, const QString& focusNodeId) {
    if (pushUndo) pushUndoSnapshot();
    const WorkflowGraph next = AiArchitect::applyGraphPatch(workbench_->canvas()->exportGraph(), patch);
    if (!patch.workflowName.trimmed().isEmpty()) currentWorkflow_.name = patch.workflowName.trimmed();
    currentWorkflow_.graph = next;
    workbench_->canvas()->loadGraph(next);
    workbench_->setActiveWorkflowName(currentWorkflow_.name);
    dirty_ = true;
    if (!focusNodeId.isEmpty()) {
        if (const auto* n = next.findNode(focusNodeId)) {
            selectedNodeId_ = n->id;
            workbench_->inspector()->inspectNode(*n);
        }
    } else if (patch.mode == "replace") {
        selectedNodeId_.clear();
        workbench_->inspector()->clearSelection();
        threadPane_->setSelectedNode({}, {});
    }
    syncSummaries();
}

void MainWindow::syncSummaries() {
    QString modelHint;
    if (aiConfig_.driver == "cli") {
        const QString bin = aiConfig_.cliCommand.trimmed().section(' ', 0, 0);
        modelHint = bin.isEmpty() ? QString("CLI") : QString("CLI · %1").arg(bin);
    } else if (const auto prov = resolveEffectiveProvider()) {
        modelHint = prov->name;
    }
    const bool usingWf = !activeThread_.workflowId.isEmpty();
    const QString envLbl = (activeThread_.runMode == "local" || activeThread_.runMode == "live") ? "本机" : "沙盒";
    if (!usingWf) {
        const QString pol = (toolApprovalPolicy_ == "ask") ? "审批" : (toolApprovalPolicy_ == "readonly" ? "只读" : "");
        QString combined = modelHint.isEmpty() ? QString("%1 · 未配模型").arg(envLbl) : QString("%1 · %2").arg(envLbl, modelHint);
        if (!pol.isEmpty()) combined += QString(" · %1").arg(pol);
        threadPane_->setActiveModeSummary(currentWorkflow_.name, false, activeThread_.runMode, combined);
    } else {
        threadPane_->setActiveModeSummary(currentWorkflow_.name, true, activeThread_.runMode, modelHint);
    }
}

void MainWindow::updateCanvasRunVisuals(int replayIdx, const QString& runningNodeId, int runningIter, const QString& runningWireId, const QString& waitingHumanNodeId) {
    QHash<QString, NodeRunBadge> badges;
    const int limit = qMin(replayIdx + 1, static_cast<int>(activeSteps_.size()));
    QString focusWire = runningWireId;
    for (int i = 0; i < limit; ++i) {
        const auto& st = activeSteps_[i];
        badges[st.nodeId] = {"completed", st.iteration, {}};
        if (i == limit - 1 && focusWire.isEmpty()) focusWire = st.incomingWireId;
    }
    if (!runningNodeId.isEmpty()) badges[runningNodeId] = {"running", runningIter, QString("第 %1 轮").arg(qMax(1, runningIter))};
    if (!waitingHumanNodeId.isEmpty()) badges[waitingHumanNodeId] = {"waiting_human", badges.value(waitingHumanNodeId).iteration, "等待人工审批"};
    workbench_->canvas()->setRunVisualState(badges, focusWire);
}

std::optional<RunRecord> MainWindow::getLatestWorkflowRun() const {
    if (!activeRunId_.isEmpty()) {
        if (auto r = storage_->getRun(activeRunId_)) return r;
    }
    const auto runs = storage_->listRuns(currentWorkflow_.id, 1);
    if (!runs.empty()) return storage_->getRun(runs.front().id);
    return std::nullopt;
}

QString MainWindow::currentMemorySummary() const {
    QString mem = "-- MB";
#ifdef Q_OS_WIN
    PROCESS_MEMORY_COUNTERS_EX pmc{};
    if (GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&pmc), sizeof(pmc))) {
        mem = QString("%1 MB").arg(QString::number(static_cast<double>(pmc.PrivateUsage) / (1024.0 * 1024.0), 'f', 1));
    }
#endif
    return QString("原生 C++20 · 内存 %1").arg(mem);
}

} // namespace af
