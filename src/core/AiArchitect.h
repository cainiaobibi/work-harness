#pragma once

#include "core/LlmClient.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QTimer>
#include <optional>
#include <vector>

namespace af {

enum class AiLayer {
    Macro,   // 宏观层：一句话生成/重塑整套工作流 + 自动排版
    Micro,   // 微观层：单独调整、增强或对抗挑战单个节点
    Quality  // 效果层：全面扫描提示词与架构，结合运行轨迹打磨到完美
};

struct AiArchitectConfig {
    QString driver = "api"; // "api" | "cli"
    QString providerId;     // empty = default provider
    QString modelOverride;  // empty = provider default model
    QString cliCommand = "codex exec --skip-git-repo-check -";
    bool bridgeEnabled = true;
    int bridgePort = 47890;

    static AiArchitectConfig load(const Storage& storage);
    void save(Storage& storage) const;
};

struct AuditIssue {
    QString id;
    QString severity = "warn"; // "error" | "warn" | "tip"
    QString category = "prompt"; // "firewall" | "prompt" | "loop" | "contract" | "clarity"
    QString nodeId;
    QString wireId;
    QString title;
    QString reason;
    QString suggestion;

    QJsonObject toJson() const;
    static AuditIssue fromJson(const QJsonObject& obj);
};

struct StaticAuditReport {
    int score = 100;
    std::vector<AuditIssue> issues;
    QJsonObject toJson() const;
};

struct AuditEnvironmentContext {
    QHash<QString, bool> pluginEnabledBySlug;
    QSet<QString> enabledMcpToolKeys;   // "<pluginSlug>:<serverKey>:<toolName>" and qualifiedName
    QSet<QString> enabledLibraryTools;
};

struct GraphPatch {
    QString mode = "patch"; // "replace" | "patch"
    QString workflowName;
    QString summary;
    QString reasoning;
    int scoreBefore = -1;
    int scoreAfter = -1;
    std::vector<AuditIssue> issues;

    WorkflowGraph replacementGraph;
    std::vector<NodeSpec> upsertNodes;
    QStringList removeNodeIds;
    std::vector<WireSpec> upsertWires;
    QStringList removeWireIds;
    bool autoLayout = false;

    bool hasGraphChanges() const;
    QJsonObject toJson() const;
    static GraphPatch fromJson(const QJsonObject& obj, const WorkflowGraph& baseGraph);
};

struct ArchitectResult {
    bool ok = false;
    AiLayer layer = AiLayer::Macro;
    bool autoApply = false;
    QString error;
    QString rawReply;
    QString engineUsed;
    int durationMs = 0;
    int polishRound = 1;
    GraphPatch patch;
};

// Pure C++20 Three-Layer AI Architect & Prompt Perfection Engine (Dual API + CLI Driver).
// Strict RAII: QProcess & QTimer are owned via QPointer and cleaned on finish/cancel/destruction.
class AiArchitect : public QObject {
    Q_OBJECT
public:
    explicit AiArchitect(Storage* storage, LlmClient* llm, QObject* parent = nullptr);
    ~AiArchitect() override;

    bool isBusy() const { return busy_; }
    void cancel();

    // Deterministic 0-Token Core Utilities (instant, offline-capable)
    static void autoLayoutGraph(WorkflowGraph& graph);
    static WorkflowGraph applyGraphPatch(const WorkflowGraph& current, const GraphPatch& patch);
    static StaticAuditReport runStaticAudit(const WorkflowGraph& graph, const AuditEnvironmentContext* envCtx = nullptr);
    static GraphPatch buildStaticAutoFixPatch(const WorkflowGraph& graph);

    // Layer 1 — 宏观层：一句话生成或重塑整个工作流
    void runMacro(const WorkflowGraph& current, const QString& workflowName, const QString& instruction, const AiArchitectConfig& cfg);

    // Layer 2 — 微观层：单独调整或对抗挑战单个节点
    void runMicro(const WorkflowGraph& current, const QString& targetNodeId, const QString& instruction, bool challengeMode, const AiArchitectConfig& cfg);

    // Layer 3 — 效果层：扫描提示词与架构（可结合最近运行轨迹），可选多轮自动磨到完美
    void runQuality(const WorkflowGraph& current,
                    const QString& instruction,
                    const std::optional<RunRecord>& latestRun,
                    bool autoPolishLoop,
                    const AiArchitectConfig& cfg);

signals:
    void statusUpdated(const QString& text);
    void roundPatchReady(const af::ArchitectResult& intermediateResult);
    void finished(const af::ArchitectResult& result);

private:
    void dispatchPrompt(AiLayer layer,
                        const QString& systemPrompt,
                        const QString& userPrompt,
                        const WorkflowGraph& baseGraph,
                        const AiArchitectConfig& cfg,
                        bool autoApply,
                        int polishRound,
                        int maxPolishRounds,
                        const QString& qualityInstruction,
                        const std::optional<RunRecord>& latestRun);

    void dispatchViaApi(const QString& systemPrompt,
                        const QString& userPrompt,
                        const AiArchitectConfig& cfg,
                        quint64 token,
                        std::function<void(bool ok, const QString& text, const QString& err, int ms, const QString& engineLabel)> done);

    void dispatchViaCli(const QString& systemPrompt,
                        const QString& userPrompt,
                        const AiArchitectConfig& cfg,
                        quint64 token,
                        std::function<void(bool ok, const QString& text, const QString& err, int ms, const QString& engineLabel)> done);

    void cleanupActiveProcess();

    Storage* storage_ = nullptr;
    LlmClient* llm_ = nullptr;
    bool busy_ = false;
    quint64 reqToken_ = 0;
    QPointer<QProcess> activeProc_;
    QPointer<QTimer> activeTimeout_;
};

} // namespace af
