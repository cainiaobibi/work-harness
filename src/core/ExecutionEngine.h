#pragma once

#include "core/LlmClient.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QElapsedTimer>
#include <QHash>
#include <QObject>
#include <cstdint>
#include <optional>
#include <vector>

namespace af {

class ExecutionEngine : public QObject {
    Q_OBJECT
public:
    ExecutionEngine(Storage* storage, LlmClient* llmClient, QObject* parent = nullptr);
    ~ExecutionEngine() override = default;

    bool isRunning() const { return running_; }
    bool isWaitingHuman() const { return waitingHuman_; }
    QString currentRunId() const { return runId_; }

    void startRun(const WorkflowRecord& workflow, const QString& mode, const QJsonObject& inputData, int maxSteps = 40);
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
    struct LoopState {
        QStringList items;
        int index = 0;
        QStringList results;
    };

    void stepNext();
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
        int durationMs
    );
    void finishRun(const QString& status, const QJsonObject& finalOutput = {}, const QString& error = {});

    std::vector<const WireSpec*> outgoingWires(const QString& nodeId, const QString& port) const;
    QString buildUserPrompt(const NodeSpec& node, const QJsonObject& filteredInput, const QJsonObject& ctx) const;

    Storage* storage_ = nullptr;     // non-owning (owned by MainWindow)
    LlmClient* llmClient_ = nullptr; // non-owning (owned by MainWindow)

    uint64_t runToken_ = 0;
    bool running_ = false;
    bool waitingHuman_ = false;

    QString runId_;
    WorkflowRecord workflow_;
    QString mode_ = "sandbox";
    int maxSteps_ = 40;
    int stepIndex_ = 0;

    QString currentNodeId_;
    QString incomingWireId_;
    QJsonObject currentPayload_;

    // Mutable execution state (all value types, cleared cleanly on new run)
    QJsonObject inputData_;
    QJsonObject nodesOutputs_;
    QString lastDeliverable_;
    QJsonObject lastVerdict_;
    QJsonObject loopCtx_;
    QHash<QString, int> nodeVisits_;
    QHash<QString, int> orchRetries_;
    QHash<QString, LoopState> loopStates_;

    // Pending human gate context
    NodeSpec pendingHumanNode_;
    int pendingHumanIteration_ = 1;
    QJsonObject pendingHumanRawIn_;
    QJsonObject pendingHumanFilteredIn_;
    QStringList pendingHumanFwLog_;
    QElapsedTimer pendingHumanTimer_;
};

} // namespace af
