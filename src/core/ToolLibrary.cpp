#include "core/ToolLibrary.h"
#include "core/CodexTools.h"
#include "core/McpClient.h"
#include "core/PluginManager.h"
#include "ui/Dialogs.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <algorithm>

namespace af {

namespace {

static const char* kPoliciesKey = "tool_library_policies_json";
static const char* kUsageKey = "tool_library_usage_json";
static const char* kLegacyDisabledKey = "default_agent_disabled_tools";

// Normalize query terms for robust bilingual (Chinese + English) matching
QStringList splitQueryTerms(const QString& raw) {
    QString s = raw.trimmed().toLower();
    if (s.isEmpty()) return {};
    static const QRegularExpression sep(R"([\s,，、;/|]+)");
    QStringList parts = s.split(sep, Qt::SkipEmptyParts);
    // Also expand common Chinese intent bigrams/trigrams if user/agent passes a continuous Chinese phrase
    if (parts.size() == 1 && parts[0].size() >= 4) {
        const QString p = parts[0];
        static const QStringList kZhKeywords = {
            "文件", "读取", "目录", "搜索", "检索", "补丁", "修改", "写入", "代码",
            "命令", "终端", "构建", "测试", "网页", "联网", "抓取", "浏览器", "截图",
            "识图", "图片", "桌面", "点击", "窗口", "计划", "折叠", "展开", "记忆",
            "经验", "子智能体", "技能", "连接", "自定义", "接口", "脚本", "创建",
            "编辑", "查看", "配置", "下载", "驱动"
        };
        for (const QString& kw : kZhKeywords) {
            if (p.contains(kw) && !parts.contains(kw)) parts << kw;
        }
    }
    return parts;
}

int scoreManagedItem(const ManagedToolItem& item, const QStringList& terms) {
    if (terms.isEmpty()) return 10;
    const QString nameLow = item.name.toLower();
    const QString titleLow = item.titleZh.toLower();
    const QString descLow = item.description.toLower();
    const QString catLow = item.category.toLower();
    const QString catZhLow = ToolLibrary::categoryLabelZh(item.category).toLower();
    const QString tagsJoined = item.tags.join(' ').toLower();

    int score = 0;
    for (const QString& term : terms) {
        if (term.isEmpty()) continue;
        if (nameLow == term) {
            score += 120;
        } else if (nameLow.contains(term)) {
            score += 65;
        } else if (titleLow.contains(term)) {
            score += 55;
        } else if (tagsJoined.contains(term)) {
            score += 42;
        } else if (catLow == term || catZhLow.contains(term)) {
            score += 36;
        } else if (descLow.contains(term)) {
            score += 24;
        }
    }
    return score;
}

} // namespace

QString ToolLibrary::categoryLabelZh(const QString& category) {
    if (category == "workspace") return "文件与代码";
    if (category == "system") return "终端与桌面";
    if (category == "web") return "联网与浏览";
    if (category == "context") return "上下文与规划";
    if (category == "custom") return "自定义工具";
    if (category == "mcp") return "MCP 连接器";
    if (category == "skill") return "Skill 技能";
    return "其他工具";
}

QString ToolLibrary::safetyLabelZh(const QString& safetyLevel) {
    if (safetyLevel == "high_risk") return "高危审批";
    if (safetyLevel == "workspace_write") return "工作区写入";
    return "只读安全";
}

QString ToolLibrary::approvalLabelZh(const QString& approvalOverride) {
    if (approvalOverride == "auto") return "强制放行";
    if (approvalOverride == "ask") return "每次审批";
    if (approvalOverride == "deny") return "禁止调用";
    return "跟随全局";
}

QString ToolLibrary::builtInCategory(const QString& toolName) {
    if (toolName == "read_file" || toolName == "list_dir" || toolName == "grep_files" ||
        toolName == "apply_patch" || toolName == "write_file") {
        return "workspace";
    }
    if (toolName == "shell_command" || toolName == "computer_use") {
        return "system";
    }
    if (toolName == "web_search" || toolName == "web_fetch" || toolName == "browser_inspect" || toolName == "view_image") {
        return "web";
    }
    return "context";
}

QString ToolLibrary::builtInSafetyLevel(const QString& toolName) {
    if (toolName == "shell_command") return "high_risk";
    if (toolName == "apply_patch" || toolName == "write_file" || toolName == "computer_use") return "workspace_write";
    return "readonly";
}

QStringList ToolLibrary::builtInSearchTags(const QString& toolName) {
    static const QHash<QString, QStringList> kTags = {
        {"read_file",           {"file", "read", "code", "view", "source", "cat", "config", "log", "读文件", "查看代码", "读取", "查看", "日志", "配置"}},
        {"list_dir",            {"dir", "ls", "tree", "folder", "files", "explore", "目录", "文件夹", "浏览", "列出"}},
        {"grep_files",          {"grep", "search", "find", "regex", "rg", "code", "全文检索", "搜代码", "查找", "检索"}},
        {"apply_patch",         {"patch", "diff", "edit", "modify", "refactor", "改代码", "补丁", "编辑文件", "修改"}},
        {"write_file",          {"write", "create", "save", "new file", "overwrite", "script", "ps1", "py", "cs", "新建文件", "写入", "写代码", "脚本", "创建"}},
        {"shell_command",       {"shell", "powershell", "cmd", "terminal", "exec", "run", "build", "test", "git", "终端", "命令", "编译", "运行", "测试"}},
        {"computer_use",        {"desktop", "gui", "window", "mouse", "keyboard", "click", "type", "screenshot", "screen", "桌面", "窗口", "键鼠", "点击", "截图"}},
        {"web_search",          {"web", "internet", "search", "google", "ddg", "docs", "news", "online", "联网", "搜索", "查资料", "全网"}},
        {"web_fetch",           {"http", "https", "url", "fetch", "scrape", "webpage", "download", "网页", "抓取", "读取链接"}},
        {"browser_inspect",     {"browser", "chrome", "cdp", "dom", "canvas", "console", "render", "playtest", "screenshot", "ui", "浏览器", "页面测试", "控制台", "截图", "渲染"}},
        {"view_image",          {"image", "png", "jpg", "vision", "picture", "photo", "看图", "识图", "图片", "多模态"}},
        {"update_plan",         {"plan", "todo", "steps", "checklist", "progress", "计划", "步骤", "清单"}},
        {"unfold_turn",         {"unfold", "expand", "history", "recall", "turn", "sqlite", "展开", "恢复上下文", "历史"}},
        {"spawn_subagent",      {"subagent", "delegate", "isolate", "parallel", "research", "子智能体", "分治", "委托"}},
        {"save_project_memory", {"memory", "remember", "pitfall", "convention", "knowledge", "记忆", "经验", "沉淀"}},
    };
    return kTags.value(toolName);
}

bool ToolLibrary::isBuiltInToolName(const QString& toolName) {
    if (toolName == "search_tools" || toolName == "ask_user") return true;
    for (const auto& d : CodexToolRunner::catalog()) {
        if (d.name == toolName) return true;
    }
    return false;
}

bool ToolLibrary::isSubagentRestricted(const QString& toolName, const QString& safetyLevel) {
    if (safetyLevel == "workspace_write" || safetyLevel == "high_risk") return true;
    static const QSet<QString> kBlocked = {
        "write_file", "apply_patch", "shell_command", "update_plan",
        "spawn_subagent", "save_project_memory", "unfold_turn", "computer_use"
    };
    return kBlocked.contains(toolName);
}

ToolSpecDef ToolLibrary::buildSearchToolsSpec() {
    ToolSpecDef spec;
    spec.name = "search_tools";
    spec.description =
        "Queries the standalone Tool Library (built-in coding, shell, web, browser, desktop, context tools, user custom tools, MCP connectors, and local Skills). "
        "Tools are NOT pre-mounted per agent; call this tool with keywords or a category to discover and immediately activate the exact tools you need for this turn.";
    spec.parametersSchema = QJsonObject{
        {"type", "object"},
        {"properties", QJsonObject{
            {"query", QJsonObject{
                {"type", "string"},
                {"description", "Keywords describing the needed capability in Chinese or English (e.g. 'read file list grep', 'patch edit write', 'shell build test', 'web search fetch', 'browser screenshot', 'desktop', 'memory', or a custom tool name/tag)."}
            }},
            {"category", QJsonObject{
                {"type", "string"},
                {"enum", QJsonArray{"all", "workspace", "system", "web", "context", "custom", "mcp", "skill"}},
                {"description", "Optional category filter (default 'all')."}
            }},
            {"list_all", QJsonObject{
                {"type", "boolean"},
                {"description", "If true, return a concise categorized index of all enabled tools in the library without activating all schemas."}
            }}
        }},
        {"additionalProperties", false}
    };
    return spec;
}

ToolSpecDef ToolLibrary::buildAskUserSpec() {
    ToolSpecDef spec;
    spec.name = "ask_user";
    spec.description =
        "Suspends execution immediately and prompts the user for input, confirmation, or a physical/manual action "
        "(e.g. clicking a prompt on a connected hardware device, logging in, supplying credentials, or deciding next steps). "
        "CRITICAL: Call `ask_user` cleanly by itself — NEVER emit speculative shell/other tool calls in the same turn while waiting for the user!";
    spec.parametersSchema = QJsonObject{
        {"type", "object"},
        {"properties", QJsonObject{
            {"question", QJsonObject{
                {"type", "string"},
                {"description", "Clear, direct question or concrete physical action instruction for the user."}
            }},
            {"options", QJsonObject{
                {"type", "array"},
                {"items", QJsonObject{{"type", "string"}}},
                {"description", "Optional 2-4 short clickable quick-reply options for the user."}
            }},
            {"reason", QJsonObject{
                {"type", "string"},
                {"description", "Optional brief explanation of what happened so far and why user input is required."}
            }}
        }},
        {"required", QJsonArray{"question"}},
        {"additionalProperties", false}
    };
    return spec;
}

QHash<QString, ToolPolicyRecord> ToolLibrary::loadBuiltInPolicies(Storage* storage) {
    QHash<QString, ToolPolicyRecord> map;
    if (!storage) return map;

    // 1. Backward-compatible import of legacy disabled list
    const QString disRaw = storage->getSetting(kLegacyDisabledKey, "");
    for (const QString& s : disRaw.split(',', Qt::SkipEmptyParts)) {
        const QString name = s.trimmed();
        if (!name.isEmpty()) {
            ToolPolicyRecord p;
            p.enabled = false;
            map.insert(name, p);
        }
    }

    // 2. Authoritative JSON policies (overrides legacy)
    const QString raw = storage->getSetting(kPoliciesKey, "");
    if (!raw.trimmed().isEmpty()) {
        const QJsonObject root = QJsonDocument::fromJson(raw.toUtf8()).object();
        for (auto it = root.begin(); it != root.end(); ++it) {
            if (!it.value().isObject()) continue;
            const QJsonObject o = it.value().toObject();
            ToolPolicyRecord p;
            p.enabled = o.value("enabled").toBool(true);
            p.alwaysLoaded = o.value("always_loaded").toBool(false);
            p.approvalOverride = o.value("approval_override").toString("inherit");
            if (p.approvalOverride != "auto" && p.approvalOverride != "ask" && p.approvalOverride != "deny") {
                p.approvalOverride = "inherit";
            }
            map.insert(it.key(), p);
        }
    }
    return map;
}

void ToolLibrary::saveBuiltInPolicies(Storage* storage, const QHash<QString, ToolPolicyRecord>& policies) {
    if (!storage) return;
    QJsonObject root;
    QStringList disabledLegacy;
    for (auto it = policies.begin(); it != policies.end(); ++it) {
        const auto& p = it.value();
        root.insert(it.key(), QJsonObject{
            {"enabled", p.enabled},
            {"always_loaded", p.alwaysLoaded},
            {"approval_override", p.approvalOverride}
        });
        if (!p.enabled) disabledLegacy << it.key();
    }
    disabledLegacy.sort();
    storage->setSetting(kPoliciesKey, QString::fromUtf8(QJsonDocument(root).toJson(QJsonDocument::Compact)));
    storage->setSetting(kLegacyDisabledKey, disabledLegacy.join(','));
}

void ToolLibrary::setBuiltInPolicy(Storage* storage, const QString& toolName, const ToolPolicyRecord& policy) {
    if (!storage || toolName.trimmed().isEmpty()) return;
    auto all = loadBuiltInPolicies(storage);
    all.insert(toolName.trimmed(), policy);
    saveBuiltInPolicies(storage, all);
}

void ToolLibrary::setAllOnDemand(Storage* storage) {
    if (!storage) return;
    auto policies = loadBuiltInPolicies(storage);
    for (const auto& d : CodexToolRunner::catalog()) {
        auto p = policies.value(d.name);
        p.alwaysLoaded = false;
        policies.insert(d.name, p);
    }
    saveBuiltInPolicies(storage, policies);

    for (auto ct : storage->listCustomTools()) {
        if (ct.alwaysLoaded) {
            ct.alwaysLoaded = false;
            storage->saveCustomTool(ct);
        }
    }
}

QHash<QString, ToolUsageStat> ToolLibrary::loadUsageStats(Storage* storage) {
    QHash<QString, ToolUsageStat> out;
    if (!storage) return out;
    const QString raw = storage->getSetting(kUsageKey, "");
    if (raw.trimmed().isEmpty()) return out;
    const QJsonObject obj = QJsonDocument::fromJson(raw.toUtf8()).object();
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        if (!it.value().isObject()) continue;
        const QJsonObject o = it.value().toObject();
        ToolUsageStat st;
        st.callCount = o.value("count").toInt(0);
        st.lastUsedAt = o.value("last_used_at").toString();
        out.insert(it.key(), st);
    }
    return out;
}

void ToolLibrary::recordToolInvocation(Storage* storage, const QString& toolName) {
    if (!storage || toolName.trimmed().isEmpty() || toolName == "search_tools") return;
    auto stats = loadUsageStats(storage);
    auto st = stats.value(toolName);
    st.callCount += 1;
    st.lastUsedAt = utcNowIso();
    stats.insert(toolName, st);

    QJsonObject obj;
    for (auto it = stats.begin(); it != stats.end(); ++it) {
        obj.insert(it.key(), QJsonObject{
            {"count", it.value().callCount},
            {"last_used_at", it.value().lastUsedAt}
        });
    }
    storage->setSetting(kUsageKey, QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact)));
}

ToolSpecDef ToolLibrary::buildCustomToolSpec(const CustomToolRecord& rec) {
    ToolSpecDef spec;
    spec.name = rec.name;
    spec.description = rec.description.trimmed().isEmpty() ? rec.titleZh : rec.description.trimmed();
    const QJsonDocument doc = QJsonDocument::fromJson(rec.paramsSchemaJson.toUtf8());
    if (doc.isObject() && !doc.object().isEmpty()) {
        QJsonObject schema = doc.object();
        if (!schema.contains("type")) schema["type"] = "object";
        if (!schema.contains("properties")) schema["properties"] = QJsonObject{};
        spec.parametersSchema = schema;
    } else {
        spec.parametersSchema = QJsonObject{
            {"type", "object"},
            {"properties", QJsonObject{}},
            {"additionalProperties", true}
        };
    }
    return spec;
}

std::vector<ManagedToolItem> ToolLibrary::listAllItems(Storage* storage,
                                                       const QString& workspaceRoot,
                                                       const QString& dataDir) {
    std::vector<ManagedToolItem> out;
    const auto policies = loadBuiltInPolicies(storage);
    const auto usage = loadUsageStats(storage);

    // Build schema lookup map for all built-in tools
    const auto allBuiltInSpecs = CodexToolRunner::buildToolSpecs({});
    QHash<QString, ToolSpecDef> specByName;
    for (const auto& s : allBuiltInSpecs) specByName.insert(s.name, s);

    // 1. Built-in native C++20 tools
    for (const auto& desc : CodexToolRunner::catalog()) {
        ManagedToolItem item;
        item.id = desc.name;
        item.name = desc.name;
        item.titleZh = desc.titleZh;
        item.description = desc.briefZh;
        item.sourceKind = "builtin";
        item.category = builtInCategory(desc.name);
        item.tags = builtInSearchTags(desc.name);
        item.safetyLevel = builtInSafetyLevel(desc.name);
        const auto pol = policies.value(desc.name);
        item.enabled = pol.enabled;
        item.alwaysLoaded = pol.alwaysLoaded;
        item.approvalOverride = pol.approvalOverride;
        const auto u = usage.value(desc.name);
        item.callCount = u.callCount;
        item.lastUsedAt = u.lastUsedAt;
        item.detailPathOrTarget = "原生 C++20 内置实现";
        if (specByName.contains(desc.name)) {
            item.schema = specByName.value(desc.name);
        }
        out.push_back(std::move(item));
    }

    // 2. User custom tools persisted in SQLite
    if (storage) {
        for (const auto& ct : storage->listCustomTools()) {
            ManagedToolItem item;
            item.id = ct.id;
            item.name = ct.name;
            item.titleZh = ct.titleZh.isEmpty() ? ct.name : ct.titleZh;
            item.description = ct.description;
            item.sourceKind = (ct.kind == "http") ? "custom_http" : "custom_shell";
            item.category = ct.category.isEmpty() ? "custom" : ct.category;
            item.tags = ct.tags;
            item.tags << "custom" << "自定义" << ct.kind;
            item.safetyLevel = ct.safetyLevel;
            item.enabled = ct.enabled;
            item.alwaysLoaded = ct.alwaysLoaded;
            item.approvalOverride = ct.approvalOverride;
            const auto u = usage.value(ct.name);
            item.callCount = u.callCount;
            item.lastUsedAt = u.lastUsedAt;
            item.detailPathOrTarget = (ct.kind == "http")
                                          ? QString("%1 %2").arg(ct.httpMethod, ct.httpUrlTemplate)
                                          : ct.commandTemplate;
            item.schema = buildCustomToolSpec(ct);
            item.customRecord = ct;
            out.push_back(std::move(item));
        }

        // 3. Configured MCP connectors + their cached executable tools (100% zero-preload on-demand!)
        const auto mcpServers = McpClientManager::loadServers(storage);
        QHash<QString, McpServerConfig> mcpById;
        QHash<QString, bool> mcpEffectiveEnabled;
        for (const auto& m : mcpServers) {
            mcpById.insert(m.id, m);
            const bool effEnabled = McpClientManager::isServerEffectivelyEnabled(storage, m);
            mcpEffectiveEnabled.insert(m.id, effEnabled);
            ManagedToolItem item;
            item.id = m.id;
            item.name = m.name;
            item.titleZh = m.name;
            item.description = QString("%1 外部连接器 · %2").arg(m.transport.toUpper(), m.commandOrUrl);
            item.sourceKind = "mcp";
            item.category = "mcp";
            item.tags = {"mcp", "connector", "连接器", m.transport, m.name};
            item.safetyLevel = "workspace_write";
            item.enabled = effEnabled;
            item.alwaysLoaded = false;
            item.approvalOverride = m.approvalOverride;
            item.detailPathOrTarget = m.commandOrUrl + (m.args.isEmpty() ? QString() : (" " + m.args));
            out.push_back(std::move(item));
        }

        // 3b. Individual cached executable MCP tools discovered via tools/list
        for (const auto& mt : McpClientManager::loadCachedTools(storage)) {
            if (!mcpById.contains(mt.serverId)) continue;
            const auto& srv = mcpById.value(mt.serverId);
            ManagedToolItem item;
            item.id = mt.serverId + "::" + mt.toolName;
            item.name = mt.qualifiedName;
            item.titleZh = QString("%1 · %2").arg(srv.name, mt.toolName);
            item.description = mt.description.isEmpty()
                                   ? QString("MCP 工具 %1（来自 %2）").arg(mt.toolName, srv.name)
                                   : mt.description;
            item.sourceKind = "mcp_tool";
            item.category = "mcp";
            item.tags = {"mcp", srv.name, mt.toolName, mt.qualifiedName};
            for (const QString& part : mt.toolName.split('_', Qt::SkipEmptyParts)) {
                if (part.size() >= 2) item.tags << part;
            }
            item.safetyLevel = mt.safetyLevel;
            item.enabled = mcpEffectiveEnabled.value(mt.serverId, false);
            item.alwaysLoaded = false; // Zero-preload: even 234 REA tools cost 0 tokens until search_tools activates them!
            item.approvalOverride = srv.approvalOverride;
            const auto u = usage.value(mt.qualifiedName);
            item.callCount = u.callCount;
            item.lastUsedAt = u.lastUsedAt;
            item.detailPathOrTarget = QString("%1 (%2)").arg(srv.name, mt.toolName);

            ToolSpecDef spec;
            spec.name = mt.qualifiedName;
            spec.description = QString("[MCP:%1/%2] %3").arg(srv.name, mt.toolName, item.description);
            spec.parametersSchema = mt.inputSchema;
            if (!spec.parametersSchema.contains("type")) spec.parametersSchema.insert("type", "object");
            if (!spec.parametersSchema.contains("properties")) spec.parametersSchema.insert("properties", QJsonObject{});
            item.schema = std::move(spec);
            item.mcpTool = mt;
            out.push_back(std::move(item));
        }
    }

    // 4. Unified authoritative Skill discovery (respects PluginManager enable/disable & deduplication!)
    if (!workspaceRoot.isEmpty() || !dataDir.isEmpty() || storage != nullptr) {
        for (const auto& sk : PluginManager::discoverEffectiveSkills(storage, workspaceRoot, dataDir, true)) {
            ManagedToolItem item;
            item.id = sk.filePath;
            item.name = sk.name;
            item.titleZh = sk.pluginName.isEmpty() ? sk.name : QString("%1 · %2").arg(sk.pluginName, sk.name);
            item.description = sk.description.trimmed().isEmpty() ? sk.filePath : sk.description.trimmed();
            item.sourceKind = "skill";
            item.category = "skill";
            item.tags = {"skill", "技能", sk.source, sk.name};
            if (!sk.pluginSlug.isEmpty()) item.tags << sk.pluginSlug << sk.pluginName;
            item.safetyLevel = "readonly";
            item.enabled = sk.enabled;
            item.alwaysLoaded = false;
            item.detailPathOrTarget = sk.filePath;
            out.push_back(std::move(item));
        }
    }

    return out;
}

ToolLibrarySummary ToolLibrary::summarize(Storage* storage, const QString& workspaceRoot, const QString& dataDir) {
    ToolLibrarySummary s;
    const auto items = listAllItems(storage, workspaceRoot, dataDir);
    for (const auto& it : items) {
        if (it.sourceKind == "builtin") ++s.totalBuiltin;
        else if (it.sourceKind == "custom_shell" || it.sourceKind == "custom_http") ++s.totalCustom;
        else if (it.sourceKind == "mcp") ++s.totalMcp;
        else if (it.sourceKind == "mcp_tool") ++s.totalMcpTools;
        else if (it.sourceKind == "skill") ++s.totalSkills;

        if (it.schema.has_value() && it.enabled && it.approvalOverride != "deny") {
            ++s.enabledExecutable;
            if (it.alwaysLoaded) ++s.alwaysLoadedExecutable;
            else ++s.onDemandExecutable;
        }
    }
    return s;
}

std::vector<ToolSpecDef> ToolLibrary::buildInitialActiveSpecs(Storage* storage,
                                                              const QSet<QString>& extraDisabled,
                                                              bool subagentReadOnly) {
    std::vector<ToolSpecDef> specs;
    // Always expose ONLY the ultra-compact protocol primitives (all capability tools stay 100% decoupled & zero-preload!)
    specs.push_back(buildSearchToolsSpec());
    if (!subagentReadOnly) {
        specs.push_back(buildAskUserSpec());
    }

    const auto items = listAllItems(storage);
    for (const auto& it : items) {
        if (!it.schema.has_value()) continue;
        if (!it.enabled || it.approvalOverride == "deny") continue;
        if (extraDisabled.contains(it.name)) continue;
        if (subagentReadOnly && isSubagentRestricted(it.name, it.safetyLevel)) continue;
        if (it.alwaysLoaded) {
            specs.push_back(*it.schema);
        }
    }
    return specs;
}

QString ToolLibrary::buildDirectoryPrompt(Storage* storage,
                                          const QString& workspaceRoot,
                                          const QString& dataDir,
                                          const std::vector<ToolSpecDef>& initiallyLoaded,
                                          bool subagentReadOnly) {
    const auto items = listAllItems(storage, workspaceRoot, dataDir);
    QHash<QString, int> catCount;
    QStringList customNames;
    int enabledExec = 0;
    int onDemandCount = 0;
    int skillCount = 0;
    int mcpCount = 0;
    int mcpToolCount = 0;
    QHash<QString, int> mcpToolsPerServer;
    QStringList mcpServerLines;
    QStringList skillLines;

    for (const auto& it : items) {
        if (!it.enabled || it.approvalOverride == "deny") continue;
        if (it.sourceKind == "skill") {
            ++skillCount;
            if (skillLines.size() < 12) {
                skillLines << QString("  - Skill `%1`: %2 (guide: `%3`)")
                                  .arg(it.name, it.description.trimmed().left(68), it.detailPathOrTarget);
            }
            continue;
        }
        if (it.sourceKind == "mcp") { ++mcpCount; continue; }
        if (it.sourceKind == "mcp_tool") {
            ++mcpToolCount;
            if (it.mcpTool.has_value()) {
                mcpToolsPerServer[it.mcpTool->serverId] = mcpToolsPerServer.value(it.mcpTool->serverId, 0) + 1;
            }
            if (!subagentReadOnly || !isSubagentRestricted(it.name, it.safetyLevel)) {
                ++enabledExec;
                if (!it.alwaysLoaded) ++onDemandCount;
            }
            continue;
        }
        if (!it.schema.has_value()) continue;
        if (subagentReadOnly && isSubagentRestricted(it.name, it.safetyLevel)) continue;
        ++enabledExec;
        if (!it.alwaysLoaded) ++onDemandCount;
        catCount[it.category] = catCount.value(it.category, 0) + 1;
        if (it.sourceKind == "custom_shell" || it.sourceKind == "custom_http") {
            customNames << it.name;
        }
    }

    for (const auto& it : items) {
        if (it.sourceKind != "mcp" || !it.enabled || it.approvalOverride == "deny") continue;
        const int cnt = mcpToolsPerServer.value(it.id, 0);
        mcpServerLines << QString("  - MCP server `%1` (%2 tools on-demand — call `search_tools(category=\"mcp\", query=\"%1 ...\")` to activate)")
                              .arg(it.name).arg(cnt);
    }

    QStringList pinnedNames;
    for (const auto& s : initiallyLoaded) {
        if (s.name != "search_tools" && s.name != "ask_user") pinnedNames << s.name;
    }

    QStringList indexLines;
    for (const auto& it : items) {
        if (!it.enabled || it.approvalOverride == "deny") continue;
        if (!it.schema.has_value() || it.sourceKind == "mcp_tool") continue; // MCP tools stay summarized per server to keep prompt lean!
        if (subagentReadOnly && isSubagentRestricted(it.name, it.safetyLevel)) continue;
        QString brief = it.titleZh.trimmed();
        if (!it.description.trimmed().isEmpty()) {
            const QString shortDesc = it.description.trimmed().left(32);
            brief = brief.isEmpty() ? shortDesc : QString("%1（%2）").arg(brief, shortDesc);
        }
        indexLines << QString("  - `%1` [%2]: %3").arg(it.name, it.category, brief);
    }

    QString out = QString(
        "\n\n## Standalone Tool Library (Zero-Preload On-Demand Discovery)\n"
        "- Tools live in an independent global Tool Library (%1 executable tools enabled: %2 on-demand, %3 pinned; plus %4 local skills, %5 MCP servers / %6 MCP tools). "
        "Their full JSON schemas are NOT pre-mounted so context stays lean and decoupled — call `search_tools(query=..., category=...)` to activate any tool below on demand.\n"
        "- **MANDATORY TOOL-DISCOVERY HABIT**:\n"
        "  - Need to verify unfamiliar platform/vendor rules or docs? Activate `web_search` / `web_fetch` (`category=\"web\"`) FIRST instead of guessing!\n"
        "  - Multi-step task? Activate `update_plan` (`category=\"context\"`) to stay organized.\n"
        "  - Reading/editing files, listing directories, or searching code? Activate `read_file` / `write_file` / `apply_patch` / `list_dir` / `grep_files` (`category=\"workspace\"`) instead of writing bulky PowerShell via `shell_command`!\n"
        "  - Discovered a verified environment fact or pitfall? Activate `save_project_memory` (`category=\"context\"`).\n"
        "  - Need physical user action, missing prerequisite, or approval? Call `ask_user(question=..., options=...)` cleanly and WAIT — NEVER combine it with trailing shell calls.\n"
        "- **On-Demand Capability Index** (call `search_tools` to unlock schemas):\n%7\n")
        .arg(enabledExec)
        .arg(onDemandCount)
        .arg(pinnedNames.size())
        .arg(skillCount)
        .arg(mcpCount)
        .arg(mcpToolCount)
        .arg(indexLines.join('\n'));

    if (!customNames.isEmpty()) {
        out += QString("  - `custom` (%1): user-defined tools (%2)\n").arg(customNames.size()).arg(customNames.join(", "));
    }
    if (!mcpServerLines.isEmpty()) {
        out += "- **Installed MCP Servers (Zero-Preload — search via `search_tools(category=\"mcp\", query=...)`)**:\n"
               + mcpServerLines.join('\n') + "\n";
    }
    if (!skillLines.isEmpty()) {
        out += "- **Installed Skills (activate `read_file` to read full SKILL.md before executing specialized workflows)**:\n"
               + skillLines.join('\n') + "\n";
    }
    if (!pinnedNames.isEmpty()) {
        out += QString("- Already pinned & ready immediately: %1\n").arg(pinnedNames.join(", "));
    }
    return out;
}

std::optional<ManagedToolItem> ToolLibrary::resolveExecutableTool(Storage* storage,
                                                                  const QString& toolName,
                                                                  const QSet<QString>& extraDisabled,
                                                                  bool subagentReadOnly) {
    const auto items = listAllItems(storage);
    for (const auto& it : items) {
        if (it.name != toolName) continue;
        if (!it.schema.has_value()) return std::nullopt;
        if (!it.enabled || it.approvalOverride == "deny") return std::nullopt;
        if (extraDisabled.contains(it.name)) return std::nullopt;
        if (subagentReadOnly && isSubagentRestricted(it.name, it.safetyLevel)) return std::nullopt;
        return it;
    }
    return std::nullopt;
}

std::optional<McpCachedTool> ToolLibrary::resolveMcpTool(Storage* storage, const QString& qualifiedName) {
    if (!storage || !qualifiedName.startsWith("mcp__")) return std::nullopt;
    const auto servers = McpClientManager::loadServers(storage);
    QSet<QString> enabledIds;
    for (const auto& s : servers) {
        if (McpClientManager::isServerEffectivelyEnabled(storage, s) && s.approvalOverride != "deny") {
            enabledIds.insert(s.id);
        }
    }
    for (const auto& t : McpClientManager::loadCachedTools(storage)) {
        if (t.qualifiedName == qualifiedName && enabledIds.contains(t.serverId)) {
            return t;
        }
    }
    return std::nullopt;
}

ToolSearchResponse ToolLibrary::searchForAgent(Storage* storage,
                                               const QString& workspaceRoot,
                                               const QString& dataDir,
                                               const QString& query,
                                               const QString& categoryFilter,
                                               bool listAll,
                                               const QSet<QString>& extraDisabled,
                                               bool subagentReadOnly,
                                               int maxActivate) {
    ToolSearchResponse resp;
    const QString cat = categoryFilter.trimmed().toLower();
    const auto all = listAllItems(storage, workspaceRoot, dataDir);

    std::vector<ManagedToolItem> pool;
    for (const auto& it : all) {
        if (!it.enabled || it.approvalOverride == "deny") continue;
        if (extraDisabled.contains(it.name)) continue;
        if (subagentReadOnly && it.schema.has_value() && isSubagentRestricted(it.name, it.safetyLevel)) continue;
        if (!cat.isEmpty() && cat != "all" && it.category != cat) continue;
        pool.push_back(it);
    }

    const QStringList terms = splitQueryTerms(query);
    if (listAll && terms.isEmpty()) {
        // Concise categorized index (zero schema bloat)
        QStringList lines;
        lines << QString("Tool Library Index (%1 enabled entries). Call `search_tools(query=...)` or `search_tools(category=...)` to activate specific tools:").arg(pool.size());
        const QStringList order = {"workspace", "system", "web", "context", "custom", "mcp", "skill"};
        for (const auto& c : order) {
            QStringList catLines;
            int mcpShown = 0;
            int mcpOmitted = 0;
            for (const auto& it : pool) {
                if (it.category != c) continue;
                if (it.sourceKind == "mcp_tool") {
                    if (cat != "mcp") continue; // In full-library index, summarize by MCP server instead of dumping 200+ tools
                    if (mcpShown >= 40) { ++mcpOmitted; continue; }
                    ++mcpShown;
                }
                catLines << QString("  - %1 (%2) [%3]: %4")
                                .arg(it.name, it.titleZh, safetyLabelZh(it.safetyLevel), it.description.left(90));
                resp.matchedItems.push_back(it);
            }
            if (mcpOmitted > 0) {
                catLines << QString("  ... (+%1 more MCP tools; narrow with search_tools(category=\"mcp\", query=\"...\"))").arg(mcpOmitted);
            }
            if (!catLines.isEmpty()) {
                lines << QString("\n[%1 / %2]").arg(c, categoryLabelZh(c));
                lines << catLines;
            }
        }
        resp.formattedOutput = lines.join('\n');
        return resp;
    }

    struct Scored {
        int score;
        ManagedToolItem item;
    };
    std::vector<Scored> scored;
    for (const auto& it : pool) {
        const int sc = scoreManagedItem(it, terms);
        if (sc > 0) scored.push_back({sc, it});
    }
    std::stable_sort(scored.begin(), scored.end(), [](const Scored& a, const Scored& b) {
        if (a.score != b.score) return a.score > b.score;
        return a.item.callCount > b.item.callCount;
    });

    if (scored.empty()) {
        resp.formattedOutput = QString("No enabled tools in the Tool Library matched query=%1 (category=%2). "
                                       "Try broader English/Chinese keywords or call search_tools(list_all=true) to view the full index.")
                                   .arg(query.isEmpty() ? QString("(empty)") : query,
                                        cat.isEmpty() ? QString("all") : cat);
        return resp;
    }

    QStringList lines;
    QStringList activatedNames;
    int execActivated = 0;
    const int limit = qBound(1, maxActivate, 12);
    for (const auto& entry : scored) {
        const auto& it = entry.item;
        if (it.schema.has_value()) {
            if (execActivated >= limit) continue;
            resp.matchedItems.push_back(it);
            resp.activatedSpecs.push_back(*it.schema);
            activatedNames << it.name;
            ++execActivated;
            lines << QString("- [ACTIVATED] %1 (%2) | category=%3 | safety=%4\n  %5")
                         .arg(it.name, it.titleZh, it.category, it.safetyLevel, it.description);
        } else if (it.sourceKind == "skill") {
            if (static_cast<int>(resp.matchedItems.size()) >= limit + 4) continue;
            resp.matchedItems.push_back(it);
            lines << QString("- [SKILL] %1: %2\n  Guide file: %3 (activate `read_file` to read instructions)")
                         .arg(it.name, it.description, it.detailPathOrTarget);
        } else if (it.sourceKind == "mcp") {
            if (static_cast<int>(resp.matchedItems.size()) >= limit + 4) continue;
            resp.matchedItems.push_back(it);
            lines << QString("- [MCP] %1: %2").arg(it.name, it.description);
        }
    }

    QString header = activatedNames.isEmpty()
                         ? QString("Found %1 reference item(s) in Tool Library:").arg(resp.matchedItems.size())
                         : QString("Activated %1 tool(s) from Tool Library for immediate use: %2")
                               .arg(activatedNames.size())
                               .arg(activatedNames.join(", "));
    resp.formattedOutput = header + "\n\n" + lines.join('\n');
    return resp;
}

bool ToolLibrary::isValidCustomToolName(const QString& name, QString* errorOut) {
    const QString n = name.trimmed();
    static const QRegularExpression re("^[a-z][a-z0-9_]{1,47}$");
    if (!re.match(n).hasMatch()) {
        if (errorOut) *errorOut = "工具标识必须由小写字母开头，仅含小写字母、数字和下划线（长度 2~48），例如 git_changelog";
        return false;
    }
    if (isBuiltInToolName(n)) {
        if (errorOut) *errorOut = QString("工具标识 '%1' 与内置原生工具重名，请更换其他名称").arg(n);
        return false;
    }
    return true;
}

QByteArray ToolLibrary::exportCustomToolsJson(Storage* storage) {
    QJsonArray arr;
    if (storage) {
        for (const auto& ct : storage->listCustomTools()) {
            QJsonArray tags;
            for (const QString& t : ct.tags) tags.append(t);
            arr.append(QJsonObject{
                {"name", ct.name},
                {"title_zh", ct.titleZh},
                {"description", ct.description},
                {"category", ct.category},
                {"tags", tags},
                {"kind", ct.kind},
                {"command_template", ct.commandTemplate},
                {"http_method", ct.httpMethod},
                {"http_url_template", ct.httpUrlTemplate},
                {"http_headers_json", ct.httpHeadersJson},
                {"http_body_template", ct.httpBodyTemplate},
                {"params_schema_json", ct.paramsSchemaJson},
                {"safety_level", ct.safetyLevel},
                {"timeout_ms", ct.timeoutMs},
                {"enabled", ct.enabled},
                {"always_loaded", ct.alwaysLoaded},
                {"approval_override", ct.approvalOverride}
            });
        }
    }
    QJsonObject root{
        {"schema", "agentflow_tool_library_v1"},
        {"exported_at", utcNowIso()},
        {"tools", arr}
    };
    return QJsonDocument(root).toJson(QJsonDocument::Indented);
}

int ToolLibrary::importCustomToolsJson(Storage* storage, const QByteArray& jsonBytes, QString* errorOut) {
    if (!storage) return 0;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonBytes);
    if (!doc.isObject() && !doc.isArray()) {
        if (errorOut) *errorOut = "无效的 JSON 格式";
        return 0;
    }
    const QJsonArray arr = doc.isArray() ? doc.array() : doc.object().value("tools").toArray();
    if (arr.isEmpty()) {
        if (errorOut) *errorOut = "JSON 中未找到 tools 工具列表";
        return 0;
    }
    int imported = 0;
    for (const auto& v : arr) {
        if (!v.isObject()) continue;
        const QJsonObject o = v.toObject();
        const QString name = o.value("name").toString().trimmed();
        if (!isValidCustomToolName(name)) continue;

        CustomToolRecord rec;
        if (const auto existing = storage->getCustomToolByName(name)) {
            rec.id = existing->id;
            rec.createdAt = existing->createdAt;
        }
        rec.name = name;
        rec.titleZh = o.value("title_zh").toString(name);
        rec.description = o.value("description").toString();
        rec.category = o.value("category").toString("custom");
        for (const auto& tv : o.value("tags").toArray()) {
            const QString ts = tv.toString().trimmed();
            if (!ts.isEmpty()) rec.tags << ts;
        }
        rec.kind = o.value("kind").toString("shell");
        rec.commandTemplate = o.value("command_template").toString();
        rec.httpMethod = o.value("http_method").toString("GET");
        rec.httpUrlTemplate = o.value("http_url_template").toString();
        rec.httpHeadersJson = o.value("http_headers_json").toString("{}");
        rec.httpBodyTemplate = o.value("http_body_template").toString();
        rec.paramsSchemaJson = o.value("params_schema_json").toString("{\"type\":\"object\",\"properties\":{}}");
        rec.safetyLevel = o.value("safety_level").toString("readonly");
        rec.timeoutMs = o.value("timeout_ms").toInt(30000);
        rec.enabled = o.value("enabled").toBool(true);
        rec.alwaysLoaded = o.value("always_loaded").toBool(false);
        rec.approvalOverride = o.value("approval_override").toString("inherit");
        storage->saveCustomTool(rec);
        ++imported;
    }
    return imported;
}

} // namespace af
