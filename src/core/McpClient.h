#pragma once

#include "core/CodexTools.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QHash>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QProcess>
#include <QString>
#include <QStringList>
#include <QTimer>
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

// Native C++20 MCP Client Runtime supporting BOTH:
//   - stdio transport (newline-delimited JSON-RPC 2.0 + Content-Length fallback, Windows .cmd resolution, Job Object cleanup)
//   - Streamable HTTP / SSE transport (JSON-RPC 2.0 POST + Mcp-Session-Id + text/event-stream parsing + loopback proxy bypass)
// Integrates with AgentFlowHarness's Zero-Preload Tool Library so even 200+ tool servers (like REA)
// consume near-zero prompt tokens until the agent activates specific tools on demand via `search_tools`.
class McpClientManager : public QObject {
    Q_OBJECT
public:
    static McpClientManager& instance();

    // Persistence (DPAPI-protected envJson & headersJson, backward-compatible with legacy mcp_servers_json)
    static std::vector<McpServerConfig> loadServers(Storage* storage);
    static void saveServers(Storage* storage, const std::vector<McpServerConfig>& servers);

    // Cached MCP tools discovered via tools/list (0ms instant startup & search_tools indexing)
    static std::vector<McpCachedTool> loadCachedTools(Storage* storage, const QString& serverId = {});
    static void saveCachedToolsForServer(Storage* storage,
                                         const QString& serverId,
                                         const std::vector<McpCachedTool>& tools);
    static void removeCachedToolsForServer(Storage* storage, const QString& serverId);

    // Naming & argv helpers
    static QString sanitizeIdentifier(const QString& raw);
    static QString makeQualifiedToolName(const QString& serverName,
                                         const QString& serverId,
                                         const QString& originalToolName);
    static QStringList resolveArgsList(const McpServerConfig& cfg);
    static QStringList splitShellArgs(const QString& argsStr);

    // Connect, run initialize -> notifications/initialized -> paginated tools/list, persist cache
    void syncServerTools(Storage* storage,
                         const McpServerConfig& cfg,
                         std::function<void(McpSyncResult)> callback,
                         int timeoutMs = 45000);

    // Execute tools/call on a configured MCP server (auto-connects on demand!)
    void callTool(Storage* storage,
                  const QString& serverId,
                  const QString& originalToolName,
                  const QJsonObject& args,
                  const QString& workspaceRoot,
                  const QString& dataDir,
                  std::function<void(ToolExecResult)> callback,
                  int timeoutMs = 60000);

    McpServerRuntimeState runtimeState(const QString& serverId) const;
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
        McpServerConfig cfg;
        QProcess* proc = nullptr;
        void* winJobHandle = nullptr;
        QByteArray readBuf;
        QString stderrTail;
        bool initialized = false;
        bool initializing = false;
        QString serverVersion;
        int nextId = 1;
        QHash<int, std::shared_ptr<PendingRpc>> pending;
        std::vector<std::function<void(bool ok, const QString& err)>> readyWaiters;
    };

    struct HttpSession {
        McpServerConfig cfg;
        QString sessionId;
        bool initialized = false;
        bool initializing = false;
        QString serverVersion;
        int nextId = 1;
        std::vector<std::function<void(bool ok, const QString& err)>> readyWaiters;
    };

    explicit McpClientManager(QObject* parent = nullptr);
    ~McpClientManager() override;

    QNetworkAccessManager* ensureNam(Storage* storage);

    // Stdio internals
    void ensureStdioReady(const McpServerConfig& cfg,
                          std::function<void(bool ok, const QString& err)> onReady,
                          int timeoutMs);
    void sendStdioRequest(const QString& serverId,
                          const QString& method,
                          const QJsonObject& params,
                          int timeoutMs,
                          std::function<void(bool ok, const QJsonObject& result, const QString& error)> cb);
    void sendStdioNotification(const QString& serverId, const QString& method, const QJsonObject& params = {});
    void onStdioReadyRead(const QString& serverId);
    void dispatchStdioJsonLine(const QString& serverId, const QByteArray& jsonBytes);
    void failAllStdioPending(const QString& serverId, const QString& reason);

    // HTTP / Streamable HTTP internals
    void ensureHttpReady(Storage* storage,
                         const McpServerConfig& cfg,
                         std::function<void(bool ok, const QString& err)> onReady,
                         int timeoutMs);
    void sendHttpRpc(Storage* storage,
                     const McpServerConfig& cfg,
                     const QString& sessionId,
                     int rpcId,
                     const QString& method,
                     const QJsonObject& params,
                     bool isNotification,
                     int timeoutMs,
                     std::function<void(bool ok, const QJsonObject& result, const QString& newSessionId, const QString& error)> cb);

    // Shared paginated tools/list helper
    void fetchToolsListPage(Storage* storage,
                            const McpServerConfig& cfg,
                            const QString& cursor,
                            int pageIdx,
                            std::shared_ptr<std::vector<McpCachedTool>> accum,
                            std::function<void(McpSyncResult)> cb,
                            int timeoutMs);

    static ToolExecResult formatMcpCallOutput(const QJsonObject& result,
                                              const QString& workspaceRoot,
                                              const QString& dataDir,
                                              int durationMs);

    QHash<QString, std::shared_ptr<StdioSession>> stdioSessions_;
    QHash<QString, std::shared_ptr<HttpSession>> httpSessions_;
    QHash<QString, McpServerRuntimeState> states_;
    QNetworkAccessManager* nam_ = nullptr;
    Storage* lastNamStorage_ = nullptr;
};

} // namespace af
