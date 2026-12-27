#pragma once

#include "core/CodexTools.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QMap>
#include <QNetworkAccessManager>
#include <QObject>
#include <QPoint>
#include <QPointer>
#include <QProcess>
#include <QString>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <functional>
#include <memory>
#include <vector>

namespace af {

// Minimal pure-C++20 RFC-6455 WebSocket client over localhost QTcpSocket (zero Qt6::WebSockets dependency)
class LocalCdpSocket : public QObject {
    Q_OBJECT
public:
    explicit LocalCdpSocket(QObject* parent = nullptr);
    ~LocalCdpSocket() override;

    bool isConnected() const { return handshakeDone_; }
    void connectToUrl(const QString& wsUrl);
    void sendText(const QString& text);
    void close();

signals:
    void connected();
    void disconnected();
    void textMessageReceived(const QString& text);
    void errorOccurred(const QString& err);

private:
    void onReadyRead();
    void parseFrames();
    void sendFrame(quint8 opcode, const QByteArray& payload);

    QTcpSocket* sock_ = nullptr;
    QString path_;
    QString hostHeader_;
    bool handshakeDone_ = false;
    QByteArray recvBuf_;
    QByteArray fragBuf_;
    quint8 fragOpcode_ = 0;
};

// Persistent Hot-Pool AI-Dedicated Headless Browser (Pure C++20 Chrome/Edge CDP):
// - Launches headless Chromium ONCE on demand and stays hot across multi-turn interactions (30-120ms/step, 5-10x faster!)
// - Maintains stateful page/DOM/game session across calls when `url` is omitted
// - Auto-tags visible interactive elements with `[ref=1..N]` for one-shot accurate clicking/typing without guessing coordinates
// - Supports optional `screenshot: false` (0 vision tokens, ultra-fast DOM/console check) and `close: true`
// - Automatically reclaims process & temp profile after 5 minutes of inactivity (0 MB idle footprint, strict RAII!)
class PersistentAiBrowser : public QObject {
    Q_OBJECT
public:
    explicit PersistentAiBrowser(QObject* parent = nullptr);
    ~PersistentAiBrowser() override;

    static QString findBrowserExecutable();
    bool isWarm() const;

    void execute(const QJsonObject& args,
                 const QString& workspaceRoot,
                 std::function<void(ToolExecResult)> callback);

    void cancelActiveRequest();
    void shutdown();

private:
    void bootWarmBrowser();
    void pollDevToolsTarget();
    void connectCdp(const QString& wsUrl);
    void beginStepOnWarmCdp();
    int sendCdp(const QString& method, const QJsonObject& params = {},
                std::function<void(const QJsonObject&)> onResult = nullptr);
    void onCdpMessage(const QString& text);
    void runNextAction();
    void runFinalAuditAndScreenshot();
    void finishStep(bool ok, const QString& err = {});
    void armIdleTimer();

    // Persistent warm browser state
    std::unique_ptr<QTemporaryDir> profileDir_;
    QPointer<QProcess> browserProc_;
    QPointer<LocalCdpSocket> cdp_;
    QNetworkAccessManager* nam_ = nullptr;
    QPointer<QTimer> pollTimer_;
    QPointer<QTimer> idleTimer_;
    quint16 debugPort_ = 0;
    int pollAttempts_ = 0;
    int nextMsgId_ = 1;
    int currentViewportW_ = 0;
    int currentViewportH_ = 0;
    QString currentPageUrl_;
    bool cdpReady_ = false;
    QMap<int, std::function<void(const QJsonObject&)>> pendingCdp_;

    // Per-request state
    bool requestActive_ = false;
    bool hotReused_ = false;
    bool waitingLoadEvent_ = false;
    quint64 reqToken_ = 0;
    QPointer<QTimer> reqTimeoutTimer_;
    std::function<void(ToolExecResult)> callback_;

    QString targetUrl_;
    QString workspaceRoot_;
    int reqWidth_ = 1280;
    int reqHeight_ = 800;
    int reqWaitMs_ = 600;
    int reqTimeoutMs_ = 30000;
    bool reqScreenshot_ = true;
    QJsonArray actions_;
    int actionIdx_ = 0;
    qint64 stepStartMs_ = 0;

    // Runtime telemetry (cleared on fresh navigation, preserved across stateful follow-up actions)
    QStringList exceptions_;
    QStringList consoleErrors_;
    QStringList consoleWarnings_;
    QStringList consoleLogs_;
    QStringList networkErrors_;
    QStringList actionLog_;
    std::vector<QPoint> clickedPoints_;
    QJsonObject domProbe_;
    QString savedScreenshotPath_;
    QString screenshotDataUrl_;
    double nonDarkPixelPct_ = 0.0;
    int screenshotW_ = 0;
    int screenshotH_ = 0;
};

// Native Windows Desktop Computer Use Engine (Win32 SendInput + QScreen/GDI):
// Provides real desktop eyes (list_windows, screenshot) and hands (click, double_click, right_click,
// move, drag, scroll, type Unicode, keypress combos, wait).
class DesktopComputerUse {
public:
    static bool isReadOnlyAction(const QString& action);
    static ToolExecResult executeSync(const QJsonObject& args, const QString& workspaceRoot);
};

} // namespace af
