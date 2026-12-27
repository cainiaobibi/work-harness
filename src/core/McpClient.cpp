#include "core/McpClient.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QStandardPaths>
#include <QUrl>

#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace af {

namespace {

constexpr const char* kMcpServersKey = "mcp_servers_json";
constexpr const char* kMcpToolsCacheKey = "mcp_tools_cache_json";

bool isLocalOrLanHost(const QString& hostRaw) {
    const QString h = hostRaw.trimmed().toLower();
    if (h.isEmpty() || h == "localhost" || h == "127.0.0.1" || h == "::1" || h.endsWith(".local")) return true;
    if (h.startsWith("192.168.") || h.startsWith("10.")) return true;
    if (h.startsWith("172.")) {
        const QStringList p = h.split('.');
        if (p.size() >= 2 && p[1].toInt() >= 16 && p[1].toInt() <= 31) return true;
    }
    return false;
}

class McpExternalProxyFactory : public QNetworkProxyFactory {
public:
    explicit McpExternalProxyFactory(Storage* st) : storage_(st) {}
    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery& query) override {
        if (isLocalOrLanHost(query.peerHostName())) {
            return {QNetworkProxy(QNetworkProxy::NoProxy)};
        }
        if (storage_) {
            const QString raw = storage_->getSetting("web_proxy_url", "").trimmed();
            const QString low = raw.toLower();
            if (low == "direct" || low == "none" || low == "off") {
                return {QNetworkProxy(QNetworkProxy::NoProxy)};
            }
            if (!raw.isEmpty() && low != "system" && low != "auto") {
                const QUrl u = QUrl::fromUserInput(raw);
                if (u.isValid() && !u.host().isEmpty()) {
                    QNetworkProxy::ProxyType pt = QNetworkProxy::HttpProxy;
                    if (u.scheme().startsWith("socks", Qt::CaseInsensitive)) pt = QNetworkProxy::Socks5Proxy;
                    return {QNetworkProxy(pt, u.host(), static_cast<quint16>(u.port(8080)), u.userName(), u.password())};
                }
            }
        }
        return QNetworkProxyFactory::systemProxyForQuery(query);
    }
private:
    Storage* storage_ = nullptr;
};

#ifdef Q_OS_WIN
void* attachWinJobKillOnClose(qint64 pid) {
    if (pid <= 0) return nullptr;
    HANDLE j = CreateJobObjectW(nullptr, nullptr);
    if (!j) return nullptr;
    JOBOBJECT_EXTENDED_LIMIT_INFORMATION info{};
    info.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
    SetInformationJobObject(j, JobObjectExtendedLimitInformation, &info, sizeof(info));
    HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(pid));
    if (!hProc) {
        CloseHandle(j);
        return nullptr;
    }
    if (!AssignProcessToJobObject(j, hProc)) {
        CloseHandle(hProc);
        CloseHandle(j);
        return nullptr;
    }
    CloseHandle(hProc);
    return j;
}

void killWinTreeAndCloseJob(qint64 pid, void*& jobPtr) {
    if (pid > 0) {
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap != INVALID_HANDLE_VALUE) {
            std::vector<std::pair<DWORD, DWORD>> edges;
            PROCESSENTRY32W pe{};
            pe.dwSize = sizeof(pe);
            if (Process32FirstW(snap, &pe)) {
                do {
                    edges.emplace_back(pe.th32ProcessID, pe.th32ParentProcessID);
                } while (Process32NextW(snap, &pe));
            }
            CloseHandle(snap);

            const DWORD root = static_cast<DWORD>(pid);
            std::vector<DWORD> toKill;
            std::vector<DWORD> q{root};
            QSet<DWORD> seen{root};
            while (!q.empty()) {
                const DWORD cur = q.back();
                q.pop_back();
                for (const auto& [cid, ppid] : edges) {
                    if (ppid == cur && !seen.contains(cid)) {
                        seen.insert(cid);
                        q.push_back(cid);
                        toKill.push_back(cid);
                    }
                }
            }
            for (int i = static_cast<int>(toKill.size()) - 1; i >= 0; --i) {
                if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, toKill[static_cast<size_t>(i)])) {
                    TerminateProcess(h, 1);
                    CloseHandle(h);
                }
            }
        }
    }
    if (jobPtr) {
        HANDLE j = static_cast<HANDLE>(jobPtr);
        TerminateJobObject(j, 1);
        CloseHandle(j);
        jobPtr = nullptr;
    }
}

QString resolveWindowsExecutable(const QString& rawCmd) {
    const QString cmd = rawCmd.trimmed();
    if (cmd.isEmpty()) return cmd;
    if (QFileInfo::exists(cmd)) return QDir::toNativeSeparators(QFileInfo(cmd).absoluteFilePath());
    QString found = QStandardPaths::findExecutable(cmd);
    if (!found.isEmpty()) return QDir::toNativeSeparators(found);
    if (!cmd.contains('.') && !cmd.contains('\\') && !cmd.contains('/')) {
        for (const char* ext : {".cmd", ".bat", ".exe"}) {
            found = QStandardPaths::findExecutable(cmd + ext);
            if (!found.isEmpty()) return QDir::toNativeSeparators(found);
        }
    }
    return cmd;
}
#endif

// Extract a JSON-RPC response object from either plain application/json or text/event-stream SSE body
bool parseHttpMcpResponseBody(const QByteArray& body, const QString& contentType, QJsonObject& outObj, QString& errOut) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) {
        outObj = QJsonObject{};
        return true;
    }
    if (contentType.contains("text/event-stream", Qt::CaseInsensitive) || trimmed.startsWith("event:") || trimmed.startsWith("data:")) {
        // Parse SSE lines and return the last valid JSON-RPC object containing result or error
        QJsonObject lastJson;
        const QList<QByteArray> lines = body.split('\n');
        for (QByteArray line : lines) {
            line = line.trimmed();
            if (!line.startsWith("data:")) continue;
            const QByteArray payload = line.mid(5).trimmed();
            if (payload.isEmpty() || payload == "[DONE]") continue;
            const QJsonDocument d = QJsonDocument::fromJson(payload);
            if (d.isObject()) {
                const QJsonObject o = d.object();
                if (o.contains("result") || o.contains("error")) {
                    outObj = o;
                    return true;
                }
                lastJson = o;
            }
        }
        if (!lastJson.isEmpty()) {
            outObj = lastJson;
            return true;
        }
        errOut = QString("HTTP MCP SSE 响应中未找到有效 JSON-RPC 载荷：%1").arg(QString::fromUtf8(trimmed.left(240)));
        return false;
    }
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        errOut = QString("HTTP MCP 返回非 JSON 对象：%1").arg(QString::fromUtf8(trimmed.left(240)));
        return false;
    }
    outObj = doc.object();
    return true;
}

} // namespace

McpClientManager& McpClientManager::instance() {
    static McpClientManager* s_inst = nullptr;
    if (!s_inst) {
        s_inst = new McpClientManager(qApp);
        if (qApp) {
            QObject::connect(qApp, &QCoreApplication::aboutToQuit, s_inst, []() {
                if (s_inst) s_inst->disconnectAll();
            });
        }
    }
    return *s_inst;
}

McpClientManager::McpClientManager(QObject* parent) : QObject(parent) {}

McpClientManager::~McpClientManager() {
    disconnectAll();
}

QNetworkAccessManager* McpClientManager::ensureNam(Storage* storage) {
    if (!nam_ || lastNamStorage_ != storage) {
        if (nam_) nam_->deleteLater();
        nam_ = new QNetworkAccessManager(this);
        nam_->setProxyFactory(new McpExternalProxyFactory(storage));
        lastNamStorage_ = storage;
    }
    return nam_;
}

// ==================== Persistence & Naming ====================

std::vector<McpServerConfig> McpClientManager::loadServers(Storage* storage) {
    std::vector<McpServerConfig> out;
    if (!storage) return out;
    const QString raw = storage->getSetting(kMcpServersKey, "[]");
    const QJsonArray arr = QJsonDocument::fromJson(raw.toUtf8()).array();
    for (const QJsonValue& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        McpServerConfig c;
        c.id = o.value("id").toString();
        if (c.id.isEmpty()) c.id = generateId("mcp");
        c.name = o.value("name").toString().trimmed();
        c.transport = o.value("transport").toString("stdio").trimmed().toLower();
        if (c.transport != "http") c.transport = "stdio";
        c.commandOrUrl = o.value("commandOrUrl").toString().trimmed();
        c.args = o.value("args").toString();
        for (const auto& av : o.value("argsList").toArray()) {
            c.argsList << av.toString();
        }
        c.cwd = o.value("cwd").toString().trimmed();
        c.envJson = Storage::unprotectSecret(o.value("envJson").toString());
        c.headersJson = Storage::unprotectSecret(o.value("headersJson").toString());
        c.sourceUrl = o.value("sourceUrl").toString().trimmed();
        c.installDir = o.value("installDir").toString().trimmed();
        c.approvalOverride = o.value("approvalOverride").toString("inherit").trimmed().toLower();
        if (c.approvalOverride != "auto" && c.approvalOverride != "ask" && c.approvalOverride != "deny") {
            c.approvalOverride = "inherit";
        }
        c.enabled = o.value("enabled").toBool(true);
        if (!c.name.isEmpty()) out.push_back(std::move(c));
    }
    return out;
}

void McpClientManager::saveServers(Storage* storage, const std::vector<McpServerConfig>& servers) {
    if (!storage) return;
    QJsonArray arr;
    for (const auto& c : servers) {
        QJsonArray al;
        for (const QString& a : c.argsList) al.append(a);
        QJsonObject obj{
            {"id", c.id.isEmpty() ? generateId("mcp") : c.id},
            {"name", c.name},
            {"transport", c.transport},
            {"commandOrUrl", c.commandOrUrl},
            {"args", c.args},
            {"argsList", al},
            {"cwd", c.cwd},
            {"envJson", c.envJson.trimmed().isEmpty() ? QString() : Storage::protectSecret(c.envJson)},
            {"headersJson", c.headersJson.trimmed().isEmpty() ? QString() : Storage::protectSecret(c.headersJson)},
            {"sourceUrl", c.sourceUrl},
            {"installDir", c.installDir},
            {"approvalOverride", c.approvalOverride},
            {"enabled", c.enabled}
        };
        arr.append(obj);
    }
    storage->setSetting(kMcpServersKey, QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
}

std::vector<McpCachedTool> McpClientManager::loadCachedTools(Storage* storage, const QString& serverId) {
    std::vector<McpCachedTool> out;
    if (!storage) return out;
    const QString raw = storage->getSetting(kMcpToolsCacheKey, "{}");
    const QJsonObject root = QJsonDocument::fromJson(raw.toUtf8()).object();
    for (auto it = root.begin(); it != root.end(); ++it) {
        if (!serverId.isEmpty() && it.key() != serverId) continue;
        if (!it.value().isArray()) continue;
        for (const auto& tv : it.value().toArray()) {
            if (!tv.isObject()) continue;
            const QJsonObject o = tv.toObject();
            McpCachedTool t;
            t.serverId = it.key();
            t.serverName = o.value("serverName").toString();
            t.toolName = o.value("toolName").toString();
            t.qualifiedName = o.value("qualifiedName").toString();
            t.description = o.value("description").toString();
            t.inputSchema = o.value("inputSchema").toObject();
            t.safetyLevel = o.value("safetyLevel").toString("workspace_write");
            if (!t.toolName.isEmpty() && !t.qualifiedName.isEmpty()) {
                out.push_back(std::move(t));
            }
        }
    }
    return out;
}

void McpClientManager::saveCachedToolsForServer(Storage* storage,
                                                const QString& serverId,
                                                const std::vector<McpCachedTool>& tools) {
    if (!storage || serverId.trimmed().isEmpty()) return;
    const QString raw = storage->getSetting(kMcpToolsCacheKey, "{}");
    QJsonObject root = QJsonDocument::fromJson(raw.toUtf8()).object();
    QJsonArray arr;
    for (const auto& t : tools) {
        arr.append(QJsonObject{
            {"serverName", t.serverName},
            {"toolName", t.toolName},
            {"qualifiedName", t.qualifiedName},
            {"description", t.description},
            {"inputSchema", t.inputSchema},
            {"safetyLevel", t.safetyLevel}
        });
    }
    root.insert(serverId, arr);
    storage->setSetting(kMcpToolsCacheKey, QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
}

void McpClientManager::removeCachedToolsForServer(Storage* storage, const QString& serverId) {
    if (!storage || serverId.trimmed().isEmpty()) return;
    const QString raw = storage->getSetting(kMcpToolsCacheKey, "{}");
    QJsonObject root = QJsonDocument::fromJson(raw.toUtf8()).object();
    if (root.contains(serverId)) {
        root.remove(serverId);
        storage->setSetting(kMcpToolsCacheKey, QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
    }
}

QString McpClientManager::sanitizeIdentifier(const QString& raw) {
    QString out;
    out.reserve(raw.size());
    bool prevUnder = false;
    for (const QChar ch : raw.toLower()) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            out.append(ch);
            prevUnder = false;
        } else if (!prevUnder && !out.isEmpty()) {
            out.append('_');
            prevUnder = true;
        }
    }
    while (out.endsWith('_')) out.chop(1);
    return out;
}

QString McpClientManager::makeQualifiedToolName(const QString& serverName,
                                                const QString& serverId,
                                                const QString& originalToolName) {
    QString srv = sanitizeIdentifier(serverName);
    if (srv.isEmpty()) srv = sanitizeIdentifier(serverId);
    if (srv.isEmpty()) srv = "srv";
    if (srv.size() > 18) srv = srv.left(18);

    QString tn = sanitizeIdentifier(originalToolName);
    if (tn.isEmpty()) tn = "tool";

    QString full = QString("mcp__%1__%2").arg(srv, tn);
    if (full.size() <= 64) return full;

    // Deterministic 6-hex collision-proof suffix when original tool name is very long
    const QByteArray digest = QCryptographicHash::hash((serverId + ":" + originalToolName).toUtf8(),
                                                       QCryptographicHash::Sha1).toHex().left(6);
    const int keepTool = qMax(8, 64 - 5 - srv.size() - 2 - 7);
    return QString("mcp__%1__%2_%3").arg(srv, tn.left(keepTool), QString::fromLatin1(digest));
}

QStringList McpClientManager::splitShellArgs(const QString& argsStr) {
    QStringList out;
    QString cur;
    QChar quote = QChar(0);
    bool inTok = false;
    for (int i = 0; i < argsStr.size(); ++i) {
        const QChar c = argsStr.at(i);
        if (quote != QChar(0)) {
            if (c == quote) {
                quote = QChar(0);
            } else if (c == '\\' && quote == '"' && i + 1 < argsStr.size() && argsStr.at(i + 1) == '"') {
                cur.append('"');
                ++i;
            } else {
                cur.append(c);
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            inTok = true;
            continue;
        }
        if (c.isSpace()) {
            if (inTok) {
                out << cur;
                cur.clear();
                inTok = false;
            }
            continue;
        }
        cur.append(c);
        inTok = true;
    }
    if (inTok) out << cur;
    return out;
}

QStringList McpClientManager::resolveArgsList(const McpServerConfig& cfg) {
    if (!cfg.argsList.isEmpty()) return cfg.argsList;
    return splitShellArgs(cfg.args);
}

McpServerRuntimeState McpClientManager::runtimeState(const QString& serverId) const {
    return states_.value(serverId);
}

// ==================== Stdio Transport ====================

void McpClientManager::failAllStdioPending(const QString& serverId, const QString& reason) {
    auto s = stdioSessions_.value(serverId);
    if (!s) return;
    auto waiters = std::move(s->readyWaiters);
    s->readyWaiters.clear();
    s->initializing = false;
    s->initialized = false;
    for (auto& w : waiters) {
        if (w) w(false, reason);
    }
    auto pendingCopy = s->pending;
    s->pending.clear();
    for (auto it = pendingCopy.begin(); it != pendingCopy.end(); ++it) {
        if (it.value()->timer) {
            it.value()->timer->stop();
            it.value()->timer->deleteLater();
        }
        if (it.value()->cb) it.value()->cb(false, {}, reason);
    }
}

void McpClientManager::ensureStdioReady(const McpServerConfig& cfg,
                                        std::function<void(bool ok, const QString& err)> onReady,
                                        int timeoutMs) {
    auto existing = stdioSessions_.value(cfg.id);
    if (existing && existing->proc && existing->proc->state() == QProcess::Running) {
        if (existing->initialized) {
            onReady(true, {});
            return;
        }
        if (existing->initializing) {
            existing->readyWaiters.push_back(std::move(onReady));
            return;
        }
    }

    disconnectServer(cfg.id);

    auto s = std::make_shared<StdioSession>();
    s->cfg = cfg;
    s->initializing = true;
    s->readyWaiters.push_back(std::move(onReady));
    s->proc = new QProcess(this);
    stdioSessions_.insert(cfg.id, s);

    states_[cfg.id].status = "connecting";
    states_[cfg.id].lastError.clear();
    emit serverStateChanged(cfg.id);

    // Environment: force UTF-8 for Python MCP servers + apply custom envJson
    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("PYTHONUTF8", "1");
    env.insert("PYTHONIOENCODING", "utf-8");
    if (!cfg.envJson.trimmed().isEmpty()) {
        const QJsonObject eo = QJsonDocument::fromJson(cfg.envJson.toUtf8()).object();
        for (auto it = eo.begin(); it != eo.end(); ++it) {
            if (!it.key().trimmed().isEmpty()) {
                env.insert(it.key().trimmed(), it.value().toString());
            }
        }
    }
    s->proc->setProcessEnvironment(env);
    if (!cfg.cwd.trimmed().isEmpty() && QDir(cfg.cwd).exists()) {
        s->proc->setWorkingDirectory(cfg.cwd);
    }

    const QString serverId = cfg.id;
    connect(s->proc, &QProcess::readyReadStandardOutput, this, [this, serverId]() {
        onStdioReadyRead(serverId);
    });
    connect(s->proc, &QProcess::readyReadStandardError, this, [this, serverId]() {
        auto sess = stdioSessions_.value(serverId);
        if (!sess || !sess->proc) return;
        sess->stderrTail += QString::fromUtf8(sess->proc->readAllStandardError());
        if (sess->stderrTail.size() > 4096) sess->stderrTail = sess->stderrTail.right(4096);
    });
    connect(s->proc, &QProcess::errorOccurred, this, [this, serverId](QProcess::ProcessError pe) {
        auto sess = stdioSessions_.value(serverId);
        if (!sess) return;
        const QString err = QString("MCP stdio 进程启动/通信失败（%1）：%2%3")
                                .arg(static_cast<int>(pe))
                                .arg(sess->proc ? sess->proc->errorString() : QString())
                                .arg(sess->stderrTail.trimmed().isEmpty() ? QString() : ("\nstderr: " + sess->stderrTail.trimmed().right(400)));
        states_[serverId].status = "error";
        states_[serverId].lastError = err;
        emit serverStateChanged(serverId);
        failAllStdioPending(serverId, err);
    });
    connect(s->proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, serverId](int exitCode, QProcess::ExitStatus) {
                auto sess = stdioSessions_.value(serverId);
                if (!sess) return;
                const QString tail = sess->stderrTail.trimmed().right(400);
                const QString reason = QString("MCP stdio 进程已退出（exitCode=%1）%2")
                                           .arg(exitCode)
                                           .arg(tail.isEmpty() ? QString() : ("\nstderr: " + tail));
                if (!sess->initialized) {
                    states_[serverId].status = "error";
                    states_[serverId].lastError = reason;
                } else {
                    states_[serverId].status = "idle";
                }
                emit serverStateChanged(serverId);
                failAllStdioPending(serverId, reason);
            });

    QString program = cfg.commandOrUrl.trimmed();
    QStringList args = resolveArgsList(cfg);
#ifdef Q_OS_WIN
    program = resolveWindowsExecutable(program);
    if (program.endsWith(".cmd", Qt::CaseInsensitive) || program.endsWith(".bat", Qt::CaseInsensitive)) {
        // Qt QProcess cannot reliably run .cmd/.bat shims (like npx.cmd) directly with complex args without cmd.exe
        QStringList wrapped;
        wrapped << "/d" << "/s" << "/c" << program;
        wrapped.append(args);
        program = "cmd.exe";
        args = wrapped;
    }
#endif

    s->proc->start(program, args, QIODevice::ReadWrite);
    if (!s->proc->waitForStarted(6000)) {
        const QString err = QString("无法启动 MCP 命令 '%1'：%2\n请确认对应运行时（如 node/npx/python/uvx）已加入 PATH。")
                                .arg(cfg.commandOrUrl, s->proc->errorString());
        states_[serverId].status = "error";
        states_[serverId].lastError = err;
        emit serverStateChanged(serverId);
        failAllStdioPending(serverId, err);
        disconnectServer(serverId);
        return;
    }

#ifdef Q_OS_WIN
    s->winJobHandle = attachWinJobKillOnClose(s->proc->processId());
#endif

    // Send MCP initialize handshake
    QJsonObject initParams{
        {"protocolVersion", "2024-11-05"},
        {"capabilities", QJsonObject{}},
        {"clientInfo", QJsonObject{{"name", "AgentFlowHarness"}, {"version", "2.2.0"}}}
    };
    sendStdioRequest(serverId, "initialize", initParams, qBound(8000, timeoutMs, 45000),
                     [this, serverId](bool ok, const QJsonObject& result, const QString& err) {
                         auto sess = stdioSessions_.value(serverId);
                         if (!sess) return;
                         if (!ok) {
                             states_[serverId].status = "error";
                             states_[serverId].lastError = err;
                             emit serverStateChanged(serverId);
                             failAllStdioPending(serverId, err);
                             return;
                         }
                         const QJsonObject si = result.value("serverInfo").toObject();
                         sess->serverVersion = si.value("version").toString();
                         sess->initialized = true;
                         sess->initializing = false;
                         sendStdioNotification(serverId, "notifications/initialized", QJsonObject{});

                         states_[serverId].status = "connected";
                         states_[serverId].serverVersion = sess->serverVersion;
                         states_[serverId].lastError.clear();
                         emit serverStateChanged(serverId);

                         auto waiters = std::move(sess->readyWaiters);
                         sess->readyWaiters.clear();
                         for (auto& w : waiters) {
                             if (w) w(true, {});
                         }
                     });
}

void McpClientManager::sendStdioRequest(const QString& serverId,
                                        const QString& method,
                                        const QJsonObject& params,
                                        int timeoutMs,
                                        std::function<void(bool ok, const QJsonObject& result, const QString& error)> cb) {
    auto s = stdioSessions_.value(serverId);
    if (!s || !s->proc || s->proc->state() != QProcess::Running) {
        cb(false, {}, "MCP stdio 会话未运行");
        return;
    }

    const int id = s->nextId++;
    auto p = std::make_shared<PendingRpc>();
    p->id = id;
    p->method = method;
    p->cb = std::move(cb);
    p->timer = new QTimer(this);
    p->timer->setSingleShot(true);
    connect(p->timer, &QTimer::timeout, this, [this, serverId, id, method]() {
        auto sess = stdioSessions_.value(serverId);
        if (!sess || !sess->pending.contains(id)) return;
        auto req = sess->pending.take(id);
        if (req->timer) req->timer->deleteLater();
        const QString tail = sess->stderrTail.trimmed().right(300);
        const QString err = QString("MCP 请求 '%1' 超时%2")
                                .arg(method, tail.isEmpty() ? QString() : ("\nstderr: " + tail));
        if (req->cb) req->cb(false, {}, err);
    });
    s->pending.insert(id, p);
    p->timer->start(qBound(3000, timeoutMs, 180000));

    QJsonObject frame{
        {"jsonrpc", "2.0"},
        {"id", id},
        {"method", method}
    };
    if (!params.isEmpty()) frame.insert("params", params);
    const QByteArray line = QJsonDocument(frame).toJson(QJsonDocument::Compact) + "\n";
    s->proc->write(line);
}

void McpClientManager::sendStdioNotification(const QString& serverId, const QString& method, const QJsonObject& params) {
    auto s = stdioSessions_.value(serverId);
    if (!s || !s->proc || s->proc->state() != QProcess::Running) return;
    QJsonObject frame{{"jsonrpc", "2.0"}, {"method", method}};
    if (!params.isEmpty()) frame.insert("params", params);
    s->proc->write(QJsonDocument(frame).toJson(QJsonDocument::Compact) + "\n");
}

void McpClientManager::onStdioReadyRead(const QString& serverId) {
    auto s = stdioSessions_.value(serverId);
    if (!s || !s->proc) return;
    s->readBuf.append(s->proc->readAllStandardOutput());

    while (!s->readBuf.isEmpty()) {
        // Support LSP-style Content-Length framing if emitted by older MCP servers
        if (s->readBuf.startsWith("Content-Length:") || s->readBuf.startsWith("content-length:")) {
            const int hdrEnd = s->readBuf.indexOf("\r\n\r\n");
            if (hdrEnd < 0) break;
            const QByteArray hdr = s->readBuf.left(hdrEnd);
            static const QRegularExpression reLen(R"(Content-Length:\s*(\d+))", QRegularExpression::CaseInsensitiveOption);
            const auto m = reLen.match(QString::fromLatin1(hdr));
            if (!m.hasMatch()) {
                s->readBuf.remove(0, hdrEnd + 4);
                continue;
            }
            const int len = m.captured(1).toInt();
            if (s->readBuf.size() < hdrEnd + 4 + len) break;
            const QByteArray payload = s->readBuf.mid(hdrEnd + 4, len);
            s->readBuf.remove(0, hdrEnd + 4 + len);
            dispatchStdioJsonLine(serverId, payload);
            continue;
        }

        // Standard MCP newline-delimited JSON-RPC framing
        const int nl = s->readBuf.indexOf('\n');
        if (nl < 0) break;
        const QByteArray line = s->readBuf.left(nl).trimmed();
        s->readBuf.remove(0, nl + 1);
        if (!line.isEmpty() && line.startsWith('{')) {
            dispatchStdioJsonLine(serverId, line);
        }
    }
}

void McpClientManager::dispatchStdioJsonLine(const QString& serverId, const QByteArray& jsonBytes) {
    auto s = stdioSessions_.value(serverId);
    if (!s) return;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isObject()) return;
    const QJsonObject obj = doc.object();

    // Handle server-to-client ping cleanly if sent
    if (obj.contains("method") && !obj.contains("result") && !obj.contains("error")) {
        if (obj.value("method").toString() == "ping" && obj.contains("id")) {
            QJsonObject pong{{"jsonrpc", "2.0"}, {"id", obj.value("id")}, {"result", QJsonObject{}}};
            if (s->proc && s->proc->state() == QProcess::Running) {
                s->proc->write(QJsonDocument(pong).toJson(QJsonDocument::Compact) + "\n");
            }
        }
        return;
    }

    if (!obj.contains("id")) return;
    const int id = obj.value("id").toInt(-1);
    if (!s->pending.contains(id)) return;

    auto req = s->pending.take(id);
    if (req->timer) {
        req->timer->stop();
        req->timer->deleteLater();
    }
    if (obj.contains("error") && obj.value("error").isObject()) {
        const QJsonObject eo = obj.value("error").toObject();
        const QString msg = eo.value("message").toString("Unknown MCP error");
        if (req->cb) req->cb(false, {}, QString("MCP error %1: %2").arg(eo.value("code").toInt()).arg(msg));
        return;
    }
    if (req->cb) req->cb(true, obj.value("result").toObject(), {});
}

// ==================== Streamable HTTP / SSE Transport ====================

void McpClientManager::sendHttpRpc(Storage* storage,
                                   const McpServerConfig& cfg,
                                   const QString& sessionId,
                                   int rpcId,
                                   const QString& method,
                                   const QJsonObject& params,
                                   bool isNotification,
                                   int timeoutMs,
                                   std::function<void(bool ok, const QJsonObject& result, const QString& newSessionId, const QString& error)> cb) {
    const QUrl url(cfg.commandOrUrl.trimmed());
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https")) {
        cb(false, {}, {}, QString("无效的 MCP HTTP URL：%1").arg(cfg.commandOrUrl));
        return;
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setRawHeader("Accept", "application/json, text/event-stream");
    if (!sessionId.isEmpty()) {
        req.setRawHeader("Mcp-Session-Id", sessionId.toUtf8());
    }
    if (!cfg.headersJson.trimmed().isEmpty()) {
        const QJsonObject ho = QJsonDocument::fromJson(cfg.headersJson.toUtf8()).object();
        for (auto it = ho.begin(); it != ho.end(); ++it) {
            if (!it.key().trimmed().isEmpty()) {
                req.setRawHeader(it.key().trimmed().toUtf8(), it.value().toString().toUtf8());
            }
        }
    }

    QJsonObject frame{{"jsonrpc", "2.0"}, {"method", method}};
    if (!isNotification) frame.insert("id", rpcId);
    if (!params.isEmpty()) frame.insert("params", params);

    QNetworkReply* reply = ensureNam(storage)->post(req, QJsonDocument(frame).toJson(QJsonDocument::Compact));
    auto doneFlag = std::make_shared<bool>(false);
    auto* timer = new QTimer(reply);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, reply, [reply, doneFlag, cb, method]() {
        if (*doneFlag) return;
        *doneFlag = true;
        reply->abort();
        cb(false, {}, {}, QString("HTTP MCP 请求 '%1' 超时").arg(method));
    });
    timer->start(qBound(4000, timeoutMs, 180000));

    connect(reply, &QNetworkReply::finished, this, [reply, timer, doneFlag, cb, isNotification]() {
        timer->stop();
        if (*doneFlag) {
            reply->deleteLater();
            return;
        }
        *doneFlag = true;
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString newSid = QString::fromUtf8(reply->rawHeader("Mcp-Session-Id")).trimmed();
        const QString ctype = reply->header(QNetworkRequest::ContentTypeHeader).toString();
        const QByteArray body = reply->readAll();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        if (isNotification && httpStatus >= 200 && httpStatus < 300) {
            cb(true, {}, newSid, {});
            return;
        }
        if (netErr != QNetworkReply::NoError && (httpStatus < 200 || httpStatus >= 300)) {
            cb(false, {}, newSid, QString("HTTP %1: %2 %3").arg(httpStatus).arg(errStr, QString::fromUtf8(body.left(240))));
            return;
        }
        QJsonObject parsed;
        QString perr;
        if (!parseHttpMcpResponseBody(body, ctype, parsed, perr)) {
            cb(false, {}, newSid, perr);
            return;
        }
        if (parsed.contains("error") && parsed.value("error").isObject()) {
            const QJsonObject eo = parsed.value("error").toObject();
            cb(false, {}, newSid, QString("MCP error %1: %2").arg(eo.value("code").toInt()).arg(eo.value("message").toString()));
            return;
        }
        cb(true, parsed.value("result").toObject(), newSid, {});
    });
}

void McpClientManager::ensureHttpReady(Storage* storage,
                                       const McpServerConfig& cfg,
                                       std::function<void(bool ok, const QString& err)> onReady,
                                       int timeoutMs) {
    auto s = httpSessions_.value(cfg.id);
    if (s && s->initialized && s->cfg.commandOrUrl == cfg.commandOrUrl && s->cfg.headersJson == cfg.headersJson) {
        onReady(true, {});
        return;
    }
    if (s && s->initializing) {
        s->readyWaiters.push_back(std::move(onReady));
        return;
    }

    s = std::make_shared<HttpSession>();
    s->cfg = cfg;
    s->initializing = true;
    s->readyWaiters.push_back(std::move(onReady));
    httpSessions_.insert(cfg.id, s);

    states_[cfg.id].status = "connecting";
    states_[cfg.id].lastError.clear();
    emit serverStateChanged(cfg.id);

    const QString serverId = cfg.id;
    QJsonObject initParams{
        {"protocolVersion", "2024-11-05"},
        {"capabilities", QJsonObject{}},
        {"clientInfo", QJsonObject{{"name", "AgentFlowHarness"}, {"version", "2.2.0"}}}
    };
    sendHttpRpc(storage, cfg, {}, s->nextId++, "initialize", initParams, false, timeoutMs,
                [this, storage, serverId, cfg](bool ok, const QJsonObject& result, const QString& newSid, const QString& err) {
                    auto sess = httpSessions_.value(serverId);
                    if (!sess) return;
                    sess->initializing = false;
                    if (!ok) {
                        states_[serverId].status = "error";
                        states_[serverId].lastError = err;
                        emit serverStateChanged(serverId);
                        auto waiters = std::move(sess->readyWaiters);
                        sess->readyWaiters.clear();
                        for (auto& w : waiters) if (w) w(false, err);
                        return;
                    }
                    sess->sessionId = newSid;
                    sess->serverVersion = result.value("serverInfo").toObject().value("version").toString();
                    sess->initialized = true;
                    // Best-effort notifications/initialized
                    sendHttpRpc(storage, cfg, sess->sessionId, 0, "notifications/initialized", QJsonObject{}, true, 5000,
                                [](bool, const QJsonObject&, const QString&, const QString&) {});

                    states_[serverId].status = "connected";
                    states_[serverId].serverVersion = sess->serverVersion;
                    states_[serverId].lastError.clear();
                    emit serverStateChanged(serverId);

                    auto waiters = std::move(sess->readyWaiters);
                    sess->readyWaiters.clear();
                    for (auto& w : waiters) if (w) w(true, {});
                });
}

// ==================== Public Sync & Tool Call APIs ====================

void McpClientManager::fetchToolsListPage(Storage* storage,
                                          const McpServerConfig& cfg,
                                          const QString& cursor,
                                          int pageIdx,
                                          std::shared_ptr<std::vector<McpCachedTool>> accum,
                                          std::function<void(McpSyncResult)> cb,
                                          int timeoutMs) {
    QJsonObject params;
    if (!cursor.isEmpty()) params.insert("cursor", cursor);

    auto handlePage = [this, storage, cfg, pageIdx, accum, cb, timeoutMs](bool ok, const QJsonObject& result, const QString& err) {
        if (!ok) {
            states_[cfg.id].status = "error";
            states_[cfg.id].lastError = err;
            emit serverStateChanged(cfg.id);
            McpSyncResult r;
            r.ok = false;
            r.serverId = cfg.id;
            r.serverName = cfg.name;
            r.error = err;
            cb(std::move(r));
            return;
        }
        const QJsonArray arr = result.value("tools").toArray();
        for (const auto& tv : arr) {
            if (!tv.isObject()) continue;
            const QJsonObject to = tv.toObject();
            const QString origName = to.value("name").toString().trimmed();
            if (origName.isEmpty()) continue;

            McpCachedTool ct;
            ct.serverId = cfg.id;
            ct.serverName = cfg.name;
            ct.toolName = origName;
            ct.qualifiedName = makeQualifiedToolName(cfg.name, cfg.id, origName);
            ct.description = to.value("description").toString().trimmed();
            ct.inputSchema = to.value("inputSchema").toObject();
            if (!ct.inputSchema.contains("type")) ct.inputSchema.insert("type", "object");
            if (!ct.inputSchema.contains("properties")) ct.inputSchema.insert("properties", QJsonObject{});

            const QJsonObject ann = to.value("annotations").toObject();
            if (ann.value("destructiveHint").toBool(false)) {
                ct.safetyLevel = "high_risk";
            } else if (ann.value("readOnlyHint").toBool(false)) {
                ct.safetyLevel = "readonly";
            } else {
                ct.safetyLevel = "workspace_write";
            }
            accum->push_back(std::move(ct));
        }

        const QString nextCursor = result.value("nextCursor").toString().trimmed();
        if (!nextCursor.isEmpty() && pageIdx < 48 && accum->size() < 5000) {
            fetchToolsListPage(storage, cfg, nextCursor, pageIdx + 1, accum, cb, timeoutMs);
            return;
        }

        saveCachedToolsForServer(storage, cfg.id, *accum);
        states_[cfg.id].status = "connected";
        states_[cfg.id].toolCount = static_cast<int>(accum->size());
        states_[cfg.id].lastError.clear();
        emit serverStateChanged(cfg.id);

        McpSyncResult out;
        out.ok = true;
        out.serverId = cfg.id;
        out.serverName = cfg.name;
        out.serverVersion = states_[cfg.id].serverVersion;
        out.toolCount = static_cast<int>(accum->size());
        out.tools = *accum;
        cb(std::move(out));
    };

    if (cfg.transport == "http") {
        auto sess = httpSessions_.value(cfg.id);
        const QString sid = sess ? sess->sessionId : QString();
        const int rid = sess ? sess->nextId++ : 2;
        sendHttpRpc(storage, cfg, sid, rid, "tools/list", params, false, timeoutMs,
                    [handlePage](bool ok, const QJsonObject& res, const QString&, const QString& err) {
                        handlePage(ok, res, err);
                    });
    } else {
        sendStdioRequest(cfg.id, "tools/list", params, timeoutMs, handlePage);
    }
}

void McpClientManager::syncServerTools(Storage* storage,
                                       const McpServerConfig& cfg,
                                       std::function<void(McpSyncResult)> callback,
                                       int timeoutMs) {
    auto accum = std::make_shared<std::vector<McpCachedTool>>();
    auto onReady = [this, storage, cfg, accum, callback, timeoutMs](bool ok, const QString& err) {
        if (!ok) {
            McpSyncResult r;
            r.ok = false;
            r.serverId = cfg.id;
            r.serverName = cfg.name;
            r.error = err;
            callback(std::move(r));
            return;
        }
        fetchToolsListPage(storage, cfg, {}, 0, accum, callback, timeoutMs);
    };

    if (cfg.transport == "http") {
        ensureHttpReady(storage, cfg, std::move(onReady), timeoutMs);
    } else {
        ensureStdioReady(cfg, std::move(onReady), timeoutMs);
    }
}

ToolExecResult McpClientManager::formatMcpCallOutput(const QJsonObject& result,
                                                     const QString& workspaceRoot,
                                                     const QString& dataDir,
                                                     int durationMs) {
    ToolExecResult out;
    out.durationMs = durationMs;
    const bool isErr = result.value("isError").toBool(false);
    out.ok = !isErr;

    QStringList parts;
    const QJsonArray content = result.value("content").toArray();
    for (const auto& cv : content) {
        if (!cv.isObject()) continue;
        const QJsonObject item = cv.toObject();
        const QString typ = item.value("type").toString();
        if (typ == "text") {
            parts << item.value("text").toString();
        } else if (typ == "image") {
            const QByteArray raw = QByteArray::fromBase64(item.value("data").toString().toLatin1());
            const QString mime = item.value("mimeType").toString("image/png");
            const QString ext = mime.contains("jpeg", Qt::CaseInsensitive) ? "jpg"
                              : (mime.contains("webp", Qt::CaseInsensitive) ? "webp" : "png");
            const QString base = !workspaceRoot.trimmed().isEmpty() ? workspaceRoot : dataDir;
            const QString tmpDir = QDir(base).filePath(".agentflow_tmp");
            QDir().mkpath(tmpDir);
            const QString fp = QDir(tmpDir).filePath(
                QString("mcp_img_%1.%2").arg(QDateTime::currentMSecsSinceEpoch()).arg(ext));
            QFile f(fp);
            if (!raw.isEmpty() && f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(raw);
                f.close();
                out.savedImagePath = QDir::cleanPath(fp);
                parts << QString("[Image attachment saved: %1 (%2 bytes)]").arg(out.savedImagePath).arg(raw.size());
            }
        } else if (typ == "resource") {
            const QJsonObject resObj = item.value("resource").toObject();
            const QString uri = resObj.value("uri").toString();
            const QString txt = resObj.value("text").toString();
            parts << (txt.isEmpty() ? QString("[Resource: %1]").arg(uri) : QString("[Resource: %1]\n%2").arg(uri, txt));
        } else {
            parts << QString::fromUtf8(QJsonDocument(item).toJson(QJsonDocument::Compact));
        }
    }

    if (parts.isEmpty() && result.contains("structuredContent")) {
        parts << QString::fromUtf8(QJsonDocument(result.value("structuredContent").toObject()).toJson(QJsonDocument::Indented));
    }
    if (parts.isEmpty()) {
        parts << QString::fromUtf8(QJsonDocument(result).toJson(QJsonDocument::Compact));
    }

    out.output = CodexToolRunner::truncateMiddle(parts.join("\n\n"), 24000);
    if (isErr) out.error = out.output.left(320);
    return out;
}

void McpClientManager::callTool(Storage* storage,
                                const QString& serverId,
                                const QString& originalToolName,
                                const QJsonObject& args,
                                const QString& workspaceRoot,
                                const QString& dataDir,
                                std::function<void(ToolExecResult)> callback,
                                int timeoutMs) {
    auto et = std::make_shared<QElapsedTimer>();
    et->start();

    std::optional<McpServerConfig> found;
    for (const auto& s : loadServers(storage)) {
        if (s.id == serverId) { found = s; break; }
    }
    if (!found.has_value()) {
        ToolExecResult r;
        r.ok = false;
        r.error = QString("未找到 MCP 服务器：%1").arg(serverId);
        r.output = "Error: " + r.error;
        callback(std::move(r));
        return;
    }
    if (!found->enabled) {
        ToolExecResult r;
        r.ok = false;
        r.error = QString("MCP 服务器 '%1' 已被停用").arg(found->name);
        r.output = "Error: " + r.error;
        callback(std::move(r));
        return;
    }

    const McpServerConfig cfg = *found;
    const QJsonObject callParams{
        {"name", originalToolName},
        {"arguments", args}
    };

    auto invokeNow = [this, storage, cfg, callParams, workspaceRoot, dataDir, callback, timeoutMs, et](bool ok, const QString& err) {
        if (!ok) {
            ToolExecResult r;
            r.ok = false;
            r.durationMs = static_cast<int>(et->elapsed());
            r.error = err;
            r.output = "MCP connection error: " + err;
            callback(std::move(r));
            return;
        }
        auto onResp = [workspaceRoot, dataDir, callback, et](bool rpcOk, const QJsonObject& result, const QString& rpcErr) {
            if (!rpcOk) {
                ToolExecResult r;
                r.ok = false;
                r.durationMs = static_cast<int>(et->elapsed());
                r.error = rpcErr;
                r.output = "MCP tools/call failed: " + rpcErr;
                callback(std::move(r));
                return;
            }
            callback(formatMcpCallOutput(result, workspaceRoot, dataDir, static_cast<int>(et->elapsed())));
        };

        if (cfg.transport == "http") {
            auto sess = httpSessions_.value(cfg.id);
            const QString sid = sess ? sess->sessionId : QString();
            const int rid = sess ? sess->nextId++ : 3;
            sendHttpRpc(storage, cfg, sid, rid, "tools/call", callParams, false, timeoutMs,
                        [onResp](bool rpcOk, const QJsonObject& res, const QString&, const QString& rpcErr) {
                            onResp(rpcOk, res, rpcErr);
                        });
        } else {
            sendStdioRequest(cfg.id, "tools/call", callParams, timeoutMs, onResp);
        }
    };

    if (cfg.transport == "http") {
        ensureHttpReady(storage, cfg, std::move(invokeNow), timeoutMs);
    } else {
        ensureStdioReady(cfg, std::move(invokeNow), timeoutMs);
    }
}

void McpClientManager::disconnectServer(const QString& serverId) {
    if (auto s = stdioSessions_.take(serverId)) {
        failAllStdioPending(serverId, "MCP 连接已断开");
        if (s->proc) {
            s->proc->disconnect(this);
            const qint64 pid = s->proc->processId();
            if (s->proc->state() != QProcess::NotRunning) {
                s->proc->closeWriteChannel();
                if (!s->proc->waitForFinished(350)) {
#ifdef Q_OS_WIN
                    killWinTreeAndCloseJob(pid, s->winJobHandle);
#endif
                    s->proc->kill();
                    s->proc->waitForFinished(400);
                }
            }
#ifdef Q_OS_WIN
            if (s->winJobHandle) {
                CloseHandle(static_cast<HANDLE>(s->winJobHandle));
                s->winJobHandle = nullptr;
            }
#endif
            s->proc->deleteLater();
            s->proc = nullptr;
        }
    }
    httpSessions_.remove(serverId);
    if (states_.contains(serverId)) {
        states_[serverId].status = "idle";
        emit serverStateChanged(serverId);
    }
}

void McpClientManager::disconnectAll() {
    const QStringList ids = stdioSessions_.keys() + httpSessions_.keys();
    for (const QString& id : ids) {
        disconnectServer(id);
    }
}

} // namespace af
