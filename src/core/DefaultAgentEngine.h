#pragma once

#include "core/CodexTools.h"
#include "core/ContextEngine.h"
#include "core/LlmClient.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QElapsedTimer>
#include <QObject>
#include <QPointer>
#include <QSet>
#include <QString>
#include <QStringList>
#include <functional>
#include <optional>
#include <vector>

namespace af {

struct DefaultAgentTurnConfig {
    ProviderConfig provider;
    QString modelOverride;
    QString workspacePath;
    QString dataDir;
    QString projectId;
    QString threadId;
    QString executionEnv = "sandbox"; // "sandbox" (workspace-isolated) | "local" (direct host)
    QString approvalPolicy = "auto";  // "auto" | "ask" | "readonly"
    QString mcpSummary;               // Optional active MCP server connections summary
    QSet<QString> disabledTools;
    int maxToolRounds = 0;           // 0 = unlimited for progressing long tasks; LLM Sidecar Supervisor kills spin loops!
    bool enableSupervisor = true;    // Zero-history LLM Sidecar Supervisor (旁侧监工) detects & halts meaningless spin loops
    std::optional<ProviderConfig> supervisorProvider; // Optional stronger independent provider for Supervisor (eliminates shared blind spots!)
    QString supervisorModelOverride;
    int contextWindowTokens = 56000; // Safe budget for 64K local models (configurable: 32K/64K/128K/256K)
    int subagentDepth = 0;           // 0 = main agent; >=1 = isolated zero-history read-only sub-agent
    double temperature = 0.25;
    int maxTokens = 16384;
};

struct DefaultAgentFinishedPayload {
    bool ok = false;
    QString threadId;
    QString status; // "completed" | "failed" | "stopped"
    QString finalText;
    QString error;
    QString modelUsed;
    int totalRounds = 0;
    int tokensIn = 0;
    int tokensOut = 0;
    std::vector<StepRecord> toolSteps;
    ContextTelemetry contextTelemetry;
};

struct SupervisorVerdict {
    QString verdict = "continue"; // "continue" | "steer" | "ask_user" | "abort_spin"
    bool progressMade = true;
    QString diagnosis;
    QString guidance;
    QStringList options;
};

struct ManualCompactionResult {
    bool ok = false;
    QString error;
    int compactedThroughTurn = 0;
    int tokensBefore = 0;
    int tokensAfter = 0;
    QString summary;
    QString residualDiff;
};

// Native C++20 Codex-grade Default Agent Engine with Universal Context Self-Management:
// - 12 foundational tools (9 Codex tools + unfold_turn + spawn_subagent + save_project_memory)
// - Self-Context editable <graph> + reversible whole-turn fold/unfold
// - REMORY-inspired 2-stage decoupled Residual Compaction (Summary + Residual Diff) backed by SQLite
// - Cross-session project experience memory & zero-history isolated sub-agent delegation
class DefaultAgentEngine : public QObject {
    Q_OBJECT
public:
    explicit DefaultAgentEngine(LlmClient* llmClient, Storage* storage = nullptr, QObject* parent = nullptr);
    ~DefaultAgentEngine() override;

    bool isRunning() const { return running_; }
    bool isWaitingApproval() const { return waitingApproval_; }
    QString activeThreadId() const { return config_.threadId; }
    int currentRoundCount() const { return roundCount_; }
    qint64 elapsedSeconds() const { return running_ ? (runElapsed_.elapsed() / 1000) : 0; }
    const std::vector<StepRecord>& activeToolSteps() const { return toolSteps_; }
    const ContextTelemetry& lastTelemetry() const { return lastTelemetry_; }

    void startTurn(const DefaultAgentTurnConfig& config,
                   const std::vector<ThreadMessage>& threadHistory,
                   const QString& userText,
                   const QStringList& attachedFiles);

    // Trigger manual 2-stage Residual Compaction (/compact) on an existing thread
    void runManualCompaction(const DefaultAgentTurnConfig& config,
                             const std::vector<ThreadMessage>& threadHistory,
                             std::function<void(ManualCompactionResult)> callback);

    // Format human-readable /context report directly from SQLite for any thread
    static QString buildThreadContextReport(Storage* storage,
                                            const QString& projectId,
                                            const QString& threadId,
                                            const std::vector<ThreadMessage>& threadHistory,
                                            int windowBudgetTokens);

    void submitApproval(bool approved, const QString& feedback = {});
    void stop();

    static QString buildCodexSystemPrompt(const QString& workspacePath,
                                          const QString& approvalPolicy,
                                          const std::vector<ToolSpecDef>& enabledTools,
                                          bool includeContextProtocol = true,
                                          const QString& executionEnv = "sandbox");
    static QString discoverProjectInstructions(const QString& workspacePath);
    static QString detectGitBranch(const QString& workspacePath);

    // Pure deterministic helpers (unit-tested in runSelfTest!)
    static bool isSoftFailureOutput(const QString& output);
    static bool looksLikeInternalArtifactEcho(const QString& text);
    static bool detectStagnationSignal(const std::vector<StepRecord>& steps, QString& reasonOut);
    static SupervisorVerdict parseSupervisorVerdict(const QString& rawText);
    static QString detectShellToolMisuseHint(const QString& cmd,
                                             const std::vector<ToolSpecDef>& activeSpecs,
                                             Storage* storage,
                                             const QSet<QString>& disabledTools);

    // Built-in deterministic verification suite (invoked via --self-test-tools)
    static bool runSelfTest(QString& reportOut);

signals:
    void statusUpdated(const QString& statusText);
    void streamDeltaUpdated(const QString& statusText, const QString& phase, const QString& previewText);
    void contextTelemetryUpdated(const af::ContextTelemetry& telemetry);
    void milestoneReached(const QString& threadId, const QString& title, const QString& detail);
    void loopNodeActivated(const QString& nodeId, const QString& wireId, const QString& state, int roundIndex, const QString& detail);
    void nodeLogAppended(const QString& nodeId, const QString& nodeLabel, const QString& line, bool replaceStreamLine);
    void toolStepStarted(const QString& summaryLabel, int roundIndex);
    void toolStepCompleted(const af::StepRecord& step, const std::vector<af::StepRecord>& allSteps);
    void planUpdated(const QString& explanation, const std::vector<af::PlanStepItem>& items);
    void approvalRequested(const af::HumanWaitPayload& payload);
    void turnFinished(const af::DefaultAgentFinishedPayload& payload);

private:
    void requestNextModelTurn();
    void runSidecarSupervisorAsync(const QString& triggerReason, std::function<void(SupervisorVerdict)> onDone);
    void runResidualCompactionAsync(int cutoffTurn,
                                    int tokensBefore,
                                    std::function<void(bool ok, const QString& summary, const QString& residual, const QString& err)> onDone);
    void processNextPendingToolCall();
    void executeCurrentToolCall(bool fromGate = false);
    void executeIsolatedSubagent(const ToolCallRequest& call);
    void recordToolResultAndAdvance(const ToolCallRequest& call, const ToolExecResult& result, const QString& statusTag);
    QString buildStructuredHandoffReport(const QString& headline,
                                         const QString& stopReason,
                                         const QString& userNote = {}) const;
    void generateHandoffAndFinishAsync(const QString& headline,
                                       const QString& stopReason,
                                       const QString& finishStatus,
                                       bool okFlag,
                                       const QString& userNote = {});
    void finishRun(bool ok, const QString& status, const QString& finalText, const QString& error);

    LlmClient* llmClient_ = nullptr; // non-owning
    Storage* storage_ = nullptr;     // non-owning (optional)
    CodexToolRunner* toolRunner_ = nullptr; // owned by this
    QPointer<DefaultAgentEngine> activeSubagent_;

    ContextEngine contextEngine_;
    QString systemPrompt_;
    std::vector<ThreadMessage> priorThreadHistory_;
    AgentChatMessage currentUserMessage_;

    bool running_ = false;
    bool waitingApproval_ = false;
    bool waitingRoundContinue_ = false;
    bool waitingAskUser_ = false;
    bool waitingSupervisorGate_ = false;
    bool justCompacted_ = false;
    bool supervisorAuditing_ = false;
    quint64 runToken_ = 0;

    DefaultAgentTurnConfig config_;
    int activeRoundLimit_ = 0; // 0 = unlimited; >0 pauses via HumanGate & extends on approval
    QString lastCallSig_;
    int sameCallStreak_ = 0;
    int lastSupervisorAuditRound_ = 0;
    int consecutiveSupervisorSteers_ = 0;
    int toolHintNudgesGiven_ = 0;
    QString pendingSupervisorGuidance_;
    QElapsedTimer runElapsed_;
    std::vector<ToolSpecDef> activeToolSpecs_;
    std::vector<ToolCallRequest> pendingToolCalls_;
    size_t pendingToolIdx_ = 0;
    int currentTurnNo_ = 0;
    int staleGraphRounds_ = 0;

    std::vector<StepRecord> toolSteps_;
    int roundCount_ = 0;
    int totalTokensIn_ = 0;
    int totalTokensOut_ = 0;
    QString lastModelUsed_;
    QString lastAssistantText_;
    SupervisorVerdict lastSupervisorVerdict_;
    QString lastSupervisorTrigger_;
    QString lastAskUserQuestion_;
    QString lastAskUserReason_;
    QStringList lastAskUserOptions_;
    ContextTelemetry lastTelemetry_;
};

} // namespace af
