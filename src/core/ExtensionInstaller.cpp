#include "core/ExtensionInstaller.h"
#include "core/McpClient.h"
#include "core/SecurityUtils.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QNetworkProxyFactory>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QProcess>
#include <QProcessEnvironment>
#include <QRegularExpression>
#include <QSet>
#include <QStandardPaths>
#include <QTimer>
#include <QUrl>

namespace af {

namespace {

QString expandPluginVars(QString s, const QString& baseDir) {
    if (baseDir.trimmed().isEmpty()) return s;
    const QString clean = QDir::cleanPath(baseDir);
    s.replace("${CLAUDE_PLUGIN_ROOT}", clean);
    s.replace("${CODEX_PLUGIN_ROOT}", clean);
    s.replace("${CURSOR_PLUGIN_ROOT}", clean);
    s.replace("${PLUGIN_ROOT}", clean);
    s.replace("${workspaceFolder}", clean);
    s.replace("$PLUGIN_ROOT", clean);
    return s;
}

QString joinArgsForDisplay(const QStringList& argsList) {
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

QString slugifyDirName(const QString& raw, const QString& fallback = "extension") {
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
    return out.isEmpty() ? fallback : out.left(64);
}

bool copyDirectoryRecursive(const QString& srcDir, const QString& dstDir, int depth = 0) {
    return SecurityUtils::safeCopyDirectoryNoSymlinks(srcDir, dstDir, nullptr, qMax(1, 10 - depth));
}

McpServerConfig parseSingleMcpServerObj(const QString& fallbackName,
                                        const QJsonObject& obj,
                                        const QString& baseDir,
                                        const QString& sourceUrl) {
    McpServerConfig cfg;
    cfg.id = generateId("mcp");
    cfg.name = obj.value("name").toString(fallbackName).trimmed();
    if (cfg.name.isEmpty()) cfg.name = "mcp-server";
    cfg.sourceUrl = sourceUrl;
    cfg.installDir = baseDir;
    cfg.enabled = obj.value("disabled").toBool(false) ? false : obj.value("enabled").toBool(true);

    const QString url = obj.value("url").toString(obj.value("serverUrl").toString(obj.value("endpoint").toString())).trimmed();
    const QString typeStr = obj.value("type").toString(obj.value("transport").toString()).trimmed().toLower();
    if (!url.isEmpty() || typeStr == "http" || typeStr == "sse" || typeStr == "streamable-http" || typeStr == "streamable_http") {
        cfg.transport = "http";
        cfg.commandOrUrl = expandPluginVars(url.isEmpty() ? obj.value("commandOrUrl").toString().trimmed() : url, baseDir);
        if (obj.value("headers").isObject()) {
            cfg.headersJson = QString::fromUtf8(QJsonDocument(obj.value("headers").toObject()).toJson(QJsonDocument::Compact));
        }
    } else {
        cfg.transport = "stdio";
        cfg.commandOrUrl = expandPluginVars(obj.value("command").toString(obj.value("commandOrUrl").toString()).trimmed(), baseDir);
        if (obj.value("args").isArray()) {
            for (const auto& av : obj.value("args").toArray()) {
                cfg.argsList << expandPluginVars(av.toString(), baseDir);
            }
            cfg.args = joinArgsForDisplay(cfg.argsList);
        } else if (obj.value("args").isString()) {
            cfg.args = expandPluginVars(obj.value("args").toString().trimmed(), baseDir);
            cfg.argsList = McpClientManager::splitShellArgs(cfg.args);
        }
        const QString cwd = expandPluginVars(obj.value("cwd").toString().trimmed(), baseDir);
        if (!cwd.isEmpty()) cfg.cwd = cwd;
        if (obj.value("env").isObject()) {
            QJsonObject envExpanded;
            const QJsonObject rawEnv = obj.value("env").toObject();
            for (auto it = rawEnv.begin(); it != rawEnv.end(); ++it) {
                envExpanded.insert(it.key(), expandPluginVars(it.value().toString(), baseDir));
            }
            cfg.envJson = QString::fromUtf8(QJsonDocument(envExpanded).toJson(QJsonDocument::Compact));
        }
    }
    return cfg;
}

std::vector<McpServerConfig> parseOfficialServerJson(const QJsonObject& root,
                                                     const QString& baseDir,
                                                     const QString& sourceUrl) {
    std::vector<McpServerConfig> out;
    QString serverName = root.value("title").toString().trimmed();
    const QString fullName = root.value("name").toString().trimmed();
    if (serverName.isEmpty() && !fullName.isEmpty()) {
        serverName = fullName.section('/', -1);
    }
    if (serverName.isEmpty()) serverName = QFileInfo(baseDir).fileName();
    if (serverName.isEmpty()) serverName = "mcp-server";

    // 1. Official MCP Registry `packages[]` (npm / pypi / oci)
    const QJsonArray pkgs = root.value("packages").toArray();
    for (const auto& pv : pkgs) {
        if (!pv.isObject()) continue;
        const QJsonObject po = pv.toObject();
        const QString reg = po.value("registryType").toString(po.value("registry_name").toString()).trimmed().toLower();
        const QString ident = po.value("identifier").toString(po.value("name").toString()).trimmed();
        const QString ver = po.value("version").toString().trimmed();
        const QString hint = po.value("runtimeHint").toString(po.value("runtime_hint").toString()).trimmed();
        if (ident.isEmpty()) continue;

        McpServerConfig cfg;
        cfg.id = generateId("mcp");
        cfg.name = McpClientManager::sanitizeIdentifier(serverName);
        if (cfg.name.isEmpty()) cfg.name = serverName;
        cfg.transport = "stdio";
        cfg.sourceUrl = sourceUrl.isEmpty() ? root.value("repository").toObject().value("url").toString() : sourceUrl;
        cfg.installDir = baseDir;

        if (reg == "npm" || hint == "npx") {
            cfg.commandOrUrl = hint.isEmpty() ? QString("npx") : hint;
            cfg.argsList << "-y" << (ver.isEmpty() ? ident : QString("%1@%2").arg(ident, ver));
        } else if (reg == "pypi" || hint == "uvx") {
            cfg.commandOrUrl = hint.isEmpty() ? QString("uvx") : hint;
            cfg.argsList << (ver.isEmpty() ? ident : QString("%1==%2").arg(ident, ver));
        } else if (reg == "oci" || hint == "docker") {
            cfg.commandOrUrl = "docker";
            cfg.argsList << "run" << "-i" << "--rm" << (ver.isEmpty() ? ident : QString("%1:%2").arg(ident, ver));
        } else {
            continue;
        }

        const QJsonArray pkgArgs = po.value("packageArguments").toArray();
        for (const auto& av : pkgArgs) {
            if (av.isString()) {
                cfg.argsList << av.toString();
            } else if (av.isObject()) {
                const QJsonObject ao = av.toObject();
                const QString aType = ao.value("type").toString("positional");
                const QString aName = ao.value("name").toString();
                const QString aVal = ao.value("value").toString(ao.value("default").toString());
                if (aType == "named" && !aName.isEmpty()) {
                    cfg.argsList << aName;
                    if (!aVal.isEmpty()) cfg.argsList << aVal;
                } else if (!aVal.isEmpty()) {
                    cfg.argsList << aVal;
                }
            }
        }
        cfg.args = joinArgsForDisplay(cfg.argsList);
        out.push_back(std::move(cfg));
        break; // Prefer first primary package entry
    }

    // 2. Official MCP Registry `remotes[]` (Streamable HTTP / SSE)
    if (out.empty()) {
        for (const auto& rv : root.value("remotes").toArray()) {
            if (!rv.isObject()) continue;
            const QJsonObject ro = rv.toObject();
            const QString u = ro.value("url").toString().trimmed();
            if (u.isEmpty()) continue;
            McpServerConfig cfg;
            cfg.id = generateId("mcp");
            cfg.name = McpClientManager::sanitizeIdentifier(serverName);
            if (cfg.name.isEmpty()) cfg.name = serverName;
            cfg.transport = "http";
            cfg.commandOrUrl = u;
            cfg.sourceUrl = sourceUrl;
            cfg.installDir = baseDir;
            out.push_back(std::move(cfg));
            break;
        }
    }
    return out;
}

} // namespace

bool ExtensionInstaller::isRuntimeCommandAvailable(const QString& command) {
    const QString c = command.trimmed();
    if (c.isEmpty()) return false;
    if (QFileInfo::exists(c)) return true;
    if (!QStandardPaths::findExecutable(c).isEmpty()) return true;
#ifdef Q_OS_WIN
    if (!c.contains('.') && !c.contains('\\') && !c.contains('/')) {
        for (const char* ext : {".cmd", ".bat", ".exe"}) {
            if (!QStandardPaths::findExecutable(c + ext).isEmpty()) return true;
        }
    }
#endif
    return false;
}

SkillEntry ExtensionInstaller::parseSkillEntry(const QString& skillMdPath, const QString& sourceLabel) {
    SkillEntry s;
    s.filePath = QDir::cleanPath(QFileInfo(skillMdPath).absoluteFilePath());
    s.source = sourceLabel;
    const QFileInfo fi(s.filePath);
    s.name = fi.dir().dirName();

    QFile f(s.filePath);
    if (f.open(QIODevice::ReadOnly)) {
        const QString head = QString::fromUtf8(f.read(6144));
        // Strictly slice YAML frontmatter (`^---\r?\n...\r?\n---`) so markdown body never corrupts name/description!
        static const QRegularExpression reFm(R"RX(\A---\r?\n([\s\S]*?)\r?\n---(?:\r?\n|\z))RX");
        const auto fmMatch = reFm.match(head);
        if (fmMatch.hasMatch()) {
            const QStringList lines = fmMatch.captured(1).split(QRegularExpression(R"(\r?\n)"));
            for (int i = 0; i < lines.size(); ++i) {
                const QString rawLine = lines[i];
                const QString trimmed = rawLine.trimmed();
                if (trimmed.startsWith("name:")) {
                    QString v = trimmed.mid(5).trimmed();
                    if ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith('\'') && v.endsWith('\''))) {
                        if (v.size() >= 2) v = v.mid(1, v.size() - 2);
                    }
                    if (!v.isEmpty()) s.name = v;
                } else if (trimmed.startsWith("description:")) {
                    QString v = trimmed.mid(12).trimmed();
                    if (v == ">" || v == ">-" || v == ">+" || v == "|" || v == "|-" || v == "|+") {
                        const bool isFolded = v.startsWith('>');
                        QStringList blockLines;
                        int blockIndent = -1;
                        while (i + 1 < lines.size()) {
                            const QString nextLine = lines[i + 1];
                            if (nextLine.trimmed().isEmpty()) {
                                blockLines << QString();
                                ++i;
                                continue;
                            }
                            int indent = 0;
                            while (indent < nextLine.size() && (nextLine[indent] == ' ' || nextLine[indent] == '\t')) ++indent;
                            if (indent == 0) break;
                            if (blockIndent < 0) blockIndent = indent;
                            if (indent < blockIndent) break;
                            blockLines << nextLine.mid(qMin(indent, blockIndent)).trimmed();
                            ++i;
                        }
                        while (!blockLines.isEmpty() && blockLines.last().isEmpty()) blockLines.removeLast();
                        s.description = isFolded ? blockLines.join(' ').simplified() : blockLines.join('\n').trimmed();
                    } else {
                        if ((v.startsWith('"') && v.endsWith('"')) || (v.startsWith('\'') && v.endsWith('\''))) {
                            if (v.size() >= 2) v = v.mid(1, v.size() - 2);
                        }
                        if (!v.isEmpty()) s.description = v;
                    }
                }
            }
        }
    }
    if (s.description.isEmpty()) s.description = QDir::toNativeSeparators(s.filePath);

    // Read optional install origin metadata written by ExtensionInstaller
    const QString originPath = QDir(fi.absolutePath()).filePath(".agentflow_origin.json");
    QFile of(originPath);
    if (of.open(QIODevice::ReadOnly)) {
        const QJsonObject oo = QJsonDocument::fromJson(of.readAll()).object();
        s.sourceUrl = oo.value("sourceUrl").toString().trimmed();
        s.installDir = QDir::cleanPath(fi.absolutePath());
        if (sourceLabel == "内置" || sourceLabel == "已安装") s.source = "已安装";
    }
    return s;
}

bool ExtensionInstaller::normalizeGitHubRepo(const QString& rawInput,
                                             QString& ownerOut,
                                             QString& repoOut,
                                             QString& branchOut,
                                             QString& cloneUrlOut) {
    ownerOut.clear();
    repoOut.clear();
    branchOut.clear();
    cloneUrlOut.clear();

    QString s = rawInput.trimmed();
    if (s.isEmpty()) return false;

    // Shorthand: owner/repo or owner/repo@branch
    static const QRegularExpression reShort(R"(^([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+?)(?:\.git)?(?:@([A-Za-z0-9_./-]+))?$)");
    if (const auto ms = reShort.match(s); ms.hasMatch()) {
        ownerOut = ms.captured(1);
        repoOut = ms.captured(2);
        branchOut = ms.captured(3);
        cloneUrlOut = QString("https://github.com/%1/%2.git").arg(ownerOut, repoOut);
        return true;
    }

    if (s.startsWith("github.com/", Qt::CaseInsensitive)) s = "https://" + s;

    // Standard GitHub URL: https://github.com/owner/repo[/tree/branch/...]
    static const QRegularExpression reGh(
        R"(^https?://(?:www\.)?github\.com/([A-Za-z0-9_.-]+)/([A-Za-z0-9_.-]+?)(?:\.git)?(?:/(?:tree|blob)/([^/?#]+)(?:/.*)?)?(?:[?#].*)?/?$)",
        QRegularExpression::CaseInsensitiveOption);
    if (const auto mg = reGh.match(s); mg.hasMatch()) {
        ownerOut = mg.captured(1);
        repoOut = mg.captured(2);
        branchOut = mg.captured(3);
        cloneUrlOut = QString("https://github.com/%1/%2.git").arg(ownerOut, repoOut);
        return true;
    }

    // Generic HTTPS / SSH git URL fallback
    if (s.startsWith("https://", Qt::CaseInsensitive) || s.startsWith("http://", Qt::CaseInsensitive) || s.startsWith("git@", Qt::CaseInsensitive)) {
        cloneUrlOut = s;
        QString clean = s;
        clean.remove(QRegularExpression(R"(\.git$)", QRegularExpression::CaseInsensitiveOption));
        const QStringList parts = clean.split('/', Qt::SkipEmptyParts);
        if (parts.size() >= 2) {
            repoOut = parts.last();
            ownerOut = parts.at(parts.size() - 2);
            if (ownerOut.contains(':')) ownerOut = ownerOut.section(':', -1);
            return true;
        }
    }
    return false;
}

ExtensionInspectionResult ExtensionInstaller::parseMcpJsonText(const QString& jsonText,
                                                               const QString& baseDir,
                                                               const QString& sourceUrl) {
    ExtensionInspectionResult res;
    res.sourceLabel = sourceUrl.isEmpty() ? QString("JSON 配置") : sourceUrl;
    res.localDir = baseDir;

    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        res.error = QString("JSON 解析失败：%1").arg(pe.errorString());
        return res;
    }
    const QJsonObject root = doc.object();

    auto parseServerMap = [&](const QJsonObject& mapObj) {
        for (auto it = mapObj.begin(); it != mapObj.end(); ++it) {
            if (!it.value().isObject()) continue;
            auto cfg = parseSingleMcpServerObj(it.key(), it.value().toObject(), baseDir, sourceUrl);
            if (!cfg.commandOrUrl.isEmpty()) {
                res.mcpServers.push_back(std::move(cfg));
            }
        }
    };

    if (root.value("mcpServers").isObject()) {
        parseServerMap(root.value("mcpServers").toObject());
    } else if (root.value("servers").isObject()) {
        parseServerMap(root.value("servers").toObject());
    } else if (root.value("packages").isArray() || root.value("remotes").isArray()) {
        auto parsed = parseOfficialServerJson(root, baseDir, sourceUrl);
        for (auto& c : parsed) res.mcpServers.push_back(std::move(c));
    } else if (root.contains("command") || root.contains("url") || root.contains("commandOrUrl")) {
        auto cfg = parseSingleMcpServerObj(root.value("name").toString("mcp-server"), root, baseDir, sourceUrl);
        if (!cfg.commandOrUrl.isEmpty()) res.mcpServers.push_back(std::move(cfg));
    } else {
        // Bare map like { "rea": { "command": "npx", "args": [...] } }
        bool anyServer = false;
        for (auto it = root.begin(); it != root.end(); ++it) {
            if (it.value().isObject()) {
                const QJsonObject o = it.value().toObject();
                if (o.contains("command") || o.contains("url") || o.contains("serverUrl")) {
                    anyServer = true;
                    break;
                }
            }
        }
        if (anyServer) parseServerMap(root);
    }

    for (const auto& m : res.mcpServers) {
        if (m.transport == "stdio" && !isRuntimeCommandAvailable(m.commandOrUrl)) {
            res.warnings << QString("未在系统 PATH 中检测到运行时「%1」（MCP: %2），连接前请先安装对应环境。")
                                .arg(m.commandOrUrl, m.name);
        }
    }

    res.ok = !res.mcpServers.empty();
    if (!res.ok) {
        res.error = "未在 JSON 中找到有效的 mcpServers / servers / server.json 定义。";
    }
    return res;
}

ExtensionInspectionResult ExtensionInstaller::inspectLocalDirectory(const QString& dirPath,
                                                                    const QString& sourceUrl) {
    ExtensionInspectionResult res;
    const QString cleanRoot = QDir::cleanPath(QFileInfo(dirPath).absoluteFilePath());
    res.localDir = cleanRoot;
    res.sourceLabel = sourceUrl.isEmpty() ? cleanRoot : sourceUrl;
    res.repoName = QFileInfo(cleanRoot).fileName();

    QDir root(cleanRoot);
    if (!root.exists()) {
        res.error = QString("目录不存在：%1").arg(cleanRoot);
        return res;
    }

    QSet<QString> seenMcpNames;
    auto addMcps = [&](const std::vector<McpServerConfig>& list) {
        for (const auto& c : list) {
            const QString key = c.name.trimmed().toLower();
            if (key.isEmpty() || c.commandOrUrl.trimmed().isEmpty() || seenMcpNames.contains(key)) continue;
            seenMcpNames.insert(key);
            res.mcpServers.push_back(c);
        }
    };

    auto tryParseMcpFile = [&](const QString& filePath, const QString& pluginRootDir) {
        QFile f(filePath);
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) return;
        const QByteArray raw = f.readAll();
        const auto parsed = parseMcpJsonText(QString::fromUtf8(raw), pluginRootDir, sourceUrl);
        if (!parsed.mcpServers.empty()) {
            addMcps(parsed.mcpServers);
        }
    };

    auto tryParsePluginManifest = [&](const QString& manifestPath, const QString& pluginRootDir) {
        QFile f(manifestPath);
        if (!f.exists() || !f.open(QIODevice::ReadOnly)) return;
        const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        if (obj.isEmpty()) return;
        if (obj.value("mcpServers").isObject()) {
            QJsonObject wrap{{"mcpServers", obj.value("mcpServers").toObject()}};
            const auto parsed = parseMcpJsonText(QString::fromUtf8(QJsonDocument(wrap).toJson()), pluginRootDir, sourceUrl);
            addMcps(parsed.mcpServers);
        } else if (obj.value("mcpServers").isString()) {
            const QString rel = obj.value("mcpServers").toString().trimmed();
            if (!rel.isEmpty()) {
                tryParseMcpFile(QDir(pluginRootDir).filePath(rel), pluginRootDir);
            }
        }
    };

    // 1. Standard MCP manifest files (highest priority)
    for (const QString& rel : QStringList{"mcp.json", ".mcp.json", ".vscode/mcp.json", "mcp_config.json"}) {
        tryParseMcpFile(root.filePath(rel), cleanRoot);
    }

    // 2. Claude / Codex / Cursor / generic plugin manifests
    for (const QString& rel : QStringList{
             ".claude-plugin/plugin.json", ".codex-plugin/plugin.json",
             ".cursor-plugin/plugin.json", "plugin.json"}) {
        tryParsePluginManifest(root.filePath(rel), cleanRoot);
    }

    // 3. Nested plugin bundles (.agents/plugins/*, plugins/*)
    for (const QString& plugRootRel : QStringList{".agents/plugins", "plugins"}) {
        QDir pd(root.filePath(plugRootRel));
        if (!pd.exists()) continue;
        for (const QFileInfo& sub : pd.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            const QString pDir = sub.absoluteFilePath();
            tryParseMcpFile(QDir(pDir).filePath("mcp_config.json"), pDir);
            tryParseMcpFile(QDir(pDir).filePath("mcp.json"), pDir);
            tryParseMcpFile(QDir(pDir).filePath(".mcp.json"), pDir);
            tryParsePluginManifest(QDir(pDir).filePath(".claude-plugin/plugin.json"), pDir);
            tryParsePluginManifest(QDir(pDir).filePath("plugin.json"), pDir);
        }
    }

    // 4. Official MCP Registry `server.json`
    tryParseMcpFile(root.filePath("server.json"), cleanRoot);

    // 5. Fallback heuristic for bare npm / python MCP repos lacking explicit mcp.json
    if (res.mcpServers.empty()) {
        QFile pkgF(root.filePath("package.json"));
        if (pkgF.exists() && pkgF.open(QIODevice::ReadOnly)) {
            const QByteArray raw = pkgF.readAll();
            const QJsonObject pkg = QJsonDocument::fromJson(raw).object();
            const bool looksMcp = raw.contains("@modelcontextprotocol") || raw.contains("fastmcp") ||
                                  pkg.value("name").toString().contains("mcp", Qt::CaseInsensitive);
            const QString pkgName = pkg.value("name").toString().trimmed();
            if (looksMcp && !pkgName.isEmpty()) {
                McpServerConfig cfg;
                cfg.id = generateId("mcp");
                cfg.name = McpClientManager::sanitizeIdentifier(pkgName.section('/', -1));
                if (cfg.name.isEmpty()) cfg.name = "mcp-node";
                cfg.transport = "stdio";
                cfg.commandOrUrl = "npx";
                cfg.argsList << "-y" << pkgName;
                cfg.args = joinArgsForDisplay(cfg.argsList);
                cfg.sourceUrl = sourceUrl;
                cfg.installDir = cleanRoot;
                addMcps({cfg});
            }
        }
    }

    // 6. Discover all SKILL.md files (root, skills/*, .agents/skills/*, .claude/skills/*, plugins/*/skills/*, etc.)
    QSet<QString> seenSkills;
    auto recordSkillFile = [&](const QString& smd) {
        if (!QFileInfo::exists(smd)) return;
        const QString canonical = QDir::cleanPath(QFileInfo(smd).absoluteFilePath()).toLower();
        if (seenSkills.contains(canonical)) return;
        seenSkills.insert(canonical);
        auto sk = parseSkillEntry(smd, "待安装");
        if (!sourceUrl.isEmpty()) sk.sourceUrl = sourceUrl;
        res.skills.push_back(std::move(sk));
    };

    auto scanSkillParentDir = [&](const QString& parentDir) {
        QDir d(parentDir);
        if (!d.exists()) return;
        recordSkillFile(d.filePath("SKILL.md"));
        for (const QFileInfo& sub : d.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
            recordSkillFile(QDir(sub.absoluteFilePath()).filePath("SKILL.md"));
        }
    };

    recordSkillFile(root.filePath("SKILL.md"));
    for (const QString& rel : QStringList{"skills", ".agents/skills", ".claude/skills", ".codex/skills", ".cursor/skills"}) {
        scanSkillParentDir(root.filePath(rel));
    }
    for (const QString& plugRootRel : QStringList{".agents/plugins", "plugins"}) {
        QDir pd(root.filePath(plugRootRel));
        if (!pd.exists()) continue;
        for (const QFileInfo& sub : pd.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
            scanSkillParentDir(QDir(sub.absoluteFilePath()).filePath("skills"));
        }
    }

    // Runtime hints for stdio MCP servers
    for (const auto& m : res.mcpServers) {
        if (m.transport == "stdio" && !isRuntimeCommandAvailable(m.commandOrUrl)) {
            res.warnings << QString("未在系统 PATH 中检测到运行时「%1」（MCP: %2），连接前请确认已安装。")
                                .arg(m.commandOrUrl, m.name);
        }
    }

    res.ok = (!res.mcpServers.empty() || !res.skills.empty());
    if (!res.ok) {
        res.error = "该目录/仓库中未检测到标准 MCP 配置（mcp.json / server.json / plugin.json）或 SKILL.md 技能文件。";
    }
    return res;
}

void ExtensionInstaller::fetchGitHubAndInspectAsync(Storage* storage,
                                                    const QString& dataDir,
                                                    const QString& repoInput,
                                                    QObject* contextObj,
                                                    std::function<void(ExtensionInspectionResult)> callback) {
    QString owner, repo, branch, cloneUrl;
    if (!normalizeGitHubRepo(repoInput, owner, repo, branch, cloneUrl)) {
        ExtensionInspectionResult err;
        err.error = QString("无法识别仓库地址：%1\n请输入 GitHub URL（如 https://github.com/morluto/rea）或 owner/repo。").arg(repoInput);
        callback(std::move(err));
        return;
    }

    const QString extRoot = QDir(dataDir).filePath("extensions");
    QDir().mkpath(extRoot);
    const QString slug = slugifyDirName(owner + "-" + repo, "repo");
    const QString targetDir = QDir(extRoot).filePath(slug);
    const QString displayUrl = (!owner.isEmpty() && !repo.isEmpty() && cloneUrl.contains("github.com", Qt::CaseInsensitive))
                                   ? QString("https://github.com/%1/%2").arg(owner, repo)
                                   : cloneUrl;

    QPointer<QObject> guard(contextObj);

    const QString gitExe = QStandardPaths::findExecutable("git");
    if (!gitExe.isEmpty()) {
        auto* proc = new QProcess(contextObj);
        QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
        env.insert("GIT_TERMINAL_PROMPT", "0");
        if (storage) {
            const QString proxy = storage->getSetting("web_proxy_url", "").trimmed();
            if (!proxy.isEmpty() && proxy.compare("system", Qt::CaseInsensitive) != 0 &&
                proxy.compare("direct", Qt::CaseInsensitive) != 0 &&
                proxy.compare("none", Qt::CaseInsensitive) != 0) {
                env.insert("HTTPS_PROXY", proxy);
                env.insert("HTTP_PROXY", proxy);
            }
        }
        proc->setProcessEnvironment(env);

        QStringList args;
        const bool alreadyCloned = QDir(QDir(targetDir).filePath(".git")).exists();
        if (alreadyCloned) {
            proc->setWorkingDirectory(targetDir);
            args << "pull" << "--ff-only";
        } else {
            if (QDir(targetDir).exists()) QDir(targetDir).removeRecursively();
            args << "clone" << "--depth" << "1";
            if (!branch.isEmpty()) args << "--branch" << branch;
            args << cloneUrl << targetDir;
        }

        auto doneFlag = std::make_shared<bool>(false);
        auto* timer = new QTimer(proc);
        timer->setSingleShot(true);
        QObject::connect(timer, &QTimer::timeout, proc, [proc, doneFlag, guard, callback]() {
            if (*doneFlag) return;
            *doneFlag = true;
            proc->kill();
            proc->deleteLater();
            if (guard) {
                ExtensionInspectionResult err;
                err.error = "拉取 GitHub 仓库超时（90s），请检查网络连接或在「工具库 → 搜索与代理配置」中配置代理。";
                callback(std::move(err));
            }
        });
        timer->start(90000);

        QObject::connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), proc,
                         [proc, timer, doneFlag, guard, callback, targetDir, displayUrl, owner, repo](int code, QProcess::ExitStatus) {
                             timer->stop();
                             if (*doneFlag) { proc->deleteLater(); return; }
                             *doneFlag = true;
                             const QString errOut = QString::fromUtf8(proc->readAllStandardError()).trimmed();
                             proc->deleteLater();
                             if (!guard) return;
                             if (code != 0 && !QDir(targetDir).exists()) {
                                 ExtensionInspectionResult err;
                                 err.error = QString("git 拉取失败（exit=%1）：%2").arg(code).arg(errOut.right(400));
                                 callback(std::move(err));
                                 return;
                             }
                             auto res = inspectLocalDirectory(targetDir, displayUrl);
                             if (!owner.isEmpty() && !repo.isEmpty()) res.repoName = owner + "/" + repo;
                             callback(std::move(res));
                         });
        proc->start(gitExe, args);
        return;
    }

    // Fallback without git: download GitHub codeload ZIP archive and extract via PowerShell Expand-Archive
    if (owner.isEmpty() || repo.isEmpty()) {
        ExtensionInspectionResult err;
        err.error = "未检测到 git 且该 URL 非标准 GitHub 仓库，无法自动拉取。";
        callback(std::move(err));
        return;
    }

    const QString ref = branch.isEmpty() ? QString("HEAD") : ("refs/heads/" + branch);
    const QUrl zipUrl(QString("https://codeload.github.com/%1/%2/zip/%3").arg(owner, repo, ref));
    auto* nam = new QNetworkAccessManager(contextObj);
    QNetworkRequest req(zipUrl);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    QNetworkReply* reply = nam->get(req);

    QObject::connect(reply, &QNetworkReply::finished, contextObj,
                     [reply, nam, guard, callback, extRoot, slug, targetDir, displayUrl, owner, repo]() {
                         const QByteArray zipBytes = reply->readAll();
                         const bool netOk = (reply->error() == QNetworkReply::NoError && !zipBytes.isEmpty());
                         const QString errStr = reply->errorString();
                         reply->deleteLater();
                         nam->deleteLater();
                         if (!guard) return;
                         if (!netOk) {
                             ExtensionInspectionResult err;
                             err.error = QString("下载 GitHub 压缩包失败：%1").arg(errStr);
                             callback(std::move(err));
                             return;
                         }

                         const QString zipPath = QDir(extRoot).filePath(slug + ".zip");
                         const QString unpackTmp = QDir(extRoot).filePath(slug + "_unpack");
                         QDir(unpackTmp).removeRecursively();
                         QFile zf(zipPath);
                         if (!zf.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                             ExtensionInspectionResult err;
                             err.error = "无法写入临时压缩包文件。";
                             callback(std::move(err));
                             return;
                         }
                         zf.write(zipBytes);
                         zf.close();

                         QProcess unzip;
                         unzip.start("powershell.exe", {
                             "-NoProfile", "-ExecutionPolicy", "Bypass", "-Command",
                             QString("Expand-Archive -LiteralPath '%1' -DestinationPath '%2' -Force")
                                 .arg(QString(zipPath).replace('\'', "''"),
                                      QString(unpackTmp).replace('\'', "''"))
                         });
                         unzip.waitForFinished(45000);
                         QFile::remove(zipPath);

                         QDir ud(unpackTmp);
                         const auto entries = ud.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot);
                         if (entries.isEmpty()) {
                             ExtensionInspectionResult err;
                             err.error = "解压 GitHub 压缩包失败。";
                             callback(std::move(err));
                             return;
                         }
                         QDir(targetDir).removeRecursively();
                         if (!QDir().rename(entries.first().absoluteFilePath(), targetDir)) {
                             copyDirectoryRecursive(entries.first().absoluteFilePath(), targetDir);
                         }
                         QDir(unpackTmp).removeRecursively();

                         auto res = inspectLocalDirectory(targetDir, displayUrl);
                         res.repoName = owner + "/" + repo;
                         callback(std::move(res));
                     });
}

ExtensionInstallSummary ExtensionInstaller::installSelected(Storage* storage,
                                                            const QString& dataDir,
                                                            const std::vector<McpServerConfig>& selectedMcps,
                                                            const std::vector<SkillEntry>& selectedSkills,
                                                            const QString& sourceUrl) {
    ExtensionInstallSummary sum;

    // 1. Upsert MCP servers into SQLite (dedup by server name, preserving id on update)
    if (storage && !selectedMcps.empty()) {
        auto existing = McpClientManager::loadServers(storage);
        for (const auto& incoming : selectedMcps) {
            if (incoming.name.trimmed().isEmpty() || incoming.commandOrUrl.trimmed().isEmpty()) continue;
            McpServerConfig cfg = incoming;
            if (cfg.sourceUrl.isEmpty()) cfg.sourceUrl = sourceUrl;
            if (cfg.args.isEmpty() && !cfg.argsList.isEmpty()) cfg.args = joinArgsForDisplay(cfg.argsList);
            if (cfg.argsList.isEmpty() && !cfg.args.isEmpty()) cfg.argsList = McpClientManager::splitShellArgs(cfg.args);

            bool updated = false;
            for (auto& ex : existing) {
                if (ex.name.compare(cfg.name, Qt::CaseInsensitive) == 0) {
                    cfg.id = ex.id;
                    ex = cfg;
                    updated = true;
                    break;
                }
            }
            if (!updated) {
                if (cfg.id.isEmpty()) cfg.id = generateId("mcp");
                existing.push_back(cfg);
            }
            ++sum.installedMcpCount;
            sum.installedMcpIds << cfg.id;
            sum.installedMcpNames << cfg.name;
        }
        McpClientManager::saveServers(storage, existing);
    }

    // 2. Copy selected Skill directories (including references/, scripts/, assets/) into <dataDir>/skills/<slug>/
    if (!dataDir.trimmed().isEmpty() && !selectedSkills.empty()) {
        const QString skillsRoot = QDir(dataDir).filePath("skills");
        QDir().mkpath(skillsRoot);
        for (const auto& sk : selectedSkills) {
            const QFileInfo fi(sk.filePath);
            if (!fi.exists()) continue;
            const QString slug = slugifyDirName(sk.name, fi.dir().dirName());
            const QString dstDir = QDir(skillsRoot).filePath(slug);
            const QString srcDir = fi.absolutePath();
            const bool sameDir = (QDir::cleanPath(srcDir).compare(QDir::cleanPath(dstDir), Qt::CaseInsensitive) == 0);
            if (!sameDir) {
                if (QDir(dstDir).exists()) QDir(dstDir).removeRecursively();
                // Avoid copying entire giant git repo root if SKILL.md sat directly at repo root with huge src/
                const bool isRepoRootWithPkg = QFileInfo::exists(QDir(srcDir).filePath(".git")) ||
                                               QFileInfo::exists(QDir(srcDir).filePath("package.json"));
                if (isRepoRootWithPkg) {
                    QDir().mkpath(dstDir);
                    QFile::copy(fi.absoluteFilePath(), QDir(dstDir).filePath("SKILL.md"));
                    for (const QString& sub : QStringList{"references", "scripts", "assets", "docs"}) {
                        const QString sp = QDir(srcDir).filePath(sub);
                        if (QDir(sp).exists()) copyDirectoryRecursive(sp, QDir(dstDir).filePath(sub));
                    }
                } else {
                    copyDirectoryRecursive(srcDir, dstDir);
                }
            }
            // Write origin metadata marker so ToolLibrary can display provenance & allow clean 1-click uninstall
            QJsonObject origin{
                {"name", sk.name},
                {"sourceUrl", sk.sourceUrl.isEmpty() ? sourceUrl : sk.sourceUrl},
                {"installedAt", utcNowIso()}
            };
            QFile of(QDir(dstDir).filePath(".agentflow_origin.json"));
            if (of.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
                of.write(QJsonDocument(origin).toJson(QJsonDocument::Indented));
                of.close();
            }
            ++sum.installedSkillCount;
            sum.installedSkillNames << sk.name;
        }
    }

    sum.ok = (sum.installedMcpCount > 0 || sum.installedSkillCount > 0);
    if (!sum.ok) {
        sum.error = "未选择任何可安装的 MCP 或 Skill 项目。";
    }
    return sum;
}

bool ExtensionInstaller::installSingleSkillFile(const QString& dataDir,
                                                const QString& skillMdPath,
                                                QString* installedPathOut,
                                                QString* errorOut) {
    if (dataDir.trimmed().isEmpty() || !QFileInfo::exists(skillMdPath)) {
        if (errorOut) *errorOut = "SKILL.md 文件不存在";
        return false;
    }
    const auto sk = parseSkillEntry(skillMdPath, "导入");
    const auto sum = installSelected(nullptr, dataDir, {}, {sk}, QDir::cleanPath(skillMdPath));
    if (!sum.ok) {
        if (errorOut) *errorOut = sum.error;
        return false;
    }
    if (installedPathOut) {
        const QString slug = slugifyDirName(sk.name, QFileInfo(skillMdPath).dir().dirName());
        *installedPathOut = QDir::cleanPath(QDir(QDir(dataDir).filePath("skills")).filePath(slug + "/SKILL.md"));
    }
    return true;
}

bool ExtensionInstaller::uninstallSkill(const QString& dataDir,
                                        const QString& skillFilePath,
                                        QString* errorOut) {
    if (dataDir.trimmed().isEmpty() || skillFilePath.trimmed().isEmpty()) {
        if (errorOut) *errorOut = "无效的 Skill 路径";
        return false;
    }
    const QString skillsRoot = QDir(dataDir).filePath("skills");
    const QString targetDir = QFileInfo(skillFilePath).absolutePath();
    const QString trashDir = QDir(dataDir).filePath(".trash");
    return SecurityUtils::safeRemoveDirectoryInside(targetDir, skillsRoot, trashDir, errorOut);
}

} // namespace af
