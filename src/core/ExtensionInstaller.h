#pragma once

#include "core/Models.h"
#include "core/Storage.h"

#include <QObject>
#include <QString>
#include <QStringList>
#include <functional>
#include <vector>

namespace af {

struct ExtensionInspectionResult {
    bool ok = false;
    QString error;
    QString sourceLabel;                  // GitHub URL, local directory, or "JSON 配置"
    QString localDir;                     // Cloned/extracted or local directory path
    QString repoName;                     // e.g. "morluto/rea"
    std::vector<McpServerConfig> mcpServers;
    std::vector<SkillEntry> skills;
    QStringList warnings;                 // Non-fatal hints (e.g. missing runtime on PATH)
};

struct ExtensionInstallSummary {
    bool ok = false;
    QString error;
    int installedMcpCount = 0;
    int installedSkillCount = 0;
    QStringList installedMcpIds;
    QStringList installedMcpNames;
    QStringList installedSkillNames;
};

// Generic MCP / Skill / Plugin Installer for AgentFlowHarness.
// Supports installing from:
//   1. GitHub repository URLs or `owner/repo` (e.g. https://github.com/morluto/rea) via shallow git clone or codeload zip
//   2. Standard MCP JSON (`mcpServers`, VS Code `servers`, official MCP Registry `server.json`, or single server object)
//   3. Local plugin directories (auto-detecting mcp.json, .mcp.json, server.json, .claude/.codex/.cursor-plugin, SKILL.md trees)
//   4. Standalone SKILL.md files (with clean 1-click uninstall for <dataDir>/skills/*)
class ExtensionInstaller {
public:
    // Normalize user input ("morluto/rea", "https://github.com/morluto/rea/tree/main", etc.)
    static bool normalizeGitHubRepo(const QString& rawInput,
                                    QString& ownerOut,
                                    QString& repoOut,
                                    QString& branchOut,
                                    QString& cloneUrlOut);

    // Parse standard mcp.json / .mcp.json / server.json / plugin.json / single-server JSON
    static ExtensionInspectionResult parseMcpJsonText(const QString& jsonText,
                                                      const QString& baseDir = {},
                                                      const QString& sourceUrl = {});

    // Inspect an already-present local directory (cloned repo or user-selected folder)
    static ExtensionInspectionResult inspectLocalDirectory(const QString& dirPath,
                                                           const QString& sourceUrl = {});

    // Async fetch/clone from GitHub (git clone --depth 1 with codeload zip fallback) + inspect
    static void fetchGitHubAndInspectAsync(Storage* storage,
                                           const QString& dataDir,
                                           const QString& repoInput,
                                           QObject* contextObj,
                                           std::function<void(ExtensionInspectionResult)> callback);

    // Persist selected MCP servers to SQLite & install selected Skill directories into <dataDir>/skills/<slug>/
    static ExtensionInstallSummary installSelected(Storage* storage,
                                                   const QString& dataDir,
                                                   const std::vector<McpServerConfig>& selectedMcps,
                                                   const std::vector<SkillEntry>& selectedSkills,
                                                   const QString& sourceUrl = {});

    // Install a standalone SKILL.md file (and its sibling references/scripts if in a dedicated folder)
    static bool installSingleSkillFile(const QString& dataDir,
                                       const QString& skillMdPath,
                                       QString* installedPathOut = nullptr,
                                       QString* errorOut = nullptr);

    // Safely uninstall a user-installed Skill strictly inside <dataDir>/skills/
    static bool uninstallSkill(const QString& dataDir,
                               const QString& skillFilePath,
                               QString* errorOut = nullptr);

    // Parse SKILL.md frontmatter + optional .agentflow_origin.json
    static SkillEntry parseSkillEntry(const QString& skillMdPath, const QString& sourceLabel);

    // Check if a stdio executable is reachable on PATH (handles Windows .cmd/.bat/.exe)
    static bool isRuntimeCommandAvailable(const QString& command);
};

} // namespace af
