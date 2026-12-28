#include "core/CloudSync.h"
#include "core/ExtensionInstaller.h"
#include "core/McpClient.h"
#include "core/ToolLibrary.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHostInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QSet>
#include <QTimer>
#include <QUrl>

namespace af {

namespace {

constexpr const char* kCloudUrlKey = "cloud_server_url";
constexpr const char* kCloudUserIdKey = "cloud_user_id";
constexpr const char* kCloudUsernameKey = "cloud_username";
constexpr const char* kCloudEmailKey = "cloud_email";
constexpr const char* kCloudDisplayKey = "cloud_display_name";
constexpr const char* kCloudAccessTokKey = "cloud_access_token";
constexpr const char* kCloudRefreshTokKey = "cloud_refresh_token";
constexpr const char* kCloudLastRevKey = "cloud_last_revision";
constexpr const char* kCloudLastSyncKey = "cloud_last_sync_at";
constexpr const char* kCloudAutoSyncKey = "cloud_auto_sync";

// Strict allowlist of non-secret app settings permitted to sync to the cloud.
// Secret settings (web_search_*_key, cloud_*_token, etc.) can NEVER enter this list!
const QStringList& cloudSafeSettingKeys() {
    static const QStringList kKeys = {
        "dark_mode",
        "default_agent_approval",
        "default_agent_context_window",
        "default_agent_max_rounds",
        "default_agent_supervisor",
        "default_agent_supervisor_provider",
        "default_agent_supervisor_model",
        "default_agent_disabled_tools",
        "tool_library_policies_json",
        "web_proxy_url",
        "web_search_searxng_url",
        "ai_driver",
        "ai_provider_id",
        "ai_model_override",
        "ai_cli_command",
        "bridge_enabled",
        "bridge_port"
    };
    return kKeys;
}

bool isPrivateHostForCloud(const QString& hostRaw) {
    const QString h = hostRaw.trimmed().toLower();
    if (h.isEmpty() || h == "localhost" || h == "127.0.0.1" || h == "::1" || h.endsWith(".local")) return true;
    if (h.startsWith("192.168.") || h.startsWith("10.")) return true;
    if (h.startsWith("172.")) {
        const QStringList p = h.split('.');
        if (p.size() >= 2 && p[1].toInt() >= 16 && p[1].toInt() <= 31) return true;
    }
    return false;
}

class CloudProxyFactory : public QNetworkProxyFactory {
public:
    explicit CloudProxyFactory(Storage* st) : storage_(st) {}
    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery& query) override {
        if (isPrivateHostForCloud(query.peerHostName())) {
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

QString sanitizeHttpHeadersJsonForCloud(const QString& rawJson) {
    if (rawJson.trimmed().isEmpty()) return "{}";
    const QJsonDocument d = QJsonDocument::fromJson(rawJson.toUtf8());
    if (!d.isObject()) return "{}";
    QJsonObject safe;
    const QJsonObject o = d.object();
    for (auto it = o.begin(); it != o.end(); ++it) {
        const QString kl = it.key().trimmed().toLower();
        if (kl.contains("auth") || kl.contains("token") || kl.contains("secret") || kl.contains("key") || kl.contains("cookie")) {
            continue;
        }
        safe.insert(it.key(), it.value());
    }
    return QString::fromUtf8(QJsonDocument(safe).toJson(QJsonDocument::Compact));
}

QString mergeLocalSecretHeaders(const QString& cloudHeadersJson, const QString& existingLocalHeadersJson, int& preservedCounter) {
    QJsonObject merged = QJsonDocument::fromJson(cloudHeadersJson.toUtf8()).object();
    const QJsonObject localObj = QJsonDocument::fromJson(existingLocalHeadersJson.toUtf8()).object();
    for (auto it = localObj.begin(); it != localObj.end(); ++it) {
        const QString kl = it.key().trimmed().toLower();
        if (kl.contains("auth") || kl.contains("token") || kl.contains("secret") || kl.contains("key") || kl.contains("cookie")) {
            merged.insert(it.key(), it.value());
            ++preservedCounter;
        }
    }
    return QString::fromUtf8(QJsonDocument(merged).toJson(QJsonDocument::Compact));
}

QString slugifySkillDir(const QString& raw) {
    QString out;
    bool prevDash = false;
    for (const QChar ch : raw.trimmed().toLower()) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            out.append(ch);
            prevDash = false;
        } else if (ch == '-' || ch == '_' || ch == '.' || ch == ' ') {
            if (!prevDash && !out.isEmpty()) {
                out.append('-');
                prevDash = true;
            }
        }
    }
    while (out.endsWith('-')) out.chop(1);
    return out.isEmpty() ? QString("skill") : out.left(64);
}

} // namespace

CloudSyncClient::CloudSyncClient(Storage* storage, const QString& dataDir, QObject* parent)
    : QObject(parent), storage_(storage), dataDir_(dataDir) {}

QString CloudSyncClient::defaultDeviceName() {
    const QString hn = QHostInfo::localHostName().trimmed();
    return hn.isEmpty() ? QString("Windows-PC") : hn.left(48);
}

QString CloudSyncClient::normalizedBaseUrl(const QString& overrideUrl) const {
    QString u = overrideUrl.trimmed();
    if (u.isEmpty() && storage_) u = storage_->getSetting(kCloudUrlKey, "").trimmed();
    if (u.isEmpty()) u = QString::fromLatin1(kDefaultServerUrl);
    while (u.endsWith('/')) u.chop(1);
    return u;
}

QNetworkAccessManager* CloudSyncClient::ensureNam() {
    if (!nam_) {
        nam_ = new QNetworkAccessManager(this);
        nam_->setProxyFactory(new CloudProxyFactory(storage_));
    }
    return nam_;
}

CloudAccountState CloudSyncClient::accountState() const {
    CloudAccountState st;
    st.serverUrl = normalizedBaseUrl();
    if (!storage_) return st;
    st.userId = storage_->getSetting(kCloudUserIdKey, "").trimmed();
    st.username = storage_->getSetting(kCloudUsernameKey, "").trimmed();
    st.email = storage_->getSetting(kCloudEmailKey, "").trimmed();
    st.displayName = storage_->getSetting(kCloudDisplayKey, "").trimmed();
    st.lastRevision = storage_->getSetting(kCloudLastRevKey, "0").toInt();
    st.lastSyncAt = storage_->getSetting(kCloudLastSyncKey, "").trimmed();
    st.autoSync = (storage_->getSetting(kCloudAutoSyncKey, "1") != "0");
    st.loggedIn = !st.userId.isEmpty() && (!loadAccessToken().isEmpty() || !loadRefreshToken().isEmpty());
    return st;
}

void CloudSyncClient::setServerUrl(const QString& url) {
    if (!storage_) return;
    QString clean = url.trimmed();
    while (clean.endsWith('/')) clean.chop(1);
    storage_->setSetting(kCloudUrlKey, clean.isEmpty() ? QString::fromLatin1(kDefaultServerUrl) : clean);
    emit accountStateChanged(accountState());
}

void CloudSyncClient::setAutoSyncEnabled(bool enabled) {
    if (!storage_) return;
    storage_->setSetting(kCloudAutoSyncKey, enabled ? "1" : "0");
    emit accountStateChanged(accountState());
}

QString CloudSyncClient::loadAccessToken() const {
    return storage_ ? storage_->getSecretSetting(kCloudAccessTokKey, "").trimmed() : QString();
}

QString CloudSyncClient::loadRefreshToken() const {
    return storage_ ? storage_->getSecretSetting(kCloudRefreshTokKey, "").trimmed() : QString();
}

void CloudSyncClient::persistAuthSession(const QString& serverUrl,
                                         const QJsonObject& userObj,
                                         const QString& accessToken,
                                         const QString& refreshToken) {
    if (!storage_) return;
    QString cleanUrl = serverUrl.trimmed();
    while (cleanUrl.endsWith('/')) cleanUrl.chop(1);
    if (!cleanUrl.isEmpty()) storage_->setSetting(kCloudUrlKey, cleanUrl);
    storage_->setSetting(kCloudUserIdKey, userObj.value("id").toString());
    storage_->setSetting(kCloudUsernameKey, userObj.value("username").toString());
    storage_->setSetting(kCloudEmailKey, userObj.value("email").toString());
    storage_->setSetting(kCloudDisplayKey, userObj.value("displayName").toString(userObj.value("username").toString()));
    if (!accessToken.isEmpty()) storage_->setSecretSetting(kCloudAccessTokKey, accessToken);
    if (!refreshToken.isEmpty()) storage_->setSecretSetting(kCloudRefreshTokKey, refreshToken);
    emit accountStateChanged(accountState());
}

void CloudSyncClient::clearAuthSession() {
    if (!storage_) return;
    storage_->setSetting(kCloudUserIdKey, "");
    storage_->setSetting(kCloudUsernameKey, "");
    storage_->setSetting(kCloudEmailKey, "");
    storage_->setSetting(kCloudDisplayKey, "");
    storage_->setSecretSetting(kCloudAccessTokKey, "");
    storage_->setSecretSetting(kCloudRefreshTokKey, "");
    storage_->setSetting(kCloudLastRevKey, "0");
    storage_->setSetting(kCloudLastSyncKey, "");
    emit accountStateChanged(accountState());
}

// ==================== Zero-Secret Export & Secret-Preserving Merge ====================

bool CloudSyncClient::containsForbiddenSecretKeys(const QJsonValue& val, QString* offendingKeyOut) {
    static const QSet<QString> kForbidden = {
        "apikey", "api_key", "envjson", "env_json", "headersjson", "headers_json",
        "secretconfigjson", "secret_config_json", "trusttier", "trust_tier",
        "approvedfingerprint", "approved_fingerprint",
        "web_search_tavily_key", "web_search_serper_key", "web_search_brave_key",
        "cloud_access_token", "cloud_refresh_token", "password", "password_hash",
        "authorization", "x-api-key", "x_api_key", "proxy-authorization", "credentials", "credential", "cookie"
    };
    static const QSet<QString> kSafeKeyWhitelist = {
        "maxtokens", "max_tokens", "contextwindowtokens", "context_window_tokens",
        "tokensin", "tokens_in", "tokensout", "tokens_out", "zerosecretpolicy",
        "pluginworkflowkey", "plugin_workflow_key", "pluginserverkey", "plugin_server_key",
        "serverkey", "server_key", "skillkey", "skill_key", "scopekey", "scope_key",
        "entitykey", "entity_key", "key"
    };
    if (val.isObject()) {
        const QJsonObject o = val.toObject();
        for (auto it = o.begin(); it != o.end(); ++it) {
            const QString kl = it.key().trimmed().toLower();
            if (kForbidden.contains(kl) || kl.endsWith("_api_key") || kl.endsWith("_secret") ||
                kl.endsWith("_token") || kl.endsWith("_password") || kl.contains("private_key") ||
                (!kSafeKeyWhitelist.contains(kl) &&
                 (kl.contains("secret") || kl.contains("password") || kl.contains("passwd") ||
                  kl.contains("bearer") || kl.contains("passphrase") || kl.contains("apikey")))) {
                if (offendingKeyOut) *offendingKeyOut = it.key();
                return true;
            }
            if (containsForbiddenSecretKeys(it.value(), offendingKeyOut)) return true;
        }
    } else if (val.isArray()) {
        for (const auto& item : val.toArray()) {
            if (containsForbiddenSecretKeys(item, offendingKeyOut)) return true;
        }
    } else if (val.isString()) {
        const QString s = val.toString();
        if (s.contains("dpapi:")) {
            if (offendingKeyOut) *offendingKeyOut = "dpapi:<blob>";
            return true;
        }
    }
    return false;
}

QJsonObject CloudSyncClient::exportSanitizedSnapshot(Storage* storage, const QString& dataDir) {
    QJsonObject root;
    root.insert("schema", "agentflow_cloud_snapshot_v3");
    root.insert("exportedAt", utcNowIso());
    root.insert("zeroSecretPolicy", true);
    if (!storage) return root;

    // 0. Plugins Registry (STRICT ZERO-SECRET + LOCAL-TRUST-ONLY: NO secretConfigJson, NO trustTier, NO approvedFingerprint!)
    QJsonArray plgArr;
    for (const auto& p : storage->listPlugins()) {
        // Sanitize non-secret configJson defensively against accidental secret keys
        QJsonObject safeCfg;
        const QJsonObject rawCfg = QJsonDocument::fromJson(p.configJson.toUtf8()).object();
        for (auto it = rawCfg.begin(); it != rawCfg.end(); ++it) {
            QString off;
            if (!containsForbiddenSecretKeys(QJsonObject{{it.key(), it.value()}}, &off)) {
                safeCfg.insert(it.key(), it.value());
            }
        }
        plgArr.append(QJsonObject{
            {"id", p.id},
            {"slug", p.slug},
            {"name", p.name},
            {"version", p.version},
            {"description", p.description},
            {"author", p.author},
            {"category", p.category},
            {"installMode", p.installMode},
            {"sourceUrl", p.sourceUrl},
            {"config", safeCfg},
            {"enabled", p.enabled},
            {"updatedAt", p.updatedAt}
        });
    }
    root.insert("plugins", plgArr);

    // 0b. Deletion Tombstones (prevents deleted plugins/workflows from resurrecting on smart sync)
    QJsonArray tombArr;
    for (const auto& tb : storage->listSyncTombstones()) {
        tombArr.append(QJsonObject{
            {"entityKind", tb.entityKind},
            {"entityKey", tb.entityKey},
            {"deletedRev", tb.deletedRev},
            {"deletedAt", tb.deletedAt}
        });
    }
    root.insert("tombstones", tombArr);

    // 1. Personal Agents / Workflows (preserves plugin provenance & userModified flag!)
    QJsonArray wfArr;
    for (const auto& wf : storage->listWorkflows()) {
        wfArr.append(QJsonObject{
            {"id", wf.id},
            {"name", wf.name},
            {"description", wf.description},
            {"graph", wf.graph.toJson()},
            {"sourcePluginId", wf.sourcePluginId},
            {"pluginWorkflowKey", wf.pluginWorkflowKey},
            {"userModified", wf.userModified},
            {"createdAt", wf.createdAt},
            {"updatedAt", wf.updatedAt}
        });
    }
    root.insert("workflows", wfArr);

    // 2. Reusable Agent Blueprints
    QJsonArray bpArr;
    for (const auto& bp : storage->listBlueprints()) {
        bpArr.append(QJsonObject{
            {"id", bp.id},
            {"name", bp.name},
            {"description", bp.description},
            {"nodeType", nodeTypeToString(bp.nodeType)},
            {"color", bp.color},
            {"nodeTemplate", bp.nodeTemplate.toJson()},
            {"createdAt", bp.createdAt},
            {"updatedAt", bp.updatedAt}
        });
    }
    root.insert("blueprints", bpArr);

    // 3. Personal Custom Tools (HTTP headers strictly sanitized to remove Authorization/API-Key/Token!)
    QJsonArray ctArr;
    for (const auto& ct : storage->listCustomTools()) {
        ctArr.append(QJsonObject{
            {"id", ct.id},
            {"name", ct.name},
            {"titleZh", ct.titleZh},
            {"description", ct.description},
            {"category", ct.category},
            {"tags", QJsonArray::fromStringList(ct.tags)},
            {"kind", ct.kind},
            {"commandTemplate", ct.commandTemplate},
            {"httpMethod", ct.httpMethod},
            {"httpUrlTemplate", ct.httpUrlTemplate},
            {"httpHeadersJson", sanitizeHttpHeadersJsonForCloud(ct.httpHeadersJson)},
            {"httpBodyTemplate", ct.httpBodyTemplate},
            {"paramsSchemaJson", ct.paramsSchemaJson},
            {"safetyLevel", ct.safetyLevel},
            {"timeoutMs", ct.timeoutMs},
            {"enabled", ct.enabled},
            {"alwaysLoaded", ct.alwaysLoaded},
            {"approvalOverride", ct.approvalOverride},
            {"updatedAt", ct.updatedAt}
        });
    }
    root.insert("customTools", ctArr);

    // 4. Standalone External MCP Server Connectors ONLY (plugin-owned MCPs are owned strictly by plugins[]!)
    QJsonArray mcpArr;
    for (const auto& m : McpClientManager::loadServers(storage)) {
        if (!m.pluginId.trimmed().isEmpty()) continue; // Never leak plugin-owned MCPs into flat mcpServers[]!
        mcpArr.append(QJsonObject{
            {"id", m.id},
            {"name", m.name},
            {"transport", m.transport},
            {"commandOrUrl", m.commandOrUrl},
            {"args", m.args},
            {"argsList", QJsonArray::fromStringList(m.argsList)},
            {"cwd", m.cwd},
            {"sourceUrl", m.sourceUrl},
            {"approvalOverride", m.approvalOverride},
            {"enabled", m.enabled}
        });
    }
    root.insert("mcpServers", mcpArr);

    // 5. Installed Skills inside <dataDir>/skills/* (provenance + non-secret SKILL.md for seamless restore on new PCs)
    QJsonArray skArr;
    if (!dataDir.trimmed().isEmpty()) {
        QDir skRoot(QDir(dataDir).filePath("skills"));
        if (skRoot.exists()) {
            for (const QFileInfo& sub : skRoot.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name)) {
                const QString smd = QDir(sub.absoluteFilePath()).filePath("SKILL.md");
                if (!QFileInfo::exists(smd)) continue;
                const auto entry = ExtensionInstaller::parseSkillEntry(smd, "已安装");
                QString mdContent;
                QFile f(smd);
                if (f.open(QIODevice::ReadOnly)) {
                    mdContent = QString::fromUtf8(f.read(48 * 1024));
                }
                skArr.append(QJsonObject{
                    {"slug", sub.fileName()},
                    {"name", entry.name},
                    {"description", entry.description},
                    {"sourceUrl", entry.sourceUrl},
                    {"skillMd", mdContent}
                });
            }
        }
    }
    root.insert("skills", skArr);

    // 6. Model Providers Metadata ONLY (apiKey STRICTLY OMITTED!)
    QJsonArray provArr;
    for (const auto& p : storage->listProviders()) {
        provArr.append(QJsonObject{
            {"id", p.id},
            {"name", p.name},
            {"providerType", p.providerType},
            {"baseUrl", p.baseUrl},
            {"defaultModel", p.defaultModel},
            {"isDefault", p.isDefault},
            {"updatedAt", p.updatedAt}
        });
    }
    root.insert("providers", provArr);

    // 7. Strict Allowlist of Non-Secret Software Settings (NO search API keys, NO cloud auth tokens!)
    QJsonObject settingsObj;
    for (const QString& key : cloudSafeSettingKeys()) {
        const QString val = storage->getSetting(key, "");
        if (!val.isEmpty() && !val.startsWith("dpapi:")) {
            settingsObj.insert(key, val);
        }
    }
    root.insert("settings", settingsObj);

    // 8. Cross-Session Project Experience Memories (non-secret verified environment facts & pitfalls)
    QJsonArray memArr;
    QSet<QString> seenMem;
    for (const auto& proj : storage->listProjects()) {
        for (const auto& m : storage->listProjectMemories(proj.id, 60)) {
            const QString key = proj.id + "::" + m.category + "::" + m.content.trimmed();
            if (seenMem.contains(key)) continue;
            seenMem.insert(key);
            memArr.append(QJsonObject{
                {"id", m.id},
                {"projectId", m.projectId},
                {"category", m.category},
                {"content", m.content},
                {"pinned", m.pinned},
                {"updatedAt", m.updatedAt}
            });
        }
    }
    root.insert("projectMemories", memArr);

    return root;
}

CloudApplySummary CloudSyncClient::applyCloudSnapshot(Storage* storage,
                                                      const QString& dataDir,
                                                      const QJsonObject& payload) {
    CloudApplySummary sum;
    if (!storage || payload.isEmpty()) return sum;
    const bool isV3 = payload.contains("plugins") || payload.value("schema").toString().contains("v3");

    // 0. Merge Deletion Tombstones (v3+)
    QHash<QString, SyncTombstone> tombstoneMap;
    for (const auto& tb : storage->listSyncTombstones()) {
        tombstoneMap.insert(tb.entityKind + "::" + tb.entityKey, tb);
    }
    if (isV3 && payload.value("tombstones").isArray()) {
        for (const auto& v : payload.value("tombstones").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString kind = o.value("entityKind").toString().trimmed();
            const QString key = o.value("entityKey").toString().trimmed();
            const int rev = o.value("deletedRev").toInt(0);
            const QString delAt = o.value("deletedAt").toString();
            if (kind.isEmpty() || key.isEmpty()) continue;
            storage->upsertSyncTombstone(kind, key, rev, delAt);
            tombstoneMap.insert(kind + "::" + key, SyncTombstone{kind, key, rev, delAt});
        }
    }

    // 0b. Merge Plugins Registry (v3+: local-only trust_tier ALWAYS resets to "untrusted" on new cloud_stub!)
    if (isV3 && payload.value("plugins").isArray()) {
        for (const auto& v : payload.value("plugins").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString slug = o.value("slug").toString().trimmed().toLower();
            if (slug.isEmpty()) continue;
            if (tombstoneMap.contains("plugin::" + slug)) {
                const auto& tb = tombstoneMap.value("plugin::" + slug);
                if (!tb.deletedAt.isEmpty() && tb.deletedAt >= o.value("updatedAt").toString()) {
                    continue;
                }
            }
            const auto existing = storage->getPluginBySlug(slug);
            const QString cfgStr = o.value("config").isObject()
                                       ? QString::fromUtf8(QJsonDocument(o.value("config").toObject()).toJson(QJsonDocument::Compact))
                                       : QString("{}");
            if (existing.has_value()) {
                PluginRecord up = *existing;
                // Preserve local installDir, installMode, trustTier, approvedFingerprint, and DPAPI secretConfigJson!
                up.enabled = o.value("enabled").toBool(up.enabled);
                if (!cfgStr.isEmpty() && cfgStr != "{}") up.configJson = cfgStr;
                if (!existing->secretConfigJson.trimmed().isEmpty()) ++sum.localSecretsPreserved;
                storage->savePlugin(up);
            } else {
                // Not installed on this machine yet -> create clean cloud_stub (untrusted, no broken ghost MCP!)
                PluginRecord stub;
                stub.id = o.value("id").toString(QString("plg_%1").arg(slug));
                stub.slug = slug;
                stub.name = o.value("name").toString(slug);
                stub.version = o.value("version").toString("1.0.0");
                stub.description = o.value("description").toString();
                stub.author = o.value("author").toString();
                stub.category = o.value("category").toString("general");
                stub.installMode = "cloud_stub";
                stub.trustTier = "untrusted"; // STRICTLY never inherit trust from cloud!
                stub.approvedFingerprint.clear();
                stub.sourceUrl = o.value("sourceUrl").toString();
                stub.configJson = cfgStr;
                stub.enabled = o.value("enabled").toBool(true);
                storage->savePlugin(stub);
            }
            ++sum.pluginsMerged;
        }
    }

    // 1. Merge Personal Workflows (protect user_modified=1 against unmodified template overwrite!)
    {
        QHash<QString, WorkflowRecord> localMap;
        for (const auto& w : storage->listWorkflows()) localMap.insert(w.id, w);
        for (const auto& v : payload.value("workflows").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString id = o.value("id").toString().trimmed();
            const QString name = o.value("name").toString().trimmed();
            if (id.isEmpty() || name.isEmpty()) continue;
            if (tombstoneMap.contains("workflow::" + id)) {
                const auto& tb = tombstoneMap.value("workflow::" + id);
                if (!tb.deletedAt.isEmpty() && tb.deletedAt >= o.value("updatedAt").toString()) continue;
            }
            const QString cloudUpd = o.value("updatedAt").toString();
            const bool cloudUserMod = o.value("userModified").toBool(true);
            if (localMap.contains(id)) {
                const auto& loc = localMap.value(id);
                // NEVER overwrite a user-modified workflow with an unmodified plugin template update!
                if (loc.userModified && !cloudUserMod) continue;
                if (!loc.updatedAt.isEmpty() && !cloudUpd.isEmpty() && loc.updatedAt > cloudUpd) continue;
            }
            WorkflowRecord rec;
            rec.id = id;
            rec.name = name;
            rec.description = o.value("description").toString();
            rec.graph = WorkflowGraph::fromJson(o.value("graph").toObject());
            rec.sourcePluginId = o.value("sourcePluginId").toString();
            rec.pluginWorkflowKey = o.value("pluginWorkflowKey").toString();
            rec.userModified = cloudUserMod;
            rec.createdAt = o.value("createdAt").toString();
            rec.updatedAt = cloudUpd;
            storage->saveWorkflow(rec, WorkflowSaveOrigin::CloudSync);
            ++sum.workflowsMerged;
        }
    }

    // 2. Merge Blueprints
    {
        QHash<QString, BlueprintSpec> localMap;
        for (const auto& b : storage->listBlueprints()) localMap.insert(b.id, b);
        for (const auto& v : payload.value("blueprints").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString id = o.value("id").toString().trimmed();
            if (id.isEmpty()) continue;
            const QString cloudUpd = o.value("updatedAt").toString();
            if (localMap.contains(id) && !localMap.value(id).updatedAt.isEmpty() &&
                !cloudUpd.isEmpty() && localMap.value(id).updatedAt > cloudUpd) {
                continue;
            }
            BlueprintSpec bp;
            bp.id = id;
            bp.name = o.value("name").toString();
            bp.description = o.value("description").toString();
            bp.nodeType = nodeTypeFromString(o.value("nodeType").toString("agent"));
            bp.color = o.value("color").toString("#4F46E5");
            bp.nodeTemplate = NodeSpec::fromJson(o.value("nodeTemplate").toObject());
            bp.createdAt = o.value("createdAt").toString();
            bp.updatedAt = cloudUpd;
            storage->saveBlueprint(bp);
            ++sum.blueprintsMerged;
        }
    }

    // 3. Merge Custom Tools (STRICTLY preserving local Authorization/API-Key HTTP headers!)
    {
        for (const auto& v : payload.value("customTools").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString name = o.value("name").toString().trimmed();
            if (!ToolLibrary::isValidCustomToolName(name)) continue;

            const auto existing = storage->getCustomToolByName(name);
            const QString cloudUpd = o.value("updatedAt").toString();
            if (existing.has_value() && !existing->updatedAt.isEmpty() &&
                !cloudUpd.isEmpty() && existing->updatedAt > cloudUpd) {
                continue;
            }

            CustomToolRecord rec;
            rec.id = existing.has_value() ? existing->id : o.value("id").toString();
            rec.name = name;
            rec.titleZh = o.value("titleZh").toString(name);
            rec.description = o.value("description").toString();
            rec.category = o.value("category").toString("custom");
            for (const auto& tv : o.value("tags").toArray()) rec.tags << tv.toString();
            rec.kind = o.value("kind").toString("shell");
            rec.commandTemplate = o.value("commandTemplate").toString();
            rec.httpMethod = o.value("httpMethod").toString("GET");
            rec.httpUrlTemplate = o.value("httpUrlTemplate").toString();
            const QString cloudHdrs = o.value("httpHeadersJson").toString("{}");
            rec.httpHeadersJson = existing.has_value()
                                      ? mergeLocalSecretHeaders(cloudHdrs, existing->httpHeadersJson, sum.localSecretsPreserved)
                                      : cloudHdrs;
            rec.httpBodyTemplate = o.value("httpBodyTemplate").toString();
            rec.paramsSchemaJson = o.value("paramsSchemaJson").toString("{\"type\":\"object\",\"properties\":{}}");
            rec.safetyLevel = o.value("safetyLevel").toString("readonly");
            rec.timeoutMs = o.value("timeoutMs").toInt(30000);
            rec.enabled = o.value("enabled").toBool(true);
            rec.alwaysLoaded = o.value("alwaysLoaded").toBool(false);
            rec.approvalOverride = o.value("approvalOverride").toString("inherit");
            rec.updatedAt = cloudUpd;
            storage->saveCustomTool(rec);
            ++sum.customToolsMerged;
        }
    }

    // 4. Merge MCP Server Connectors (STRICTLY preserving local DPAPI envJson & headersJson!)
    {
        auto localMcps = McpClientManager::loadServers(storage);
        bool mcpChanged = false;
        for (const auto& v : payload.value("mcpServers").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString name = o.value("name").toString().trimmed();
            const QString target = o.value("commandOrUrl").toString().trimmed();
            if (name.isEmpty() || target.isEmpty()) continue;

            McpServerConfig cfg;
            cfg.id = o.value("id").toString().trimmed();
            if (cfg.id.isEmpty()) cfg.id = generateId("mcp");
            cfg.name = name;
            cfg.transport = o.value("transport").toString("stdio").trimmed().toLower();
            cfg.commandOrUrl = target;
            cfg.args = o.value("args").toString();
            for (const auto& av : o.value("argsList").toArray()) cfg.argsList << av.toString();
            if (cfg.argsList.isEmpty() && !cfg.args.isEmpty()) cfg.argsList = McpClientManager::splitShellArgs(cfg.args);
            cfg.cwd = o.value("cwd").toString();
            cfg.sourceUrl = o.value("sourceUrl").toString();
            cfg.approvalOverride = o.value("approvalOverride").toString("inherit");
            cfg.enabled = o.value("enabled").toBool(true);

            bool matched = false;
            for (auto& ex : localMcps) {
                if (ex.name.compare(cfg.name, Qt::CaseInsensitive) == 0 || ex.id == cfg.id) {
                    cfg.id = ex.id;
                    // CRITICAL: preserve local DPAPI envJson, headersJson & installDir!
                    cfg.envJson = ex.envJson;
                    cfg.headersJson = ex.headersJson;
                    cfg.installDir = ex.installDir;
                    if (!ex.envJson.trimmed().isEmpty()) ++sum.localSecretsPreserved;
                    if (!ex.headersJson.trimmed().isEmpty()) ++sum.localSecretsPreserved;
                    ex = cfg;
                    matched = true;
                    break;
                }
            }
            if (!matched) localMcps.push_back(cfg);
            mcpChanged = true;
            ++sum.mcpServersMerged;
        }
        if (mcpChanged) {
            McpClientManager::saveServers(storage, localMcps);
        }
    }

    // 5. Restore Installed Skills into <dataDir>/skills/<slug>/ (non-destructive if already present locally)
    if (!dataDir.trimmed().isEmpty()) {
        const QString skRoot = QDir(dataDir).filePath("skills");
        for (const auto& v : payload.value("skills").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString name = o.value("name").toString().trimmed();
            const QString md = o.value("skillMd").toString();
            if (name.isEmpty() || md.trimmed().isEmpty()) continue;
            const QString slug = slugifySkillDir(o.value("slug").toString(name));
            const QString dirPath = QDir(skRoot).filePath(slug);
            const QString smdPath = QDir(dirPath).filePath("SKILL.md");
            if (QFileInfo::exists(smdPath)) continue; // Keep local full copy (may contain extra references/)
            QDir().mkpath(dirPath);
            QFile f(smdPath);
            if (f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                f.write(md.toUtf8());
                f.close();
                QJsonObject origin{
                    {"name", name},
                    {"sourceUrl", o.value("sourceUrl").toString("cloud_sync")},
                    {"installedAt", utcNowIso()}
                };
                QFile of(QDir(dirPath).filePath(".agentflow_origin.json"));
                if (of.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                    of.write(QJsonDocument(origin).toJson(QJsonDocument::Indented));
                    of.close();
                }
                ++sum.skillsRestored;
            }
        }
    }

    // 6. Merge Model Providers Metadata (STRICTLY preserving local DPAPI apiKey!)
    {
        const auto localProvs = storage->listProviders();
        for (const auto& v : payload.value("providers").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString name = o.value("name").toString().trimmed();
            const QString baseUrl = o.value("baseUrl").toString().trimmed();
            if (name.isEmpty() || baseUrl.isEmpty()) continue;

            ProviderConfig cfg;
            cfg.id = o.value("id").toString().trimmed();
            cfg.name = name;
            cfg.providerType = o.value("providerType").toString("openai_compatible");
            cfg.baseUrl = baseUrl;
            cfg.defaultModel = o.value("defaultModel").toString();
            cfg.isDefault = o.value("isDefault").toBool(false);
            cfg.updatedAt = o.value("updatedAt").toString();

            for (const auto& ex : localProvs) {
                if (ex.id == cfg.id || (ex.name.compare(cfg.name, Qt::CaseInsensitive) == 0 && ex.baseUrl == cfg.baseUrl)) {
                    cfg.id = ex.id;
                    // CRITICAL: preserve local DPAPI apiKey — NEVER overwrite with empty!
                    cfg.apiKey = ex.apiKey;
                    if (!ex.apiKey.trimmed().isEmpty()) ++sum.localSecretsPreserved;
                    break;
                }
            }
            storage->saveProvider(cfg);
            ++sum.providersMerged;
        }
    }

    // 7. Apply Strict Allowlisted Non-Secret Settings
    {
        const QJsonObject sObj = payload.value("settings").toObject();
        for (const QString& key : cloudSafeSettingKeys()) {
            if (!sObj.contains(key)) continue;
            const QString val = sObj.value(key).toString();
            if (val.startsWith("dpapi:")) continue;
            storage->setSetting(key, val);
            ++sum.settingsApplied;
        }
    }

    // 8. Merge Cross-Session Project Experience Memories (deduplicated)
    {
        QSet<QString> existingKeys;
        const auto projs = storage->listProjects();
        const QString fallbackProjId = projs.empty() ? QString("proj_default") : projs.front().id;
        QSet<QString> validProjIds;
        for (const auto& p : projs) {
            validProjIds.insert(p.id);
            for (const auto& m : storage->listProjectMemories(p.id, 120)) {
                existingKeys.insert(p.id + "::" + m.category + "::" + m.content.trimmed());
            }
        }
        for (const auto& v : payload.value("projectMemories").toArray()) {
            if (!v.isObject()) continue;
            const QJsonObject o = v.toObject();
            const QString content = o.value("content").toString().trimmed();
            if (content.isEmpty()) continue;
            QString pid = o.value("projectId").toString().trimmed();
            if (pid.isEmpty() || !validProjIds.contains(pid)) pid = fallbackProjId;
            const QString cat = o.value("category").toString("pitfall").trimmed();
            const QString key = pid + "::" + cat + "::" + content;
            if (existingKeys.contains(key)) continue;
            existingKeys.insert(key);
            ProjectMemoryRecord rec;
            rec.projectId = pid;
            rec.category = cat;
            rec.content = content;
            rec.pinned = o.value("pinned").toBool(false);
            storage->saveProjectMemory(rec);
            ++sum.memoriesMerged;
        }
    }

    return sum;
}

// ==================== Async Network Layer ====================

void CloudSyncClient::sendJsonRequest(const QString& method,
                                      const QString& urlStr,
                                      const QJsonObject& body,
                                      const QString& bearerToken,
                                      int timeoutMs,
                                      std::function<void(int httpStatus, const QJsonObject& obj, const QString& netErr)> cb) {
    const QUrl u(urlStr);
    if (!u.isValid() || (u.scheme() != "http" && u.scheme() != "https")) {
        cb(0, {}, QString("无效的云端地址：%1").arg(urlStr));
        return;
    }

    QNetworkRequest req(u);
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    req.setRawHeader("Accept", "application/json");
    if (!bearerToken.trimmed().isEmpty()) {
        req.setRawHeader("Authorization", QByteArray("Bearer ") + bearerToken.trimmed().toUtf8());
    }

    const QByteArray payload = (method == "GET") ? QByteArray() : QJsonDocument(body).toJson(QJsonDocument::Compact);
    QNetworkReply* reply = nullptr;
    if (method == "GET") reply = ensureNam()->get(req);
    else if (method == "PUT") reply = ensureNam()->put(req, payload);
    else reply = ensureNam()->post(req, payload);

    auto doneFlag = std::make_shared<bool>(false);
    auto* timer = new QTimer(reply);
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, reply, [reply, doneFlag, cb]() {
        if (*doneFlag) return;
        *doneFlag = true;
        reply->abort();
        cb(0, {}, "连接云端服务器超时，请检查网络或云端服务地址");
    });
    timer->start(qBound(4000, timeoutMs, 60000));

    connect(reply, &QNetworkReply::finished, this, [reply, timer, doneFlag, cb]() {
        timer->stop();
        if (*doneFlag) { reply->deleteLater(); return; }
        *doneFlag = true;
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->readAll();
        const QNetworkReply::NetworkError ne = reply->error();
        const QString errStr = reply->errorString();
        reply->deleteLater();

        const QJsonDocument doc = QJsonDocument::fromJson(raw);
        const QJsonObject obj = doc.isObject() ? doc.object() : QJsonObject{};
        if (status == 0 && ne != QNetworkReply::NoError) {
            cb(0, obj, errStr);
            return;
        }
        cb(status, obj, ne == QNetworkReply::NoError ? QString() : errStr);
    });
}

void CloudSyncClient::sendAuthedRequest(const QString& method,
                                        const QString& relPath,
                                        const QJsonObject& body,
                                        bool allowRefreshRetry,
                                        std::function<void(int httpStatus, const QJsonObject& obj, const QString& netErr)> cb) {
    const QString base = normalizedBaseUrl();
    const QString at = loadAccessToken();
    sendJsonRequest(method, base + relPath, body, at, 25000,
                    [this, method, relPath, body, allowRefreshRetry, base, cb](int status, const QJsonObject& obj, const QString& netErr) {
                        if (status == 401 && allowRefreshRetry) {
                            const QString rt = loadRefreshToken();
                            if (!rt.isEmpty()) {
                                QJsonObject rBody{{"refreshToken", rt}, {"deviceName", defaultDeviceName()}};
                                sendJsonRequest("POST", base + "/auth/refresh", rBody, {}, 15000,
                                                [this, method, relPath, body, base, cb](int rStatus, const QJsonObject& rObj, const QString& rErr) {
                                                    if (rStatus == 200 && rObj.value("ok").toBool()) {
                                                        persistAuthSession(base,
                                                                           rObj.value("user").toObject(),
                                                                           rObj.value("accessToken").toString(),
                                                                           rObj.value("refreshToken").toString());
                                                        sendAuthedRequest(method, relPath, body, false, cb);
                                                        return;
                                                    }
                                                    clearAuthSession();
                                                    cb(401, rObj, rObj.value("error").toString(rErr.isEmpty() ? QString("登录会话已失效，请重新登录") : rErr));
                                                });
                                return;
                            }
                        }
                        cb(status, obj, netErr);
                    });
}

void CloudSyncClient::checkHealth(const QString& serverUrl, std::function<void(bool ok, const QString& info)> cb) {
    const QString base = normalizedBaseUrl(serverUrl);
    sendJsonRequest("GET", base + "/health", {}, {}, 8000, [cb](int status, const QJsonObject& obj, const QString& netErr) {
        if (status == 200 && obj.value("ok").toBool()) {
            cb(true, QString("%1 v%2（零密钥上云校验已启用）")
                         .arg(obj.value("service").toString("agentflow-cloud"), obj.value("version").toString("1.0.0")));
            return;
        }
        cb(false, obj.value("error").toString(netErr.isEmpty() ? QString("HTTP %1").arg(status) : netErr));
    });
}

void CloudSyncClient::registerAccount(const QString& serverUrl,
                                      const QString& username,
                                      const QString& email,
                                      const QString& password,
                                      const QString& displayName,
                                      std::function<void(CloudAuthResult)> cb) {
    const QString base = normalizedBaseUrl(serverUrl);
    QJsonObject body{
        {"username", username.trimmed()},
        {"email", email.trimmed()},
        {"password", password},
        {"displayName", displayName.trimmed().isEmpty() ? username.trimmed() : displayName.trimmed()},
        {"deviceName", defaultDeviceName()}
    };
    sendJsonRequest("POST", base + "/auth/register", body, {}, 18000,
                    [this, base, cb](int status, const QJsonObject& obj, const QString& netErr) {
                        CloudAuthResult res;
                        if ((status == 200 || status == 201) && obj.value("ok").toBool()) {
                            persistAuthSession(base,
                                               obj.value("user").toObject(),
                                               obj.value("accessToken").toString(),
                                               obj.value("refreshToken").toString());
                            res.ok = true;
                            res.account = accountState();
                            cb(std::move(res));
                            return;
                        }
                        res.error = obj.value("error").toString(netErr.isEmpty() ? QString("注册失败（HTTP %1）").arg(status) : netErr);
                        cb(std::move(res));
                    });
}

void CloudSyncClient::login(const QString& serverUrl,
                            const QString& account,
                            const QString& password,
                            std::function<void(CloudAuthResult)> cb) {
    const QString base = normalizedBaseUrl(serverUrl);
    QJsonObject body{
        {"account", account.trimmed()},
        {"password", password},
        {"deviceName", defaultDeviceName()}
    };
    sendJsonRequest("POST", base + "/auth/login", body, {}, 18000,
                    [this, base, cb](int status, const QJsonObject& obj, const QString& netErr) {
                        CloudAuthResult res;
                        if (status == 200 && obj.value("ok").toBool()) {
                            persistAuthSession(base,
                                               obj.value("user").toObject(),
                                               obj.value("accessToken").toString(),
                                               obj.value("refreshToken").toString());
                            const QJsonObject meta = obj.value("syncMeta").toObject();
                            res.ok = true;
                            res.account = accountState();
                            res.serverHasData = meta.value("hasData").toBool(false);
                            res.serverRevision = meta.value("revision").toInt(0);
                            cb(std::move(res));
                            return;
                        }
                        res.error = obj.value("error").toString(netErr.isEmpty() ? QString("登录失败（HTTP %1）").arg(status) : netErr);
                        cb(std::move(res));
                    });
}

void CloudSyncClient::logout(std::function<void(bool ok)> cb) {
    const QString rt = loadRefreshToken();
    const QString at = loadAccessToken();
    const QString base = normalizedBaseUrl();
    clearAuthSession();
    if (!at.isEmpty()) {
        sendJsonRequest("POST", base + "/auth/logout", QJsonObject{{"refreshToken", rt}}, at, 8000,
                        [cb](int, const QJsonObject&, const QString&) {
                            if (cb) cb(true);
                        });
    } else if (cb) {
        cb(true);
    }
}

void CloudSyncClient::fetchMe(std::function<void(CloudAuthResult)> cb) {
    if (!accountState().loggedIn) {
        CloudAuthResult r;
        r.error = "尚未登录云端账号";
        cb(std::move(r));
        return;
    }
    sendAuthedRequest("GET", "/auth/me", {}, true, [this, cb](int status, const QJsonObject& obj, const QString& netErr) {
        CloudAuthResult res;
        if (status == 200 && obj.value("ok").toBool()) {
            const QJsonObject u = obj.value("user").toObject();
            if (storage_ && !u.isEmpty()) {
                storage_->setSetting(kCloudUsernameKey, u.value("username").toString());
                storage_->setSetting(kCloudEmailKey, u.value("email").toString());
                storage_->setSetting(kCloudDisplayKey, u.value("displayName").toString());
                emit accountStateChanged(accountState());
            }
            const QJsonObject meta = obj.value("syncMeta").toObject();
            res.ok = true;
            res.account = accountState();
            res.serverHasData = meta.value("hasData").toBool(false);
            res.serverRevision = meta.value("revision").toInt(0);
            cb(std::move(res));
            return;
        }
        res.error = obj.value("error").toString(netErr.isEmpty() ? QString("HTTP %1").arg(status) : netErr);
        cb(std::move(res));
    });
}

void CloudSyncClient::changePassword(const QString& oldPassword,
                                     const QString& newPassword,
                                     std::function<void(bool ok, const QString& err)> cb) {
    sendAuthedRequest("POST", "/auth/change-password",
                      QJsonObject{{"oldPassword", oldPassword}, {"newPassword", newPassword}},
                      true,
                      [cb](int status, const QJsonObject& obj, const QString& netErr) {
                          if (status == 200 && obj.value("ok").toBool()) {
                              cb(true, {});
                              return;
                          }
                          cb(false, obj.value("error").toString(netErr.isEmpty() ? QString("HTTP %1").arg(status) : netErr));
                      });
}

void CloudSyncClient::pushSnapshotInternal(int baseRevision,
                                           bool forcePush,
                                           const CloudApplySummary& pulledSoFar,
                                           const QString& mode,
                                           int conflictRetryLeft,
                                           std::function<void(CloudSyncResult)> cb) {
    emit syncStatusUpdated("正在脱敏打包并上传云端（零密钥出机）…");
    const QJsonObject sanitized = exportSanitizedSnapshot(storage_, dataDir_);
    QJsonObject body{
        {"deviceName", defaultDeviceName()},
        {"force", forcePush},
        {"payload", sanitized}
    };
    if (baseRevision >= 0 && !forcePush) {
        body.insert("baseRevision", baseRevision);
    }

    sendAuthedRequest("PUT", "/sync/snapshot", body, true,
                      [this, pulledSoFar, mode, conflictRetryLeft, cb](int status, const QJsonObject& obj, const QString& netErr) {
                          if (status == 409 && obj.value("conflict").toBool() && conflictRetryLeft > 0) {
                              // Optimistic conflict: auto-merge newer server snapshot while preserving local secrets, then retry once!
                              emit syncStatusUpdated("检测到另一台设备的新版本，正在自动合并并重试上传…");
                              const int srvRev = obj.value("serverRevision").toInt(0);
                              const QJsonObject srvPayload = obj.value("serverPayload").toObject();
                              const auto merged2 = applyCloudSnapshot(storage_, dataDir_, srvPayload);
                              CloudApplySummary combined = pulledSoFar;
                              combined.workflowsMerged += merged2.workflowsMerged;
                              combined.blueprintsMerged += merged2.blueprintsMerged;
                              combined.customToolsMerged += merged2.customToolsMerged;
                              combined.mcpServersMerged += merged2.mcpServersMerged;
                              combined.skillsRestored += merged2.skillsRestored;
                              combined.providersMerged += merged2.providersMerged;
                              combined.settingsApplied += merged2.settingsApplied;
                              combined.memoriesMerged += merged2.memoriesMerged;
                              combined.localSecretsPreserved += merged2.localSecretsPreserved;
                              pushSnapshotInternal(srvRev, false, combined, mode, conflictRetryLeft - 1, cb);
                              return;
                          }

                          CloudSyncResult res;
                          res.mode = mode;
                          res.pulled = pulledSoFar;
                          if (status == 200 && obj.value("ok").toBool()) {
                              res.ok = true;
                              res.revision = obj.value("revision").toInt(0);
                              res.updatedAt = obj.value("updatedAt").toString();
                              res.cloudCounts = obj.value("counts").toObject();
                              res.strippedSecretCount = obj.value("strippedSecretCount").toInt(0);
                              if (storage_) {
                                  storage_->setSetting(kCloudLastRevKey, QString::number(res.revision));
                                  storage_->setSetting(kCloudLastSyncKey, res.updatedAt);
                              }
                              emit accountStateChanged(accountState());
                              emit syncCompleted(res);
                              cb(std::move(res));
                              return;
                          }
                          res.error = obj.value("error").toString(netErr.isEmpty() ? QString("上传失败（HTTP %1）").arg(status) : netErr);
                          cb(std::move(res));
                      });
}

void CloudSyncClient::syncNow(const QString& modeRaw,
                              std::function<void(CloudSyncResult)> cb,
                              bool forcePush) {
    const QString mode = modeRaw.trimmed().toLower().isEmpty() ? QString("smart") : modeRaw.trimmed().toLower();
    if (!accountState().loggedIn) {
        CloudSyncResult r;
        r.mode = mode;
        r.error = "尚未登录云端账号";
        cb(std::move(r));
        return;
    }

    if (mode == "push") {
        const int baseRev = accountState().lastRevision;
        pushSnapshotInternal(baseRev, forcePush, {}, "push", forcePush ? 0 : 1, std::move(cb));
        return;
    }

    // "smart" or "pull": first fetch cloud snapshot
    emit syncStatusUpdated("正在拉取云端最新数据…");
    sendAuthedRequest("GET", "/sync/snapshot", {}, true,
                      [this, mode, cb](int status, const QJsonObject& obj, const QString& netErr) {
                          if (status != 200 || !obj.value("ok").toBool()) {
                              CloudSyncResult r;
                              r.mode = mode;
                              r.error = obj.value("error").toString(netErr.isEmpty() ? QString("拉取失败（HTTP %1）").arg(status) : netErr);
                              cb(std::move(r));
                              return;
                          }

                          const bool hasData = obj.value("hasData").toBool(false);
                          const int srvRev = obj.value("revision").toInt(0);
                          CloudApplySummary applied;
                          if (hasData) {
                              applied = applyCloudSnapshot(storage_, dataDir_, obj.value("payload").toObject());
                          }

                          if (mode == "pull") {
                              CloudSyncResult r;
                              r.ok = true;
                              r.mode = "pull";
                              r.revision = srvRev;
                              r.updatedAt = obj.value("updatedAt").toString();
                              r.pulled = applied;
                              r.cloudCounts = obj.value("counts").toObject();
                              if (storage_ && hasData) {
                                  storage_->setSetting(kCloudLastRevKey, QString::number(srvRev));
                                  storage_->setSetting(kCloudLastSyncKey, r.updatedAt);
                              }
                              emit accountStateChanged(accountState());
                              emit syncCompleted(r);
                              cb(std::move(r));
                              return;
                          }

                          // "smart": now push merged sanitized snapshot back with optimistic baseRevision = srvRev!
                          pushSnapshotInternal(srvRev, false, applied, "smart", 1, cb);
                      });
}

} // namespace af
