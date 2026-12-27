#pragma once

#include <QJsonObject>
#include <QObject>
#include <QTcpServer>
#include <QTimer>
#include <QUrlQuery>
#include <functional>

namespace af {

// Ultra-lightweight localhost-only (127.0.0.1) async HTTP/JSON bridge server.
// Exposes the full AgentFlowHarness desktop control plane to external AI assistants
// (Antigravity / Codex CLI / Claude Code / MCP clients) in real time.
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
    QString lastError() const { return lastError_; }

private:
    void onNewConnection();
    void handleHttpRequest(QTcpSocket* sock, QTimer* guardTimer, const QByteArray& rawRequest);
    static void sendJsonResponse(QTcpSocket* sock, int statusCode, const QJsonObject& payload);
    static QByteArray statusReasonPhrase(int statusCode);

    QTcpServer* server_ = nullptr; // owned by this
    RouteHandler routeHandler_;
    QString lastError_;
};

} // namespace af
