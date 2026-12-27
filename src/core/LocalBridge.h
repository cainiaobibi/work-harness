#pragma once

#include "core/AiArchitect.h"
#include "core/Models.h"

#include <QJsonObject>
#include <QObject>
#include <QTcpServer>
#include <functional>

namespace af {

// Ultra-lightweight localhost-only (127.0.0.1) HTTP/JSON bridge server.
// Allows external AI assistants (Antigravity / Codex CLI / Claude Code) to inspect,
// patch, auto-layout, audit, and trigger runs on the live desktop canvas in real time.
class LocalBridgeServer : public QObject {
    Q_OBJECT
public:
    struct Handlers {
        std::function<QJsonObject()> getHealth;
        std::function<QJsonObject()> getWorkflow;
        std::function<QJsonObject(const QJsonObject& body)> applyPatch;
        std::function<QJsonObject()> runAudit;
        std::function<QJsonObject()> getLatestRun;
        std::function<QJsonObject(const QJsonObject& body)> triggerRun;
        std::function<QJsonObject()> getActiveThread;
        std::function<QJsonObject(const QString& threadId)> getThreadTurns;
        std::function<QJsonObject(const QString& threadId)> getThreadContextState;
        std::function<QJsonObject(const QString& threadId)> stopThread;
    };

    explicit LocalBridgeServer(QObject* parent = nullptr);
    ~LocalBridgeServer() override;

    void setHandlers(Handlers handlers) { handlers_ = std::move(handlers); }
    bool start(quint16 port);
    void stop();

    bool isListening() const { return server_ && server_->isListening(); }
    quint16 port() const { return server_ ? server_->serverPort() : 0; }
    QString lastError() const { return lastError_; }

private:
    void onNewConnection();
    void handleHttpRequest(QTcpSocket* sock, const QByteArray& rawRequest);
    static void sendJsonResponse(QTcpSocket* sock, int statusCode, const QByteArray& statusText, const QJsonObject& payload);

    QTcpServer* server_ = nullptr; // owned by this
    Handlers handlers_;
    QString lastError_;
};

} // namespace af
