#include "core/LocalBridge.h"
#include "core/SecurityUtils.h"

#include <QFile>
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

    const quint16 actualPort = server_->serverPort();
    authToken_ = SecurityUtils::generateSecureTokenHex(32);
    tokenFilePath_ = SecurityUtils::bridgeTokenFilePath(actualPort);

    QString tokErr;
    if (!SecurityUtils::writeOwnerOnlySecretFile(tokenFilePath_, (authToken_ + "\n").toUtf8(), &tokErr)) {
        lastError_ = QString("无法安全写入本地桥接 Token 文件：%1").arg(tokErr);
        server_->close();
        authToken_.clear();
        tokenFilePath_.clear();
        return false;
    }
    return true;
}

void LocalBridgeServer::stop() {
    if (server_ && server_->isListening()) {
        server_->close();
    }
    if (!tokenFilePath_.isEmpty() && !authToken_.isEmpty()) {
        // Only remove token file if it still contains our instance token
        QFile f(tokenFilePath_);
        if (f.open(QIODevice::ReadOnly)) {
            const QByteArray existing = f.readAll().trimmed();
            f.close();
            if (SecurityUtils::constantTimeEquals(existing, authToken_.toUtf8())) {
                QFile::remove(tokenFilePath_);
            }
        }
    }
    authToken_.clear();
    tokenFilePath_.clear();
}

QByteArray LocalBridgeServer::statusReasonPhrase(int statusCode) {
    switch (statusCode) {
    case 200: return "OK";
    case 201: return "Created";
    case 400: return "Bad Request";
    case 401: return "Unauthorized";
    case 403: return "Forbidden";
    case 404: return "Not Found";
    case 405: return "Method Not Allowed";
    case 409: return "Conflict";
    case 413: return "Payload Too Large";
    case 415: return "Unsupported Media Type";
    case 500: return "Internal Server Error";
    case 503: return "Service Unavailable";
    case 504: return "Gateway Timeout";
    default:  return (statusCode >= 200 && statusCode < 300) ? "OK" : "Error";
    }
}

BridgeAuthCheckResult LocalBridgeServer::validateRequestHeaders(const QString& method,
                                                                const QString& path,
                                                                const QHash<QString, QString>& lowerHeaders,
                                                                bool hasBody,
                                                                quint16 listeningPort,
                                                                const QString& expectedToken) {
    BridgeAuthCheckResult res;
    const QString upperMethod = method.trimmed().toUpper();

    // 1. Strict Host header validation (blocks DNS rebinding)
    const QString host = lowerHeaders.value("host").trimmed().toLower();
    const QString portStr = QString::number(listeningPort);
    const bool hostValid =
        (host == QString("127.0.0.1:%1").arg(portStr)) ||
        (host == QString("localhost:%1").arg(portStr)) ||
        (host == QString("[::1]:%1").arg(portStr)) ||
        (host == "127.0.0.1") ||
        (host == "localhost");
    if (!hostValid) {
        res.httpStatus = 403;
        res.error = QString("Forbidden Host header: %1").arg(host.isEmpty() ? "<missing>" : host);
        return res;
    }

    // 2. Reject browser Origin / cross-site Sec-Fetch-Site headers (blocks browser CSRF)
    const QString origin = lowerHeaders.value("origin").trimmed();
    if (!origin.isEmpty()) {
        res.httpStatus = 403;
        res.error = "Browser Origin header is forbidden on local bridge";
        return res;
    }
    const QString secFetchSite = lowerHeaders.value("sec-fetch-site").trimmed().toLower();
    if (!secFetchSite.isEmpty() && secFetchSite != "none") {
        res.httpStatus = 403;
        res.error = QString("Cross-site Sec-Fetch-Site rejected: %1").arg(secFetchSite);
        return res;
    }

    // 3. Reject OPTIONS preflight cleanly
    if (upperMethod == "OPTIONS") {
        res.httpStatus = 403;
        res.error = "CORS preflight OPTIONS is disabled on local bridge";
        return res;
    }

    // 4. Enforce Content-Type: application/json on mutating methods with body (blocks text/plain CSRF)
    if ((upperMethod == "POST" || upperMethod == "PUT" || upperMethod == "PATCH" || upperMethod == "DELETE") && hasBody) {
        const QString ct = lowerHeaders.value("content-type").trimmed().toLower();
        if (!ct.startsWith("application/json")) {
            res.httpStatus = 415;
            res.error = "Content-Type must be application/json";
            return res;
        }
    }

    // 5. Constant-time bearer token check (ALL endpoints, with minimal stripped /api/health fallback)
    QString providedToken = lowerHeaders.value("x-agentflow-token").trimmed();
    if (providedToken.isEmpty()) {
        const QString auth = lowerHeaders.value("authorization").trimmed();
        if (auth.startsWith("Bearer ", Qt::CaseInsensitive)) {
            providedToken = auth.mid(7).trimmed();
        }
    }

    const bool tokenOk = !expectedToken.isEmpty() &&
                         SecurityUtils::constantTimeEquals(providedToken.toUtf8(), expectedToken.toUtf8());
    if (!tokenOk) {
        if (upperMethod == "GET" && path == "/api/health" && providedToken.isEmpty()) {
            res.allowed = true;
            res.minimalHealthOnly = true;
            res.httpStatus = 200;
            return res;
        }
        res.httpStatus = 401;
        res.error = "Unauthorized: missing or invalid local bridge token";
        return res;
    }

    res.allowed = true;
    res.minimalHealthOnly = false;
    res.httpStatus = 200;
    return res;
}

void LocalBridgeServer::onNewConnection() {
    while (server_->hasPendingConnections()) {
        QTcpSocket* sock = server_->nextPendingConnection();
        if (!sock) continue;

        auto buffer = std::make_shared<QByteArray>();
        auto handled = std::make_shared<bool>(false);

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
            if (buffer->size() > 8 * 1024 * 1024) {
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

    const QList<QByteArray> lines = head.split('\n');
    if (lines.isEmpty()) {
        sendJsonResponse(sock, 400, {{"ok", false}, {"error", "Malformed HTTP request"}});
        return;
    }

    const QByteArray reqLine = lines.first().trimmed();
    const QList<QByteArray> parts = reqLine.split(' ');
    if (parts.size() < 2) {
        sendJsonResponse(sock, 400, {{"ok", false}, {"error", "Malformed HTTP request"}});
        return;
    }

    QHash<QString, QString> lowerHeaders;
    for (int i = 1; i < lines.size(); ++i) {
        const QByteArray ln = lines[i].trimmed();
        const int colon = ln.indexOf(':');
        if (colon <= 0) continue;
        const QString k = QString::fromLatin1(ln.left(colon)).trimmed().toLower();
        const QString v = QString::fromUtf8(ln.mid(colon + 1)).trimmed();
        lowerHeaders.insert(k, v);
    }

    const QString method = QString::fromLatin1(parts[0]).toUpper();
    const QUrl targetUrl("http://127.0.0.1" + QString::fromUtf8(parts[1]));
    const QString path = targetUrl.path();
    const QUrlQuery query(targetUrl);

    const BridgeAuthCheckResult authCheck = validateRequestHeaders(
        method, path, lowerHeaders, !bodyBytes.trimmed().isEmpty(), port(), authToken_);
    if (!authCheck.allowed) {
        sendJsonResponse(sock, authCheck.httpStatus, {{"ok", false}, {"error", authCheck.error}});
        return;
    }
    if (authCheck.minimalHealthOnly) {
        // Minimal liveness probe only: strictly strips workspace/project/thread/memory details
        sendJsonResponse(sock, 200, {
            {"ok", true},
            {"app", "AgentFlowHarness"},
            {"version", "2.2.0"},
            {"authRequired", true}
        });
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
    resp += "X-Content-Type-Options: nosniff\r\n";
    resp += "Content-Length: " + QByteArray::number(body.size()) + "\r\n";
    resp += "Connection: close\r\n\r\n";
    resp += body;
    sock->write(resp);
    sock->flush();
    sock->disconnectFromHost();
}

} // namespace af
