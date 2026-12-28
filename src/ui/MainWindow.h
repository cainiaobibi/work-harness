#pragma once

#include "core/AiArchitect.h"
#include "core/CloudSync.h"
#include "core/DefaultAgentEngine.h"
#include "core/ExecutionEngine.h"
#include "core/LlmClient.h"
#include "core/LocalBridge.h"
#include "core/Storage.h"
#include "ui/AgentStorePage.h"
#include "ui/AiCopilotPane.h"
#include "ui/PluginsPage.h"
#include "ui/SidebarPanel.h"
#include "ui/Theme.h"
#include "ui/ToolLibraryPage.h"
#include "ui/WorkbenchPane.h"

#include <QDateTime>
#include <QLabel>
#include <QMainWindow>
#include <QPointer>
#include <QProcess>
#include <QPushButton>
#include <QSet>
#include <QSplitter>
#include <QStackedWidget>
#include <QTimer>
#include <memory>
#include <optional>
#include <vector>

namespace af {

class CleanMenu;

class MainWindow : public QMainWindow {
    Q_OBJECT
public:
    explicit MainWindow(const QString& dataDir, QWidget* parent = nullptr);
    ~MainWindow() override;

    void setDarkMode(bool dark);
    void setCanvasOpen(bool open);
    void setFilesOpen(bool open);
    void openFileInRightPane(const QString& pathOrRel, int lineNumber = 0);
    void inspectNodeById(const QString& nodeId);
    void runDemoTaskForQa(const QString& taskText);
    void simulateLiveNodeLogForQa();
    void showComposerPlusMenu(QWidget* anchor);

protected:
    void showEvent(QShowEvent* event) override;
    void changeEvent(QEvent* event) override;
    bool nativeEvent(const QByteArray& eventType, void* message, qintptr* result) override;

private:
    QWidget* buildRightTopBar(QWidget* parent);
    void applyChromeTheme();
    void applyWinTitleBarTheme();
    void updateWindowControlIcons();
    void updateThreadBreadcrumb();

    void wireAllSignals();
    void wireLocalBridge();
    void restartLocalBridge();
    void openAiEngineDialog();
    void openCloudAccountDialog();
    void applyCloudPulledStateToUi();
    void scheduleCloudAutoSync();
    void openAgentLibrary();
    void setAgentStoreOpen(bool open);
    void openToolLibrary();
    void setToolLibraryOpen(bool open);
    void openPluginsPage(const QString& focusPluginId = {});
    void setPluginsPageOpen(bool open, const QString& focusPluginId = {});
    void reloadDisabledToolsFromLibrary();

    // Projects & Threads
    void ensureDefaultProjectAndThread();
    void refreshSidebar();
    void loadThread(const QString& threadId);
    void createNewThread(const QString& projectId = {});
    void createThreadForAgent(const QString& workflowId, const QString& title, const QString& runMode, bool openCanvas);
    void switchAgentWithContextPrompt(const QString& targetWorkflowId, const QString& targetLabel, bool openCanvasIfCustom);
    void createNewProject();
    void chooseProjectWorkspace(const QString& projectId);
    QString resolveEffectiveWorkspace() const;
    std::optional<ProviderConfig> resolveEffectiveProvider() const;
    void saveDefaultAgentSettings();
    void showToolsStatusCard();
    void showContextStatusCard();
    void runManualContextCompaction();
    void clearActiveProjectMemories();

    // Workflows (Agents)
    void loadWorkflow(const QString& workflowId);
    void loadDefaultAgentCanvas();
    void saveCurrentWorkflow(bool silent = false);
    QString uniqueAgentName(const QString& baseName) const;
    void populateNewAgentSubmenu(CleanMenu* sub, bool bindToActiveThread, bool openCanvas);
    void showComposerLoopMenu(QWidget* anchor);
    void showWorkflowManageMenu(QWidget* anchor);
    void showRunModeMenu(QWidget* anchor);
    void showSettingsMenu(QWidget* anchor);
    void showAddNodeMenu(const QPoint& globalPos, const QPointF& scenePos);

    // Direct Codex Default Agent & Custom Workflow Loop Execution
    void handleUserTask(const QString& taskText, const std::vector<ComposerContextItem>& contextItems);
    void executeDirectChat(const QString& taskText,
                           const QStringList& attachedFiles,
                           const std::vector<ThreadMessage>& priorHistory,
                           const QString& extraPromptContext = {});
    void executeWorkflowLoop(const QString& fullInput, const QString& priorHistoryTranscript = {});
    void stopAllExecution();
    void cleanupDirectCli();

    // Undo / Redo & AI Loop Patches
    void pushUndoSnapshot();
    void performUndo();
    void performRedo();
    void applyPatchToCanvas(const GraphPatch& patch, bool pushUndo = true, const QString& focusNodeId = {});
    void syncSummaries();
    void updateCanvasRunVisuals(int replayIdx = -1, const QString& runningNodeId = {}, int runningIter = 0, const QString& runningWireId = {}, const QString& waitingHumanNodeId = {});
    std::optional<RunRecord> getLatestWorkflowRun() const;
    QString currentMemorySummary() const;

    QString dataDir_;
    ThemePalette theme_ = darkTheme();
    std::unique_ptr<Storage> storage_;
    LlmClient* llmClient_ = nullptr;
    DefaultAgentEngine* defaultAgent_ = nullptr;
    CodexToolRunner* bridgeToolRunner_ = nullptr;
    ExecutionEngine* engine_ = nullptr;
    AiArchitect* architect_ = nullptr;
    LocalBridgeServer* bridge_ = nullptr;
    CloudSyncClient* cloudSync_ = nullptr;
    QTimer* autoSyncTimer_ = nullptr;
    AiArchitectConfig aiConfig_;
    QString toolApprovalPolicy_ = "auto"; // "auto" | "ask" | "readonly"
    int contextWindowTokens_ = 56000;
    int maxToolRounds_ = 0;               // 0 = unlimited for long autonomous tasks
    bool enableSupervisor_ = true;        // Zero-history LLM Sidecar Supervisor (旁侧监工)
    QString supervisorProviderId_;        // Optional independent stronger provider for Sidecar Supervisor
    QString supervisorModelOverride_;
    QSet<QString> disabledTools_;
    std::optional<HumanWaitPayload> pendingGatePayload_;
    QDateTime pendingGateSince_;

    bool winFrameInitialized_ = false;
    quint64 directChatToken_ = 0;
    QPointer<QProcess> directCliProc_;
    QPointer<QTimer> directCliTimer_;

    // Default 2-Column Codex Desktop (Sidebar | Centered Chat) + On-Demand Right Visual Workflow Canvas
    QSplitter* rootSplitter_ = nullptr;
    SidebarPanel* sidebar_ = nullptr;
    QWidget* rightArea_ = nullptr;
    QWidget* rightTopBar_ = nullptr;
    QPushButton* expandSidebarBtn_ = nullptr;
    QLabel* breadcrumbLbl_ = nullptr;
    QPushButton* clearThreadBtn_ = nullptr;
    QPushButton* toggleFilesBtn_ = nullptr;
    QPushButton* toggleCanvasBtn_ = nullptr;
    QWidget* winSep_ = nullptr;
    QPushButton* minBtn_ = nullptr;
    QPushButton* maxBtn_ = nullptr;
    QPushButton* closeBtn_ = nullptr;

    QStackedWidget* mainViewStack_ = nullptr;
    QSplitter* contentSplitter_ = nullptr;
    AiCopilotPane* threadPane_ = nullptr;
    WorkbenchPane* workbench_ = nullptr;
    AgentStorePage* agentStore_ = nullptr;
    ToolLibraryPage* toolLibrary_ = nullptr;
    PluginsPage* pluginsPage_ = nullptr;

    ProjectRecord activeProject_;
    ThreadRecord activeThread_;
    WorkflowRecord currentWorkflow_;
    QString selectedNodeId_;
    bool dirty_ = false;
    std::vector<StepRecord> activeSteps_;
    QHash<QString, NodeRunBadge> defaultAgentBadges_;
    QString activeRunId_;
    std::vector<WorkflowGraph> undoStack_;
    std::vector<WorkflowGraph> redoStack_;
};

} // namespace af
