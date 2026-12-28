#pragma once

#include "core/CodexTools.h"
#include "core/LlmClient.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QElapsedTimer>
#include <QHash>
#include <QJsonArray>
#include <QObject>
#include <cstdint>
#include <memory>
#include <optional>
#include <vector>

namespace af {

struct ExecutionRunEnv {
    QString workspacePath;
    QString dataDir;
    QString approvalPolicy = "auto"; // "auto" | "ask" | "readonly"
    QString threadId;
    bool isPluginWorkflow = false;
    QString sourcePluginTrustTier = "untrusted"; // "builtin" | "trusted_local" | "untrusted"
};

class ExecutionEngine : public QObject {
    Q_OBJECT
public:
    ExecutionEngine(Storage* storage, LlmClient* llmClient, QObject* parent = nullptr);
    ~ExecutionEngine() override;

    bool isRunning() const { return running_; }
    bool isWaitingHuman() const { return waitKind_ != WaitKind::None; }
    QString currentRunId() const { return runId_; }
    QString runThreadId() const { return env_.threadId; }
    QJsonObject currentVars() const { return vars_; }

    // maxSteps == 0 means unlimited (fixes legacy qBound(5, 0, 200) -> 5 bug!)
    void startRun(const WorkflowRecord& workflow,
                  const QString& mode,
                  const QJsonObject& inputData,
                  int maxSteps = 200,
                  const ExecutionRunEnv& env = {});
    void stopRun();
    void submitHumanDecision(const HumanDecision& decision);

signals:
    void runStarted(const QString& runId);
    void stepStarted(int stepIndex, const QString& nodeId, const QString& nodeLabel, int iteration, const QString& incomingWireId);
    void nodeLogAppended(const QString& nodeId, const QString& nodeLabel, const QString& line, bool replaceStreamLine);
    void stepCompleted(const af::StepRecord& step);
    void humanWaitRequested(const af::HumanWaitPayload& payload);
    void runFinished(const QString& runId, const QString& status, const QString& error, const QJsonObject& finalOutput);

private:
    enum class WaitKind {
        None,
        HumanGateNode,
        ToolNodeApproval,
        AgentToolApproval
    };

    struct LoopState {
        std::vector<QJsonValue> items;
        int index = 0;
        QStringList results;
    };

    struct PendingToolNodeExec {
        NodeSpec node;
        int iteration = 1;
        QJsonObject rawInput;
        QJsonObject filteredInput;
        QStringList fwLog;
        QString toolKind;         // "mcp" | "builtin" | "custom"
        QString serverId;         // for mcp
        QString resolvedToolName; // original tool name
        QString displayLabel;
        QJsonObject argsObj;
        std::optional<CustomToolRecord> customRec;
        QElapsedTimer timer;
    };

    struct AgentNodeTurnSession {
        NodeSpec node;
        int iteration = 1;
        QJsonObject rawInput;
        QJsonObject filteredInput;
        QStringList fwLog;
        QString sysPrompt;
        QString renderedFirstPrompt;
        ProviderConfig provider;
        std::vector<AgentChatMessage> messages;
        std::vector<ToolSpecDef> scopedAllSpecs;   // Full allowlisted pool for this node
        std::vector<ToolSpecDef> activeToolSpecs;  // Currently mounted schemas sent to LLM
        QHash<QString, McpCachedTool> mcpByQualName;
        QHash<QString, QString> mcpApprovalByServer;
        QHash<QString, QString> mcpTrustByServer;
        QHash<QString, CustomToolRecord> customByName;
        QSet<QString> allowedToolNames;            // Hard dispatch allowlist
        std::vector<ToolCallRequest> pendingToolCalls;
        size_t pendingToolIdx = 0;
        int toolRound = 0;
        int httpRetriesLeft = 2;
        int totalTokensIn = 0;
        int totalTokensOut = 0;
        QString lastCallSig;
        int sameFailStreak = 0;
        QJsonArray toolCallTrace;
        QElapsedTimer timer;
    };

    void stepNext();
    void executeToolNodeAsync(const NodeSpec& node,
                              int iteration,
                              const QJsonObject& rawInput,
                              const QJsonObject& filteredInput,
                              const QStringList& fwLog,
                              const QJsonObject& ctx);
    void runPreparedToolNode(std::shared_ptr<PendingToolNodeExec> exec);
    void completeToolNodeResult(const std::shared_ptr<PendingToolNodeExec>& exec, const ToolExecResult& res);

    void startAgentToolLoop(const NodeSpec& node,
                            int iteration,
                            const QJsonObject& rawInput,
                            const QJsonObject& filteredInput,
                            const QStringList& fwLog,
                            const QString& sysPrompt,
                            const QString& userPrompt,
                            const ProviderConfig& provider);
    void requestNextAgentNodeTurn();
    void processNextAgentNodeToolCall();
    void executeCurrentAgentNodeToolCall(bool fromApprovalGate);
    void recordAgentNodeToolResultAndAdvance(const ToolCallRequest& call, const ToolExecResult& res);
    void finalizeAgentNodeOutput(const QString& rawText,
                                 const NodeSpec& node,
                                 int iteration,
                                 const QJsonObject& rawInput,
                                 const QJsonObject& filteredInput,
                                 const QStringList& fwLog,
                                 const QString& rendered,
                                 int tokensIn,
                                 int tokensOut,
                                 int durationMs,
                                 const QJsonArray& toolTrace = {});

    void finishCurrentStep(
        const NodeSpec& node,
        int iteration,
        const QJsonObject& rawInput,
        const QJsonObject& filteredInput,
        const QStringList& fwLog,
        const QString& promptRendered,
        const QString& rawOutput,
        const QJsonObject& parsedOutput,
        const QString& routedPort,
        const QJsonObject& nextPayload,
        int tokensIn,
        int tokensOut,
        int durationMs,
        const QJsonValue& varValueOverride = QJsonValue(QJsonValue::Undefined),
        const QString& errorReason = {}
    );
    void finishRun(const QString& status, const QJsonObject& finalOutput = {}, const QString& error = {});

    std::vector<const WireSpec*> outgoingWires(const QString& nodeId, const QString& port) const;
    QString buildUserPrompt(const NodeSpec& node, const QJsonObject& filteredInput, const QJsonObject& ctx) const;
    static bool evaluateSemanticToolSuccess(const NodeSpec& node, const ToolExecResult& res, QString& reasonOut);

    Storage* storage_ = nullptr;          // non-owning (owned by MainWindow)
    LlmClient* llmClient_ = nullptr;      // non-owning (owned by MainWindow)
    CodexToolRunner* toolRunner_ = nullptr; // owned by this

    uint64_t runToken_ = 0;
    bool running_ = false;
    WaitKind waitKind_ = WaitKind::None;

    QString runId_;
    WorkflowRecord workflow_;
    QString mode_ = "sandbox";
    ExecutionRunEnv env_;
    int maxSteps_ = 200; // 0 = unlimited
    int stepIndex_ = 0;

    QString currentNodeId_;
    QString incomingWireId_;
    QJsonObject currentPayload_;
    QString lastStepError_;

    // Mutable execution state (cleared cleanly on new run)
    QJsonObject inputData_;
    QJsonObject vars_;         // Canonical named blackboard (ctx["vars"])
    QJsonObject nodesOutputs_; // Indexed by BOTH node.id and node.agentSlug
    QString lastDeliverable_;
    QJsonObject lastVerdict_;
    QJsonObject loopCtx_;
    QHash<QString, int> nodeVisits_;
    QHash<QString, int> orchRetries_;
    QHash<QString, LoopState> loopStates_;

    // Pending WaitKind::HumanGateNode context
    NodeSpec pendingHumanNode_;
    int pendingHumanIteration_ = 1;
    QJsonObject pendingHumanRawIn_;
    QJsonObject pendingHumanFilteredIn_;
    QStringList pendingHumanFwLog_;
    QElapsedTimer pendingHumanTimer_;

    // Pending WaitKind::ToolNodeApproval context
    std::shared_ptr<PendingToolNodeExec> pendingToolExec_;

    // Active/Suspended Agent/Critic Tool-Calling Session (WaitKind::AgentToolApproval)
    std::shared_ptr<AgentNodeTurnSession> activeAgentSession_;
};

} // namespace af
