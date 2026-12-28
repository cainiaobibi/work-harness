#include "core/PluginManager.h"
#include "core/ExtensionInstaller.h"
#include "core/McpClient.h"
#include "core/SecurityUtils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QSet>
#include <QUuid>

namespace af {

namespace {

QString makeSlugFromRaw(const QString& raw, const QString& fallback = "plugin") {
    QString out;
    bool prevDash = false;
    for (const QChar ch : raw.trimmed().toLower()) {
        if ((ch >= 'a' && ch <= 'z') || (ch >= '0' && ch <= '9')) {
            out.append(ch);
            prevDash = false;
        } else if (ch == '-' || ch == '_' || ch == '.' || ch == '/' || ch == ' ') {
            if (!prevDash && !out.isEmpty()) {
                out.append('-');
                prevDash = true;
            }
        }
    }
    while (out.endsWith('-')) out.chop(1);
    if (out.size() > 49) out = out.left(49);
    while (out.endsWith('-')) out.chop(1);
    if (!SecurityUtils::isValidPluginSlug(out)) {
        return SecurityUtils::isValidPluginSlug(fallback) ? fallback : QString("plugin-ext");
    }
    return out;
}

QString joinArgsDisplay(const QStringList& argsList) {
    QStringList quoted;
    for (const QString& a : argsList) {
        if (a.isEmpty() || a.contains(' ') || a.contains('\t')) {
            QString esc = a;
            esc.replace('"', "\\\"");
            quoted << ("\"" + esc + "\"");
        } else {
            quoted << a;
        }
    }
    return quoted.join(' ');
}

// Parse MCP definitions preserving raw template variables (${PLUGIN_ROOT}/${WORKSPACE}/${PLUGIN_CONFIG.*}) unexpanded!
std::vector<McpServerConfig> parseRawMcpServersFromObject(const QJsonObject& serversObj,
                                                          const QString& sourceUrl) {
    std::vector<McpServerConfig> out;
    for (auto it = serversObj.begin(); it != serversObj.end(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject o = it.value().toObject();
        McpServerConfig cfg;
        cfg.id = generateId("mcp");
        cfg.pluginServerKey = it.key().trimmed();
        cfg.name = o.value("name").toString(cfg.pluginServerKey).trimmed();
        if (cfg.name.isEmpty()) cfg.name = "mcp-server";
        if (cfg.pluginServerKey.isEmpty()) cfg.pluginServerKey = McpClientManager::sanitizeIdentifier(cfg.name);
        cfg.sourceUrl = sourceUrl;
        cfg.enabled = o.value("disabled").toBool(false) ? false : o.value("enabled").toBool(true);

        const QString url = o.value("url").toString(o.value("serverUrl").toString(o.value("endpoint").toString())).trimmed();
        const QString typeStr = o.value("type").toString(o.value("transport").toString()).trimmed().toLower();
        if (!url.isEmpty() || typeStr == "http" || typeStr == "sse" || typeStr == "streamable-http" || typeStr == "streamable_http") {
            cfg.transport = "http";
            cfg.commandOrUrl = url.isEmpty() ? o.value("commandOrUrl").toString().trimmed() : url;
            if (o.value("headers").isObject()) {
                cfg.headersJson = QString::fromUtf8(QJsonDocument(o.value("headers").toObject()).toJson(QJsonDocument::Compact));
            }
        } else {
            cfg.transport = "stdio";
            cfg.commandOrUrl = o.value("command").toString(o.value("commandOrUrl").toString()).trimmed();
            if (o.value("args").isArray()) {
                for (const auto& av : o.value("args").toArray()) cfg.argsList << av.toString();
                cfg.args = joinArgsDisplay(cfg.argsList);
            } else if (o.value("args").isString()) {
                cfg.args = o.value("args").toString().trimmed();
                cfg.argsList = McpClientManager::splitShellArgs(cfg.args);
            }
            cfg.cwd = o.value("cwd").toString().trimmed();
            if (o.value("env").isObject()) {
                cfg.envJson = QString::fromUtf8(QJsonDocument(o.value("env").toObject()).toJson(QJsonDocument::Compact));
            }
        }
        if (!cfg.commandOrUrl.isEmpty()) {
            out.push_back(std::move(cfg));
        }
    }
    return out;
}

std::vector<McpServerConfig> parseRawMcpFile(const QString& filePath, const QString& sourceUrl) {
    QFile f(filePath);
    if (!f.exists() || !f.open(QIODevice::ReadOnly)) return {};
    const QJsonDocument doc = QJsonDocument::fromJson(f.readAll());
    if (!doc.isObject()) return {};
    const QJsonObject root = doc.object();
    if (root.value("mcpServers").isObject()) {
        return parseRawMcpServersFromObject(root.value("mcpServers").toObject(), sourceUrl);
    }
    if (root.value("servers").isObject()) {
        return parseRawMcpServersFromObject(root.value("servers").toObject(), sourceUrl);
    }
    return {};
}

} // namespace

std::vector<PluginConfigField> PluginManager::parseConfigSchema(const QString& manifestJson) {
    std::vector<PluginConfigField> out;
    const QJsonObject mf = QJsonDocument::fromJson(manifestJson.toUtf8()).object();
    for (const auto& v : mf.value("config_schema").toArray()) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        PluginConfigField f;
        f.key = o.value("key").toString().trimmed();
        if (f.key.isEmpty()) continue;
        f.label = o.value("label").toString(f.key).trimmed();
        f.type = o.value("type").toString("string").trimmed().toLower();
        f.required = o.value("required").toBool(false);
        f.secret = o.value("secret").toBool(false);
        f.defaultValue = o.value("default").toString();
        out.push_back(std::move(f));
    }
    return out;
}

PluginInspectionResult PluginManager::inspectDirectory(const QString& dirPath, const QString& sourceUrl) {
    PluginInspectionResult res;
    if (dirPath.trimmed().isEmpty()) {
        res.error = "插件目录路径为空";
        return res;
    }
    if (SecurityUtils::isReparseOrSymlink(dirPath)) {
        res.error = "插件根目录为符号链接/NTFS Junction，已拒绝加载";
        return res;
    }
    const QFileInfo rootFi(dirPath);
    if (!rootFi.exists() || !rootFi.isDir()) {
        res.error = QString("插件目录不存在：%1").arg(dirPath);
        return res;
    }
    const QString canonRoot = QDir::cleanPath(rootFi.canonicalFilePath());
    res.sourceDir = canonRoot;
    res.sourceUrl = sourceUrl.trimmed().isEmpty() ? canonRoot : sourceUrl.trimmed();

    // 1. Locate & parse plugin manifest (v1 + Antigravity / Claude / Codex compatible)
    QString manifestPath;
    for (const QString& rel : QStringList{
             "plugin.json", ".agentflow-plugin/plugin.json",
             ".claude-plugin/plugin.json", ".codex-plugin/plugin.json", ".cursor-plugin/plugin.json"}) {
        QString cand;
        if (SecurityUtils::resolvePathInsideRoot(canonRoot, rel, cand)) {
            if (QFileInfo(cand).isFile()) {
                manifestPath = cand;
                break;
            }
        }
    }

    QJsonObject mf;
    if (!manifestPath.isEmpty()) {
        QFile f(manifestPath);
        if (f.open(QIODevice::ReadOnly)) {
            QJsonParseError pe{};
            const QJsonDocument d = QJsonDocument::fromJson(f.readAll(), &pe);
            if (pe.error != QJsonParseError::NoError || !d.isObject()) {
                res.error = QString("plugin.json 解析失败：%1").arg(pe.errorString());
                return res;
            }
            mf = d.object();
        }
    }
    res.rawManifest = mf;

    // 2. Normalize slug & displayName (handles BOTH Manifest v1 `id`+`name` AND real Antigravity `name`(slug)+`displayName`!)
    const QString mfId = mf.value("id").toString().trimmed();
    const QString mfName = mf.value("name").toString().trimmed();
    const QString mfDisplay = mf.value("displayName").toString(mf.value("display_name").toString()).trimmed();
    const QString dirSlug = makeSlugFromRaw(QFileInfo(canonRoot).fileName(), "plugin-ext");

    const QString rawSlug = !mfId.isEmpty() ? mfId : (!mfName.isEmpty() ? mfName : dirSlug);
    if (!mfId.isEmpty() && !SecurityUtils::isValidPluginSlug(mfId.toLower())) {
        res.error = QString("非法插件标识 slug（仅允许小写字母/数字/连字符，2~49字符）：%1").arg(mfId);
        return res;
    }
    res.slug = SecurityUtils::isValidPluginSlug(rawSlug.toLower()) ? rawSlug.toLower() : makeSlugFromRaw(rawSlug, dirSlug);
    if (!mfDisplay.isEmpty()) {
        res.displayName = mfDisplay;
    } else if (!mfId.isEmpty() && !mfName.isEmpty()) {
        res.displayName = mfName;
    } else if (!mfName.isEmpty()) {
        res.displayName = mfName;
    } else {
        res.displayName = res.slug;
    }
    res.version = mf.value("version").toString("1.0.0").trimmed();
    res.description = mf.value("description").toString().trimmed();
    res.author = mf.value("author").toString().trimmed();
    res.category = mf.value("category").toString("general").trimmed();
    res.requiresWorkspaceCode = mf.value("requires_workspace_code").toBool(false);
    res.configSchema = parseConfigSchema(QString::fromUtf8(QJsonDocument(mf).toJson(QJsonDocument::Compact)));

    // 3. Discover MCP servers strictly inside pluginRoot (preserving raw template variables!)
    QSet<QString> seenServerKeys;
    auto addMcps = [&](const std::vector<McpServerConfig>& list) {
        for (const auto& c : list) {
            const QString k = c.pluginServerKey.trimmed().toLower();
            if (k.isEmpty() || seenServerKeys.contains(k)) continue;
            seenServerKeys.insert(k);
            res.mcpServers.push_back(c);
        }
    };

    if (mf.value("mcpServers").isObject()) {
        addMcps(parseRawMcpServersFromObject(mf.value("mcpServers").toObject(), res.sourceUrl));
    }
    const QString explicitMcp = mf.value("mcp_config").toString(
        mf.value("mcpServers").isString() ? mf.value("mcpServers").toString() : QString()).trimmed();
    if (!explicitMcp.isEmpty()) {
        QString mcpPath, err;
        if (!SecurityUtils::resolvePathInsideRoot(canonRoot, explicitMcp, mcpPath, &err)) {
            res.error = QString("Manifest mcp_config 路径越界或非法：%1").arg(err);
            return res;
        }
        addMcps(parseRawMcpFile(mcpPath, res.sourceUrl));
    } else {
        for (const QString& rel : QStringList{"mcp_config.json", "mcp.json", ".mcp.json", "server.json"}) {
            QString mcpPath;
            if (SecurityUtils::resolvePathInsideRoot(canonRoot, rel, mcpPath) && QFileInfo(mcpPath).isFile()) {
                addMcps(parseRawMcpFile(mcpPath, res.sourceUrl));
            }
        }
    }

    // 4. Discover Skills strictly inside pluginRoot
    const QString explicitSkillsDir = mf.value("skills_dir").toString().trimmed();
    QString skillsDirAbs;
    if (!explicitSkillsDir.isEmpty()) {
        QString err;
        if (!SecurityUtils::resolvePathInsideRoot(canonRoot, explicitSkillsDir, skillsDirAbs, &err)) {
            res.error = QString("Manifest skills_dir 路径越界或非法：%1").arg(err);
            return res;
        }
        res.skillsRelDir = explicitSkillsDir;
    } else if (SecurityUtils::resolvePathInsideRoot(canonRoot, "skills", skillsDirAbs) && QFileInfo(skillsDirAbs).isDir()) {
        res.skillsRelDir = "skills";
    }

    if (!skillsDirAbs.isEmpty() && QFileInfo(skillsDirAbs).isDir()) {
        QDir sd(skillsDirAbs);
        for (const QFileInfo& sub : sd.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
            if (SecurityUtils::isReparseOrSymlink(sub.absoluteFilePath())) {
                res.error = QString("技能目录含符号链接/Junction，已拒绝：%1").arg(sub.fileName());
                return res;
            }
            const QString smd = QDir(sub.absoluteFilePath()).filePath("SKILL.md");
            if (QFileInfo::exists(smd) && !SecurityUtils::isReparseOrSymlink(smd)) {
                SkillEntry sk = ExtensionInstaller::parseSkillEntry(smd, "插件");
                sk.pluginSlug = res.slug;
                sk.pluginName = res.displayName;
                sk.skillKey = QString("%1::%2").arg(res.slug, sk.name);
                res.skills.push_back(std::move(sk));
            }
        }
    }

    // 5. Discover Workflow templates strictly inside pluginRoot (workflows/*.json + root workflow.json)
    auto loadWorkflowJsonFile = [&](const QString& wfPath, const QString& keyFallback) {
        QFile f(wfPath);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QJsonObject wo = QJsonDocument::fromJson(f.readAll()).object();
        if (wo.isEmpty() || !wo.value("graph").isObject()) return;
        WorkflowRecord wf;
        wf.pluginWorkflowKey = wo.value("key").toString(wo.value("plugin_workflow_key").toString(keyFallback)).trimmed();
        if (wf.pluginWorkflowKey.isEmpty()) wf.pluginWorkflowKey = keyFallback;
        wf.id = QString("wf_plg_%1_%2").arg(McpClientManager::sanitizeIdentifier(res.slug).left(12),
                                            McpClientManager::sanitizeIdentifier(wf.pluginWorkflowKey).left(18));
        wf.name = wo.value("name").toString(wf.pluginWorkflowKey).trimmed();
        wf.description = wo.value("description").toString().trimmed();
        wf.graph = WorkflowGraph::fromJson(wo.value("graph").toObject());
        wf.userModified = false;
        res.workflows.push_back(std::move(wf));
    };

    const QString explicitWfDir = mf.value("workflows_dir").toString().trimmed();
    QString wfDirAbs;
    if (!explicitWfDir.isEmpty()) {
        QString err;
        if (!SecurityUtils::resolvePathInsideRoot(canonRoot, explicitWfDir, wfDirAbs, &err)) {
            res.error = QString("Manifest workflows_dir 路径越界或非法：%1").arg(err);
            return res;
        }
    } else {
        SecurityUtils::resolvePathInsideRoot(canonRoot, "workflows", wfDirAbs);
    }
    if (!wfDirAbs.isEmpty() && QFileInfo(wfDirAbs).isDir()) {
        QDir wd(wfDirAbs);
        for (const QFileInfo& fi : wd.entryInfoList({"*.json"}, QDir::Files, QDir::Name)) {
            if (SecurityUtils::isReparseOrSymlink(fi.absoluteFilePath())) continue;
            loadWorkflowJsonFile(fi.absoluteFilePath(), fi.completeBaseName());
        }
    }
    if (res.workflows.empty()) {
        QString rootWf;
        if (SecurityUtils::resolvePathInsideRoot(canonRoot, "workflow.json", rootWf) && QFileInfo(rootWf).isFile()) {
            loadWorkflowJsonFile(rootWf, res.slug);
        }
    }

    // Warnings for runtime availability & external workspace code dependencies
    if (res.requiresWorkspaceCode) {
        res.warnings << "该插件声明依赖工作区外部源码（requires_workspace_code），建议使用「本地开发链接」模式接入。";
    }
    for (const auto& m : res.mcpServers) {
        if (m.transport == "stdio" && !m.commandOrUrl.contains("${") && !ExtensionInstaller::isRuntimeCommandAvailable(m.commandOrUrl)) {
            res.warnings << QString("未在 PATH 中检测到运行时「%1」（MCP: %2），可在安装后配置本机运行时覆盖。").arg(m.commandOrUrl, m.name);
        }
    }

    res.ok = (!res.mcpServers.empty() || !res.skills.empty() || !res.workflows.empty() || !manifestPath.isEmpty());
    if (!res.ok) {
        res.error = "该目录未包含有效的 plugin.json、MCP 配置、Skill 技能或工作流模板。";
    }
    return res;
}

QString PluginManager::computeCombinedPluginFingerprint(Storage* storage, const PluginRecord& plugin) {
    if (!storage) return {};
    const auto srvs = storage->listMcpServers(plugin.id);
    QString cmd;
    QStringList allArgs;
    QStringList envKeys;
    for (const auto& s : srvs) {
        if (s.transport != "stdio") continue;
        if (cmd.isEmpty()) cmd = s.commandOrUrl;
        else cmd += "|" + s.commandOrUrl;
        allArgs << s.argsList;
        const QJsonObject eo = QJsonDocument::fromJson(s.envJson.toUtf8()).object();
        for (auto it = eo.begin(); it != eo.end(); ++it) envKeys << it.key();
    }
    return SecurityUtils::computePluginCodeFingerprint(plugin.installDir, plugin.manifestJson, cmd, allArgs, envKeys);
}

PluginInstallResult PluginManager::installPlugin(Storage* storage,
                                                 const QString& dataDir,
                                                 const PluginInspectionResult& inspection,
                                                 const QString& installMode,
                                                 const QString& trustTier,
                                                 const QString& configJson,
                                                 const QString& secretConfigJson) {
    PluginInstallResult out;
    if (!storage || !inspection.ok) {
        out.error = inspection.error.isEmpty() ? "无效的插件检查结果或存储未就绪" : inspection.error;
        return out;
    }
    if (!SecurityUtils::isValidPluginSlug(inspection.slug)) {
        out.error = QString("非法插件 slug：%1").arg(inspection.slug);
        return out;
    }

    const QString mode = (installMode == "linked") ? "linked" : "managed";
    if (inspection.requiresWorkspaceCode && mode == "managed") {
        out.warnings << "警告：插件声明 requires_workspace_code=true，托管复制可能找不到工作区外部依赖，建议改用本地链接模式。";
    }

    const QString pluginsRoot = QDir(dataDir).filePath("plugins");
    const QString stagingRoot = QDir(dataDir).filePath(".staging");
    const QString trashRoot = QDir(dataDir).filePath(".trash");
    QString finalDir = inspection.sourceDir;
    QString stagedTmp;

    // Phase A: Filesystem staging for managed plugins (symlink-safe!)
    if (mode == "managed") {
        QDir().mkpath(pluginsRoot);
        QDir().mkpath(stagingRoot);
        stagedTmp = QDir(stagingRoot).filePath(QString("%1_%2").arg(inspection.slug, QUuid::createUuid().toString(QUuid::Id128).left(8)));
        QString copyErr;
        if (!SecurityUtils::safeCopyDirectoryNoSymlinks(inspection.sourceDir, stagedTmp, &copyErr)) {
            QDir(stagedTmp).removeRecursively();
            out.error = copyErr;
            return out;
        }
        finalDir = QDir::cleanPath(QDir(pluginsRoot).filePath(inspection.slug));
        if (QDir(finalDir).exists()) {
            QString rmErr;
            if (!SecurityUtils::safeRemoveDirectoryInside(finalDir, pluginsRoot, trashRoot, &rmErr)) {
                QDir(stagedTmp).removeRecursively();
                out.error = QString("无法替换旧版本插件目录：%1").arg(rmErr);
                return out;
            }
        }
        if (!QDir().rename(stagedTmp, finalDir)) {
            QDir(stagedTmp).removeRecursively();
            out.error = QString("原子重命名插件目录失败：%1").arg(finalDir);
            return out;
        }
    }

    // Phase B: Single SQLite BEGIN IMMEDIATE transaction (ON CONFLICT DO UPDATE preserves user overrides!)
    const QString pluginId = QString("plg_%1").arg(inspection.slug);
    const auto existingPlugin = storage->getPlugin(pluginId);

    PluginRecord pr;
    pr.id = pluginId;
    pr.slug = inspection.slug;
    pr.name = inspection.displayName;
    pr.version = inspection.version;
    pr.description = inspection.description;
    pr.author = inspection.author;
    pr.category = inspection.category;
    pr.installMode = mode;
    pr.trustTier = (trustTier == "builtin" || trustTier == "trusted_local") ? trustTier : "untrusted";
    pr.installDir = finalDir;
    pr.sourceUrl = inspection.sourceUrl;
    pr.manifestJson = QString::fromUtf8(QJsonDocument(inspection.rawManifest).toJson(QJsonDocument::Compact));
    pr.configJson = (!configJson.trimmed().isEmpty() && configJson.trimmed() != "{}")
                        ? configJson
                        : (existingPlugin.has_value() ? existingPlugin->configJson : QString("{}"));
    pr.secretConfigJson = !secretConfigJson.trimmed().isEmpty()
                              ? secretConfigJson
                              : (existingPlugin.has_value() ? existingPlugin->secretConfigJson : QString());
    pr.enabled = existingPlugin.has_value() ? existingPlugin->enabled : true;

    // Pre-compute code fingerprint for trusted_local / builtin plugins (single stdio command or combined)
    if (pr.trustTier == "trusted_local" || pr.trustTier == "builtin") {
        QString cmd;
        QStringList argsAll, envKeys;
        for (const auto& m : inspection.mcpServers) {
            if (m.transport != "stdio") continue;
            if (cmd.isEmpty()) cmd = m.commandOrUrl;
            else cmd += "|" + m.commandOrUrl;
            argsAll << m.argsList;
            const QJsonObject eo = QJsonDocument::fromJson(m.envJson.toUtf8()).object();
            for (auto it = eo.begin(); it != eo.end(); ++it) envKeys << it.key();
        }
        pr.approvedFingerprint = SecurityUtils::computePluginCodeFingerprint(finalDir, pr.manifestJson, cmd, argsAll, envKeys);
    }

    const bool txOk = storage->runInTransaction([&]() {
        pr = storage->savePlugin(pr);

        // Preserve existing plugin MCP ids, approvalOverride, and local env overrides across upgrades
        const auto existingMcps = storage->listMcpServers(pluginId);
        QHash<QString, McpServerConfig> exMcpByKey;
        for (const auto& em : existingMcps) exMcpByKey.insert(em.pluginServerKey.toLower(), em);
        QSet<QString> keptMcpIds;

        for (McpServerConfig m : inspection.mcpServers) {
            m.pluginId = pluginId;
            m.installDir = finalDir;
            const QString keyLow = m.pluginServerKey.toLower();
            if (exMcpByKey.contains(keyLow)) {
                const auto& ex = exMcpByKey.value(keyLow);
                m.id = ex.id;
                m.approvalOverride = ex.approvalOverride;
                m.enabled = ex.enabled;
                if (m.envJson.trimmed().isEmpty() && !ex.envJson.trimmed().isEmpty()) m.envJson = ex.envJson;
                if (m.headersJson.trimmed().isEmpty() && !ex.headersJson.trimmed().isEmpty()) m.headersJson = ex.headersJson;
            }
            keptMcpIds.insert(m.id);
            storage->saveMcpServer(m);
            ++out.installedMcpCount;
        }
        for (const auto& em : existingMcps) {
            if (!keptMcpIds.contains(em.id)) storage->deleteMcpServer(em.id);
        }

        // Import workflow templates WITHOUT overwriting any user_modified == true workflow!
        const auto allWfs = storage->listWorkflows();
        QHash<QString, WorkflowRecord> exWfByKey;
        for (const auto& w : allWfs) {
            if (w.sourcePluginId == pluginId && !w.pluginWorkflowKey.isEmpty()) {
                exWfByKey.insert(w.pluginWorkflowKey, w);
            }
        }
        for (WorkflowRecord wf : inspection.workflows) {
            wf.sourcePluginId = pluginId;
            if (exWfByKey.contains(wf.pluginWorkflowKey)) {
                const auto& ex = exWfByKey.value(wf.pluginWorkflowKey);
                if (ex.userModified) {
                    out.warnings << QString("工作流「%1」已被用户自定义修改，已保留您的版本未覆盖。").arg(ex.name);
                    continue;
                }
                wf.id = ex.id;
                wf.createdAt = ex.createdAt;
            }
            wf.userModified = false;
            storage->saveWorkflow(wf, WorkflowSaveOrigin::PluginTemplate);
            ++out.installedWorkflowCount;
        }

        out.installedSkillCount = static_cast<int>(inspection.skills.size());
        return true;
    });

    if (!txOk) {
        if (mode == "managed" && !existingPlugin.has_value()) {
            SecurityUtils::safeRemoveDirectoryInside(finalDir, pluginsRoot, trashRoot);
        }
        out.error = QString("数据库事务落库失败：%1").arg(storage->lastError());
        return out;
    }

    out.ok = true;
    out.plugin = pr;
    out.warnings.append(inspection.warnings);
    return out;
}

bool PluginManager::togglePlugin(Storage* storage, const QString& pluginId, bool enabled, QString* errorOut) {
    if (!storage) {
        if (errorOut) *errorOut = "存储未初始化";
        return false;
    }
    const auto p = storage->getPlugin(pluginId);
    if (!p.has_value()) {
        if (errorOut) *errorOut = QString("未找到插件：%1").arg(pluginId);
        return false;
    }
    if (!storage->setPluginEnabled(pluginId, enabled)) {
        if (errorOut) *errorOut = storage->lastError();
        return false;
    }
    if (!enabled) {
        // Immediately tear down all live stdio/HTTP sessions owned by this plugin
        for (const auto& srv : storage->listMcpServers(pluginId)) {
            McpClientManager::instance().disconnectServer(srv.id);
        }
    }
    return true;
}

PluginInstallResult PluginManager::reloadPlugin(Storage* storage,
                                                const QString& dataDir,
                                                const QString& pluginId,
                                                bool approveNewFingerprint) {
    PluginInstallResult out;
    if (!storage) {
        out.error = "存储未初始化";
        return out;
    }
    const auto p = storage->getPlugin(pluginId);
    if (!p.has_value()) {
        out.error = QString("未找到插件：%1").arg(pluginId);
        return out;
    }
    if (p->installMode == "cloud_stub" || p->installDir.trimmed().isEmpty() || !QDir(p->installDir).exists()) {
        out.error = QString("插件「%1」本地目录不存在，请先从源重新安装。").arg(p->name);
        return out;
    }

    // Disconnect old processes before reload
    for (const auto& srv : storage->listMcpServers(pluginId)) {
        McpClientManager::instance().disconnectServer(srv.id);
    }

    const auto insp = inspectDirectory(p->installDir, p->sourceUrl);
    if (!insp.ok) {
        out.error = insp.error;
        return out;
    }

    // Verify whether code fingerprint changed on linked reload
    QString nextTrust = p->trustTier;
    if (p->trustTier == "trusted_local" && !approveNewFingerprint) {
        QString cmd;
        QStringList argsAll, envKeys;
        for (const auto& m : insp.mcpServers) {
            if (m.transport != "stdio") continue;
            if (cmd.isEmpty()) cmd = m.commandOrUrl;
            else cmd += "|" + m.commandOrUrl;
            argsAll << m.argsList;
            const QJsonObject eo = QJsonDocument::fromJson(m.envJson.toUtf8()).object();
            for (auto it = eo.begin(); it != eo.end(); ++it) envKeys << it.key();
        }
        const QString newManifestJson = QString::fromUtf8(QJsonDocument(insp.rawManifest).toJson(QJsonDocument::Compact));
        const QString newFp = SecurityUtils::computePluginCodeFingerprint(p->installDir, newManifestJson, cmd, argsAll, envKeys);
        if (newFp != p->approvedFingerprint) {
            nextTrust = "untrusted"; // Downgrade until user explicitly re-trusts changed code!
        }
    } else if (approveNewFingerprint) {
        nextTrust = "trusted_local";
    }

    // For managed reload on same directory, use linked-style in-place DB refresh (do not copy dir onto itself)
    const QString mode = (p->installMode == "managed") ? "linked" : p->installMode;
    out = installPlugin(storage, dataDir, insp, mode, nextTrust, p->configJson, p->secretConfigJson);
    if (out.ok && p->installMode == "managed") {
        out.plugin.installMode = "managed";
        storage->savePlugin(out.plugin);
    }
    if (out.ok && nextTrust == "untrusted" && p->trustTier == "trusted_local") {
        out.warnings << "检测到插件代码或配置变更，信任等级已重置为「待信任」，请复核后重新信任。";
    }
    return out;
}

bool PluginManager::trustPlugin(Storage* storage, const QString& pluginId, QString* errorOut) {
    if (!storage) return false;
    const auto p = storage->getPlugin(pluginId);
    if (!p.has_value()) {
        if (errorOut) *errorOut = "未找到插件";
        return false;
    }
    const QString fp = computeCombinedPluginFingerprint(storage, *p);
    return storage->setPluginTrust(pluginId, "trusted_local", fp);
}

bool PluginManager::updatePluginConfiguration(Storage* storage,
                                              const QString& pluginId,
                                              const QString& configJson,
                                              const QString& secretConfigJson,
                                              QString* errorOut) {
    if (!storage) return false;
    if (!storage->updatePluginConfig(pluginId, configJson, secretConfigJson)) {
        if (errorOut) *errorOut = storage->lastError();
        return false;
    }
    // Tear down live MCP sessions so updated config takes effect immediately on next call
    for (const auto& srv : storage->listMcpServers(pluginId)) {
        McpClientManager::instance().disconnectServer(srv.id);
    }
    return true;
}

bool PluginManager::uninstallPlugin(Storage* storage,
                                    const QString& dataDir,
                                    const QString& pluginId,
                                    bool removePluginData,
                                    QString* errorOut) {
    if (!storage) {
        if (errorOut) *errorOut = "存储未初始化";
        return false;
    }
    const auto p = storage->getPlugin(pluginId);
    if (!p.has_value()) {
        if (errorOut) *errorOut = QString("未找到插件：%1").arg(pluginId);
        return false;
    }

    // 1. Disconnect all MCP sessions owned by this plugin first
    for (const auto& srv : storage->listMcpServers(pluginId)) {
        McpClientManager::instance().disconnectServer(srv.id);
    }

    // 2. Atomic SQLite uninstall: detach modified/bound workflows, write tombstone, delete plugin (CASCADE cleans MCP & skill_policies)
    const int baseRev = storage->getSetting("cloud_last_revision", "0").toInt();
    const bool txOk = storage->runInTransaction([&]() {
        storage->detachWorkflowsFromPlugin(pluginId, true);
        storage->upsertSyncTombstone("plugin", p->slug, baseRev);
        return storage->deletePlugin(pluginId);
    });
    if (!txOk) {
        if (errorOut) *errorOut = QString("卸载插件事务失败：%1").arg(storage->lastError());
        return false;
    }

    // 3. Filesystem cleanup via safe .trash staging (NEVER deletes linked source directories!)
    const QString pluginsRoot = QDir(dataDir).filePath("plugins");
    const QString pluginDataRoot = QDir(dataDir).filePath("plugin_data");
    const QString trashRoot = QDir(dataDir).filePath(".trash");

    if (p->installMode == "managed" && !p->installDir.trimmed().isEmpty()) {
        SecurityUtils::safeRemoveDirectoryInside(p->installDir, pluginsRoot, trashRoot);
    }
    if (removePluginData && !p->slug.isEmpty()) {
        const QString pd = QDir(pluginDataRoot).filePath(p->slug);
        if (QDir(pd).exists()) {
            SecurityUtils::safeRemoveDirectoryInside(pd, pluginDataRoot, trashRoot);
        }
    }
    return true;
}

bool PluginManager::isSkillEffectivelyEnabled(Storage* storage, const SkillEntry& sk) {
    if (!storage) return sk.enabled;
    if (!sk.pluginId.trimmed().isEmpty()) {
        const auto p = storage->getPlugin(sk.pluginId);
        if (!p.has_value() || !p->enabled || p->installMode == "cloud_stub") return false;
    }
    if (!sk.skillKey.trimmed().isEmpty()) {
        if (const auto pol = storage->getSkillPolicy(sk.skillKey)) {
            return pol->enabled;
        }
    }
    return true;
}

std::vector<SkillEntry> PluginManager::discoverEffectiveSkills(Storage* storage,
                                                               const QString& workspaceRoot,
                                                               const QString& dataDir,
                                                               bool includeDisabled) {
    std::vector<SkillEntry> out;
    QSet<QString> seenNames; // Authoritative precedence dedup: managed plugin > linked plugin > installed > workspace > global

    auto pushSkill = [&](SkillEntry sk) {
        const QString dedupKey = (!sk.pluginSlug.isEmpty() ? (sk.pluginSlug + "::") : QString()) + sk.name.trimmed().toLower();
        if (seenNames.contains(dedupKey)) return;
        // Also prevent workspace/global duplicate of an already-registered plugin skill with the same name
        if (sk.pluginSlug.isEmpty() && seenNames.contains("any::" + sk.name.trimmed().toLower())) return;

        sk.enabled = isSkillEffectivelyEnabled(storage, sk);
        if (!includeDisabled && !sk.enabled) return;

        seenNames.insert(dedupKey);
        seenNames.insert("any::" + sk.name.trimmed().toLower());
        out.push_back(std::move(sk));
    };

    // 1. Registered Plugins (managed first, then linked — NEVER leaks uninstalled/disabled .agents/plugins/*!)
    if (storage) {
        const auto plugins = storage->listPlugins();
        for (const QString& targetMode : QStringList{"managed", "linked"}) {
            for (const auto& p : plugins) {
                if (p.installMode != targetMode || p.installDir.trimmed().isEmpty()) continue;
                if (!includeDisabled && !p.enabled) continue;
                const QJsonObject mf = QJsonDocument::fromJson(p.manifestJson.toUtf8()).object();
                const QString relSkills = mf.value("skills_dir").toString("skills").trimmed();
                QString skillsDir;
                if (!SecurityUtils::resolvePathInsideRoot(p.installDir, relSkills, skillsDir) || !QFileInfo(skillsDir).isDir()) {
                    continue;
                }
                QDir sd(skillsDir);
                for (const QFileInfo& sub : sd.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
                    const QString smd = QDir(sub.absoluteFilePath()).filePath("SKILL.md");
                    if (!QFileInfo::exists(smd) || SecurityUtils::isReparseOrSymlink(smd)) continue;
                    SkillEntry sk = ExtensionInstaller::parseSkillEntry(smd, "插件");
                    sk.pluginId = p.id;
                    sk.pluginSlug = p.slug;
                    sk.pluginName = p.name;
                    sk.skillKey = QString("%1::%2").arg(p.slug, sk.name);
                    pushSkill(std::move(sk));
                }
            }
        }
    }

    auto scanLooseSkills = [&](const QString& skillsRoot, const QString& sourceLabel) {
        QDir root(skillsRoot);
        if (!root.exists()) return;
        for (const QFileInfo& sub : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
            const QString smd = QDir(sub.absoluteFilePath()).filePath("SKILL.md");
            if (!QFileInfo::exists(smd) || SecurityUtils::isReparseOrSymlink(smd)) continue;
            SkillEntry sk = ExtensionInstaller::parseSkillEntry(smd, sourceLabel);
            sk.skillKey = "local::" + QDir::cleanPath(QFileInfo(smd).canonicalFilePath()).toLower();
            pushSkill(std::move(sk));
        }
    };

    // 2. Standalone user-installed skills in <dataDir>/skills
    if (!dataDir.trimmed().isEmpty()) {
        scanLooseSkills(QDir(dataDir).filePath("skills"), "已安装");
    }
    // 3. Standalone workspace skills (NOT .agents/plugins/*, which is governed strictly by PluginManager!)
    if (!workspaceRoot.trimmed().isEmpty()) {
        scanLooseSkills(QDir(workspaceRoot).filePath(".agents/skills"), "工作区");
        scanLooseSkills(QDir(workspaceRoot).filePath("skills"), "工作区");
    }
    // 4. Global user skills
    const QString home = QDir::homePath();
    scanLooseSkills(QDir(home).filePath(".agents/skills"), "全局");
    scanLooseSkills(QDir(home).filePath(".gemini/config/skills"), "全局");
    return out;
}

PluginStats PluginManager::computeStats(Storage* storage, const PluginRecord& plugin, const QString& dataDir) {
    PluginStats st;
    if (!storage) return st;
    const auto mcps = storage->listMcpServers(plugin.id);
    st.mcpCount = static_cast<int>(mcps.size());
    for (const auto& m : mcps) {
        st.mcpToolCount += static_cast<int>(storage->listMcpCachedTools(m.id).size());
    }
    for (const auto& sk : discoverEffectiveSkills(storage, {}, dataDir, true)) {
        if (sk.pluginId == plugin.id) ++st.skillCount;
    }
    for (const auto& wf : storage->listWorkflows()) {
        if (wf.sourcePluginId == plugin.id) ++st.workflowCount;
    }
    return st;
}

QStringList PluginManager::linkedWriteProtectedRoots(Storage* storage) {
    QStringList roots;
    if (!storage) return roots;
    for (const auto& p : storage->listPlugins()) {
        if (p.installMode == "linked" && !p.installDir.trimmed().isEmpty() && QDir(p.installDir).exists()) {
            roots << QDir::cleanPath(p.installDir);
        }
    }
    roots.removeDuplicates();
    return roots;
}

QStringList PluginManager::activePluginSkillReadOnlyRoots(Storage* storage) {
    QStringList roots;
    if (!storage) return roots;
    for (const auto& p : storage->listPlugins()) {
        if (!p.enabled || p.installMode == "cloud_stub" || p.installDir.trimmed().isEmpty()) continue;
        const QJsonObject mf = QJsonDocument::fromJson(p.manifestJson.toUtf8()).object();
        const QString relSkills = mf.value("skills_dir").toString("skills").trimmed();
        QString skillsDir;
        if (SecurityUtils::resolvePathInsideRoot(p.installDir, relSkills, skillsDir) && QFileInfo(skillsDir).isDir()) {
            roots << skillsDir;
        }
    }
    roots.removeDuplicates();
    return roots;
}

std::optional<McpCachedTool> PluginManager::resolveToolRefToMcp(Storage* storage,
                                                                const ToolRef& ref,
                                                                const QString& fallbackName) {
    if (!storage) return std::nullopt;
    const auto servers = storage->listMcpServers();
    QHash<QString, McpServerConfig> enabledSrvById;
    QHash<QString, QString> pluginSlugById;
    for (const auto& p : storage->listPlugins()) pluginSlugById.insert(p.id, p.slug);
    for (const auto& s : servers) {
        if (McpClientManager::isServerEffectivelyEnabled(storage, s) && s.approvalOverride != "deny") {
            enabledSrvById.insert(s.id, s);
        }
    }

    const auto allTools = storage->listMcpCachedTools();
    // 1. Canonical structured ToolRef match (collision-proof across machines!)
    if (!ref.isEmpty() && (ref.kind.isEmpty() || ref.kind == "mcp")) {
        for (const auto& t : allTools) {
            if (!enabledSrvById.contains(t.serverId)) continue;
            if (t.toolName != ref.toolName) continue;
            const auto& srv = enabledSrvById.value(t.serverId);
            const QString pSlug = pluginSlugById.value(srv.pluginId);
            const bool pluginMatch = ref.pluginSlug.isEmpty() || (pSlug.compare(ref.pluginSlug, Qt::CaseInsensitive) == 0);
            const bool srvMatch = ref.serverKey.isEmpty() ||
                                  (srv.pluginServerKey.compare(ref.serverKey, Qt::CaseInsensitive) == 0) ||
                                  (srv.name.compare(ref.serverKey, Qt::CaseInsensitive) == 0);
            if (pluginMatch && srvMatch) return t;
        }
    }
    // 2. Fallback by qualifiedName
    const QString qn = !fallbackName.trimmed().isEmpty() ? fallbackName.trimmed() : ref.toolName.trimmed();
    if (!qn.isEmpty()) {
        for (const auto& t : allTools) {
            if (enabledSrvById.contains(t.serverId) && (t.qualifiedName == qn || t.toolName == qn)) {
                return t;
            }
        }
    }
    return std::nullopt;
}

} // namespace af
