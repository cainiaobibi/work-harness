#include "core/LocalBridge.h"

#include <QHostAddress>
#include <QJsonDocument>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>

namespace af {

LocalBridgeServer::LocalBridgeServer(QObject* parent)
    : QObject(parent), server_(new QTcpServer(this)) {
    connect(server_, &QTcpServer::newConnection, this, &LocalBridgeServer::onNewConnection);
}

LocalBridgeServer::~LocalBridgeServer() {
    stop();
}

bool LocalBridgeServer::start(quint16 port) {
    stop();
    lastError_.clear();
    if (!server_->listen(QHostAddress::LocalHost, port)) {
        lastError_ = server_->errorString();
        return false;
    }
    return true;
}

void LocalBridgeServer::stop() {
    if (server_ && server_->isListening()) {
        server_->close();
    }
}

void LocalBridgeServer::onNewConnection() {
    while (server_->hasPendingConnections()) {
        QTcpSocket* sock = server_->nextPendingConnection();
        if (!sock) continue;

        auto buffer = std::make_shared<QByteArray>();
        auto handled = std::make_shared<bool>(false);

        // Guard against stalled clients (clean up after 5s)
        auto* guardTimer = new QTimer(sock);
        guardTimer->setSingleShot(true);
        connect(guardTimer, &QTimer::timeout, sock, [sock]() { sock->disconnectFromHost(); });
        guardTimer->start(5000);

        connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        connect(sock, &QTcpSocket::readyRead, this, [this, sock, buffer, handled]() {
            if (*handled) return;
            buffer->append(sock->readAll());
            if (buffer->size() > 4 * 1024 * 1024) { // 4 MB safety ceiling
                *handled = true;
                sendJsonResponse(sock, 413, "Payload Too Large", {{"ok", false}, {"error", "Payload too large"}});
                return;
            }

            const int headerEnd = buffer->indexOf("\r\n\r\n");
            if (headerEnd < 0) return;

            int contentLen = 0;
            const QList<QByteArray> headerLines = buffer->left(headerEnd).split('\n');
            for (const QByteArray& rawLine : headerLines) {
                const QByteArray line = rawLine.trimmed();
                if (line.toLower().startsWith("content-length:")) {
                    contentLen = line.mid(15).trimmed().toInt();
                }
            }

            const int totalExpected = headerEnd + 4 + qMax(0, contentLen);
            if (buffer->size() < totalExpected) return;

            *handled = true;
            handleHttpRequest(sock, buffer->left(totalExpected));
        });
    }
}

void LocalBridgeServer::handleHttpRequest(QTcpSocket* sock, const QByteArray& rawRequest) {
    const int headerEnd = rawRequest.indexOf("\r\n\r\n");
    const QByteArray head = (headerEnd >= 0) ? rawRequest.left(headerEnd) : rawRequest;
    const QByteArray bodyBytes = (headerEnd >= 0) ? rawRequest.mid(headerEnd + 4) : QByteArray();

    const int firstLineEnd = head.indexOf("\r\n");
    const QByteArray reqLine = (firstLineEnd >= 0) ? head.left(firstLineEnd) : head;
    const QList<QByteArray> parts = reqLine.split(' ');
    if (parts.size() < 2) {
        sendJsonResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Malformed HTTP request"}});
        return;
    }

    const QString method = QString::fromLatin1(parts[0]).toUpper();
    QString path = QString::fromUtf8(parts[1]);
    const int qIdx = path.indexOf('?');
    if (qIdx >= 0) path = path.left(qIdx);

    if (method == "OPTIONS") {
        sendJsonResponse(sock, 200, "OK", {{"ok", true}});
        return;
    }

    QJsonObject bodyObj;
    if (!bodyBytes.trimmed().isEmpty()) {
        const QJsonDocument doc = QJsonDocument::fromJson(bodyBytes);
        if (!doc.isObject()) {
            sendJsonResponse(sock, 400, "Bad Request", {{"ok", false}, {"error", "Request body must be a JSON object"}});
            return;
        }
        bodyObj = doc.object();
    }

    if (method == "GET" && path == "/api/health") {
        sendJsonResponse(sock, 200, "OK", handlers_.getHealth ? handlers_.getHealth() : QJsonObject{{"ok", true}});
        return;
    }
    if (method == "GET" && path == "/api/workflow") {
        sendJsonResponse(sock, 200, "OK", handlers_.getWorkflow ? handlers_.getWorkflow() : QJsonObject{{"ok", false}});
        return;
    }
    if (method == "POST" && path == "/api/workflow/apply") {
        if (!handlers_.applyPatch) {
            sendJsonResponse(sock, 503, "Service Unavailable", {{"ok", false}, {"error", "Handler unavailable"}});
            return;
        }
        const QJsonObject res = handlers_.applyPatch(bodyObj);
        const bool ok = res.value("ok").toBool(false);
        sendJsonResponse(sock, ok ? 200 : 400, ok ? "OK" : "Bad Request", res);
        return;
    }
    if (method == "GET" && path == "/api/audit") {
        sendJsonResponse(sock, 200, "OK", handlers_.runAudit ? handlers_.runAudit() : QJsonObject{{"ok", false}});
        return;
    }
    if (method == "GET" && path == "/api/runs/latest") {
        sendJsonResponse(sock, 200, "OK", handlers_.getLatestRun ? handlers_.getLatestRun() : QJsonObject{{"ok", false}});
        return;
    }
    if (method == "POST" && path == "/api/workflow/run") {
        if (!handlers_.triggerRun) {
            sendJsonResponse(sock, 503, "Service Unavailable", {{"ok", false}, {"error", "Handler unavailable"}});
            return;
        }
        const QJsonObject res = handlers_.triggerRun(bodyObj);
        const bool ok = res.value("ok").toBool(false);
        sendJsonResponse(sock, ok ? 200 : 400, ok ? "OK" : "Bad Request", res);
        return;
    }
    if (method == "GET" && path == "/api/threads/active") {
        sendJsonResponse(sock, 200, "OK", handlers_.getActiveThread ? handlers_.getActiveThread() : QJsonObject{{"ok", false}});
        return;
    }
    if (path.startsWith("/api/threads/")) {
        const QString tail = path.mid(QString("/api/threads/").size());
        const QStringList segs = tail.split('/', Qt::SkipEmptyParts);
        if (segs.size() == 2) {
            const QString tid = QUrl::fromPercentEncoding(segs[0].toUtf8());
            const QString sub = segs[1];
            if (method == "GET" && sub == "turns") {
                sendJsonResponse(sock, 200, "OK", handlers_.getThreadTurns ? handlers_.getThreadTurns(tid) : QJsonObject{{"ok", false}});
                return;
            }
            if (method == "GET" && sub == "context-state") {
                sendJsonResponse(sock, 200, "OK", handlers_.getThreadContextState ? handlers_.getThreadContextState(tid) : QJsonObject{{"ok", false}});
                return;
            }
            if (method == "POST" && sub == "stop") {
                if (!handlers_.stopThread) {
                    sendJsonResponse(sock, 503, "Service Unavailable", {{"ok", false}, {"error", "Handler unavailable"}});
                    return;
                }
                const QJsonObject res = handlers_.stopThread(tid);
                const bool ok = res.value("ok").toBool(false);
                sendJsonResponse(sock, ok ? 200 : 400, ok ? "OK" : "Bad Request", res);
                return;
            }
        }
    }

    sendJsonResponse(sock, 404, "Not Found", {
        {"ok", false},
        {"error", QString("Unknown endpoint: %1 %2").arg(method, path)},
        {"endpoints", QJsonArray{
            "GET /api/health", "GET /api/workflow", "POST /api/workflow/apply",
            "GET /api/audit", "GET /api/runs/latest", "POST /api/workflow/run",
            "GET /api/threads/active", "GET /api/threads/<id>/turns",
            "GET /api/threads/<id>/context-state", "POST /api/threads/<id>/stop"
        }}
    });
}

void LocalBridgeServer::sendJsonResponse(QTcpSocket* sock, int statusCode, const QByteArray& statusText, const QJsonObject& payload) {
    if (!sock) return;
    const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    QByteArray resp;
    resp.reserve(body.size() + 256);
    resp += "HTTP/1.1 " + QByteArray::number(statusCode) + " " + statusText + "\r\n";
    resp += "Content-Type: application/json; charset=utf-8\r\n";
    resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    resp += "Connection: close\r\n\r\n";
    resp += body;
    sock->write(resp);
    sock->flush();
    sock->disconnectFromHost();
}

} // namespace af
