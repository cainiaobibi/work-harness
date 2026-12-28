#pragma once

#include "core/LlmClient.h"
#include "core/Models.h"

#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QSet>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <functional>
#include <memory>
#include <vector>

namespace af {

struct PlanStepItem {
    QString step;
    QString status = "pending"; // "pending" | "in_progress" | "completed"
};

struct ToolDescriptor {
    QString name;
    QString titleZh;
    QString briefZh;
    bool mutating = false;
};

enum class ToolSafetyLevel {
    ReadOnly,
    WorkspaceWrite,
    HighRisk
};

enum class ApprovalDecision {
    Allow,
    RequireApproval,
    Deny
};

struct ToolSafetyAssessment {
    ToolSafetyLevel level = ToolSafetyLevel::ReadOnly;
    ApprovalDecision decision = ApprovalDecision::Allow;
    QString reason;
    QString preview;
};

struct ToolExecResult {
    bool ok = false;
    QString output;
    QString rawText;                       // Un-truncated data-plane output (capped at 4 MB, redacted before JSON parse)
    QJsonValue structuredJson = QJsonValue(QJsonValue::Undefined); // Parsed JSON object/array from rawText BEFORE 24KB LLM truncation
    QString error;
    int durationMs = 0;
    QStringList imageDataUrls;             // Populated by view_image / browser_inspect / computer_use
    QString savedImagePath;                // Saved local PNG path for inline chat thumbnail preview
    bool hasPlanUpdate = false;            // Populated by update_plan
    QString planExplanation;
    std::vector<PlanStepItem> planItems;
};

class PersistentAiBrowser;
class Storage;

class CodexToolRunner : public QObject {
    Q_OBJECT
public:
    explicit CodexToolRunner(LlmClient* llmClient, Storage* storage = nullptr, QObject* parent = nullptr);
    ~CodexToolRunner() override;

    void setStorage(Storage* storage) { storage_ = storage; }

    // Catalog & JSON Schemas modeled directly on openai/codex
    static const std::vector<ToolDescriptor>& catalog();
    static std::vector<ToolSpecDef> buildToolSpecs(const QSet<QString>& disabledTools = {});

    // Safety classification & Codex approval policy ("auto" | "ask" | "readonly") + execution environment ("sandbox" | "local")
    static ToolSafetyAssessment assessSafety(const ToolCallRequest& call,
                                             const QString& workspaceRoot,
                                             const QString& approvalPolicy,
                                             const QString& executionEnv = "sandbox",
                                             const QStringList& extraReadOnlyRoots = {},
                                             const QStringList& writeProtectedRoots = {});
    static ToolSafetyAssessment assessCustomToolSafety(const CustomToolRecord& rec,
                                                       const ToolCallRequest& call,
                                                       const QString& approvalPolicy,
                                                       const QString& executionEnv = "sandbox");
    static ToolSafetyAssessment assessMcpToolSafety(const McpCachedTool& tool,
                                                    const QString& approvalOverride,
                                                    const ToolCallRequest& call,
                                                    const QString& approvalPolicy,
                                                    const QString& executionEnv = "sandbox",
                                                    const QString& pluginTrustTier = "untrusted");

    // Concise one-line UI label for live tool trace
    static QString formatCallSummary(const ToolCallRequest& call, const QString& workspaceRoot);

    // Path resolution & workspace boundary check
    static QString resolveWorkspacePath(const QString& rawPath, const QString& workspaceRoot);
    static bool isPathInsideWorkspace(const QString& absPath, const QString& workspaceRoot);
    static QString truncateMiddle(const QString& text, int maxChars);
    static QString unwrapSearchUrl(const QString& rawUrl);

    // Unified async execution (instant for native C++20 tools, non-blocking for shell_command, web_search & web_fetch)
    void execute(const ToolCallRequest& call,
                 const QString& workspaceRoot,
                 std::function<void(ToolExecResult)> callback,
                 const QString& executionEnv = "sandbox");

    // Execute a user-defined custom tool (CLI/PowerShell command template or HTTP/Webhook endpoint)
    void executeCustomTool(const CustomToolRecord& rec,
                           const QJsonObject& args,
                           const QString& workspaceRoot,
                           std::function<void(ToolExecResult)> callback,
                           const QString& executionEnv = "sandbox");

    void cancel();

private:
    ToolExecResult runReadFile(const QJsonObject& args, const QString& workspaceRoot) const;
    ToolExecResult runListDir(const QJsonObject& args, const QString& workspaceRoot) const;
    ToolExecResult runGrepFiles(const QJsonObject& args, const QString& workspaceRoot) const;
    ToolExecResult runApplyPatch(const QJsonObject& args, const QString& workspaceRoot) const;
    ToolExecResult runWriteFile(const QJsonObject& args, const QString& workspaceRoot) const;
    ToolExecResult runUpdatePlan(const QJsonObject& args) const;
    ToolExecResult runViewImage(const QJsonObject& args, const QString& workspaceRoot) const;

    void runShellCommand(const QJsonObject& args,
                         const QString& workspaceRoot,
                         const QString& executionEnv,
                         std::function<void(ToolExecResult)> callback);
    void runWebSearch(const QJsonObject& args,
                      std::function<void(ToolExecResult)> callback);
    void runWebFetch(const QJsonObject& args,
                     std::function<void(ToolExecResult)> callback);
    void runBrowserInspect(const QJsonObject& args,
                           const QString& workspaceRoot,
                           std::function<void(ToolExecResult)> callback);

    QNetworkAccessManager* ensureWebNam();
    void cleanupActiveProcess();

    LlmClient* llmClient_ = nullptr; // non-owning
    Storage* storage_ = nullptr;     // non-owning (optional: web_search keys & proxy config)
    quint64 execToken_ = 0;
    QPointer<QProcess> activeProc_;
    QPointer<QTimer> activeTimer_;
    std::shared_ptr<void> activeProcJob_; // Win32 Job Object handle for killing full child process tree on timeout/cancel
    QPointer<QNetworkReply> activeWebReply_;
    QPointer<QNetworkAccessManager> webNam_; // Proxy-aware NAM for external web_search / web_fetch
    QPointer<PersistentAiBrowser> aiBrowser_; // Persistent hot CDP browser pool (owned by this)
};

} // namespace af
