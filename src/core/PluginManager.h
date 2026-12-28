#pragma once

#include "core/Models.h"
#include "core/Storage.h"

#include <QJsonArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

namespace af {

struct PluginConfigField {
    QString key;
    QString label;
    QString type = "string"; // "string" | "directory" | "file" | "boolean"
    bool required = false;
    bool secret = false;
    QString defaultValue;
};

struct PluginInspectionResult {
    bool ok = false;
    QString error;
    QString sourceDir;
    QString sourceUrl;

    QString slug;
    QString displayName;
    QString version = "1.0.0";
    QString description;
    QString author;
    QString category = "general";
    bool requiresWorkspaceCode = false;
    QString skillsRelDir;
    QJsonObject rawManifest;
    std::vector<PluginConfigField> configSchema;

    std::vector<McpServerConfig> mcpServers;
    std::vector<SkillEntry> skills;
    std::vector<WorkflowRecord> workflows;
    QStringList warnings;
};

struct PluginStats {
    int mcpCount = 0;
    int mcpToolCount = 0;
    int skillCount = 0;
    int workflowCount = 0;
};

struct PluginInstallResult {
    bool ok = false;
    QString error;
    PluginRecord plugin;
    int installedMcpCount = 0;
    int installedSkillCount = 0;
    int installedWorkflowCount = 0;
    QStringList warnings;
};

// Single authoritative facade for Plugin lifecycle, ownership invariants, trust fingerprinting,
// unified Skill discovery, and Sandbox write-protection roots.
class PluginManager {
public:
    // Safely inspect a plugin folder (supports Manifest v1 + Antigravity/Claude/Codex legacy plugin.json)
    // Preserves raw ${PLUGIN_ROOT}/${WORKSPACE}/${PLUGIN_DATA}/${PLUGIN_CONFIG.*} templates unexpanded!
    static PluginInspectionResult inspectDirectory(const QString& dirPath, const QString& sourceUrl = {});

    // Atomic two-phase install (Staging -> BEGIN IMMEDIATE DB txn -> clear tombstones)
    static PluginInstallResult installPlugin(Storage* storage,
                                             const QString& dataDir,
                                             const PluginInspectionResult& inspection,
                                             const QString& installMode = "managed", // "managed" | "linked"
                                             const QString& trustTier = "untrusted", // "builtin" | "trusted_local" | "untrusted"
                                             const QString& configJson = "{}",
                                             const QString& secretConfigJson = {});

    // Master toggle: updates plugins.enabled without clobbering granular child switches; disconnects MCPs on disable
    static bool togglePlugin(Storage* storage, const QString& pluginId, bool enabled, QString* errorOut = nullptr);

    // Reload manifest/MCPs/unmodified workflows from installDir; re-checks fingerprint for linked plugins
    static PluginInstallResult reloadPlugin(Storage* storage,
                                            const QString& dataDir,
                                            const QString& pluginId,
                                            bool approveNewFingerprint = false);

    // Compute and lock fresh SHA-256 code fingerprint -> sets trust_tier = "trusted_local"
    static bool trustPlugin(Storage* storage, const QString& pluginId, QString* errorOut = nullptr);

    // Update non-secret + DPAPI secret config and disconnect stale MCP sessions so new config takes effect
    static bool updatePluginConfiguration(Storage* storage,
                                          const QString& pluginId,
                                          const QString& configJson,
                                          const QString& secretConfigJson,
                                          QString* errorOut = nullptr);

    // Two-phase Windows-safe uninstall (disconnect MCPs -> txn detach workflows + tombstone + CASCADE -> .trash)
    static bool uninstallPlugin(Storage* storage,
                                const QString& dataDir,
                                const QString& pluginId,
                                bool removePluginData = false,
                                QString* errorOut = nullptr);

    // Effective enabled gate for Skills (plugin.enabled && skill_policy.enabled)
    static bool isSkillEffectivelyEnabled(Storage* storage, const SkillEntry& sk);

    // Single authoritative deduplicated Skill discovery (managed > linked > workspace > global)
    static std::vector<SkillEntry> discoverEffectiveSkills(Storage* storage,
                                                           const QString& workspaceRoot,
                                                           const QString& dataDir,
                                                           bool includeDisabled = false);

    // Compute live counts for plugin card badges
    static PluginStats computeStats(Storage* storage, const PluginRecord& plugin, const QString& dataDir);

    // Active linked plugin directories that MUST be write-protected in Sandbox (R2-S1)
    static QStringList linkedWriteProtectedRoots(Storage* storage);

    // Scoped read-only skill roots (<plugin.install_dir>/<skills_dir>) for Sandbox read_file allowlist
    static QStringList activePluginSkillReadOnlyRoots(Storage* storage);

    // Resolve canonical ToolRef to live McpCachedTool (respecting effectiveEnabled!)
    static std::optional<McpCachedTool> resolveToolRefToMcp(Storage* storage,
                                                            const ToolRef& ref,
                                                            const QString& fallbackName = {});

    // Parse config_schema entries from plugin manifestJson
    static std::vector<PluginConfigField> parseConfigSchema(const QString& manifestJson);

    // Compute fresh SHA-256 code fingerprint covering all stdio MCP servers in a plugin
    static QString computeCombinedPluginFingerprint(Storage* storage, const PluginRecord& plugin);
};

} // namespace af
