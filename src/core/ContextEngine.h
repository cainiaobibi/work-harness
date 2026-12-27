#pragma once

#include "core/LlmClient.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QJsonObject>
#include <QMap>
#include <QSet>
#include <QString>
#include <QStringList>
#include <vector>

namespace af {

struct WorkingGraphNode {
    QString id;
    QString type = "finding"; // goal | subgoal | finding | hypothesis | deadend | plan | answer
    QString content;
    QStringList parents;
    QString status;
    QString source;
    QMap<QString, QString> extraAttrs;
    int version = 1;
    bool removed = false;

    QJsonObject toJson() const;
    static WorkingGraphNode fromJson(const QJsonObject& obj);
};

struct GraphOpResult {
    QString strippedText;
    int nodesAdded = 0;
    int nodesEdited = 0;
    int nodesRemoved = 0;
    std::vector<int> foldedTurns;
    std::vector<int> unfoldedTurns;
    QStringList errors;
    bool graphMutated = false;
};

struct ContextTurn {
    int turnNo = 0;
    QString assistantText; // Cleaned (stripped of <graph>) assistant text
    std::vector<ToolCallRequest> toolCalls;
    std::vector<AgentChatMessage> toolResults; // role == "tool"
    bool folded = false;
    QString foldNote;
    bool explicitlyUnfolded = false; // Restored even if <= compactedThroughTurn
    int rawChars = 0;
    QString createdAt;

    QJsonObject toJson() const;
    static ContextTurn fromJson(const QJsonObject& obj, int turnNo, bool folded,
                                const QString& foldNote, int rawChars, const QString& createdAt);
};

struct ContextTelemetry {
    int estimatedTokens = 0;
    int windowBudgetTokens = 56000;
    double usageRatio = 0.0;
    int totalTurns = 0;
    int activeTurns = 0;
    int foldedTurns = 0;
    int compactedThroughTurn = 0;
    int compactionCount = 0;
    int graphNodeCount = 0;
    int projectMemoryCount = 0;
    int rawCharsTotal = 0;
    int activeCharsTotal = 0;
};

// Pure C++20 Three-in-One Universal Context Self-Management Engine:
//   1. Self-Context (XMU DeepLIT): Editable <graph> working graph + reversible whole-turn fold/unfold
//   2. REMORY-Inspired Decoupled Residual Compaction: Stage-1 Summary + Stage-2 Residual Diff (Full - Summary)
//      persisted in SQLite with lossless turn archive + cross-session project experience memory
//   3. Model-Agnostic & Prefix-Cache-Friendly: 0 extra VRAM, works identically across llama.cpp / OpenAI / Anthropic / Gemini
class ContextEngine {
public:
    ContextEngine() = default;

    // Bind to SQLite storage and restore any persisted thread graph, turns, compaction checkpoint & project memories
    void loadSession(Storage* storage, const QString& projectId, const QString& threadId, int windowBudgetTokens = 56000);
    void resetInMemory();
    // Mark all currently loaded turns as belonging to prior completed user prompts (stay archived & unfoldable, never placed after new user prompt!)
    void markPriorSessionBoundary();

    // Auto-fold bulky old turns (e.g. large write_file/read_file) during long runs when model forgets to fold manually
    int autoFoldBulkyTurns(int keepRecentTurns = 6, int minRawChars = 3500);

    // Token estimation (CJK-aware, accurate for mixed Chinese + code)
    static int estimateTokens(const QString& text);
    static int estimateMessageTokens(const AgentChatMessage& msg);
    static int estimateMessagesTokens(const std::vector<AgentChatMessage>& msgs);

    // Protocol instructions injected into the stable system prompt (prefix-cache friendly)
    static QString buildContextProtocolPrompt(bool enableSubagentTool, bool enableMemoryTool);
    QString formatProjectMemoriesSection() const;

    // Parse & apply <graph> ops (add/edit/link/remove/fold/unfold) from raw assistant text and return clean prose
    GraphOpResult applyModelReply(const QString& rawAssistantText);

    // Lossless turn lifecycle (H_t vs F_t)
    int beginTurn(const QString& cleanedAssistantText, const std::vector<ToolCallRequest>& toolCalls);
    void appendToolResultToTurn(int turnNo, const AgentChatMessage& toolMsg);
    void commitTurnToStorage(int turnNo);

    // Reversible whole-turn fold / unfold
    bool foldTurn(int turnNo, const QString& note, QString* errOut = nullptr);
    bool unfoldTurn(int turnNo, QString* errOut = nullptr);

    // Lossless raw turn inspection (for unfold_turn tool, reads RAM or SQLite even after compaction)
    QString inspectRawTurn(int turnNo, int maxChars = 16000) const;

    // Working graph serialization & deterministic Harness milestone upsert (0 extra LLM tokens)
    void upsertSystemGraphNode(const QString& id, const QString& type, const QString& content, const QString& source = {});
    QString serializeGraphXml() const;
    int activeGraphNodeCount() const;

    // Prefix-cache-friendly message assembly: c_t = System(+ProjMem) | Checkpoint(Summary+Residual) | History(F_t) | <graph>+Telemetry
    std::vector<AgentChatMessage> assembleMessages(
        const QString& systemPrompt,
        const std::vector<ThreadMessage>& priorThreadHistory,
        const AgentChatMessage& currentUserMessage,
        int staleGraphRounds = 0) const;

    // Telemetry & high-watermark checks
    ContextTelemetry computeTelemetry(const std::vector<AgentChatMessage>& assembled) const;
    bool shouldTriggerAutoCompaction(const std::vector<AgentChatMessage>& assembled, int keepRecentTurns = 3) const;
    int computeCompactionCutoffTurn(int keepRecentTurns = 3) const;

    // 2-Stage REMORY-Inspired Decoupled Residual Compaction (Stage 1: Summary, Stage 2: Residual Diff = Full - Summary)
    QString buildCompactionSliceText(int throughTurn, int maxChars = 72000) const;
    static QString buildStage1SummarySystemPrompt();
    static QString buildStage1SummaryUserPrompt(const QString& rawSliceText, const QString& currentGraphXml);
    static QString buildStage2ResidualSystemPrompt();
    static QString buildStage2ResidualUserPrompt(const QString& rawSliceText, const QString& stage1Summary);

    // Persist checkpoint atomically to SQLite (all compacted turns remain 100% lossless in context_turns!)
    void installCompactionCheckpoint(int throughTurn, const QString& summary, const QString& residualDiff);

    // Save cross-session project experience memory
    ProjectMemoryRecord saveProjectMemory(const QString& category, const QString& content, bool pinned = false);
    const std::vector<ProjectMemoryRecord>& projectMemories() const { return projectMemories_; }

    // Human-readable report for /context and /compact UI cards
    QString formatStatusReport(const ContextTelemetry& telemetry) const;

    // Accessors
    int windowBudgetTokens() const { return windowBudgetTokens_; }
    void setWindowBudgetTokens(int tokens) { windowBudgetTokens_ = qBound(8192, tokens, 1000000); }
    int compactedThroughTurn() const { return compactedThroughTurn_; }
    int compactionCount() const { return compactionCount_; }
    const QString& compactionSummary() const { return compactionSummary_; }
    const QString& residualDiff() const { return residualDiff_; }
    int totalTurnCount() const { return static_cast<int>(turns_.size()); }
    int latestTurnNo() const { return turns_.empty() ? 0 : turns_.back().turnNo; }
    QStringList recentUsedToolNames(int maxTurns = 10) const;

private:
    ContextTurn* findTurn(int turnNo);
    const ContextTurn* findTurn(int turnNo) const;
    QJsonObject serializeGraphJson() const;
    void loadGraphJson(const QJsonObject& obj);
    void persistState();
    QString buildTelemetryFooter(const std::vector<AgentChatMessage>& draftMsgs, int staleGraphRounds) const;

    Storage* storage_ = nullptr; // non-owning
    QString projectId_;
    QString threadId_;
    int windowBudgetTokens_ = 56000;

    // Working Graph (G_t)
    QStringList nodeOrder_;
    QMap<QString, WorkingGraphNode> nodes_;

    // Lossless History (H_t) with per-turn folded state -> Active View (F_t)
    std::vector<ContextTurn> turns_;
    int nextTurnNo_ = 1;
    int priorSessionMaxTurnNo_ = 0; // Turns <= this belong to earlier completed user prompts (archived; placed BEFORE new user prompt only if explicitly unfolded)

    // REMORY-Inspired Checkpoint (Summary + Residual Diff)
    QString compactionSummary_;
    QString residualDiff_;
    int compactedThroughTurn_ = 0;
    int compactionCount_ = 0;

    // Cross-session Project Experience Residual
    std::vector<ProjectMemoryRecord> projectMemories_;
};

} // namespace af
