#include "core/LocalBridge.h"

#include <QHostAddress>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QTcpSocket>
#include <QTimer>
#include <QUrl>
#include <memory>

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

QByteArray LocalBridgeServer::statusReasonPhrase(int statusCode) {
    switch (statusCode) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 404: return "Not Found";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    default:  return (statusCode >= 200 && statusCode < 300) ? "OK" : "Error";
    }
}

void LocalBridgeServer::onNewConnection() {
    while (server_->hasPendingConnections()) {
        QTcpSocket* sock = server_->nextPendingConnection();
        if (!sock) continue;

        auto buffer = std::make_shared<QByteArray>();
        auto handled = std::make_shared<bool>(false);

        // Guard against stalled clients while reading request headers/body (extended on async route)
        auto* guardTimer = new QTimer(sock);
        guardTimer->setSingleShot(true);
        connect(guardTimer, &QTimer::timeout, sock, [sock]() {
            if (sock && sock->state() == QAbstractSocket::ConnectedState) {
                sendJsonResponse(sock, 504, {{"ok", false}, {"error", "Bridge request timed out"}});
            } else if (sock) {
                sock->disconnectFromHost();
            }
        });
        guardTimer->start(15000);

        connect(sock, &QTcpSocket::disconnected, sock, &QObject::deleteLater);
        connect(sock, &QTcpSocket::readyRead, this, [this, sock, guardTimer, buffer, handled]() {
            if (*handled) return;
            buffer->append(sock->readAll());
            if (buffer->size() > 8 * 1024 * 1024) { // 8 MB safety ceiling
                *handled = true;
                sendJsonResponse(sock, 413, {{"ok", false}, {"error", "Payload too large (limit 8MB)"}});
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
            handleHttpRequest(sock, guardTimer, buffer->left(totalExpected));
        });
    }
}

void LocalBridgeServer::handleHttpRequest(QTcpSocket* sock, QTimer* guardTimer, const QByteArray& rawRequest) {
    const int headerEnd = rawRequest.indexOf("\r\n\r\n");
    const QByteArray head = (headerEnd >= 0) ? rawRequest.left(headerEnd) : rawRequest;
    const QByteArray bodyBytes = (headerEnd >= 0) ? rawRequest.mid(headerEnd + 4) : QByteArray();

    const int firstLineEnd = head.indexOf("\r\n");
    const QByteArray reqLine = (firstLineEnd >= 0) ? head.left(firstLineEnd) : head;
    const QList<QByteArray> parts = reqLine.split(' ');
    if (parts.size() < 2) {
        sendJsonResponse(sock, 400, {{"ok", false}, {"error", "Malformed HTTP request"}});
        return;
    }

    const QString method = QString::fromLatin1(parts[0]).toUpper();
    const QUrl targetUrl("http://127.0.0.1" + QString::fromUtf8(parts[1]));
    const QString path = targetUrl.path();
    const QUrlQuery query(targetUrl);

    if (method == "OPTIONS") {
        sendJsonResponse(sock, 200, {{"ok", true}});
        return;
    }

    QJsonObject bodyObj;
    if (!bodyBytes.trimmed().isEmpty()) {
        QJsonParseError perr{};
        const QJsonDocument doc = QJsonDocument::fromJson(bodyBytes, &perr);
        if (perr.error != QJsonParseError::NoError || !doc.isObject()) {
            sendJsonResponse(sock, 400, {{"ok", false}, {"error", "Request body must be a valid JSON object"}});
            return;
        }
        bodyObj = doc.object();
    }

    if (!routeHandler_) {
        sendJsonResponse(sock, 503, {{"ok", false}, {"error", "Bridge router not initialized"}});
        return;
    }

    // Extend guard timer up to 130s to cleanly accommodate async LLM/compaction/tool-test operations
    if (guardTimer) guardTimer->start(130000);

    QPointer<QTcpSocket> safeSock(sock);
    QPointer<QTimer> safeTimer(guardTimer);
    auto sent = std::make_shared<bool>(false);
    RespondFn respond = [safeSock, safeTimer, sent](int statusCode, const QJsonObject& payload) {
        if (*sent) return;
        *sent = true;
        if (safeTimer) safeTimer->stop();
        if (!safeSock || safeSock->state() != QAbstractSocket::ConnectedState) return;
        sendJsonResponse(safeSock.data(), statusCode, payload);
    };

    routeHandler_(method, path, query, bodyObj, std::move(respond));
}

void LocalBridgeServer::sendJsonResponse(QTcpSocket* sock, int statusCode, const QJsonObject& payload) {
    if (!sock) return;
    const QByteArray body = QJsonDocument(payload).toJson(QJsonDocument::Compact);
    QByteArray resp;
    resp.reserve(body.size() + 256);
    resp += "HTTP/1.1 " + QByteArray::number(statusCode) + " " + statusReasonPhrase(statusCode) + "\r\n";
    resp += "Content-Type: application/json; charset=utf-8\r\n";
    resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    resp += "Connection: close\r\n\r\n";
    resp += body;
    sock->write(resp);
    sock->flush();
    sock->disconnectFromHost();
}

} // namespace af
