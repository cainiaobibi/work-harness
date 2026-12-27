#pragma once

#include "core/LlmClient.h"
#include "core/Models.h"
#include "core/Storage.h"

#include <QHash>
#include <QSet>
#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

namespace af {

// Unified catalog entry representing any managed capability in the standalone Tool Library
// (built-in native C++20 tools, user custom CLI/HTTP tools, MCP connectors, or local Skills).
struct ManagedToolItem {
    QString id;                         // built-in tool name, or custom tool id / mcp id / skill path
    QString name;                       // canonical tool name (e.g. "read_file", "git_changelog")
    QString titleZh;                    // human-readable Chinese title
    QString description;                // concise capability description
    QString sourceKind;                 // "builtin" | "custom_shell" | "custom_http" | "mcp" | "skill"
    QString category;                   // "workspace" | "system" | "web" | "context" | "custom" | "mcp" | "skill"
    QStringList tags;                   // bilingual search keywords for agent self-discovery
    QString safetyLevel = "readonly";   // "readonly" | "workspace_write" | "high_risk"
    bool enabled = true;
    bool alwaysLoaded = false;          // false = zero-preload on-demand discovery via search_tools (default!)
    QString approvalOverride = "inherit"; // "inherit" | "auto" | "ask" | "deny"
    int callCount = 0;                  // 100% real call count persisted in SQLite
    QString lastUsedAt;                 // ISO UTC timestamp of last real invocation
    QString detailPathOrTarget;         // command template / HTTP URL / SKILL.md path / MCP target
    std::optional<ToolSpecDef> schema;  // present for directly executable tools (builtin + custom + synced MCP tools)
    std::optional<CustomToolRecord> customRecord;
    std::optional<McpCachedTool> mcpTool;
};

struct ToolUsageStat {
    int callCount = 0;
    QString lastUsedAt;
};

struct ToolSearchResponse {
    std::vector<ManagedToolItem> matchedItems;
    std::vector<ToolSpecDef> activatedSpecs; // executable tool schemas to inject into activeToolSpecs_
    QString formattedOutput;                 // concise structured text returned to LLM
};

struct ToolLibrarySummary {
    int totalBuiltin = 0;
    int totalCustom = 0;
    int totalMcp = 0;
    int totalMcpTools = 0;
    int totalSkills = 0;
    int enabledExecutable = 0;
    int onDemandExecutable = 0;
    int alwaysLoadedExecutable = 0;
};

// Standalone Zero-Preload Tool Library Registry & Policy Manager.
// Agents do NOT manually mount tools; they query enabled tools on demand via `search_tools`,
// while humans centrally enable/disable, tune supply mode (on-demand vs always-on),
// set per-tool approval policy, and CRUD custom CLI/HTTP tools.
class ToolLibrary {
public:
    // Built-in metadata (categories, bilingual search tags, safety levels)
    static QString categoryLabelZh(const QString& category);
    static QString safetyLabelZh(const QString& safetyLevel);
    static QString approvalLabelZh(const QString& approvalOverride);
    static QString builtInCategory(const QString& toolName);
    static QString builtInSafetyLevel(const QString& toolName);
    static QStringList builtInSearchTags(const QString& toolName);
    static bool isBuiltInToolName(const QString& toolName);
    static bool isSubagentRestricted(const QString& toolName, const QString& safetyLevel);

    // Lightweight protocol meta-tools ALWAYS available to agents (zero capability coupling!)
    static ToolSpecDef buildSearchToolsSpec();
    static ToolSpecDef buildAskUserSpec();

    // Policy overrides & real usage persistence (backed by Storage app_settings)
    static QHash<QString, ToolPolicyRecord> loadBuiltInPolicies(Storage* storage);
    static void saveBuiltInPolicies(Storage* storage, const QHash<QString, ToolPolicyRecord>& policies);
    static void setBuiltInPolicy(Storage* storage, const QString& toolName, const ToolPolicyRecord& policy);
    static void setAllOnDemand(Storage* storage);

    static QHash<QString, ToolUsageStat> loadUsageStats(Storage* storage);
    static void recordToolInvocation(Storage* storage, const QString& toolName);

    // Full unified inventory (100% real data: built-in + SQLite custom + SQLite MCP + local SKILL.md)
    static std::vector<ManagedToolItem> listAllItems(Storage* storage,
                                                     const QString& workspaceRoot = {},
                                                     const QString& dataDir = {});
    static ToolLibrarySummary summarize(Storage* storage,
                                        const QString& workspaceRoot = {},
                                        const QString& dataDir = {});

    // Build ToolSpecDef for a user-defined custom tool
    static ToolSpecDef buildCustomToolSpec(const CustomToolRecord& rec);

    // Initial active specs at turn start: search_tools + any tools user explicitly pinned to alwaysLoaded
    static std::vector<ToolSpecDef> buildInitialActiveSpecs(Storage* storage,
                                                            const QSet<QString>& extraDisabled = {},
                                                            bool subagentReadOnly = false);

    // Compact (~60 tokens) directory prompt telling the agent what exists in the Tool Library without preloading schemas
    static QString buildDirectoryPrompt(Storage* storage,
                                        const QString& workspaceRoot,
                                        const QString& dataDir,
                                        const std::vector<ToolSpecDef>& initiallyLoaded,
                                        bool subagentReadOnly = false);

    // Resolve an executable tool by exact name (checks enabled policy + subagent rules)
    static std::optional<ManagedToolItem> resolveExecutableTool(Storage* storage,
                                                                const QString& toolName,
                                                                const QSet<QString>& extraDisabled = {},
                                                                bool subagentReadOnly = false);

    // Resolve an MCP tool by qualified name (e.g. "mcp__rea__open_binary")
    static std::optional<McpCachedTool> resolveMcpTool(Storage* storage, const QString& qualifiedName);

    // Agent self-discovery query (`search_tools`) across built-in, custom tools, MCP & local Skills
    static ToolSearchResponse searchForAgent(Storage* storage,
                                             const QString& workspaceRoot,
                                             const QString& dataDir,
                                             const QString& query,
                                             const QString& categoryFilter = "all",
                                             bool listAll = false,
                                             const QSet<QString>& extraDisabled = {},
                                             bool subagentReadOnly = false,
                                             int maxActivate = 8);

    // Validate custom tool identifier (snake_case, non-colliding with reserved built-ins)
    static bool isValidCustomToolName(const QString& name, QString* errorOut = nullptr);

    // JSON Export / Import for Custom Tools
    static QByteArray exportCustomToolsJson(Storage* storage);
    static int importCustomToolsJson(Storage* storage, const QByteArray& jsonBytes, QString* errorOut = nullptr);
};

} // namespace af
