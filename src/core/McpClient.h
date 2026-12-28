#pragma once

#include "core/CodexTools.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
#include <cstdint>
#include <functional>
#include <memory>
#include <vector>

namespace af {

struct McpSyncResult {
    bool ok = false;
    QString serverId;
    QString serverName;
    QString serverVersion;
    QString error;
    int toolCount = 0;
    std::vector<McpCachedTool> tools;
};

struct McpServerRuntimeState {
    QString status = "idle"; // "idle" | "connecting" | "connected" | "error"
    QString lastError;
    QString serverVersion;
    int toolCount = 0;
};

struct ResolvedMcpLaunchSpec {
    bool ok = false;
    QString error;
    McpServerConfig resolvedCfg;
    QString pluginSlug;
    QString pluginTrustTier = "untrusted"; // "builtin" | "trusted_local" | "untrusted"
    QString launchFingerprint;             // SHA-256 of resolved command + args + cwd + env + headers
    QStringList activeSecrets;             // Decrypted secret values (len >= 6) for SecretRedactor
};

// Native C++20 MCP Client Runtime v2:
//   - Normalized SQLite persistence via Storage (no app_settings blob races)
//   - Fingerprint-bucketed stdio sessions keyed by (serverId, resolvedLaunchFingerprint)
//   - Full async non-blocking startup/teardown + queued callback dispatch (zero GUI freeze, zero re-entrancy)
//   - Monotonic sessionGen & shared_ptr pending draining (disconnectServer never wedges or leaks timers)
//   - Pre-parse SecretRedactor + 4 MB structuredJson data plane decoupled from 24 KB LLM display output
//   - BatBadBut defense (no cmd.exe .cmd/.bat fallback for untrusted plugins) + cold-start trust fingerprint check
class McpClientManager : public QObject {
    Q_OBJECT
public:
    static McpClientManager& instance();

    // Normalized SQLite persistence helpers (backward-compatible signatures)
    static std::vector<McpServerConfig> loadServers(Storage* storage);
    static void saveServers(Storage* storage, const std::vector<McpServerConfig>& servers);
    static McpServerConfig saveServer(Storage* storage, const McpServerConfig& server);
    static bool deleteServer(Storage* storage, const QString& serverId);

    // Effective enabled gate (enforces parent plugin enabled state across all callers!)
    static bool isServerEffectivelyEnabled(Storage* storage, const McpServerConfig& cfg);

    // Runtime template expansion + LocalRuntimeOverride + cold-start trust fingerprint check
    static ResolvedMcpLaunchSpec resolveLaunchSpec(Storage* storage,
                                                   const McpServerConfig& cfg,
                                                   const QString& workspaceRoot,
                                                   const QString& dataDir,
                                                   bool verifyColdStartFingerprint = true);

    // Cached MCP tools discovered via tools/list
    static std::vector<McpCachedTool> loadCachedTools(Storage* storage, const QString& serverId = {});
    static void saveCachedToolsForServer(Storage* storage,
                                         const QString& serverId,
                                         const std::vector<McpCachedTool>& tools);
    static void removeCachedToolsForServer(Storage* storage, const QString& serverId);

    // Naming & argv helpers
    static QString sanitizeIdentifier(const QString& raw);
    static QString makeQualifiedToolName(const QString& serverName,
                                         const QString& serverId,
                                         const QString& originalToolName,
                                         const QString& pluginSlug = {},
                                         const QString& serverKey = {});
    static QStringList resolveArgsList(const McpServerConfig& cfg);
    static QStringList splitShellArgs(const QString& argsStr);

    // Dual-plane output formatter (pre-parse SecretRedactor + 4MB structuredJson + 24KB display truncation)
    static ToolExecResult formatMcpCallOutput(const QJsonObject& result,
                                              const QString& workspaceRoot,
                                              const QString& dataDir,
                                              int durationMs,
                                              const QStringList& activeSecrets = {});

    // Connect, run initialize -> notifications/initialized -> paginated tools/list, persist cache
    void syncServerTools(Storage* storage,
                         const McpServerConfig& cfg,
                         std::function<void(McpSyncResult)> callback,
                         int timeoutMs = 45000,
                         const QString& workspaceRoot = {},
                         const QString& dataDir = {});

    // Execute tools/call on a configured MCP server (auto-connects into fingerprint bucket on demand!)
    void callTool(Storage* storage,
                  const QString& serverId,
                  const QString& originalToolName,
                  const QJsonObject& args,
                  const QString& workspaceRoot,
                  const QString& dataDir,
                  std::function<void(ToolExecResult)> callback,
                  int timeoutMs = 60000);

    McpServerRuntimeState runtimeState(const QString& serverId) const;
    int activeStdioBucketCount(const QString& serverId = {}) const;
    void disconnectServer(const QString& serverId);
    void disconnectAll();

signals:
    void serverStateChanged(const QString& serverId);

private:
    struct PendingRpc {
        int id = 0;
        QString method;
        QTimer* timer = nullptr;
        std::function<void(bool ok, const QJsonObject& result, const QString& error)> cb;
    };

    struct StdioSession {
        uint64_t sessionGen = 0;
        QString serverId;
        QString bucketKey;
        McpServerConfig cfg;
        QStringList activeSecrets;
        QProcess* proc = nullptr;
        QTimer* startTimer = nullptr;
        void* winJobHandle = nullptr;
        QByteArray readBuf;
        QString stderrTail;
        bool initialized = false;
        bool initializing = false;
        bool closed = false;
        qint64 lastUsedMs = 0;
        QString serverVersion;
        int nextId = 1;
        QHash<int, std::shared_ptr<PendingRpc>> pending;
        std::vector<std::function<void(bool ok, const QString& err)>> readyWaiters;
    };

    struct HttpSession {
        uint64_t sessionGen = 0;
        QString serverId;
        QString launchFingerprint;
        McpServerConfig cfg;
        QStringList activeSecrets;
        QString sessionId;
        bool initialized = false;
        bool initializing = false;
        bool closed = false;
        QString serverVersion;
        int nextId = 1;
        QList<QPointer<QNetworkReply>> activeReplies;
        std::vector<std::function<void(bool ok, const QString& err)>> readyWaiters;
    };

    explicit McpClientManager(QObject* parent = nullptr);
    ~McpClientManager() override;

    QNetworkAccessManager* ensureNam(Storage* storage);
    void evictStaleStdioBucketsForServer(const QString& serverId, const QString& keepBucketKey);
    void teardownStdioSession(const std::shared_ptr<StdioSession>& s, const QString& reason);

    // Stdio internals (keyed by bucketKey = serverId + "::" + launchFingerprint)
    void ensureStdioReady(const ResolvedMcpLaunchSpec& spec,
                          std::function<void(bool ok, const QString& bucketKey, const QString& err)> onReady,
                          int timeoutMs);
    void sendStdioRequest(const QString& bucketKey,
                          const QString& method,
                          const QJsonObject& params,
                          int timeoutMs,
                          std::function<void(bool ok, const QJsonObject& result, const QString& error)> cb);
    void sendStdioNotification(const QString& bucketKey, const QString& method, const QJsonObject& params = {});
    void onStdioReadyRead(const QString& bucketKey, uint64_t sessionGen);
    void dispatchStdioJsonLine(const std::shared_ptr<StdioSession>& s, const QByteArray& jsonBytes);
    void failAllStdioPending(const std::shared_ptr<StdioSession>& s, const QString& reason);

    // HTTP / Streamable HTTP internals
    void ensureHttpReady(Storage* storage,
                         const ResolvedMcpLaunchSpec& spec,
                         std::function<void(bool ok, const QString& err)> onReady,
                         int timeoutMs);
    void sendHttpRpc(Storage* storage,
                     const std::shared_ptr<HttpSession>& sess,
                     int rpcId,
                     const QString& method,
                     const QJsonObject& params,
                     bool isNotification,
                     int timeoutMs,
                     std::function<void(bool ok, const QJsonObject& result, const QString& newSessionId, const QString& error)> cb);

    // Shared paginated tools/list helper
    void fetchToolsListPage(Storage* storage,
                            const ResolvedMcpLaunchSpec& spec,
                            const QString& bucketKey,
                            const QString& cursor,
                            int pageIdx,
                            std::shared_ptr<std::vector<McpCachedTool>> accum,
                            std::function<void(McpSyncResult)> cb,
                            int timeoutMs);

    QHash<QString, std::shared_ptr<StdioSession>> stdioSessions_; // keyed by bucketKey
    QHash<QString, std::shared_ptr<HttpSession>> httpSessions_;   // keyed by serverId
    QHash<QString, McpServerRuntimeState> states_;                // keyed by serverId
    uint64_t nextSessionGen_ = 1;
    QNetworkAccessManager* nam_ = nullptr;
    Storage* lastNamStorage_ = nullptr;
};

} // namespace af
