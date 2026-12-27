#pragma once

#include "core/AiArchitect.h"
#include "core/CodexTools.h"
#include "core/Models.h"
#include "ui/Theme.h"

#include <QHBoxLayout>
#include <QLabel>
#include <QPlainTextEdit>
#include <QPointer>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>
#include <optional>
#include <vector>

namespace af {

// Column 2: Authentic Codex Desktop Thread & Execution Stream.
// Normal messages directly execute the active Agent Loop Harness on real tasks (with live step trace,
// inline HumanGate approval, and final deliverable); selecting a node (@node) or using /loop, /audit, /polish
// seamlessly edits and optimizes the Loop right inside the same conversation!
class AiCopilotPane : public QWidget {
    Q_OBJECT
public:
    explicit AiCopilotPane(QWidget* parent = nullptr);

    void setTheme(const ThemePalette& theme);
    void setActiveModeSummary(const QString& workflowLabel, bool usingWorkflow, const QString& runMode, const QString& modelHint);
    void setSelectedNode(const QString& nodeId, const QString& nodeLabel);
    void setTempDirForClipboard(const QString& dirPath) { clipboardTempDir_ = dirPath; }

    // Rich composer context chips (file / folder / skill / url / browser / node)
    void attachContextItem(const ComposerContextItem& item);
    void removeContextItem(const QString& kind, const QString& value);
    bool hasContextItem(const QString& kind, const QString& value) const;
    bool pasteClipboardImageToContext();
    void setComposerDraftText(const QString& text);
    QPushButton* plusButton() const { return plusBtn_; }

    void loadThreadMessages(const std::vector<ThreadMessage>& messages);
    void appendUserMessage(const QString& text, const QStringList& attachedFiles = {}, const QString& targetNodeLabel = {});
    void appendAssistantMessage(const QString& content, const QString& metaLine = {});

    // Live Agent Loop / Default Agent tool execution inside the conversation thread
    void beginLiveRun(const QString& workflowName, const QString& mode);
    void updateLiveRunSteps(const std::vector<StepRecord>& steps, const QString& activeNodeLabel = {});
    void updateLiveStatusText(const QString& statusText);
    void updateLiveStream(const QString& statusText, const QString& phase, const QString& previewText);
    void updateLivePlan(const QString& explanation, const std::vector<PlanStepItem>& items);
    void showInlineHumanGate(const HumanWaitPayload& payload);
    void clearInlineHumanGate();
    void finishLiveRun(const QString& status, const QString& finalDeliverable, const QString& error, const std::vector<StepRecord>& steps);

    // Direct chat / Architect busy state
    void setArchitectBusy(bool busy, const QString& statusText = {});
    void appendArchitectResult(const ArchitectResult& result, bool wasAutoApplied);
    void appendStaticAudit(const StaticAuditReport& report, const GraphPatch& autoFixPatch);
    void appendSystemNotice(const QString& title, const QString& detail = {}, bool showUndo = false);

    void focusComposer();
    bool hasMessages() const { return !entries_.empty(); }

signals:
    // Primary real work execution (routes to direct Codex chat OR active workflow loop)
    void runTaskRequested(const QString& taskText, const std::vector<af::ComposerContextItem>& contextItems);
    void stopExecutionRequested();
    void humanDecisionSubmitted(const af::HumanDecision& decision);
    void focusStepNodeRequested(const QString& nodeId);
    void openFileRequested(const QString& pathOrRel, int lineNumber);

    // Rich "+" Add Context menu & Loop / Mode controls in composer
    void plusMenuRequested(QWidget* anchorBtn);
    void loopPickerRequested(QWidget* anchorBtn);
    void runModePickerRequested(QWidget* anchorBtn);
    void openEngineSettingsRequested();
    void inspectToolsRequested();
    void inspectContextRequested();
    void compactContextRequested();
    void forgetProjectMemoryRequested();

    // Seamless Loop editing / prompt perfection via @node or /commands
    void macroRequested(const QString& instruction);
    void autoLayoutRequested();
    void microRequested(const QString& nodeId, const QString& instruction, bool challengeMode);
    void qualityStaticAuditRequested();
    void qualityScanRequested(const QString& instruction, bool includeLatestRun, bool autoPolishLoop);
    void applyPendingPatchRequested(const af::GraphPatch& patch);
    void undoRequested();
    void focusNodeRequested(const QString& nodeId);

protected:
    bool eventFilter(QObject* watched, QEvent* event) override;

private:
    struct ChatEntry {
        QString id;
        QString role = "assistant"; // "user" | "assistant" | "system"
        QString kind = "text";      // "text" | "run" | "patch" | "audit"
        QString metaLine;
        QString title;
        QString body;
        QStringList attachments;
        std::vector<StepRecord> runSteps;
        bool isToolRun = false;
        bool stepsExpanded = false;
        int expandedToolStepIdx = -1;
        int scoreBefore = -1;
        int scoreAfter = -1;
        std::vector<AuditIssue> issues;
        std::optional<GraphPatch> pendingPatch;
        bool applied = false;
        bool showUndo = false;
        bool offerAutoPolish = false;
    };

    void applyThemeStyles();
    void refreshComposerAttachments();
    void refreshSendButton();
    void rebuildMessages();
    void scrollToBottom();
    void submitInput();

    ThemePalette theme_ = lightTheme();
    bool loopRunning_ = false;
    bool architectBusy_ = false;
    bool usingWorkflow_ = false;
    QString activeWorkflowName_;
    QString runMode_ = "sandbox";
    QString modelHint_;

    QString selectedNodeId_;
    QString selectedNodeLabel_;
    bool nodeContextAttached_ = false;
    QString clipboardTempDir_;
    std::vector<ComposerContextItem> attachedContext_;

    std::vector<ChatEntry> entries_;
    std::vector<StepRecord> liveSteps_;
    bool liveStepsCollapsed_ = false;
    QString liveRunWorkflow_;
    QString liveRunMode_;
    QString liveActiveNode_;
    QString liveStreamPhase_;
    QString liveStreamPreview_;
    QString livePlanExplanation_;
    std::vector<PlanStepItem> livePlanItems_;
    std::optional<HumanWaitPayload> liveHumanGate_;

    // Centered Codex reading column + composer (max-width 780px just like Codex Desktop!)
    QScrollArea* scrollArea_ = nullptr;
    QWidget* threadBody_ = nullptr;
    QVBoxLayout* threadLay_ = nullptr;

    // Live Busy Strip (when architect is running)
    QPointer<QLabel> liveHdrLbl_;
    QPointer<QPlainTextEdit> liveStreamBox_;
    QPointer<QScrollArea> liveStepsScroll_;
    QWidget* busyStrip_ = nullptr;
    QLabel* busyLbl_ = nullptr;
    QPushButton* cancelBusyBtn_ = nullptr;

    // Exact Codex Bottom Composer
    QWidget* composerCard_ = nullptr;
    QWidget* attachRow_ = nullptr;
    QHBoxLayout* attachLay_ = nullptr;
    QPlainTextEdit* inputEdit_ = nullptr;
    QPushButton* plusBtn_ = nullptr;
    QPushButton* loopPickerBtn_ = nullptr;
    QPushButton* modePickerBtn_ = nullptr;
    QPushButton* sendBtn_ = nullptr;
};

} // namespace af
