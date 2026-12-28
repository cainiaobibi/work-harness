#pragma once

#include <QHash>
#include <QJsonObject>
#include <QObject>
#include <QTcpServer>
#include <QTimer>
#include <QUrlQuery>
#include <functional>

namespace af {

struct BridgeAuthCheckResult {
    bool allowed = false;
    bool minimalHealthOnly = false; // Unauthenticated GET /api/health returns stripped {ok,version}
    int httpStatus = 403;
    QString error;
};

// Hardened localhost-only (127.0.0.1) async HTTP/JSON bridge server.
// Security invariants (v2.1):
//   - Strict Host header allowlist (127.0.0.1:<port> / localhost:<port>) -> blocks DNS rebinding
//   - Rejects browser Origin / cross-site Sec-Fetch-Site headers -> blocks browser CSRF
//   - Enforces Content-Type: application/json on mutating requests -> blocks text/plain simple-POST
//   - Per-instance 256-bit local bearer token stored with owner-only Win32 Protected DACL / POSIX 0600
//     at %LOCALAPPDATA%/AgentFlowHarness/bridge_token_<port>
class LocalBridgeServer : public QObject {
    Q_OBJECT
public:
    using RespondFn = std::function<void(int statusCode, const QJsonObject& payload)>;
    using RouteHandler = std::function<void(const QString& method,
                                            const QString& path,
                                            const QUrlQuery& query,
                                            const QJsonObject& body,
                                            RespondFn respond)>;

    explicit LocalBridgeServer(QObject* parent = nullptr);
    ~LocalBridgeServer() override;

    void setRouteHandler(RouteHandler handler) { routeHandler_ = std::move(handler); }
    bool start(quint16 port);
    void stop();

    bool isListening() const { return server_ && server_->isListening(); }
    quint16 port() const { return server_ ? server_->serverPort() : 0; }
    QString authToken() const { return authToken_; }
    QString tokenFilePath() const { return tokenFilePath_; }
    QString lastError() const { return lastError_; }

    // Pure deterministic request-header validator (unit-tested in --self-test-tools)
    static BridgeAuthCheckResult validateRequestHeaders(const QString& method,
                                                        const QString& path,
                                                        const QHash<QString, QString>& lowerHeaders,
                                                        bool hasBody,
                                                        quint16 listeningPort,
                                                        const QString& expectedToken);

private:
    void onNewConnection();
    void handleHttpRequest(QTcpSocket* sock, QTimer* guardTimer, const QByteArray& rawRequest);
    static void sendJsonResponse(QTcpSocket* sock, int statusCode, const QJsonObject& payload);
    static QByteArray statusReasonPhrase(int statusCode);

    QTcpServer* server_ = nullptr; // owned by this
    RouteHandler routeHandler_;
    QString authToken_;
    QString tokenFilePath_;
    QString lastError_;
};

} // namespace af
