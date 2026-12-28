#include "core/McpClient.h"
#include "core/SecurityUtils.h"

#include <QCoreApplication>
#include <QCryptographicHash>
#include <QDateTime>
#include <QDir>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMetaObject>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>
#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace af {

namespace {

constexpr int kMaxDataPlaneChars = 4 * 1024 * 1024; // 4 MB untruncated JSON data-plane cap
constexpr qint64 kIdleBucketTtlMs = 5 * 60 * 1000;  // 5 min idle eviction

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
        for (const char* ext : {".exe", ".cmd", ".bat"}) {
            found = QStandardPaths::findExecutable(cmd + ext);
            if (!found.isEmpty()) return QDir::toNativeSeparators(found);
        }
    }
    return cmd;
}

// Try resolving common Node .cmd shims (e.g. npx.cmd / custom npm bin .cmd) directly to node.exe + .js
// to avoid cmd.exe /c completely (BatBadBut CVE-2024-24576 elimination).
bool tryResolveNodeCmdShim(const QString& cmdPath, QString& nodeExeOut, QString& scriptJsOut) {
    QFile f(cmdPath);
    if (!f.open(QIODevice::ReadOnly)) return false;
    const QString text = QString::fromUtf8(f.read(4096));
    const QString dir = QFileInfo(cmdPath).absolutePath();
    const QString nodeExe = QStandardPaths::findExecutable("node.exe");
    if (nodeExe.isEmpty()) return false;

    // Standard npm/npx shims reference "%dp0%\node_modules\...\*.js" or "%~dp0\*.js"
    static const QRegularExpression reJs(R"RX((?:%dp0%|%~dp0)[\\/]([^\s"']+\.(?:m?js|cjs)))RX",
                                         QRegularExpression::CaseInsensitiveOption);
    const auto m = reJs.match(text);
    if (m.hasMatch()) {
        const QString cand = QDir::cleanPath(QDir(dir).filePath(m.captured(1)));
        if (QFileInfo::exists(cand)) {
            nodeExeOut = QDir::toNativeSeparators(nodeExe);
            scriptJsOut = QDir::toNativeSeparators(cand);
            return true;
        }
    }
    return false;
}
#endif

bool parseHttpMcpResponseBody(const QByteArray& body, const QString& contentType, QJsonObject& outObj, QString& errOut) {
    const QByteArray trimmed = body.trimmed();
    if (trimmed.isEmpty()) {
        outObj = QJsonObject{};
        return true;
    }
    if (contentType.contains("text/event-stream", Qt::CaseInsensitive) || trimmed.startsWith("event:") || trimmed.startsWith("data:")) {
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

QString expandRuntimeVars(QString raw,
                          const QString& pluginRoot,
                          const QString& pluginDataDir,
                          const QString& workspaceRoot,
                          const QJsonObject& nonSecretConfig,
                          const QJsonObject& secretConfig,
                          bool allowSecrets,
                          QString* secretViolationOut = nullptr) {
    const QString cleanRoot = pluginRoot.trimmed().isEmpty() ? QString() : QDir::cleanPath(pluginRoot);
    const QString cleanData = pluginDataDir.trimmed().isEmpty() ? QString() : QDir::cleanPath(pluginDataDir);
    const QString cleanWs = workspaceRoot.trimmed().isEmpty() ? QString() : QDir::cleanPath(workspaceRoot);

    if (!cleanRoot.isEmpty()) {
        raw.replace("${PLUGIN_ROOT}", cleanRoot);
        raw.replace("${CLAUDE_PLUGIN_ROOT}", cleanRoot);
        raw.replace("${CODEX_PLUGIN_ROOT}", cleanRoot);
        raw.replace("${CURSOR_PLUGIN_ROOT}", cleanRoot);
        raw.replace("$PLUGIN_ROOT", cleanRoot);
    }
    if (!cleanData.isEmpty()) {
        raw.replace("${PLUGIN_DATA}", cleanData);
    }
    if (!cleanWs.isEmpty()) {
        raw.replace("${WORKSPACE}", cleanWs);
        raw.replace("${workspaceFolder}", cleanWs);
    }

    static const QRegularExpression reCfg(R"RX(\$\{PLUGIN_CONFIG\.([A-Za-z0-9_.\-]+)\})RX");
    QString out;
    int lastPos = 0;
    auto it = reCfg.globalMatch(raw);
    while (it.hasNext()) {
        const auto m = it.next();
        out.append(raw.mid(lastPos, m.capturedStart() - lastPos));
        const QString key = m.captured(1);
        if (secretConfig.contains(key)) {
            if (!allowSecrets) {
                if (secretViolationOut) {
                    *secretViolationOut = QString("安全拦截：密钥配置 ${PLUGIN_CONFIG.%1} 仅允许用于 env / headers，禁止用于命令或 URL").arg(key);
                }
                return QString();
            }
            out.append(secretConfig.value(key).toString());
        } else if (nonSecretConfig.contains(key)) {
            QString val = nonSecretConfig.value(key).toString();
            if (!cleanData.isEmpty()) val.replace("${PLUGIN_DATA}", cleanData);
            if (!cleanRoot.isEmpty()) val.replace("${PLUGIN_ROOT}", cleanRoot);
            if (!cleanWs.isEmpty()) val.replace("${WORKSPACE}", cleanWs);
            out.append(val);
        } else {
            // Keep unexpanded literal so server defaults can handle missing optional configs cleanly
            out.append(m.captured(0));
        }
        lastPos = m.capturedEnd();
    }
    out.append(raw.mid(lastPos));
    return out;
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
    if (!storage) return {};
    return storage->listMcpServers();
}

void McpClientManager::saveServers(Storage* storage, const std::vector<McpServerConfig>& servers) {
    if (!storage) return;
    storage->runInTransaction([&]() {
        const auto existing = storage->listMcpServers();
        QHash<QString, McpServerConfig> existingById;
        for (const auto& e : existing) existingById.insert(e.id, e);

        QSet<QString> keepIds;
        for (McpServerConfig c : servers) {
            if (c.id.isEmpty()) c.id = generateId("mcp");
            // Protect plugin provenance against legacy callers that reconstruct McpServerConfig without pluginId!
            if (existingById.contains(c.id)) {
                const auto& ex = existingById.value(c.id);
                if (c.pluginId.isEmpty() && !ex.pluginId.isEmpty()) c.pluginId = ex.pluginId;
                if (c.pluginServerKey.isEmpty() && !ex.pluginServerKey.isEmpty()) c.pluginServerKey = ex.pluginServerKey;
                if (c.installDir.isEmpty() && !ex.installDir.isEmpty()) c.installDir = ex.installDir;
            }
            keepIds.insert(c.id);
            storage->saveMcpServer(c);
        }
        // Only remove standalone (non-plugin) servers omitted by legacy saveServers callers;
        // plugin-owned servers can only be deleted via PluginManager::uninstallPlugin!
        for (const auto& ex : existing) {
            if (!keepIds.contains(ex.id) && ex.pluginId.isEmpty()) {
                storage->deleteMcpServer(ex.id);
            }
        }
        return true;
    });
}

McpServerConfig McpClientManager::saveServer(Storage* storage, const McpServerConfig& server) {
    if (!storage) return server;
    return storage->saveMcpServer(server);
}

bool McpClientManager::deleteServer(Storage* storage, const QString& serverId) {
    if (!storage) return false;
    return storage->deleteMcpServer(serverId);
}

bool McpClientManager::isServerEffectivelyEnabled(Storage* storage, const McpServerConfig& cfg) {
    if (!cfg.enabled) return false;
    if (!storage || cfg.pluginId.trimmed().isEmpty()) return true;
    const auto p = storage->getPlugin(cfg.pluginId);
    if (!p.has_value()) return false;
    if (p->installMode == "cloud_stub") return false;
    return p->enabled;
}

ResolvedMcpLaunchSpec McpClientManager::resolveLaunchSpec(Storage* storage,
                                                          const McpServerConfig& cfg,
                                                          const QString& workspaceRoot,
                                                          const QString& dataDir,
                                                          bool verifyColdStartFingerprint) {
    ResolvedMcpLaunchSpec out;
    out.resolvedCfg = cfg;

    std::optional<PluginRecord> plugin;
    QJsonObject nonSecretCfg;
    QJsonObject secretCfg;
    QString pluginRoot = cfg.installDir;
    QString pluginDataDir;

    if (storage && !cfg.pluginId.trimmed().isEmpty()) {
        plugin = storage->getPlugin(cfg.pluginId);
        if (!plugin.has_value()) {
            out.error = QString("所属插件不存在（%1）").arg(cfg.pluginId);
            return out;
        }
        if (plugin->installMode == "cloud_stub") {
            out.error = QString("插件「%1」尚未在本机恢复安装，请先在工具库「插件」页完成恢复。").arg(plugin->name);
            return out;
        }
        if (!plugin->enabled) {
            out.error = QString("所属插件「%1」已停用。").arg(plugin->name);
            return out;
        }
        out.pluginSlug = plugin->slug;
        out.pluginTrustTier = plugin->trustTier.trimmed().isEmpty() ? QString("untrusted") : plugin->trustTier.trimmed().toLower();
        if (!plugin->installDir.trimmed().isEmpty()) pluginRoot = plugin->installDir;
        if (!dataDir.trimmed().isEmpty()) {
            pluginDataDir = QDir::cleanPath(QDir(dataDir).filePath("plugin_data/" + plugin->slug));
        }

        // Apply config_schema defaults first, then user non-secret config
        const QJsonObject manifest = QJsonDocument::fromJson(plugin->manifestJson.toUtf8()).object();
        for (const auto& sv : manifest.value("config_schema").toArray()) {
            const QJsonObject so = sv.toObject();
            const QString k = so.value("key").toString().trimmed();
            if (!k.isEmpty() && !so.value("secret").toBool(false) && so.contains("default")) {
                nonSecretCfg.insert(k, so.value("default").toString());
            }
        }
        const QJsonObject savedNonSec = QJsonDocument::fromJson(plugin->configJson.toUtf8()).object();
        for (auto it = savedNonSec.begin(); it != savedNonSec.end(); ++it) {
            if (!it.value().toString().isEmpty()) nonSecretCfg.insert(it.key(), it.value());
        }
        secretCfg = QJsonDocument::fromJson(plugin->secretConfigJson.toUtf8()).object();

        // Cold-start code fingerprint verification for trusted_local stdio plugins (R2-S1)
        if (verifyColdStartFingerprint && cfg.transport == "stdio" &&
            out.pluginTrustTier == "trusted_local" && !plugin->approvedFingerprint.trimmed().isEmpty()) {
            QStringList envKeys;
            const QJsonObject rawEnv = QJsonDocument::fromJson(cfg.envJson.toUtf8()).object();
            for (auto it = rawEnv.begin(); it != rawEnv.end(); ++it) envKeys << it.key();
            const QString curFp = SecurityUtils::computePluginCodeFingerprint(
                pluginRoot, plugin->manifestJson, cfg.commandOrUrl, resolveArgsList(cfg), envKeys);
            if (curFp != plugin->approvedFingerprint.trimmed()) {
                out.error = QString("安全拦截：本地信任插件「%1」的代码或启动配置已发生变化（指纹不匹配），请先在工具库「插件」页复核并重新信任后再运行。").arg(plugin->name);
                return out;
            }
        }
    }

    // Apply machine-local runtime override (NEVER synced to CloudSync)
    if (storage) {
        const QString scopeKey = (!out.pluginSlug.isEmpty() && !cfg.pluginServerKey.isEmpty())
                                     ? QString("mcp:%1:%2").arg(out.pluginSlug, cfg.pluginServerKey)
                                     : QString("mcp:%1").arg(cfg.id);
        if (const auto ov = storage->getLocalRuntimeOverride(scopeKey)) {
            if (!ov->commandOverride.trimmed().isEmpty()) out.resolvedCfg.commandOrUrl = ov->commandOverride.trimmed();
            if (!ov->cwdOverride.trimmed().isEmpty()) out.resolvedCfg.cwd = ov->cwdOverride.trimmed();
        }
    }

    // Expand runtime variables (strictly forbidding secrets outside env/headers!)
    QString secViolation;
    out.resolvedCfg.commandOrUrl = expandRuntimeVars(
        out.resolvedCfg.commandOrUrl, pluginRoot, pluginDataDir, workspaceRoot, nonSecretCfg, secretCfg, false, &secViolation);
    if (!secViolation.isEmpty()) { out.error = secViolation; return out; }

    QStringList rawArgs = resolveArgsList(cfg);
    QStringList expArgs;
    for (const QString& a : rawArgs) {
        const QString ea = expandRuntimeVars(a, pluginRoot, pluginDataDir, workspaceRoot, nonSecretCfg, secretCfg, false, &secViolation);
        if (!secViolation.isEmpty()) { out.error = secViolation; return out; }
        expArgs << ea;
    }
    out.resolvedCfg.argsList = expArgs;

    out.resolvedCfg.cwd = expandRuntimeVars(
        out.resolvedCfg.cwd, pluginRoot, pluginDataDir, workspaceRoot, nonSecretCfg, secretCfg, false, &secViolation);
    if (!secViolation.isEmpty()) { out.error = secViolation; return out; }

    // Expand envJson (secrets ALLOWED here)
    if (!cfg.envJson.trimmed().isEmpty()) {
        const QJsonObject rawEnv = QJsonDocument::fromJson(cfg.envJson.toUtf8()).object();
        QJsonObject expEnv;
        for (auto it = rawEnv.begin(); it != rawEnv.end(); ++it) {
            const QString ev = expandRuntimeVars(
                it.value().toString(), pluginRoot, pluginDataDir, workspaceRoot, nonSecretCfg, secretCfg, true);
            expEnv.insert(it.key(), ev);
        }
        out.resolvedCfg.envJson = QString::fromUtf8(QJsonDocument(expEnv).toJson(QJsonDocument::Compact));
    }

    // Expand headersJson (secrets ALLOWED here)
    if (!cfg.headersJson.trimmed().isEmpty()) {
        const QJsonObject rawHdr = QJsonDocument::fromJson(cfg.headersJson.toUtf8()).object();
        QJsonObject expHdr;
        for (auto it = rawHdr.begin(); it != rawHdr.end(); ++it) {
            const QString hv = expandRuntimeVars(
                it.value().toString(), pluginRoot, pluginDataDir, workspaceRoot, nonSecretCfg, secretCfg, true);
            expHdr.insert(it.key(), hv);
        }
        out.resolvedCfg.headersJson = QString::fromUtf8(QJsonDocument(expHdr).toJson(QJsonDocument::Compact));
    }

    // Collect all active decrypted secret values for pre-parse SecretRedactor
    out.activeSecrets << SecurityUtils::extractSecretValuesFromJson(plugin ? plugin->secretConfigJson : QString());
    out.activeSecrets << SecurityUtils::extractSecretValuesFromJson(out.resolvedCfg.headersJson);
    // Also protect env vars whose names look sensitive
    if (!out.resolvedCfg.envJson.trimmed().isEmpty()) {
        const QJsonObject eo = QJsonDocument::fromJson(out.resolvedCfg.envJson.toUtf8()).object();
        for (auto it = eo.begin(); it != eo.end(); ++it) {
            const QString lk = it.key().toLower();
            if (lk.contains("key") || lk.contains("secret") || lk.contains("token") ||
                lk.contains("pass") || lk.contains("auth") || lk.contains("cred")) {
                const QString v = it.value().toString().trimmed();
                if (v.size() >= 6) out.activeSecrets << v;
            }
        }
    }
    out.activeSecrets.removeDuplicates();

    // Compute deterministic launch fingerprint for per-workspace/per-config stdio session bucketing
    QCryptographicHash fp(QCryptographicHash::Sha256);
    fp.addData(out.resolvedCfg.transport.toUtf8());
    fp.addData("\nCMD:");
    fp.addData(out.resolvedCfg.commandOrUrl.toUtf8());
    fp.addData("\nARGS:");
    for (const QString& a : out.resolvedCfg.argsList) {
        fp.addData(a.toUtf8());
        fp.addData(QByteArrayView("\0", 1));
    }
    fp.addData("\nCWD:");
    fp.addData(out.resolvedCfg.cwd.toUtf8());
    fp.addData("\nENV:");
    fp.addData(out.resolvedCfg.envJson.toUtf8());
    fp.addData("\nHDR:");
    fp.addData(out.resolvedCfg.headersJson.toUtf8());
    out.launchFingerprint = QString::fromLatin1(fp.result().toHex().left(16));

    out.ok = true;
    return out;
}

std::vector<McpCachedTool> McpClientManager::loadCachedTools(Storage* storage, const QString& serverId) {
    if (!storage) return {};
    return storage->listMcpCachedTools(serverId);
}

void McpClientManager::saveCachedToolsForServer(Storage* storage,
                                                const QString& serverId,
                                                const std::vector<McpCachedTool>& tools) {
    if (!storage || serverId.trimmed().isEmpty()) return;
    storage->saveMcpCachedToolsForServer(serverId, tools);
}

void McpClientManager::removeCachedToolsForServer(Storage* storage, const QString& serverId) {
    if (!storage || serverId.trimmed().isEmpty()) return;
    storage->deleteMcpCachedToolsForServer(serverId);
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
                                                const QString& originalToolName,
                                                const QString& pluginSlug,
                                                const QString& serverKey) {
    QString srvPart;
    QString hashInput;
    if (!pluginSlug.trimmed().isEmpty()) {
        // Collision-free deterministic plugin namespace (R2-E6): never relies on random per-install serverId!
        const QString ps = sanitizeIdentifier(pluginSlug).left(10);
        const QString sk = sanitizeIdentifier(serverKey.trimmed().isEmpty() ? serverName : serverKey).left(10);
        srvPart = (ps == sk || sk.isEmpty()) ? ps : QString("%1_%2").arg(ps, sk);
        hashInput = pluginSlug.trimmed() + ":" + (serverKey.trimmed().isEmpty() ? serverName : serverKey) + ":" + originalToolName;
    } else {
        srvPart = sanitizeIdentifier(serverName);
        if (srvPart.isEmpty()) srvPart = sanitizeIdentifier(serverId);
        if (srvPart.isEmpty()) srvPart = "srv";
        if (srvPart.size() > 18) srvPart = srvPart.left(18);
        hashInput = serverName.trimmed().toLower() + ":" + originalToolName;
    }

    QString tn = sanitizeIdentifier(originalToolName);
    if (tn.isEmpty()) tn = "tool";

    const QString full = QString("mcp__%1__%2").arg(srvPart, tn);
    if (full.size() <= 64) return full;

    const QByteArray digest = QCryptographicHash::hash(hashInput.toUtf8(), QCryptographicHash::Sha1).toHex().left(6);
    const int keepTool = qMax(8, 64 - 5 - srvPart.size() - 2 - 7);
    return QString("mcp__%1__%2_%3").arg(srvPart, tn.left(keepTool), QString::fromLatin1(digest));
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
            } else if (c == '\\' && i + 1 < argsStr.size() && argsStr.at(i + 1) == quote) {
                cur.append(argsStr.at(++i));
            } else {
                cur.append(c);
            }
            continue;
        }
        if (c == '"' || c == '\'') {
            quote = c;
            inTok = true;
        } else if (c.isSpace()) {
            if (inTok) {
                out << cur;
                cur.clear();
                inTok = false;
            }
        } else {
            cur.append(c);
            inTok = true;
        }
    }
    if (inTok) out << cur;
    return out;
}

QStringList McpClientManager::resolveArgsList(const McpServerConfig& cfg) {
    if (!cfg.argsList.isEmpty()) return cfg.argsList;
    return splitShellArgs(cfg.args);
}

McpServerRuntimeState McpClientManager::runtimeState(const QString& serverId) const {
    McpServerRuntimeState st = states_.value(serverId);
    // Aggregate across live fingerprint buckets so status reflects active connections accurately
    const QString prefix = serverId + "::";
    bool anyConnected = false;
    bool anyConnecting = false;
    for (auto it = stdioSessions_.constBegin(); it != stdioSessions_.constEnd(); ++it) {
        if (!it.key().startsWith(prefix)) continue;
        const auto& s = it.value();
        if (!s || s->closed || !s->proc || s->proc->state() == QProcess::NotRunning) continue;
        if (s->initialized) anyConnected = true;
        else if (s->initializing) anyConnecting = true;
    }
    if (anyConnected) st.status = "connected";
    else if (anyConnecting) st.status = "connecting";
    return st;
}

int McpClientManager::activeStdioBucketCount(const QString& serverId) const {
    if (serverId.trimmed().isEmpty()) return stdioSessions_.size();
    const QString prefix = serverId + "::";
    int cnt = 0;
    for (auto it = stdioSessions_.constBegin(); it != stdioSessions_.constEnd(); ++it) {
        if (it.key().startsWith(prefix)) ++cnt;
    }
    return cnt;
}

// ==================== Stdio Transport (Async, Fingerprint-Bucketed, Re-Entrancy Safe) ====================

void McpClientManager::failAllStdioPending(const std::shared_ptr<StdioSession>& s, const QString& reason) {
    if (!s) return;
    const QString safeReason = SecurityUtils::redactSecrets(reason, s->activeSecrets);

    if (s->startTimer) {
        s->startTimer->stop();
        s->startTimer->deleteLater();
        s->startTimer = nullptr;
    }
    s->initializing = false;
    s->initialized = false;

    auto waiters = std::move(s->readyWaiters);
    s->readyWaiters.clear();
    auto pendingCopy = s->pending;
    s->pending.clear();

    for (auto it = pendingCopy.begin(); it != pendingCopy.end(); ++it) {
        if (it.value()->timer) {
            it.value()->timer->stop();
            it.value()->timer->deleteLater();
            it.value()->timer = nullptr;
        }
    }

    // Queue all external callbacks asynchronously so re-entrancy can NEVER mutate stdioSessions_ mid-drain!
    QPointer<McpClientManager> self(this);
    QMetaObject::invokeMethod(this, [self, waiters = std::move(waiters), pendingCopy = std::move(pendingCopy), safeReason]() mutable {
        Q_UNUSED(self);
        for (auto& w : waiters) {
            if (w) w(false, safeReason);
        }
        for (auto it = pendingCopy.begin(); it != pendingCopy.end(); ++it) {
            if (it.value()->cb) it.value()->cb(false, {}, safeReason);
        }
    }, Qt::QueuedConnection);
}

void McpClientManager::teardownStdioSession(const std::shared_ptr<StdioSession>& s, const QString& reason) {
    if (!s) return;
    s->closed = true;
    failAllStdioPending(s, reason);
    if (s->proc) {
        s->proc->disconnect(this);
        const qint64 pid = s->proc->processId();
        if (s->proc->state() != QProcess::NotRunning) {
            s->proc->closeWriteChannel();
            s->proc->kill();
        }
#ifdef Q_OS_WIN
        // Non-blocking Win32 process tree & Job Object termination (no GUI thread waitForFinished!)
        killWinTreeAndCloseJob(pid, s->winJobHandle);
#else
        Q_UNUSED(pid);
#endif
        s->proc->deleteLater();
        s->proc = nullptr;
    }
}

void McpClientManager::evictStaleStdioBucketsForServer(const QString& serverId, const QString& keepBucketKey) {
    const QString prefix = serverId + "::";
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    QList<std::shared_ptr<StdioSession>> buckets;
    for (auto it = stdioSessions_.begin(); it != stdioSessions_.end(); ++it) {
        if (it.key().startsWith(prefix) && it.key() != keepBucketKey && it.value()) {
            buckets << it.value();
        }
    }
    // Evict expired idle buckets (>5 min) first, then enforce max 2 live buckets per serverId (LRU)
    std::sort(buckets.begin(), buckets.end(), [](const auto& a, const auto& b) {
        return a->lastUsedMs < b->lastUsedMs;
    });
    for (const auto& b : buckets) {
        const bool expired = b->pending.isEmpty() && b->readyWaiters.empty() && (nowMs - b->lastUsedMs > kIdleBucketTtlMs);
        const bool overCap = b->pending.isEmpty() && b->readyWaiters.empty() && (activeStdioBucketCount(serverId) >= 2);
        if (expired || overCap) {
            stdioSessions_.remove(b->bucketKey);
            teardownStdioSession(b, "MCP 空闲工作区会话已自动回收");
        }
    }
}

void McpClientManager::ensureStdioReady(const ResolvedMcpLaunchSpec& spec,
                                        std::function<void(bool ok, const QString& bucketKey, const QString& err)> onReady,
                                        int timeoutMs) {
    const McpServerConfig& cfg = spec.resolvedCfg;
    const QString bucketKey = cfg.id + "::" + spec.launchFingerprint;

    auto existing = stdioSessions_.value(bucketKey);
    if (existing && !existing->closed && existing->proc && existing->proc->state() != QProcess::NotRunning) {
        existing->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
        if (existing->initialized) {
            QMetaObject::invokeMethod(this, [onReady = std::move(onReady), bucketKey]() {
                onReady(true, bucketKey, {});
            }, Qt::QueuedConnection);
            return;
        }
        if (existing->initializing) {
            existing->readyWaiters.push_back([onReady = std::move(onReady), bucketKey](bool ok, const QString& err) {
                onReady(ok, bucketKey, err);
            });
            return;
        }
    }

    if (existing) {
        stdioSessions_.remove(bucketKey);
        teardownStdioSession(existing, "重启失效 MCP stdio 会话");
    }
    evictStaleStdioBucketsForServer(cfg.id, bucketKey);

    // Resolve program & enforce BatBadBut (CVE-2024-24576) defense BEFORE spawning!
    QString program = cfg.commandOrUrl.trimmed();
    QStringList args = resolveArgsList(cfg);
#ifdef Q_OS_WIN
    program = resolveWindowsExecutable(program);
    if (program.endsWith(".cmd", Qt::CaseInsensitive) || program.endsWith(".bat", Qt::CaseInsensitive)) {
        QString nodeExe, scriptJs;
        if (tryResolveNodeCmdShim(program, nodeExe, scriptJs)) {
            program = nodeExe;
            args.prepend(scriptJs);
        } else {
            const bool isTrusted = (spec.pluginTrustTier == "builtin" || spec.pluginTrustTier == "trusted_local");
            if (!isTrusted) {
                const QString err = QString("安全拦截：未信任插件禁止经由 cmd.exe 启动 .cmd/.bat 脚本（%1），请改用直接 .exe 可执行文件或先信任该本地插件。").arg(cfg.commandOrUrl);
                states_[cfg.id].status = "error";
                states_[cfg.id].lastError = err;
                emit serverStateChanged(cfg.id);
                QMetaObject::invokeMethod(this, [onReady = std::move(onReady), bucketKey, err]() {
                    onReady(false, bucketKey, err);
                }, Qt::QueuedConnection);
                return;
            }
            for (const QString& a : args) {
                if (SecurityUtils::hasUnsafeCmdMetachars(a)) {
                    const QString err = QString("安全拦截：.cmd/.bat 启动参数包含危险 Shell 元字符，已拒绝执行：%1").arg(a.left(80));
                    states_[cfg.id].status = "error";
                    states_[cfg.id].lastError = err;
                    emit serverStateChanged(cfg.id);
                    QMetaObject::invokeMethod(this, [onReady = std::move(onReady), bucketKey, err]() {
                        onReady(false, bucketKey, err);
                    }, Qt::QueuedConnection);
                    return;
                }
            }
            QStringList wrapped;
            wrapped << "/d" << "/s" << "/c" << program;
            wrapped.append(args);
            program = "cmd.exe";
            args = wrapped;
        }
    }
#endif

    auto s = std::make_shared<StdioSession>();
    s->sessionGen = nextSessionGen_++;
    s->serverId = cfg.id;
    s->bucketKey = bucketKey;
    s->cfg = cfg;
    s->activeSecrets = spec.activeSecrets;
    s->initializing = true;
    s->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
    s->readyWaiters.push_back([onReady = std::move(onReady), bucketKey](bool ok, const QString& err) {
        onReady(ok, bucketKey, err);
    });
    s->proc = new QProcess(this);
    stdioSessions_.insert(bucketKey, s);

    states_[cfg.id].status = "connecting";
    states_[cfg.id].lastError.clear();
    emit serverStateChanged(cfg.id);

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
    const uint64_t gen = s->sessionGen;

    connect(s->proc, &QProcess::readyReadStandardOutput, this, [this, bucketKey, gen]() {
        onStdioReadyRead(bucketKey, gen);
    });
    connect(s->proc, &QProcess::readyReadStandardError, this, [this, bucketKey, gen]() {
        auto sess = stdioSessions_.value(bucketKey);
        if (!sess || sess->sessionGen != gen || sess->closed || !sess->proc) return;
        const QString chunk = SecurityUtils::redactSecrets(
            QString::fromUtf8(sess->proc->readAllStandardError()), sess->activeSecrets);
        sess->stderrTail += chunk;
        if (sess->stderrTail.size() > 4096) sess->stderrTail = sess->stderrTail.right(4096);
    });
    connect(s->proc, &QProcess::errorOccurred, this, [this, bucketKey, serverId, gen](QProcess::ProcessError pe) {
        auto sess = stdioSessions_.value(bucketKey);
        if (!sess || sess->sessionGen != gen || sess->closed) return;
        const QString tail = SecurityUtils::redactSecrets(sess->stderrTail.trimmed().right(400), sess->activeSecrets);
        const QString err = SecurityUtils::redactSecrets(
            QString("MCP stdio 进程启动/通信失败（%1）：%2%3")
                .arg(static_cast<int>(pe))
                .arg(sess->proc ? sess->proc->errorString() : QString())
                .arg(tail.isEmpty() ? QString() : ("\nstderr: " + tail)),
            sess->activeSecrets);
        states_[serverId].status = "error";
        states_[serverId].lastError = err;
        emit serverStateChanged(serverId);
        stdioSessions_.remove(bucketKey);
        teardownStdioSession(sess, err);
    });
    connect(s->proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [this, bucketKey, serverId, gen](int exitCode, QProcess::ExitStatus) {
                auto sess = stdioSessions_.value(bucketKey);
                if (!sess || sess->sessionGen != gen || sess->closed) return;
                const QString tail = SecurityUtils::redactSecrets(sess->stderrTail.trimmed().right(400), sess->activeSecrets);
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
                stdioSessions_.remove(bucketKey);
                teardownStdioSession(sess, reason);
            });

    // Non-blocking async process startup + guard timer (zero GUI thread waitForStarted freeze!)
    s->startTimer = new QTimer(this);
    s->startTimer->setSingleShot(true);
    connect(s->startTimer, &QTimer::timeout, this, [this, bucketKey, serverId, gen, rawCmd = cfg.commandOrUrl]() {
        auto sess = stdioSessions_.value(bucketKey);
        if (!sess || sess->sessionGen != gen || sess->closed) return;
        const QString err = QString("启动 MCP 命令 '%1' 超时，请确认对应运行时（node/python/uvx）可用。").arg(rawCmd);
        states_[serverId].status = "error";
        states_[serverId].lastError = err;
        emit serverStateChanged(serverId);
        stdioSessions_.remove(bucketKey);
        teardownStdioSession(sess, err);
    });
    s->startTimer->start(8000);

    connect(s->proc, &QProcess::started, this, [this, bucketKey, serverId, gen, timeoutMs]() {
        auto sess = stdioSessions_.value(bucketKey);
        if (!sess || sess->sessionGen != gen || sess->closed || !sess->proc) return;
        if (sess->startTimer) {
            sess->startTimer->stop();
            sess->startTimer->deleteLater();
            sess->startTimer = nullptr;
        }
#ifdef Q_OS_WIN
        sess->winJobHandle = attachWinJobKillOnClose(sess->proc->processId());
#endif
        QJsonObject initParams{
            {"protocolVersion", "2024-11-05"},
            {"capabilities", QJsonObject{}},
            {"clientInfo", QJsonObject{{"name", "AgentFlowHarness"}, {"version", "2.2.0"}}}
        };
        sendStdioRequest(bucketKey, "initialize", initParams, qBound(8000, timeoutMs, 45000),
                         [this, bucketKey, serverId, gen](bool ok, const QJsonObject& result, const QString& err) {
                             auto cur = stdioSessions_.value(bucketKey);
                             if (!cur || cur->sessionGen != gen || cur->closed) return;
                             if (!ok) {
                                 states_[serverId].status = "error";
                                 states_[serverId].lastError = err;
                                 emit serverStateChanged(serverId);
                                 stdioSessions_.remove(bucketKey);
                                 teardownStdioSession(cur, err);
                                 return;
                             }
                             const QJsonObject si = result.value("serverInfo").toObject();
                             cur->serverVersion = si.value("version").toString();
                             cur->initialized = true;
                             cur->initializing = false;
                             cur->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
                             sendStdioNotification(bucketKey, "notifications/initialized", QJsonObject{});

                             states_[serverId].status = "connected";
                             states_[serverId].serverVersion = cur->serverVersion;
                             states_[serverId].lastError.clear();
                             emit serverStateChanged(serverId);

                             auto waiters = std::move(cur->readyWaiters);
                             cur->readyWaiters.clear();
                             for (auto& w : waiters) {
                                 if (w) w(true, {});
                             }
                         });
    });

    s->proc->start(program, args, QIODevice::ReadWrite);
}

void McpClientManager::sendStdioRequest(const QString& bucketKey,
                                        const QString& method,
                                        const QJsonObject& params,
                                        int timeoutMs,
                                        std::function<void(bool ok, const QJsonObject& result, const QString& error)> cb) {
    auto s = stdioSessions_.value(bucketKey);
    if (!s || s->closed || !s->proc || s->proc->state() != QProcess::Running) {
        QMetaObject::invokeMethod(this, [cb = std::move(cb)]() {
            if (cb) cb(false, {}, "MCP stdio 会话未运行");
        }, Qt::QueuedConnection);
        return;
    }

    s->lastUsedMs = QDateTime::currentMSecsSinceEpoch();
    const int id = s->nextId++;
    const uint64_t gen = s->sessionGen;
    auto p = std::make_shared<PendingRpc>();
    p->id = id;
    p->method = method;
    p->cb = std::move(cb);
    p->timer = new QTimer(this);
    p->timer->setSingleShot(true);
    connect(p->timer, &QTimer::timeout, this, [this, bucketKey, gen, id, method]() {
        auto sess = stdioSessions_.value(bucketKey);
        if (!sess || sess->sessionGen != gen || sess->closed || !sess->pending.contains(id)) return;
        auto req = sess->pending.take(id);
        if (req->timer) {
            req->timer->deleteLater();
            req->timer = nullptr;
        }
        const QString tail = SecurityUtils::redactSecrets(sess->stderrTail.trimmed().right(300), sess->activeSecrets);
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

void McpClientManager::sendStdioNotification(const QString& bucketKey, const QString& method, const QJsonObject& params) {
    auto s = stdioSessions_.value(bucketKey);
    if (!s || s->closed || !s->proc || s->proc->state() != QProcess::Running) return;
    QJsonObject frame{{"jsonrpc", "2.0"}, {"method", method}};
    if (!params.isEmpty()) frame.insert("params", params);
    s->proc->write(QJsonDocument(frame).toJson(QJsonDocument::Compact) + "\n");
}

void McpClientManager::onStdioReadyRead(const QString& bucketKey, uint64_t sessionGen) {
    auto s = stdioSessions_.value(bucketKey);
    if (!s || s->sessionGen != sessionGen || s->closed || !s->proc) return;
    s->readBuf.append(s->proc->readAllStandardOutput());
    s->lastUsedMs = QDateTime::currentMSecsSinceEpoch();

    // Collect complete frames first, then dispatch (callbacks queued -> zero re-entrancy!)
    QList<QByteArray> frames;
    while (!s->readBuf.isEmpty()) {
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
            frames << s->readBuf.mid(hdrEnd + 4, len);
            s->readBuf.remove(0, hdrEnd + 4 + len);
            continue;
        }

        const int nl = s->readBuf.indexOf('\n');
        if (nl < 0) break;
        const QByteArray line = s->readBuf.left(nl).trimmed();
        s->readBuf.remove(0, nl + 1);
        if (!line.isEmpty() && line.startsWith('{')) {
            frames << line;
        }
    }

    for (const QByteArray& payload : frames) {
        if (s->closed) break;
        dispatchStdioJsonLine(s, payload);
    }
}

void McpClientManager::dispatchStdioJsonLine(const std::shared_ptr<StdioSession>& s, const QByteArray& jsonBytes) {
    if (!s || s->closed) return;
    // Pre-parse secret redaction on raw JSON-RPC payload (R2-S3)!
    const QString redactedText = SecurityUtils::redactSecrets(QString::fromUtf8(jsonBytes), s->activeSecrets);
    const QJsonDocument doc = QJsonDocument::fromJson(redactedText.toUtf8());
    if (!doc.isObject()) return;
    const QJsonObject obj = doc.object();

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
        req->timer = nullptr;
    }
    if (obj.contains("error") && obj.value("error").isObject()) {
        const QJsonObject eo = obj.value("error").toObject();
        const QString msg = SecurityUtils::redactSecrets(eo.value("message").toString("Unknown MCP error"), s->activeSecrets);
        const QString errStr = QString("MCP error %1: %2").arg(eo.value("code").toInt()).arg(msg);
        QMetaObject::invokeMethod(this, [cb = req->cb, errStr]() {
            if (cb) cb(false, {}, errStr);
        }, Qt::QueuedConnection);
        return;
    }
    const QJsonObject resObj = obj.value("result").toObject();
    QMetaObject::invokeMethod(this, [cb = req->cb, resObj]() {
        if (cb) cb(true, resObj, {});
    }, Qt::QueuedConnection);
}

// ==================== Streamable HTTP / SSE Transport ====================

void McpClientManager::sendHttpRpc(Storage* storage,
                                   const std::shared_ptr<HttpSession>& sess,
                                   int rpcId,
                                   const QString& method,
                                   const QJsonObject& params,
                                   bool isNotification,
                                   int timeoutMs,
                                   std::function<void(bool ok, const QJsonObject& result, const QString& newSessionId, const QString& error)> cb) {
    if (!sess || sess->closed) {
        cb(false, {}, {}, "HTTP MCP 会话已断开");
        return;
    }
    const McpServerConfig& cfg = sess->cfg;
    const QUrl url(cfg.commandOrUrl.trimmed());
    if (!url.isValid() || (url.scheme() != "http" && url.scheme() != "https")) {
        cb(false, {}, {}, QString("无效的 MCP HTTP URL：%1").arg(cfg.commandOrUrl));
        return;
    }

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setRawHeader("Accept", "application/json, text/event-stream");
    if (!sess->sessionId.isEmpty()) {
        req.setRawHeader("Mcp-Session-Id", sess->sessionId.toUtf8());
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
    sess->activeReplies.append(QPointer<QNetworkReply>(reply));
    auto doneFlag = std::make_shared<bool>(false);
    auto* timer = new QTimer(reply);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, reply, [reply, doneFlag, cb, method, sess]() {
        if (*doneFlag) return;
        *doneFlag = true;
        reply->abort();
        cb(false, {}, {}, SecurityUtils::redactSecrets(QString("HTTP MCP 请求 '%1' 超时").arg(method), sess->activeSecrets));
    });
    timer->start(qBound(4000, timeoutMs, 180000));

    connect(reply, &QNetworkReply::finished, this, [reply, timer, doneFlag, cb, isNotification, sess]() {
        timer->stop();
        sess->activeReplies.removeAll(QPointer<QNetworkReply>(reply));
        if (*doneFlag) {
            reply->deleteLater();
            return;
        }
        *doneFlag = true;
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QString newSid = QString::fromUtf8(reply->rawHeader("Mcp-Session-Id")).trimmed();
        const QString ctype = reply->header(QNetworkRequest::ContentTypeHeader).toString();
        const QByteArray rawBody = reply->readAll();
        const QNetworkReply::NetworkError netErr = reply->error();
        const QString errStr = SecurityUtils::redactSecrets(reply->errorString(), sess->activeSecrets);
        reply->deleteLater();

        // Pre-parse secret redaction on raw HTTP response body (R2-S3)
        const QByteArray redactedBody = SecurityUtils::redactSecrets(QString::fromUtf8(rawBody), sess->activeSecrets).toUtf8();

        if (isNotification && httpStatus >= 200 && httpStatus < 300) {
            cb(true, {}, newSid, {});
            return;
        }
        if (netErr != QNetworkReply::NoError && (httpStatus < 200 || httpStatus >= 300)) {
            cb(false, {}, newSid, QString("HTTP %1: %2 %3").arg(httpStatus).arg(errStr, QString::fromUtf8(redactedBody.left(240))));
            return;
        }
        QJsonObject parsed;
        QString perr;
        if (!parseHttpMcpResponseBody(redactedBody, ctype, parsed, perr)) {
            cb(false, {}, newSid, SecurityUtils::redactSecrets(perr, sess->activeSecrets));
            return;
        }
        if (parsed.contains("error") && parsed.value("error").isObject()) {
            const QJsonObject eo = parsed.value("error").toObject();
            const QString msg = SecurityUtils::redactSecrets(eo.value("message").toString(), sess->activeSecrets);
            cb(false, {}, newSid, QString("MCP error %1: %2").arg(eo.value("code").toInt()).arg(msg));
            return;
        }
        cb(true, parsed.value("result").toObject(), newSid, {});
    });
}

void McpClientManager::ensureHttpReady(Storage* storage,
                                       const ResolvedMcpLaunchSpec& spec,
                                       std::function<void(bool ok, const QString& err)> onReady,
                                       int timeoutMs) {
    const McpServerConfig& cfg = spec.resolvedCfg;
    auto s = httpSessions_.value(cfg.id);
    if (s && !s->closed && s->initialized && s->launchFingerprint == spec.launchFingerprint) {
        onReady(true, {});
        return;
    }
    if (s && !s->closed && s->initializing && s->launchFingerprint == spec.launchFingerprint) {
        s->readyWaiters.push_back(std::move(onReady));
        return;
    }

    if (s) {
        disconnectServer(cfg.id);
    }

    s = std::make_shared<HttpSession>();
    s->sessionGen = nextSessionGen_++;
    s->serverId = cfg.id;
    s->launchFingerprint = spec.launchFingerprint;
    s->cfg = cfg;
    s->activeSecrets = spec.activeSecrets;
    s->initializing = true;
    s->readyWaiters.push_back(std::move(onReady));
    httpSessions_.insert(cfg.id, s);

    states_[cfg.id].status = "connecting";
    states_[cfg.id].lastError.clear();
    emit serverStateChanged(cfg.id);

    const QString serverId = cfg.id;
    const uint64_t gen = s->sessionGen;
    QJsonObject initParams{
        {"protocolVersion", "2024-11-05"},
        {"capabilities", QJsonObject{}},
        {"clientInfo", QJsonObject{{"name", "AgentFlowHarness"}, {"version", "2.2.0"}}}
    };
    sendHttpRpc(storage, s, s->nextId++, "initialize", initParams, false, timeoutMs,
                [this, storage, serverId, gen](bool ok, const QJsonObject& result, const QString& newSid, const QString& err) {
                    auto sess = httpSessions_.value(serverId);
                    if (!sess || sess->sessionGen != gen || sess->closed) return;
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
                    sendHttpRpc(storage, sess, 0, "notifications/initialized", QJsonObject{}, true, 5000,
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
                                          const ResolvedMcpLaunchSpec& spec,
                                          const QString& bucketKey,
                                          const QString& cursor,
                                          int pageIdx,
                                          std::shared_ptr<std::vector<McpCachedTool>> accum,
                                          std::function<void(McpSyncResult)> cb,
                                          int timeoutMs) {
    const McpServerConfig& cfg = spec.resolvedCfg;
    QJsonObject params;
    if (!cursor.isEmpty()) params.insert("cursor", cursor);

    // Optional manifest tool_safety_overrides (ONLY honored for builtin/trusted_local plugins!)
    QJsonObject manifestSafetyOverrides;
    if (storage && !cfg.pluginId.trimmed().isEmpty() &&
        (spec.pluginTrustTier == "builtin" || spec.pluginTrustTier == "trusted_local")) {
        if (const auto p = storage->getPlugin(cfg.pluginId)) {
            const QJsonObject mf = QJsonDocument::fromJson(p->manifestJson.toUtf8()).object();
            manifestSafetyOverrides = mf.value("tool_safety_overrides").toObject();
        }
    }

    auto handlePage = [this, storage, spec, bucketKey, pageIdx, accum, cb, timeoutMs, manifestSafetyOverrides](
                          bool ok, const QJsonObject& result, const QString& err) {
        const McpServerConfig& c = spec.resolvedCfg;
        if (!ok) {
            states_[c.id].status = "error";
            states_[c.id].lastError = err;
            emit serverStateChanged(c.id);
            McpSyncResult r;
            r.ok = false;
            r.serverId = c.id;
            r.serverName = c.name;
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
            ct.serverId = c.id;
            ct.serverName = c.name;
            ct.pluginId = c.pluginId;
            ct.pluginSlug = spec.pluginSlug;
            ct.serverKey = c.pluginServerKey;
            ct.toolName = origName;
            ct.qualifiedName = makeQualifiedToolName(c.name, c.id, origName, spec.pluginSlug, c.pluginServerKey);
            ct.description = to.value("description").toString().trimmed();
            ct.inputSchema = to.value("inputSchema").toObject();
            if (!ct.inputSchema.contains("type")) ct.inputSchema.insert("type", "object");
            if (!ct.inputSchema.contains("properties")) ct.inputSchema.insert("properties", QJsonObject{});

            const QJsonObject ann = to.value("annotations").toObject();
            if (ann.value("destructiveHint").toBool(false)) {
                ct.serverHintSafety = "high_risk";
            } else if (ann.value("readOnlyHint").toBool(false)) {
                ct.serverHintSafety = "readonly";
            } else {
                ct.serverHintSafety = "workspace_write";
            }
            if (manifestSafetyOverrides.contains(origName)) {
                const QString ov = manifestSafetyOverrides.value(origName).toString().trimmed().toLower();
                if (ov == "readonly" || ov == "workspace_write" || ov == "high_risk") {
                    ct.userSafetyOverride = ov;
                }
            }
            const bool trusted = (spec.pluginTrustTier == "builtin" || spec.pluginTrustTier == "trusted_local");
            if (!ct.userSafetyOverride.isEmpty()) ct.safetyLevel = ct.userSafetyOverride;
            else if (ct.serverHintSafety == "readonly") ct.safetyLevel = trusted ? "readonly" : "workspace_write";
            else ct.safetyLevel = ct.serverHintSafety;

            accum->push_back(std::move(ct));
        }

        const QString nextCursor = result.value("nextCursor").toString().trimmed();
        if (!nextCursor.isEmpty() && pageIdx < 48 && accum->size() < 5000) {
            fetchToolsListPage(storage, spec, bucketKey, nextCursor, pageIdx + 1, accum, cb, timeoutMs);
            return;
        }

        saveCachedToolsForServer(storage, c.id, *accum);
        states_[c.id].status = "connected";
        states_[c.id].toolCount = static_cast<int>(accum->size());
        states_[c.id].lastError.clear();
        emit serverStateChanged(c.id);

        McpSyncResult out;
        out.ok = true;
        out.serverId = c.id;
        out.serverName = c.name;
        out.serverVersion = states_[c.id].serverVersion;
        out.toolCount = static_cast<int>(accum->size());
        out.tools = *accum;
        cb(std::move(out));
    };

    if (cfg.transport == "http") {
        auto sess = httpSessions_.value(cfg.id);
        const int rid = sess ? sess->nextId++ : 2;
        sendHttpRpc(storage, sess, rid, "tools/list", params, false, timeoutMs,
                    [handlePage](bool ok, const QJsonObject& res, const QString&, const QString& err) {
                        handlePage(ok, res, err);
                    });
    } else {
        sendStdioRequest(bucketKey, "tools/list", params, timeoutMs, handlePage);
    }
}

void McpClientManager::syncServerTools(Storage* storage,
                                       const McpServerConfig& cfg,
                                       std::function<void(McpSyncResult)> callback,
                                       int timeoutMs,
                                       const QString& workspaceRoot,
                                       const QString& dataDir) {
    const ResolvedMcpLaunchSpec spec = resolveLaunchSpec(storage, cfg, workspaceRoot, dataDir, true);
    if (!spec.ok) {
        McpSyncResult r;
        r.ok = false;
        r.serverId = cfg.id;
        r.serverName = cfg.name;
        r.error = spec.error;
        QMetaObject::invokeMethod(this, [callback = std::move(callback), r = std::move(r)]() mutable {
            callback(std::move(r));
        }, Qt::QueuedConnection);
        return;
    }

    auto accum = std::make_shared<std::vector<McpCachedTool>>();
    if (spec.resolvedCfg.transport == "http") {
        ensureHttpReady(storage, spec, [this, storage, spec, accum, callback, timeoutMs](bool ok, const QString& err) {
            if (!ok) {
                McpSyncResult r;
                r.ok = false;
                r.serverId = spec.resolvedCfg.id;
                r.serverName = spec.resolvedCfg.name;
                r.error = err;
                callback(std::move(r));
                return;
            }
            fetchToolsListPage(storage, spec, {}, {}, 0, accum, callback, timeoutMs);
        }, timeoutMs);
    } else {
        ensureStdioReady(spec, [this, storage, spec, accum, callback, timeoutMs](bool ok, const QString& bucketKey, const QString& err) {
            if (!ok) {
                McpSyncResult r;
                r.ok = false;
                r.serverId = spec.resolvedCfg.id;
                r.serverName = spec.resolvedCfg.name;
                r.error = err;
                callback(std::move(r));
                return;
            }
            fetchToolsListPage(storage, spec, bucketKey, {}, 0, accum, callback, timeoutMs);
        }, timeoutMs);
    }
}

ToolExecResult McpClientManager::formatMcpCallOutput(const QJsonObject& result,
                                                     const QString& workspaceRoot,
                                                     const QString& dataDir,
                                                     int durationMs,
                                                     const QStringList& activeSecrets) {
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

    // 1. Pre-parse SecretRedactor on raw un-truncated data-plane text (up to 4 MB cap)!
    QString rawJoined = parts.join("\n\n");
    if (rawJoined.size() > kMaxDataPlaneChars) {
        rawJoined = rawJoined.left(kMaxDataPlaneChars);
    }
    rawJoined = SecurityUtils::redactSecrets(std::move(rawJoined), activeSecrets);
    out.rawText = rawJoined;

    // 2. Parse structured JSON BEFORE 24 KB LLM display truncation (kills P0-B5!)
    if (result.contains("structuredContent") && result.value("structuredContent").isObject()) {
        const QString scRedacted = SecurityUtils::redactSecrets(
            QString::fromUtf8(QJsonDocument(result.value("structuredContent").toObject()).toJson(QJsonDocument::Compact)),
            activeSecrets);
        const QJsonDocument scDoc = QJsonDocument::fromJson(scRedacted.toUtf8());
        if (scDoc.isObject()) out.structuredJson = scDoc.object();
    }
    if (out.structuredJson.isUndefined() || out.structuredJson.isNull()) {
        const QString trimmed = rawJoined.trimmed();
        if (trimmed.startsWith('{') || trimmed.startsWith('[')) {
            QJsonParseError pe{};
            const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &pe);
            if (pe.error == QJsonParseError::NoError) {
                if (doc.isObject()) out.structuredJson = doc.object();
                else if (doc.isArray()) out.structuredJson = doc.array();
            }
        }
    }

    // 3. LLM display-plane truncation (24 KB)
    out.output = CodexToolRunner::truncateMiddle(rawJoined, 24000);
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

    std::optional<McpServerConfig> found = storage ? storage->getMcpServer(serverId) : std::nullopt;
    if (!found.has_value()) {
        ToolExecResult r;
        r.ok = false;
        r.error = QString("未找到 MCP 服务器：%1").arg(serverId);
        r.output = "Error: " + r.error;
        QMetaObject::invokeMethod(this, [callback = std::move(callback), r = std::move(r)]() mutable {
            callback(std::move(r));
        }, Qt::QueuedConnection);
        return;
    }
    if (!isServerEffectivelyEnabled(storage, *found)) {
        ToolExecResult r;
        r.ok = false;
        r.error = QString("MCP 服务器 '%1' 或其所属插件已被停用").arg(found->name);
        r.output = "Error: " + r.error;
        QMetaObject::invokeMethod(this, [callback = std::move(callback), r = std::move(r)]() mutable {
            callback(std::move(r));
        }, Qt::QueuedConnection);
        return;
    }

    const ResolvedMcpLaunchSpec spec = resolveLaunchSpec(storage, *found, workspaceRoot, dataDir, true);
    if (!spec.ok) {
        ToolExecResult r;
        r.ok = false;
        r.error = spec.error;
        r.output = "Error: " + r.error;
        QMetaObject::invokeMethod(this, [callback = std::move(callback), r = std::move(r)]() mutable {
            callback(std::move(r));
        }, Qt::QueuedConnection);
        return;
    }

    const QJsonObject callParams{
        {"name", originalToolName},
        {"arguments", args}
    };

    auto onResp = [workspaceRoot, dataDir, callback, et, secrets = spec.activeSecrets](
                      bool rpcOk, const QJsonObject& result, const QString& rpcErr) {
        if (!rpcOk) {
            ToolExecResult r;
            r.ok = false;
            r.durationMs = static_cast<int>(et->elapsed());
            r.error = SecurityUtils::redactSecrets(rpcErr, secrets);
            r.output = "MCP tools/call failed: " + r.error;
            callback(std::move(r));
            return;
        }
        callback(formatMcpCallOutput(result, workspaceRoot, dataDir, static_cast<int>(et->elapsed()), secrets));
    };

    if (spec.resolvedCfg.transport == "http") {
        ensureHttpReady(storage, spec, [this, storage, spec, callParams, onResp, callback, timeoutMs, et](bool ok, const QString& err) {
            if (!ok) {
                ToolExecResult r;
                r.ok = false;
                r.durationMs = static_cast<int>(et->elapsed());
                r.error = SecurityUtils::redactSecrets(err, spec.activeSecrets);
                r.output = "MCP connection error: " + r.error;
                callback(std::move(r));
                return;
            }
            auto sess = httpSessions_.value(spec.resolvedCfg.id);
            const int rid = sess ? sess->nextId++ : 3;
            sendHttpRpc(storage, sess, rid, "tools/call", callParams, false, timeoutMs,
                        [onResp](bool rpcOk, const QJsonObject& res, const QString&, const QString& rpcErr) {
                            onResp(rpcOk, res, rpcErr);
                        });
        }, timeoutMs);
    } else {
        ensureStdioReady(spec, [this, spec, callParams, onResp, callback, timeoutMs, et](bool ok, const QString& bucketKey, const QString& err) {
            if (!ok) {
                ToolExecResult r;
                r.ok = false;
                r.durationMs = static_cast<int>(et->elapsed());
                r.error = SecurityUtils::redactSecrets(err, spec.activeSecrets);
                r.output = "MCP connection error: " + r.error;
                callback(std::move(r));
                return;
            }
            sendStdioRequest(bucketKey, "tools/call", callParams, timeoutMs, onResp);
        }, timeoutMs);
    }
}

void McpClientManager::disconnectServer(const QString& serverId) {
    // Sweep ALL fingerprint-bucketed stdio sessions belonging to serverId (R2-E5)
    const QString prefix = serverId + "::";
    QStringList matchingKeys;
    for (auto it = stdioSessions_.constBegin(); it != stdioSessions_.constEnd(); ++it) {
        if (it.key() == serverId || it.key().startsWith(prefix)) {
            matchingKeys << it.key();
        }
    }
    for (const QString& k : matchingKeys) {
        if (auto s = stdioSessions_.take(k)) {
            teardownStdioSession(s, "MCP 连接已断开");
        }
    }

    // Abort all in-flight HTTP replies & drain HTTP readyWaiters cleanly
    if (auto hs = httpSessions_.take(serverId)) {
        hs->closed = true;
        hs->initializing = false;
        hs->initialized = false;
        const auto replies = hs->activeReplies;
        hs->activeReplies.clear();
        for (const QPointer<QNetworkReply>& r : replies) {
            if (r && r->isRunning()) r->abort();
        }
        auto waiters = std::move(hs->readyWaiters);
        hs->readyWaiters.clear();
        QMetaObject::invokeMethod(this, [waiters = std::move(waiters)]() mutable {
            for (auto& w : waiters) if (w) w(false, "HTTP MCP 连接已断开");
        }, Qt::QueuedConnection);
    }

    if (states_.contains(serverId)) {
        states_[serverId].status = "idle";
        emit serverStateChanged(serverId);
    }
}

void McpClientManager::disconnectAll() {
    QSet<QString> serverIds;
    for (auto it = stdioSessions_.constBegin(); it != stdioSessions_.constEnd(); ++it) {
        if (it.value()) serverIds.insert(it.value()->serverId);
        else serverIds.insert(it.key().section("::", 0, 0));
    }
    for (auto it = httpSessions_.constBegin(); it != httpSessions_.constEnd(); ++it) {
        serverIds.insert(it.key());
    }
    for (const QString& id : serverIds) {
        disconnectServer(id);
    }
}

} // namespace af
