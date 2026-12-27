#include "core/ComputerUse.h"

#include <QApplication>
#include <QBuffer>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QGuiApplication>
#include <QImage>
#include <QJsonDocument>
#include <QNetworkProxy>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPainter>
#include <QPixmap>
#include <QRandomGenerator>
#include <QScreen>
#include <QTcpServer>
#include <QThread>
#include <QUrl>
#include <QtEndian>
#include <cmath>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace af {

namespace {

struct VisualHealthStats {
    double nonDarkPct = 0.0;
    int width = 0;
    int height = 0;
    QString dataUrl;
    QString savedPath;
};

VisualHealthStats analyzeAndEncodeScreenshot(const QImage& rawImg,
                                             const QString& workspaceRoot,
                                             const QString& prefix,
                                             const std::vector<QPoint>& clickMarkers = {}) {
    VisualHealthStats st;
    if (rawImg.isNull()) return st;

    const QImage rgb = rawImg.convertToFormat(QImage::Format_RGB32);
    st.width = rgb.width();
    st.height = rgb.height();

    // Sample pixels on a dense grid to measure non-black / rendered visual density
    const int stepX = qMax(1, st.width / 160);
    const int stepY = qMax(1, st.height / 100);
    int totalSamples = 0;
    int nonDarkSamples = 0;
    for (int y = 0; y < st.height; y += stepY) {
        const QRgb* scan = reinterpret_cast<const QRgb*>(rgb.constScanLine(y));
        for (int x = 0; x < st.width; x += stepX) {
            ++totalSamples;
            const QRgb px = scan[x];
            if (qRed(px) > 22 || qGreen(px) > 22 || qBlue(px) > 26) ++nonDarkSamples;
        }
    }
    st.nonDarkPct = totalSamples > 0 ? (100.0 * nonDarkSamples / totalSamples) : 0.0;

    // Save crisp screenshot to workspace/.agentflow_tmp/ (with subtle red click markers for user review if clicked)
    QImage savedImg = rgb;
    if (!clickMarkers.empty()) {
        QPainter p(&savedImg);
        p.setRenderHint(QPainter::Antialiasing, true);
        for (size_t i = 0; i < clickMarkers.size(); ++i) {
            const QPoint pt = clickMarkers[i];
            if (pt.x() <= 0 && pt.y() <= 0) continue;
            p.setPen(QPen(QColor(239, 68, 68, 230), 2.5));
            p.setBrush(QColor(239, 68, 68, 60));
            p.drawEllipse(pt, 12, 12);
            p.setBrush(QColor(239, 68, 68, 240));
            p.drawEllipse(pt, 3, 3);
        }
    }

    const QString baseDir = workspaceRoot.trimmed().isEmpty() ? QDir::tempPath() : workspaceRoot;
    const QString tmpDir = QDir(baseDir).filePath(".agentflow_tmp");
    QDir().mkpath(tmpDir);
    const QString fileName = QString("%1_%2.png")
                                 .arg(prefix)
                                 .arg(QDateTime::currentDateTime().toString("yyyyMMdd_HHmmss_zzz"));
    const QString fullPath = QDir(tmpDir).filePath(fileName);
    if (savedImg.save(fullPath, "PNG")) {
        st.savedPath = QDir::cleanPath(fullPath);
    }

    // Encode clean (unannotated) vision-ready PNG bounded to 1280px max dim for fast multimodal inference
    QImage scaled = rgb;
    constexpr int kMaxVisionDim = 1280;
    if (scaled.width() > kMaxVisionDim || scaled.height() > kMaxVisionDim) {
        scaled = scaled.scaled(kMaxVisionDim, kMaxVisionDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray pngBytes;
    QBuffer buf(&pngBytes);
    buf.open(QIODevice::WriteOnly);
    scaled.save(&buf, "PNG");
    st.dataUrl = QString("data:image/png;base64,%1").arg(QString::fromLatin1(pngBytes.toBase64()));
    return st;
}

quint16 allocateFreeLocalPort() {
    QTcpServer srv;
    if (!srv.listen(QHostAddress::LocalHost, 0)) return 0;
    const quint16 port = srv.serverPort();
    srv.close();
    return port;
}

QString jsonStringLiteral(const QString& s) {
    const QString arr = QString::fromUtf8(QJsonDocument(QJsonArray{s}).toJson(QJsonDocument::Compact));
    return arr.mid(1, arr.size() - 2);
}

QJsonObject buildCdpKeyEventParams(const QString& rawKey, const QString& eventType) {
    const QString k = rawKey.trimmed();
    const QString kl = k.toLower();
    QString key = k;
    QString code = k;
    QString text;
    int vk = 0;
    if (kl == "space" || k == " ") { key = " "; code = "Space"; text = " "; vk = 32; }
    else if (kl == "enter" || kl == "return") { key = "Enter"; code = "Enter"; text = "\r"; vk = 13; }
    else if (kl == "esc" || kl == "escape") { key = "Escape"; code = "Escape"; vk = 27; }
    else if (kl == "tab") { key = "Tab"; code = "Tab"; vk = 9; }
    else if (kl == "backspace") { key = "Backspace"; code = "Backspace"; vk = 8; }
    else if (kl == "arrowup" || kl == "up") { key = "ArrowUp"; code = "ArrowUp"; vk = 38; }
    else if (kl == "arrowdown" || kl == "down") { key = "ArrowDown"; code = "ArrowDown"; vk = 40; }
    else if (kl == "arrowleft" || kl == "left") { key = "ArrowLeft"; code = "ArrowLeft"; vk = 37; }
    else if (kl == "arrowright" || kl == "right") { key = "ArrowRight"; code = "ArrowRight"; vk = 39; }
    else if (k.size() == 1) {
        const QChar c = k[0];
        text = k;
        if (c >= '0' && c <= '9') { code = QString("Digit%1").arg(c); vk = c.unicode(); }
        else if (c.isLetter()) { code = QString("Key%1").arg(c.toUpper()); vk = c.toUpper().unicode(); }
    }
    QJsonObject p{{"type", eventType}, {"key", key}, {"code", code}};
    if (vk > 0) {
        p.insert("windowsVirtualKeyCode", vk);
        p.insert("nativeVirtualKeyCode", vk);
    }
    if (eventType == "keyDown" && !text.isEmpty()) p.insert("text", text);
    return p;
}

} // namespace

// ==================== LocalCdpSocket (RFC-6455 Pure C++20) ====================

LocalCdpSocket::LocalCdpSocket(QObject* parent)
    : QObject(parent), sock_(new QTcpSocket(this)) {
    connect(sock_, &QTcpSocket::connected, this, [this]() {
        QByteArray keyBytes(16, '\0');
        for (int i = 0; i < 16; ++i) {
            keyBytes[i] = static_cast<char>(QRandomGenerator::global()->bounded(256));
        }
        const QByteArray wsKey = keyBytes.toBase64();
        const QByteArray req =
            "GET " + path_.toUtf8() + " HTTP/1.1\r\n"
            "Host: " + hostHeader_.toUtf8() + "\r\n"
            "Upgrade: websocket\r\n"
            "Connection: Upgrade\r\n"
            "Sec-WebSocket-Key: " + wsKey + "\r\n"
            "Sec-WebSocket-Version: 13\r\n\r\n";
        sock_->write(req);
        sock_->flush();
    });
    connect(sock_, &QTcpSocket::readyRead, this, &LocalCdpSocket::onReadyRead);
    connect(sock_, &QTcpSocket::disconnected, this, [this]() {
        handshakeDone_ = false;
        emit disconnected();
    });
    connect(sock_, &QTcpSocket::errorOccurred, this, [this](QAbstractSocket::SocketError) {
        emit errorOccurred(sock_->errorString());
    });
}

LocalCdpSocket::~LocalCdpSocket() {
    close();
}

void LocalCdpSocket::connectToUrl(const QString& wsUrl) {
    const QUrl u(wsUrl);
    if (!u.isValid() || u.host().isEmpty()) {
        emit errorOccurred("Invalid WebSocket URL: " + wsUrl);
        return;
    }
    handshakeDone_ = false;
    recvBuf_.clear();
    fragBuf_.clear();
    fragOpcode_ = 0;
    path_ = u.path(QUrl::FullyEncoded);
    if (path_.isEmpty()) path_ = "/";
    if (u.hasQuery()) path_ += "?" + u.query(QUrl::FullyEncoded);
    const quint16 port = static_cast<quint16>(u.port(80));
    hostHeader_ = QString("%1:%2").arg(u.host()).arg(port);
    sock_->setProxy(QNetworkProxy::NoProxy);
    sock_->connectToHost(u.host(), port);
}

void LocalCdpSocket::close() {
    handshakeDone_ = false;
    if (sock_ && sock_->state() != QAbstractSocket::UnconnectedState) {
        sock_->abort();
    }
}

void LocalCdpSocket::sendText(const QString& text) {
    if (!handshakeDone_) return;
    sendFrame(0x01, text.toUtf8());
}

void LocalCdpSocket::sendFrame(quint8 opcode, const QByteArray& payload) {
    if (!sock_ || sock_->state() != QAbstractSocket::ConnectedState) return;
    QByteArray frame;
    frame.reserve(payload.size() + 16);
    frame.append(static_cast<char>(0x80 | (opcode & 0x0F)));

    const quint64 len = static_cast<quint64>(payload.size());
    if (len < 126) {
        frame.append(static_cast<char>(0x80 | len));
    } else if (len <= 0xFFFF) {
        frame.append(static_cast<char>(0x80 | 126));
        quint16 l16 = qToBigEndian(static_cast<quint16>(len));
        frame.append(reinterpret_cast<const char*>(&l16), 2);
    } else {
        frame.append(static_cast<char>(0x80 | 127));
        quint64 l64 = qToBigEndian(len);
        frame.append(reinterpret_cast<const char*>(&l64), 8);
    }

    quint8 mask[4];
    for (int i = 0; i < 4; ++i) mask[i] = static_cast<quint8>(QRandomGenerator::global()->bounded(256));
    frame.append(reinterpret_cast<const char*>(mask), 4);

    for (int i = 0; i < payload.size(); ++i) {
        frame.append(static_cast<char>(static_cast<quint8>(payload[i]) ^ mask[i & 3]));
    }
    sock_->write(frame);
    sock_->flush();
}

void LocalCdpSocket::onReadyRead() {
    recvBuf_.append(sock_->readAll());
    if (!handshakeDone_) {
        const int idx = recvBuf_.indexOf("\r\n\r\n");
        if (idx < 0) return;
        const QByteArray hdr = recvBuf_.left(idx);
        recvBuf_.remove(0, idx + 4);
        if (!hdr.contains("101")) {
            emit errorOccurred("CDP WebSocket handshake rejected: " + QString::fromUtf8(hdr.left(200)));
            return;
        }
        handshakeDone_ = true;
        emit connected();
    }
    parseFrames();
}

void LocalCdpSocket::parseFrames() {
    while (recvBuf_.size() >= 2) {
        const quint8 b0 = static_cast<quint8>(recvBuf_[0]);
        const quint8 b1 = static_cast<quint8>(recvBuf_[1]);
        const bool fin = (b0 & 0x80) != 0;
        const quint8 opcode = b0 & 0x0F;
        const bool masked = (b1 & 0x80) != 0;
        quint64 payloadLen = b1 & 0x7F;
        int offset = 2;

        if (payloadLen == 126) {
            if (recvBuf_.size() < offset + 2) return;
            quint16 v = 0;
            std::memcpy(&v, recvBuf_.constData() + offset, 2);
            payloadLen = qFromBigEndian(v);
            offset += 2;
        } else if (payloadLen == 127) {
            if (recvBuf_.size() < offset + 8) return;
            quint64 v = 0;
            std::memcpy(&v, recvBuf_.constData() + offset, 8);
            payloadLen = qFromBigEndian(v);
            offset += 8;
        }

        quint8 mask[4] = {0, 0, 0, 0};
        if (masked) {
            if (recvBuf_.size() < offset + 4) return;
            std::memcpy(mask, recvBuf_.constData() + offset, 4);
            offset += 4;
        }

        if (static_cast<quint64>(recvBuf_.size() - offset) < payloadLen) return;
        QByteArray payload = recvBuf_.mid(offset, static_cast<int>(payloadLen));
        recvBuf_.remove(0, offset + static_cast<int>(payloadLen));

        if (masked) {
            for (int i = 0; i < payload.size(); ++i) {
                payload[i] = static_cast<char>(static_cast<quint8>(payload[i]) ^ mask[i & 3]);
            }
        }

        if (opcode == 0x09) { sendFrame(0x0A, payload); continue; }
        if (opcode == 0x08) { close(); return; }
        if (opcode == 0x01 || opcode == 0x02) {
            fragOpcode_ = opcode;
            fragBuf_ = payload;
        } else if (opcode == 0x00) {
            fragBuf_.append(payload);
        }

        if (fin && (fragOpcode_ == 0x01)) {
            const QString msg = QString::fromUtf8(fragBuf_);
            fragBuf_.clear();
            fragOpcode_ = 0;
            emit textMessageReceived(msg);
        }
    }
}

// ==================== PersistentAiBrowser (Hot CDP Pool + Ref Map + Idle Reclaim) ====================

PersistentAiBrowser::PersistentAiBrowser(QObject* parent)
    : QObject(parent), nam_(new QNetworkAccessManager(this)) {
    nam_->setProxy(QNetworkProxy::NoProxy);
    idleTimer_ = new QTimer(this);
    idleTimer_->setSingleShot(true);
    connect(idleTimer_, &QTimer::timeout, this, [this]() {
        if (!requestActive_) shutdown();
    });
}

PersistentAiBrowser::~PersistentAiBrowser() {
    shutdown();
}

QString PersistentAiBrowser::findBrowserExecutable() {
    const QString pf = qEnvironmentVariable("ProgramFiles", "C:/Program Files");
    const QString pf86 = qEnvironmentVariable("ProgramFiles(x86)", "C:/Program Files (x86)");
    const QString localApp = qEnvironmentVariable("LOCALAPPDATA");
    const QStringList candidates = {
        pf + "/Google/Chrome/Application/chrome.exe",
        pf86 + "/Google/Chrome/Application/chrome.exe",
        localApp + "/Google/Chrome/Application/chrome.exe",
        pf86 + "/Microsoft/Edge/Application/msedge.exe",
        pf + "/Microsoft/Edge/Application/msedge.exe",
        pf + "/BraveSoftware/Brave-Browser/Application/brave.exe",
        localApp + "/Chromium/Application/chrome.exe"
    };
    for (const QString& c : candidates) {
        if (!c.isEmpty() && QFileInfo::exists(c)) return QDir::cleanPath(c);
    }
    return {};
}

bool PersistentAiBrowser::isWarm() const {
    return cdpReady_ && cdp_ && cdp_->isConnected() &&
           browserProc_ && browserProc_->state() == QProcess::Running;
}

void PersistentAiBrowser::armIdleTimer() {
    if (idleTimer_) idleTimer_->start(300000); // Reclaim Chrome RAM automatically after 5 min idle
}

void PersistentAiBrowser::execute(const QJsonObject& args,
                                  const QString& workspaceRoot,
                                  std::function<void(ToolExecResult)> callback) {
    cancelActiveRequest();
    if (idleTimer_) idleTimer_->stop();

    stepStartMs_ = QDateTime::currentMSecsSinceEpoch();
    ++reqToken_;

    // Explicit close request -> reclaim browser immediately
    if (args.value("close").toBool(false)) {
        const bool wasWarm = isWarm();
        shutdown();
        ToolExecResult r;
        r.ok = true;
        r.durationMs = static_cast<int>(QDateTime::currentMSecsSinceEpoch() - stepStartMs_);
        r.output = wasWarm ? "Closed persistent AI browser session and reclaimed memory."
                           : "AI browser session was already closed.";
        if (callback) callback(std::move(r));
        return;
    }

    requestActive_ = true;
    callback_ = std::move(callback);
    workspaceRoot_ = workspaceRoot;
    reqWidth_ = qBound(320, args.value("width").toInt(1280), 2560);
    reqHeight_ = qBound(240, args.value("height").toInt(800), 1600);
    reqScreenshot_ = args.value("screenshot").toBool(true);
    reqTimeoutMs_ = qBound(6000, args.value("timeout_ms").toInt(30000), 90000);
    actions_ = args.value("actions").toArray();
    actionIdx_ = 0;
    actionLog_.clear();
    clickedPoints_.clear();
    domProbe_ = QJsonObject{};
    savedScreenshotPath_.clear();
    screenshotDataUrl_.clear();
    nonDarkPixelPct_ = 0.0;
    screenshotW_ = 0;
    screenshotH_ = 0;
    waitingLoadEvent_ = false;

    targetUrl_ = args.value("url").toString().trimmed();
    if (!targetUrl_.isEmpty()) {
        if (!targetUrl_.startsWith("http://", Qt::CaseInsensitive) &&
            !targetUrl_.startsWith("https://", Qt::CaseInsensitive) &&
            !targetUrl_.startsWith("file://", Qt::CaseInsensitive)) {
            const QString abs = CodexToolRunner::resolveWorkspacePath(targetUrl_, workspaceRoot_);
            if (QFileInfo::exists(abs)) {
                targetUrl_ = QUrl::fromLocalFile(abs).toString();
            } else {
                finishStep(false, "Invalid url (must be http://, https://, file://, or existing local HTML path): " + targetUrl_);
                return;
            }
        }
        reqWaitMs_ = qBound(100, args.value("wait_ms").toInt(650), 10000);
    } else {
        if (!isWarm()) {
            finishStep(false, "No warm AI browser page is open yet. Provide 'url' on the first call to open a page.");
            return;
        }
        reqWaitMs_ = qBound(0, args.value("wait_ms").toInt(120), 10000);
    }

    reqTimeoutTimer_ = new QTimer(this);
    reqTimeoutTimer_->setSingleShot(true);
    const quint64 token = reqToken_;
    connect(reqTimeoutTimer_, &QTimer::timeout, this, [this, token]() {
        if (requestActive_ && token == reqToken_) {
            finishStep(false, QString("browser_inspect timed out after %1 ms").arg(reqTimeoutMs_));
        }
    });
    reqTimeoutTimer_->start(reqTimeoutMs_);

    if (isWarm()) {
        hotReused_ = true;
        beginStepOnWarmCdp();
    } else {
        hotReused_ = false;
        bootWarmBrowser();
    }
}

void PersistentAiBrowser::bootWarmBrowser() {
    // Clean any stale dead process first without touching requestActive_
    if (pollTimer_) { pollTimer_->stop(); pollTimer_->deleteLater(); pollTimer_.clear(); }
    if (cdp_) { cdp_->close(); cdp_->deleteLater(); cdp_.clear(); }
    if (browserProc_) {
        if (browserProc_->state() != QProcess::NotRunning) {
            browserProc_->kill();
            browserProc_->waitForFinished(600);
        }
        browserProc_->deleteLater();
        browserProc_.clear();
    }
    profileDir_.reset();
    pendingCdp_.clear();
    cdpReady_ = false;
    currentViewportW_ = 0;
    currentViewportH_ = 0;

    const QString exe = findBrowserExecutable();
    if (exe.isEmpty()) {
        finishStep(false, "No Chromium/Chrome/Edge executable found on this Windows machine.");
        return;
    }

    debugPort_ = allocateFreeLocalPort();
    if (debugPort_ == 0) {
        finishStep(false, "Failed to allocate local CDP port for AI browser.");
        return;
    }

    profileDir_ = std::make_unique<QTemporaryDir>();
    if (!profileDir_->isValid()) {
        finishStep(false, "Failed to create temporary AI browser profile directory.");
        return;
    }

    browserProc_ = new QProcess(this);
    const QStringList cliArgs = {
        "--headless=new",
        "--disable-gpu",
        "--no-first-run",
        "--no-default-browser-check",
        "--disable-background-networking",
        "--disable-extensions",
        "--disable-renderer-backgrounding",
        "--disable-background-timer-throttling",
        "--disable-backgrounding-occluded-windows",
        "--mute-audio",
        QString("--remote-debugging-port=%1").arg(debugPort_),
        QString("--user-data-dir=%1").arg(profileDir_->path()),
        QString("--window-size=%1,%2").arg(reqWidth_).arg(reqHeight_),
        "about:blank"
    };
    connect(browserProc_, &QProcess::errorOccurred, this, [this](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart && requestActive_) {
            finishStep(false, "Failed to launch AI browser: " + (browserProc_ ? browserProc_->errorString() : QString()));
        }
    });
    connect(browserProc_, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this, [this](int, QProcess::ExitStatus) {
        cdpReady_ = false;
    });
    browserProc_->start(exe, cliArgs);

    pollAttempts_ = 0;
    pollTimer_ = new QTimer(this);
    connect(pollTimer_, &QTimer::timeout, this, &PersistentAiBrowser::pollDevToolsTarget);
    pollTimer_->start(90); // Fast 90ms poll for snappy startup
}

void PersistentAiBrowser::pollDevToolsTarget() {
    if (!requestActive_) return;
    if (++pollAttempts_ > 75) {
        finishStep(false, "Timed out waiting for AI browser DevTools endpoint on localhost.");
        return;
    }
    const quint64 token = reqToken_;
    QNetworkRequest req(QUrl(QString("http://127.0.0.1:%1/json/list").arg(debugPort_)));
    QNetworkReply* rep = nam_->get(req);
    connect(rep, &QNetworkReply::finished, this, [this, rep, token]() {
        const auto err = rep->error();
        const QByteArray raw = rep->readAll();
        rep->deleteLater();
        if (!requestActive_ || token != reqToken_ || err != QNetworkReply::NoError) return;

        const QJsonArray arr = QJsonDocument::fromJson(raw).array();
        for (const auto& v : arr) {
            const QJsonObject o = v.toObject();
            if (o.value("type").toString() == "page" && !o.value("webSocketDebuggerUrl").toString().isEmpty()) {
                if (pollTimer_) pollTimer_->stop();
                connectCdp(o.value("webSocketDebuggerUrl").toString());
                return;
            }
        }
    });
}

void PersistentAiBrowser::connectCdp(const QString& wsUrl) {
    if (!requestActive_) return;
    cdp_ = new LocalCdpSocket(this);
    connect(cdp_, &LocalCdpSocket::errorOccurred, this, [this](const QString& err) {
        cdpReady_ = false;
        if (requestActive_) finishStep(false, "CDP socket error: " + err);
    });
    connect(cdp_, &LocalCdpSocket::disconnected, this, [this]() {
        cdpReady_ = false;
    });
    connect(cdp_, &LocalCdpSocket::textMessageReceived, this, &PersistentAiBrowser::onCdpMessage);
    connect(cdp_, &LocalCdpSocket::connected, this, [this]() {
        cdpReady_ = true;
        sendCdp("Page.enable");
        sendCdp("Runtime.enable");
        sendCdp("Log.enable");
        sendCdp("Network.enable");
        if (requestActive_) beginStepOnWarmCdp();
    });
    cdp_->connectToUrl(wsUrl);
}

void PersistentAiBrowser::beginStepOnWarmCdp() {
    if (!requestActive_ || !isWarm()) return;

    if (currentViewportW_ != reqWidth_ || currentViewportH_ != reqHeight_) {
        currentViewportW_ = reqWidth_;
        currentViewportH_ = reqHeight_;
        sendCdp("Emulation.setDeviceMetricsOverride", QJsonObject{
            {"width", reqWidth_},
            {"height", reqHeight_},
            {"deviceScaleFactor", 1},
            {"mobile", false}
        });
    }

    const quint64 token = reqToken_;
    if (!targetUrl_.isEmpty()) {
        // Fresh navigation: reset error counters for this page
        exceptions_.clear();
        consoleErrors_.clear();
        consoleWarnings_.clear();
        consoleLogs_.clear();
        networkErrors_.clear();
        currentPageUrl_ = targetUrl_;
        waitingLoadEvent_ = true;

        sendCdp("Page.navigate", QJsonObject{{"url", targetUrl_}}, [this, token](const QJsonObject& res) {
            if (!requestActive_ || token != reqToken_) return;
            const QString navErr = res.value("errorText").toString();
            if (!navErr.isEmpty()) {
                waitingLoadEvent_ = false;
                finishStep(false, "Navigation failed: " + navErr);
                return;
            }
            // Fallback settle timer in case page is already loaded or single-page hash nav doesn't emit loadEventFired
            QTimer::singleShot(qMax(reqWaitMs_, 350), this, [this, token]() {
                if (requestActive_ && token == reqToken_ && waitingLoadEvent_) {
                    waitingLoadEvent_ = false;
                    runNextAction();
                }
            });
        });
    } else {
        // Stateful hot-session follow-up: ZERO reload, run actions immediately!
        if (reqWaitMs_ > 0) {
            QTimer::singleShot(reqWaitMs_, this, [this, token]() {
                if (requestActive_ && token == reqToken_) runNextAction();
            });
        } else {
            runNextAction();
        }
    }
}

int PersistentAiBrowser::sendCdp(const QString& method, const QJsonObject& params,
                                 std::function<void(const QJsonObject&)> onResult) {
    if (!cdp_ || !cdp_->isConnected()) return 0;
    const int id = nextMsgId_++;
    if (onResult) pendingCdp_.insert(id, std::move(onResult));
    QJsonObject msg{{"id", id}, {"method", method}};
    if (!params.isEmpty()) msg.insert("params", params);
    cdp_->sendText(QString::fromUtf8(QJsonDocument(msg).toJson(QJsonDocument::Compact)));
    return id;
}

void PersistentAiBrowser::onCdpMessage(const QString& text) {
    const QJsonObject obj = QJsonDocument::fromJson(text.toUtf8()).object();

    if (obj.contains("id")) {
        const int id = obj.value("id").toInt();
        auto it = pendingCdp_.find(id);
        if (it != pendingCdp_.end()) {
            auto cb = std::move(it.value());
            pendingCdp_.erase(it);
            if (obj.contains("error")) {
                cb(QJsonObject{{"cdpError", obj.value("error").toObject().value("message").toString()}});
            } else {
                cb(obj.value("result").toObject());
            }
        }
        return;
    }

    const QString method = obj.value("method").toString();
    const QJsonObject p = obj.value("params").toObject();

    if (method == "Page.loadEventFired" && requestActive_ && waitingLoadEvent_) {
        waitingLoadEvent_ = false;
        const quint64 token = reqToken_;
        // Brief settle after load so rAF & initial scripts paint cleanly
        const int settle = qMin(reqWaitMs_, 450);
        QTimer::singleShot(qMax(120, settle), this, [this, token]() {
            if (requestActive_ && token == reqToken_) runNextAction();
        });
        return;
    }

    if (method == "Runtime.exceptionThrown") {
        const QJsonObject det = p.value("exceptionDetails").toObject();
        const QJsonObject exc = det.value("exception").toObject();
        QString desc = exc.value("description").toString();
        if (desc.isEmpty()) desc = det.value("text").toString();
        const QString srcUrl = det.value("url").toString();
        const int line = det.value("lineNumber").toInt() + 1;
        const int col = det.value("columnNumber").toInt() + 1;
        QString entry = desc.left(400);
        if (!srcUrl.isEmpty()) entry += QString("  @ %1:%2:%3").arg(srcUrl).arg(line).arg(col);
        if (exceptions_.size() < 40) exceptions_ << entry;
    } else if (method == "Runtime.consoleAPICalled") {
        const QString type = p.value("type").toString();
        QStringList parts;
        for (const auto& av : p.value("args").toArray()) {
            const QJsonObject ao = av.toObject();
            if (ao.contains("value")) {
                const QJsonValue v = ao.value("value");
                parts << (v.isString() ? v.toString() : QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact)));
            } else if (!ao.value("description").toString().isEmpty()) {
                parts << ao.value("description").toString();
            }
        }
        const QString line = parts.join(' ').left(360);
        if (type == "error" && consoleErrors_.size() < 40) consoleErrors_ << line;
        else if (type == "warning" && consoleWarnings_.size() < 30) consoleWarnings_ << line;
        else if (consoleLogs_.size() < 30) consoleLogs_ << QString("[%1] %2").arg(type, line);
    } else if (method == "Log.entryAdded") {
        const QJsonObject entry = p.value("entry").toObject();
        const QString lvl = entry.value("level").toString();
        const QString txt = entry.value("text").toString();
        const QString u = entry.value("url").toString();
        if (lvl == "error" && consoleErrors_.size() < 40) {
            consoleErrors_ << (u.isEmpty() ? txt : QString("%1 (%2)").arg(txt, u));
        }
    } else if (method == "Network.responseReceived") {
        const QJsonObject resp = p.value("response").toObject();
        const int status = resp.value("status").toInt();
        if (status >= 400 && networkErrors_.size() < 30) {
            networkErrors_ << QString("HTTP %1 %2").arg(status).arg(resp.value("url").toString());
        }
    } else if (method == "Network.loadingFailed") {
        if (!p.value("canceled").toBool() && networkErrors_.size() < 30) {
            networkErrors_ << QString("Load failed: %1").arg(p.value("errorText").toString());
        }
    }
}

void PersistentAiBrowser::runNextAction() {
    if (!requestActive_) return;
    if (actionIdx_ >= actions_.size()) {
        runFinalAuditAndScreenshot();
        return;
    }

    const quint64 token = reqToken_;
    const QJsonObject act = actions_[actionIdx_++].toObject();
    const QString type = act.value("type").toString().trimmed().toLower();

    if (type == "wait") {
        const int ms = qBound(40, act.value("ms").toInt(400), 6000);
        actionLog_ << QString("wait(%1ms)").arg(ms);
        QTimer::singleShot(ms, this, [this, token]() {
            if (requestActive_ && token == reqToken_) runNextAction();
        });
        return;
    }

    if (type == "click") {
        const int refId = act.value("ref").toInt(0);
        QString sel = act.value("selector").toString();
        if (refId > 0) sel = QString("[data-af-ref=\"%1\"]").arg(refId);

        if (!sel.isEmpty()) {
            const QString js = QString(
                "(() => {"
                "  const el = document.querySelector(%1);"
                "  if (!el) return {ok:false, err:'Target not found'};"
                "  el.scrollIntoView({block:'center', inline:'center'});"
                "  const r = el.getBoundingClientRect();"
                "  return {ok:true, x:Math.round(r.left+r.width/2), y:Math.round(r.top+r.height/2), tag:el.tagName};"
                "})()"
            ).arg(jsonStringLiteral(sel));
            sendCdp("Runtime.evaluate", QJsonObject{{"expression", js}, {"returnByValue", true}},
                    [this, token, refId, sel](const QJsonObject& res) {
                        if (!requestActive_ || token != reqToken_) return;
                        const QJsonObject v = res.value("result").toObject().value("value").toObject();
                        if (!v.value("ok").toBool()) {
                            actionLog_ << QString("click(%1) -> FAILED: %2")
                                              .arg(refId > 0 ? QString("ref=%1").arg(refId) : sel,
                                                   v.value("err").toString("not found"));
                            runNextAction();
                            return;
                        }
                        const double cx = v.value("x").toDouble();
                        const double cy = v.value("y").toDouble();
                        clickedPoints_.push_back(QPoint(static_cast<int>(cx), static_cast<int>(cy)));
                        sendCdp("Input.dispatchMouseEvent", QJsonObject{{"type", "mouseMoved"}, {"x", cx}, {"y", cy}});
                        sendCdp("Input.dispatchMouseEvent", QJsonObject{{"type", "mousePressed"}, {"x", cx}, {"y", cy}, {"button", "left"}, {"clickCount", 1}});
                        sendCdp("Input.dispatchMouseEvent", QJsonObject{{"type", "mouseReleased"}, {"x", cx}, {"y", cy}, {"button", "left"}, {"clickCount", 1}},
                                [this, token, refId, sel, cx, cy](const QJsonObject&) {
                                    if (!requestActive_ || token != reqToken_) return;
                                    actionLog_ << QString("click(%1 @ %2,%3) -> ok")
                                                      .arg(refId > 0 ? QString("ref=%1").arg(refId) : sel)
                                                      .arg(static_cast<int>(cx)).arg(static_cast<int>(cy));
                                    QTimer::singleShot(140, this, [this, token]() {
                                        if (requestActive_ && token == reqToken_) runNextAction();
                                    });
                                });
                    });
            return;
        }
        const double x = act.value("x").toDouble(0);
        const double y = act.value("y").toDouble(0);
        clickedPoints_.push_back(QPoint(static_cast<int>(x), static_cast<int>(y)));
        sendCdp("Input.dispatchMouseEvent", QJsonObject{{"type", "mouseMoved"}, {"x", x}, {"y", y}});
        sendCdp("Input.dispatchMouseEvent", QJsonObject{{"type", "mousePressed"}, {"x", x}, {"y", y}, {"button", "left"}, {"clickCount", 1}});
        sendCdp("Input.dispatchMouseEvent", QJsonObject{{"type", "mouseReleased"}, {"x", x}, {"y", y}, {"button", "left"}, {"clickCount", 1}},
                [this, token, x, y](const QJsonObject&) {
                    if (!requestActive_ || token != reqToken_) return;
                    actionLog_ << QString("click(%1, %2) -> ok").arg(static_cast<int>(x)).arg(static_cast<int>(y));
                    QTimer::singleShot(140, this, [this, token]() {
                        if (requestActive_ && token == reqToken_) runNextAction();
                    });
                });
        return;
    }

    if (type == "type") {
        const int refId = act.value("ref").toInt(0);
        QString sel = act.value("selector").toString();
        if (refId > 0) sel = QString("[data-af-ref=\"%1\"]").arg(refId);
        const QString txt = act.value("text").toString();

        if (!sel.isEmpty()) {
            const QString js = QString(
                "(() => {"
                "  const el = document.querySelector(%1);"
                "  if (!el) return false;"
                "  el.focus();"
                "  return true;"
                "})()"
            ).arg(jsonStringLiteral(sel));
            sendCdp("Runtime.evaluate", QJsonObject{{"expression", js}}, [this, token, refId, sel, txt](const QJsonObject&) {
                if (!requestActive_ || token != reqToken_) return;
                sendCdp("Input.insertText", QJsonObject{{"text", txt}}, [this, token, refId, sel, txt](const QJsonObject&) {
                    if (!requestActive_ || token != reqToken_) return;
                    actionLog_ << QString("type(%1, \"%2\") -> ok")
                                      .arg(refId > 0 ? QString("ref=%1").arg(refId) : sel, txt.left(40));
                    QTimer::singleShot(100, this, [this, token]() {
                        if (requestActive_ && token == reqToken_) runNextAction();
                    });
                });
            });
            return;
        }
        sendCdp("Input.insertText", QJsonObject{{"text", txt}}, [this, token, txt](const QJsonObject&) {
            if (!requestActive_ || token != reqToken_) return;
            actionLog_ << QString("type(\"%1\") -> ok").arg(txt.left(40));
            QTimer::singleShot(100, this, [this, token]() {
                if (requestActive_ && token == reqToken_) runNextAction();
            });
        });
        return;
    }

    if (type == "keypress") {
        const QString key = act.value("key").toString().trimmed();
        sendCdp("Input.dispatchKeyEvent", buildCdpKeyEventParams(key, "keyDown"));
        sendCdp("Input.dispatchKeyEvent", buildCdpKeyEventParams(key, "keyUp"), [this, token, key](const QJsonObject&) {
            if (!requestActive_ || token != reqToken_) return;
            actionLog_ << QString("keypress(%1) -> ok").arg(key);
            QTimer::singleShot(100, this, [this, token]() {
                if (requestActive_ && token == reqToken_) runNextAction();
            });
        });
        return;
    }

    if (type == "eval") {
        const QString js = act.value("js").toString();
        sendCdp("Runtime.evaluate", QJsonObject{{"expression", js}, {"returnByValue", true}, {"awaitPromise", true}},
                [this, token](const QJsonObject& res) {
                    if (!requestActive_ || token != reqToken_) return;
                    const QJsonValue v = res.value("result").toObject().value("value");
                    QString s = v.isString() ? v.toString() : QString::fromUtf8(QJsonDocument(QJsonArray{v}).toJson(QJsonDocument::Compact));
                    actionLog_ << QString("eval -> %1").arg(s.left(400));
                    QTimer::singleShot(60, this, [this, token]() {
                        if (requestActive_ && token == reqToken_) runNextAction();
                    });
                });
        return;
    }

    actionLog_ << QString("skipped unknown action type '%1'").arg(type);
    runNextAction();
}

void PersistentAiBrowser::runFinalAuditAndScreenshot() {
    if (!requestActive_) return;
    const quint64 token = reqToken_;

    // AI-Dedicated DOM + Interactive Ref Map ([ref=1..N]) + Canvas Pixel Health Probe
    static const QString kAuditJs = QStringLiteral(R"JS(
(() => {
  // Clear old data-af-ref tags and assign fresh sequential refs to visible interactive elements
  document.querySelectorAll('[data-af-ref]').forEach(el => el.removeAttribute('data-af-ref'));
  const selector = 'button, a[href], input, select, textarea, [role="button"], [onclick], .shop-item, .tower-btn, .map-btn, canvas';
  const seen = new Set();
  const refs = [];
  let nextRef = 1;
  for (const el of document.querySelectorAll(selector)) {
    if (seen.has(el) || refs.length >= 40) continue;
    const r = el.getBoundingClientRect();
    const st = getComputedStyle(el);
    if (r.width < 4 || r.height < 4 || st.display === 'none' || st.visibility === 'hidden' || st.opacity === '0') continue;
    seen.add(el);
    const id = nextRef++;
    el.setAttribute('data-af-ref', String(id));
    const tag = el.tagName.toLowerCase();
    const label = (el.innerText || el.value || el.getAttribute('aria-label') || el.getAttribute('placeholder') || el.title || '')
                    .replace(/\s+/g, ' ').trim().slice(0, 48);
    refs.push({
      ref: id,
      tag,
      id: el.id || '',
      cls: (typeof el.className === 'string' ? el.className.trim().split(/\s+/).slice(0, 2).join('.') : ''),
      label,
      disabled: !!el.disabled,
      cx: Math.round(r.left + r.width / 2),
      cy: Math.round(r.top + r.height / 2),
      x: Math.round(r.left),
      y: Math.round(r.top),
      w: Math.round(r.width),
      h: Math.round(r.height)
    });
  }

  const canvases = Array.from(document.querySelectorAll('canvas')).map((c, idx) => {
    const r = c.getBoundingClientRect();
    let nonBlackPct = -1;
    try {
      const ctx = c.getContext('2d');
      if (ctx && c.width > 0 && c.height > 0) {
        const d = ctx.getImageData(0, 0, c.width, c.height).data;
        let tot = 0, lit = 0;
        const step = Math.max(1, Math.floor((c.width * c.height) / 4000));
        for (let i = 0; i < d.length; i += 4 * step) {
          tot++;
          if (d[i+3] > 10 && (d[i] > 20 || d[i+1] > 20 || d[i+2] > 24)) lit++;
        }
        nonBlackPct = tot ? Math.round((lit / tot) * 1000) / 10 : 0;
      }
    } catch (e) {}
    return {
      index: idx,
      ref: Number(c.getAttribute('data-af-ref') || 0),
      id: c.id || '',
      width: c.width,
      height: c.height,
      x: Math.round(r.left),
      y: Math.round(r.top),
      cssW: Math.round(r.width),
      cssH: Math.round(r.height),
      nonBlackPct
    };
  });

  return {
    title: document.title || '',
    url: location.href,
    viewport: { w: window.innerWidth, h: window.innerHeight },
    bodyTextPreview: (document.body ? (document.body.innerText || '') : '').replace(/\s+/g, ' ').trim().slice(0, 650),
    refs,
    canvases
  };
})()
)JS");

    sendCdp("Runtime.evaluate", QJsonObject{{"expression", kAuditJs}, {"returnByValue", true}},
            [this, token](const QJsonObject& res) {
                if (!requestActive_ || token != reqToken_) return;
                domProbe_ = res.value("result").toObject().value("value").toObject();

                if (!reqScreenshot_) {
                    finishStep(true);
                    return;
                }

                sendCdp("Page.captureScreenshot", QJsonObject{{"format", "png"}}, [this, token](const QJsonObject& shotRes) {
                    if (!requestActive_ || token != reqToken_) return;
                    const QByteArray b64 = shotRes.value("data").toString().toLatin1();
                    if (!b64.isEmpty()) {
                        QImage img;
                        if (img.loadFromData(QByteArray::fromBase64(b64), "PNG")) {
                            const auto st = analyzeAndEncodeScreenshot(img, workspaceRoot_, "browser", clickedPoints_);
                            nonDarkPixelPct_ = st.nonDarkPct;
                            screenshotW_ = st.width;
                            screenshotH_ = st.height;
                            savedScreenshotPath_ = st.savedPath;
                            screenshotDataUrl_ = st.dataUrl;
                        }
                    }
                    finishStep(true);
                });
            });
}

void PersistentAiBrowser::finishStep(bool ok, const QString& err) {
    if (!requestActive_) return;
    requestActive_ = false;
    waitingLoadEvent_ = false;
    if (reqTimeoutTimer_) { reqTimeoutTimer_->stop(); reqTimeoutTimer_->deleteLater(); reqTimeoutTimer_.clear(); }

    ToolExecResult r;
    r.ok = ok;
    r.error = err;
    r.durationMs = static_cast<int>(QDateTime::currentMSecsSinceEpoch() - stepStartMs_);
    r.savedImagePath = savedScreenshotPath_;

    if (!ok) {
        r.output = "browser_inspect failed: " + err;
    } else {
        QStringList lines;
        const int totalErrs = exceptions_.size() + consoleErrors_.size() + networkErrors_.size();
        lines << QString("=== AI Browser Audit (%1 | %2 | %3ms) ===")
                     .arg(totalErrs == 0 ? "0 ERRORS" : QString("%1 ERRORS DETECTED").arg(totalErrs))
                     .arg(hotReused_ ? "HOT SESSION" : "COLD BOOT")
                     .arg(r.durationMs);
        lines << QString("URL: %1").arg(domProbe_.value("url").toString(currentPageUrl_));
        lines << QString("Title: %1").arg(domProbe_.value("title").toString());
        if (reqScreenshot_) {
            lines << QString("Viewport: %1x%2 | Non-dark rendered pixels: %3%")
                         .arg(screenshotW_ > 0 ? screenshotW_ : reqWidth_)
                         .arg(screenshotH_ > 0 ? screenshotH_ : reqHeight_)
                         .arg(QString::number(nonDarkPixelPct_, 'f', 1));
            if (!savedScreenshotPath_.isEmpty()) {
                lines << QString("Screenshot saved: %1 (attached visually)").arg(savedScreenshotPath_);
            }
        } else {
            lines << QString("Viewport: %1x%2 | Screenshot skipped (fast DOM/ref mode)").arg(reqWidth_).arg(reqHeight_);
        }

        const QJsonArray canvases = domProbe_.value("canvases").toArray();
        if (!canvases.isEmpty()) {
            lines << QString("\n[Canvas Elements (%1)]").arg(canvases.size());
            for (const auto& cv : canvases) {
                const QJsonObject c = cv.toObject();
                const double pct = c.value("nonBlackPct").toDouble(-1);
                lines << QString("- canvas#%1 (ref=%2 id='%3'): backing=%4x%5 rect=(%6,%7 %8x%9) | 2D lit=%10%11")
                             .arg(c.value("index").toInt())
                             .arg(c.value("ref").toInt())
                             .arg(c.value("id").toString())
                             .arg(c.value("width").toInt()).arg(c.value("height").toInt())
                             .arg(c.value("x").toInt()).arg(c.value("y").toInt())
                             .arg(c.value("cssW").toInt()).arg(c.value("cssH").toInt())
                             .arg(pct >= 0 ? QString("%1%").arg(QString::number(pct, 'f', 1)) : QString("n/a"))
                             .arg(pct >= 0 && pct < 1.0 ? QString("  <-- WARNING: BLANK/BLACK CANVAS!") : QString());
            }
        }

        if (!exceptions_.isEmpty()) {
            lines << QString("\n[Uncaught JS Exceptions (%1)]").arg(exceptions_.size());
            for (const QString& e : exceptions_) lines << "- " + e;
        }
        if (!consoleErrors_.isEmpty()) {
            lines << QString("\n[Console Errors (%1)]").arg(consoleErrors_.size());
            for (const QString& e : consoleErrors_) lines << "- " + e;
        }
        if (!networkErrors_.isEmpty()) {
            lines << QString("\n[Network Errors (%1)]").arg(networkErrors_.size());
            for (const QString& e : networkErrors_) lines << "- " + e;
        }
        if (!consoleWarnings_.isEmpty()) {
            lines << QString("\n[Console Warnings (%1)]").arg(consoleWarnings_.size());
            for (const QString& w : consoleWarnings_) lines << "- " + w;
        }
        if (!actionLog_.isEmpty()) {
            lines << "\n[Interactive Actions]";
            for (const QString& a : actionLog_) lines << "- " + a;
        }

        // AI-Dedicated Interactive Element Reference Map ([ref=N])
        const QJsonArray refs = domProbe_.value("refs").toArray();
        if (!refs.isEmpty()) {
            lines << QString("\n[Interactive Ref Map (%1 elements — click/type with {\"type\":\"click\",\"ref\":N} on same warm session without passing url)]").arg(refs.size());
            for (const auto& rv : refs) {
                const QJsonObject ro = rv.toObject();
                QString ident = ro.value("tag").toString();
                if (!ro.value("id").toString().isEmpty()) ident += "#" + ro.value("id").toString();
                else if (!ro.value("cls").toString().isEmpty()) ident += "." + ro.value("cls").toString();
                lines << QString("[%1] %2%3%4 @(%5,%6 %7x%8)")
                             .arg(ro.value("ref").toInt())
                             .arg(ident)
                             .arg(ro.value("label").toString().isEmpty() ? QString() : QString(" \"%1\"").arg(ro.value("label").toString()))
                             .arg(ro.value("disabled").toBool() ? " [disabled]" : "")
                             .arg(ro.value("cx").toInt()).arg(ro.value("cy").toInt())
                             .arg(ro.value("w").toInt()).arg(ro.value("h").toInt());
            }
        }

        const QString bodyPreview = domProbe_.value("bodyTextPreview").toString();
        if (!bodyPreview.isEmpty()) {
            lines << "\n[Rendered Text Preview]\n" + bodyPreview;
        }

        r.output = lines.join('\n');
        if (!screenshotDataUrl_.isEmpty()) {
            r.imageDataUrls.append(screenshotDataUrl_);
        }
    }

    auto cb = std::move(callback_);
    if (isWarm()) armIdleTimer();
    if (cb) cb(std::move(r));
}

void PersistentAiBrowser::cancelActiveRequest() {
    ++reqToken_;
    requestActive_ = false;
    waitingLoadEvent_ = false;
    callback_ = nullptr;
    if (reqTimeoutTimer_) { reqTimeoutTimer_->stop(); reqTimeoutTimer_->deleteLater(); reqTimeoutTimer_.clear(); }
    if (isWarm()) armIdleTimer();
}

void PersistentAiBrowser::shutdown() {
    cancelActiveRequest();
    if (idleTimer_) idleTimer_->stop();
    if (pollTimer_) { pollTimer_->stop(); pollTimer_->deleteLater(); pollTimer_.clear(); }
    if (cdp_) { cdp_->close(); cdp_->deleteLater(); cdp_.clear(); }
    if (browserProc_) {
        if (browserProc_->state() != QProcess::NotRunning) {
            browserProc_->kill();
            browserProc_->waitForFinished(800);
        }
        browserProc_->deleteLater();
        browserProc_.clear();
    }
    profileDir_.reset();
    pendingCdp_.clear();
    cdpReady_ = false;
    currentViewportW_ = 0;
    currentViewportH_ = 0;
    currentPageUrl_.clear();
}

// ==================== DesktopComputerUse (Native Win32 GUI Control) ====================

bool DesktopComputerUse::isReadOnlyAction(const QString& action) {
    const QString a = action.trimmed().toLower();
    return a == "screenshot" || a == "list_windows" || a == "wait";
}

#ifdef Q_OS_WIN
namespace {

struct WinInfo {
    HWND hwnd = nullptr;
    QString title;
    RECT rect{0, 0, 0, 0};
    bool active = false;
};

std::vector<WinInfo> enumVisibleWindows() {
    std::vector<WinInfo> list;
    const HWND fg = GetForegroundWindow();
    EnumWindows([](HWND hwnd, LPARAM lParam) -> BOOL {
        if (!IsWindowVisible(hwnd) || IsIconic(hwnd)) return TRUE;
        wchar_t buf[256] = {0};
        const int len = GetWindowTextW(hwnd, buf, 255);
        if (len <= 0) return TRUE;
        RECT r{0, 0, 0, 0};
        if (!GetWindowRect(hwnd, &r)) return TRUE;
        if ((r.right - r.left) < 40 || (r.bottom - r.top) < 30) return TRUE;
        auto* out = reinterpret_cast<std::vector<WinInfo>*>(lParam);
        out->push_back(WinInfo{hwnd, QString::fromWCharArray(buf, len), r, false});
        return TRUE;
    }, reinterpret_cast<LPARAM>(&list));
    for (auto& w : list) w.active = (w.hwnd == fg);
    return list;
}

std::optional<WinInfo> findWindowByTitle(const QString& needle) {
    if (needle.trimmed().isEmpty()) return std::nullopt;
    const auto wins = enumVisibleWindows();
    for (const auto& w : wins) {
        if (w.title.contains(needle, Qt::CaseInsensitive)) return w;
    }
    return std::nullopt;
}

void moveMouseAbs(int x, int y) {
    const int vx = GetSystemMetrics(SM_XVIRTUALSCREEN);
    const int vy = GetSystemMetrics(SM_YVIRTUALSCREEN);
    const int vw = qMax(1, GetSystemMetrics(SM_CXVIRTUALSCREEN));
    const int vh = qMax(1, GetSystemMetrics(SM_CYVIRTUALSCREEN));
    INPUT in{};
    in.type = INPUT_MOUSE;
    in.mi.dx = static_cast<LONG>(((x - vx) * 65535.0) / vw);
    in.mi.dy = static_cast<LONG>(((y - vy) * 65535.0) / vh);
    in.mi.dwFlags = MOUSEEVENTF_MOVE | MOUSEEVENTF_ABSOLUTE | MOUSEEVENTF_VIRTUALDESK;
    SendInput(1, &in, sizeof(INPUT));
}

void sendMouseButton(DWORD downFlag, DWORD upFlag) {
    INPUT ins[2]{};
    ins[0].type = INPUT_MOUSE;
    ins[0].mi.dwFlags = downFlag;
    ins[1].type = INPUT_MOUSE;
    ins[1].mi.dwFlags = upFlag;
    SendInput(2, ins, sizeof(INPUT));
}

WORD mapKeyNameToVk(const QString& rawKey) {
    const QString k = rawKey.trimmed().toLower();
    if (k == "ctrl" || k == "control") return VK_CONTROL;
    if (k == "alt") return VK_MENU;
    if (k == "shift") return VK_SHIFT;
    if (k == "win" || k == "meta" || k == "super") return VK_LWIN;
    if (k == "enter" || k == "return") return VK_RETURN;
    if (k == "esc" || k == "escape") return VK_ESCAPE;
    if (k == "tab") return VK_TAB;
    if (k == "space") return VK_SPACE;
    if (k == "backspace") return VK_BACK;
    if (k == "delete" || k == "del") return VK_DELETE;
    if (k == "up") return VK_UP;
    if (k == "down") return VK_DOWN;
    if (k == "left") return VK_LEFT;
    if (k == "right") return VK_RIGHT;
    if (k == "home") return VK_HOME;
    if (k == "end") return VK_END;
    if (k == "pageup" || k == "pgup") return VK_PRIOR;
    if (k == "pagedown" || k == "pgdn") return VK_NEXT;
    if (k.startsWith('f') && k.size() <= 3) {
        bool ok = false;
        const int fn = k.mid(1).toInt(&ok);
        if (ok && fn >= 1 && fn <= 12) return static_cast<WORD>(VK_F1 + fn - 1);
    }
    if (k.size() == 1) {
        const QChar c = k[0].toUpper();
        if ((c >= 'A' && c <= 'Z') || (c >= '0' && c <= '9')) return static_cast<WORD>(c.unicode());
    }
    return 0;
}

} // namespace
#endif

ToolExecResult DesktopComputerUse::executeSync(const QJsonObject& args, const QString& workspaceRoot) {
    QElapsedTimer et;
    et.start();
    ToolExecResult res;
    const QString action = args.value("action").toString().trimmed().toLower();
    const QString winTitle = args.value("window_title").toString().trimmed();

    auto captureShot = [&](const QString& targetTitle, const QJsonArray& regionArr) -> VisualHealthStats {
        QScreen* screen = QGuiApplication::primaryScreen();
        if (!screen) return {};
        int gx = 0, gy = 0, gw = -1, gh = -1;
#ifdef Q_OS_WIN
        if (!targetTitle.isEmpty()) {
            if (const auto w = findWindowByTitle(targetTitle)) {
                gx = w->rect.left;
                gy = w->rect.top;
                gw = qMax(1, static_cast<int>(w->rect.right - w->rect.left));
                gh = qMax(1, static_cast<int>(w->rect.bottom - w->rect.top));
            }
        }
#endif
        if (regionArr.size() == 4) {
            gx = regionArr[0].toInt();
            gy = regionArr[1].toInt();
            gw = qMax(1, regionArr[2].toInt());
            gh = qMax(1, regionArr[3].toInt());
        }
        const QPixmap pm = screen->grabWindow(0, gx, gy, gw, gh);
        return analyzeAndEncodeScreenshot(pm.toImage(), workspaceRoot, "screen");
    };

    if (action == "list_windows") {
#ifdef Q_OS_WIN
        const auto wins = enumVisibleWindows();
        QStringList lines;
        lines << QString("Visible Desktop Windows (%1):").arg(wins.size());
        for (const auto& w : wins) {
            lines << QString("- %1\"%2\"  rect=(%3,%4 %5x%6)")
                         .arg(w.active ? "[ACTIVE] " : "")
                         .arg(w.title)
                         .arg(w.rect.left).arg(w.rect.top)
                         .arg(w.rect.right - w.rect.left).arg(w.rect.bottom - w.rect.top);
        }
        res.ok = true;
        res.output = lines.join('\n');
#else
        res.ok = false;
        res.error = "list_windows is only supported on Windows.";
#endif
        res.durationMs = static_cast<int>(et.elapsed());
        return res;
    }

    if (action == "screenshot") {
        const auto st = captureShot(winTitle, args.value("region").toArray());
        if (st.dataUrl.isEmpty()) {
            res.ok = false;
            res.error = "Failed to capture desktop/window screenshot.";
            res.output = res.error;
        } else {
            res.ok = true;
            res.savedImagePath = st.savedPath;
            res.output = QString("Captured screenshot (%1x%2 | non-dark pixels: %3%)%4\nSaved: %5")
                             .arg(st.width).arg(st.height)
                             .arg(QString::number(st.nonDarkPct, 'f', 1))
                             .arg(winTitle.isEmpty() ? QString() : QString(" [window: %1]").arg(winTitle))
                             .arg(st.savedPath);
            res.imageDataUrls.append(st.dataUrl);
        }
        res.durationMs = static_cast<int>(et.elapsed());
        return res;
    }

    if (action == "wait") {
        const int ms = qBound(50, args.value("ms").toInt(500), 8000);
        QThread::msleep(static_cast<unsigned long>(ms));
        res.ok = true;
        res.output = QString("Waited %1 ms.").arg(ms);
        if (args.value("screenshot_after").toBool(false)) {
            const auto st = captureShot(winTitle, args.value("region").toArray());
            if (!st.dataUrl.isEmpty()) {
                res.savedImagePath = st.savedPath;
                res.imageDataUrls.append(st.dataUrl);
                res.output += QString("\nPost-wait screenshot (%1x%2): %3").arg(st.width).arg(st.height).arg(st.savedPath);
            }
        }
        res.durationMs = static_cast<int>(et.elapsed());
        return res;
    }

#ifdef Q_OS_WIN
    int baseX = 0;
    int baseY = 0;
    if (!winTitle.isEmpty()) {
        if (const auto w = findWindowByTitle(winTitle)) {
            SetForegroundWindow(w->hwnd);
            QThread::msleep(80);
            baseX = w->rect.left;
            baseY = w->rect.top;
        }
    }

    if (action == "click" || action == "double_click" || action == "right_click" || action == "move") {
        const int x = baseX + args.value("x").toInt(0);
        const int y = baseY + args.value("y").toInt(0);
        moveMouseAbs(x, y);
        QThread::msleep(40);
        if (action == "click") {
            sendMouseButton(MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP);
        } else if (action == "double_click") {
            sendMouseButton(MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP);
            QThread::msleep(50);
            sendMouseButton(MOUSEEVENTF_LEFTDOWN, MOUSEEVENTF_LEFTUP);
        } else if (action == "right_click") {
            sendMouseButton(MOUSEEVENTF_RIGHTDOWN, MOUSEEVENTF_RIGHTUP);
        }
        res.ok = true;
        res.output = QString("Executed %1 at (%2, %3).").arg(action).arg(x).arg(y);
    } else if (action == "drag") {
        const int x1 = baseX + args.value("x").toInt(0);
        const int y1 = baseY + args.value("y").toInt(0);
        const int x2 = baseX + args.value("to_x").toInt(x1);
        const int y2 = baseY + args.value("to_y").toInt(y1);
        moveMouseAbs(x1, y1);
        QThread::msleep(30);
        INPUT dn{}; dn.type = INPUT_MOUSE; dn.mi.dwFlags = MOUSEEVENTF_LEFTDOWN;
        SendInput(1, &dn, sizeof(INPUT));
        QThread::msleep(40);
        moveMouseAbs(x2, y2);
        QThread::msleep(40);
        INPUT up{}; up.type = INPUT_MOUSE; up.mi.dwFlags = MOUSEEVENTF_LEFTUP;
        SendInput(1, &up, sizeof(INPUT));
        res.ok = true;
        res.output = QString("Dragged from (%1, %2) to (%3, %4).").arg(x1).arg(y1).arg(x2).arg(y2);
    } else if (action == "scroll") {
        if (args.contains("x") && args.contains("y")) {
            moveMouseAbs(baseX + args.value("x").toInt(0), baseY + args.value("y").toInt(0));
            QThread::msleep(30);
        }
        const int deltaY = args.value("delta_y").toInt(-360);
        INPUT in{};
        in.type = INPUT_MOUSE;
        in.mi.dwFlags = MOUSEEVENTF_WHEEL;
        in.mi.mouseData = static_cast<DWORD>(deltaY);
        SendInput(1, &in, sizeof(INPUT));
        res.ok = true;
        res.output = QString("Scrolled wheel delta=%1.").arg(deltaY);
    } else if (action == "type") {
        const QString txt = args.value("text").toString();
        std::vector<INPUT> inputs;
        inputs.reserve(static_cast<size_t>(txt.size()) * 2);
        for (const QChar ch : txt) {
            INPUT dn{}; dn.type = INPUT_KEYBOARD; dn.ki.wScan = ch.unicode(); dn.ki.dwFlags = KEYEVENTF_UNICODE;
            INPUT up{}; up.type = INPUT_KEYBOARD; up.ki.wScan = ch.unicode(); up.ki.dwFlags = KEYEVENTF_UNICODE | KEYEVENTF_KEYUP;
            inputs.push_back(dn);
            inputs.push_back(up);
        }
        if (!inputs.empty()) SendInput(static_cast<UINT>(inputs.size()), inputs.data(), sizeof(INPUT));
        res.ok = true;
        res.output = QString("Typed %1 characters.").arg(txt.size());
    } else if (action == "keypress") {
        const QString combo = args.value("keys").toString().trimmed();
        std::vector<WORD> vks;
        for (const QString& part : combo.split('+', Qt::SkipEmptyParts)) {
            const WORD vk = mapKeyNameToVk(part);
            if (vk != 0) vks.push_back(vk);
        }
        if (vks.empty()) {
            res.ok = false;
            res.error = "Unrecognized key combination: " + combo;
            res.output = res.error;
        } else {
            std::vector<INPUT> seq;
            for (WORD vk : vks) {
                INPUT dn{}; dn.type = INPUT_KEYBOARD; dn.ki.wVk = vk;
                seq.push_back(dn);
            }
            for (auto it = vks.rbegin(); it != vks.rend(); ++it) {
                INPUT up{}; up.type = INPUT_KEYBOARD; up.ki.wVk = *it; up.ki.dwFlags = KEYEVENTF_KEYUP;
                seq.push_back(up);
            }
            SendInput(static_cast<UINT>(seq.size()), seq.data(), sizeof(INPUT));
            res.ok = true;
            res.output = QString("Pressed keys: %1").arg(combo);
        }
    } else {
        res.ok = false;
        res.error = "Unsupported computer_use action: " + action;
        res.output = res.error;
    }

    if (res.ok && args.value("screenshot_after").toBool(true)) {
        QThread::msleep(160);
        const auto st = captureShot(winTitle, args.value("region").toArray());
        if (!st.dataUrl.isEmpty()) {
            res.savedImagePath = st.savedPath;
            res.imageDataUrls.append(st.dataUrl);
            res.output += QString("\nPost-action screenshot (%1x%2 | non-dark: %3%): %4")
                              .arg(st.width).arg(st.height)
                              .arg(QString::number(st.nonDarkPct, 'f', 1))
                              .arg(st.savedPath);
        }
    }
#else
    res.ok = false;
    res.error = "GUI actions require Windows.";
    res.output = res.error;
#endif
    res.durationMs = static_cast<int>(et.elapsed());
    return res;
}

} // namespace af
