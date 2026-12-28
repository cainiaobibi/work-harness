#pragma once

#include "core/Models.h"
#include <QSqlDatabase>
#include <functional>
#include <optional>
#include <vector>

namespace af {

// Strictly RAII-managed SQLite storage (closes and unregisters QSqlDatabase on destruction).
class Storage {
public:
    explicit Storage(const QString& dbFilePath);
    ~Storage();

    Storage(const Storage&) = delete;
    Storage& operator=(const Storage&) = delete;

    bool init();
    QString lastError() const { return lastError_; }

    // Nesting-safe BEGIN IMMEDIATE ... COMMIT / ROLLBACK transaction wrapper
    bool runInTransaction(const std::function<bool()>& fn);

    // Workflows
    std::vector<WorkflowRecord> listWorkflows() const;
    std::optional<WorkflowRecord> getWorkflow(const QString& id) const;
    WorkflowRecord saveWorkflow(WorkflowRecord rec, WorkflowSaveOrigin origin = WorkflowSaveOrigin::UserEdit);
    bool deleteWorkflow(const QString& id);
    bool detachWorkflowsFromPlugin(const QString& pluginId, bool deleteUnmodifiedUnused = true);

    // Custom Reusable Agent Blueprints
    std::vector<BlueprintSpec> listBlueprints() const;
    BlueprintSpec saveBlueprint(BlueprintSpec bp);
    bool deleteBlueprint(const QString& id);

    // LLM Providers
    std::vector<ProviderConfig> listProviders() const;
    std::optional<ProviderConfig> getProvider(const QString& id = {}) const;
    ProviderConfig saveProvider(ProviderConfig cfg);
    bool deleteProvider(const QString& id);

    // Execution Runs & Step Traces
    QString createRun(const QString& workflowId, const QString& workflowName, const QString& mode, const QJsonObject& inputData);
    void appendStep(const QString& runId, const StepRecord& step);
    void updateRunStatus(const QString& runId, const QString& status, const QJsonObject& finalOutput = {}, const QString& error = {});
    std::vector<RunRecord> listRuns(const QString& workflowId = {}, int limit = 40) const;
    std::optional<RunRecord> getRun(const QString& runId) const;

    // App Settings (AI Architect config, Local Bridge port, UI theme)
    QString getSetting(const QString& key, const QString& defaultValue = {}) const;
    void setSetting(const QString& key, const QString& value);
    QString getSecretSetting(const QString& key, const QString& defaultValue = {}) const;
    void setSecretSetting(const QString& key, const QString& plainValue);

    // Windows DPAPI transparent secret protection ("dpapi:<base64>", backward-compatible with legacy plaintext)
    static QString protectSecret(const QString& plain);
    static QString unprotectSecret(const QString& stored);

    // Codex Projects & Multi-Turn Threads
    std::vector<ProjectRecord> listProjects() const;
    ProjectRecord saveProject(ProjectRecord proj);
    bool deleteProject(const QString& id);

    std::vector<ThreadRecord> listThreads(const QString& projectId = {}) const;
    std::optional<ThreadRecord> getThread(const QString& id) const;
    ThreadRecord saveThread(ThreadRecord thread);
    bool deleteThread(const QString& id);

    std::vector<ThreadMessage> listThreadMessages(const QString& threadId) const;
    ThreadMessage appendThreadMessage(ThreadMessage msg);
    bool clearThreadMessages(const QString& threadId);

    // Universal Context Self-Management & Persistent Residual Memory
    std::vector<ContextTurnRecord> listContextTurns(const QString& threadId) const;
    std::optional<ContextTurnRecord> getContextTurn(const QString& threadId, int turnNo) const;
    bool saveContextTurn(const ContextTurnRecord& rec);
    bool updateContextTurnFold(const QString& threadId, int turnNo, bool folded, const QString& foldNote);
    bool clearThreadContext(const QString& threadId);

    std::optional<ContextStateRecord> getContextState(const QString& threadId) const;
    bool saveContextState(const ContextStateRecord& rec);

    std::vector<ProjectMemoryRecord> listProjectMemories(const QString& projectId, int limit = 40) const;
    ProjectMemoryRecord saveProjectMemory(ProjectMemoryRecord rec);
    bool deleteProjectMemory(const QString& id);
    bool clearProjectMemories(const QString& projectId);

    // Standalone Tool Library — Custom Tools (CLI/HTTP)
    std::vector<CustomToolRecord> listCustomTools() const;
    std::optional<CustomToolRecord> getCustomTool(const QString& id) const;
    std::optional<CustomToolRecord> getCustomToolByName(const QString& name) const;
    CustomToolRecord saveCustomTool(CustomToolRecord rec);
    bool deleteCustomTool(const QString& id);

    // First-Class Plugins Registry (strictly ON CONFLICT DO UPDATE to preserve CASCADE children)
    std::vector<PluginRecord> listPlugins() const;
    std::optional<PluginRecord> getPlugin(const QString& id) const;
    std::optional<PluginRecord> getPluginBySlug(const QString& slug) const;
    PluginRecord savePlugin(PluginRecord rec);
    bool setPluginEnabled(const QString& id, bool enabled);
    bool setPluginTrust(const QString& id, const QString& trustTier, const QString& approvedFingerprint);
    bool updatePluginConfig(const QString& id, const QString& configJson, const QString& secretConfigJson);
    bool deletePlugin(const QString& id);

    // Normalized MCP Servers & Cached Tools (replaces legacy app_settings JSON blobs)
    std::vector<McpServerConfig> listMcpServers(const QString& pluginIdFilter = {}) const;
    std::optional<McpServerConfig> getMcpServer(const QString& id) const;
    McpServerConfig saveMcpServer(McpServerConfig cfg);
    bool deleteMcpServer(const QString& id);

    std::vector<McpCachedTool> listMcpCachedTools(const QString& serverId = {}) const;
    void saveMcpCachedToolsForServer(const QString& serverId, const std::vector<McpCachedTool>& tools);
    bool setMcpToolSafetyOverride(const QString& serverId, const QString& toolName, const QString& overrideLevel);
    void deleteMcpCachedToolsForServer(const QString& serverId);

    // Per-Skill Policy Overrides
    std::vector<SkillPolicyRecord> listSkillPolicies() const;
    std::optional<SkillPolicyRecord> getSkillPolicy(const QString& skillKey) const;
    void saveSkillPolicy(const SkillPolicyRecord& rec);

    // Machine-Local Runtime Path Overrides (NEVER uploaded to CloudSync)
    std::vector<LocalRuntimeOverride> listLocalRuntimeOverrides() const;
    std::optional<LocalRuntimeOverride> getLocalRuntimeOverride(const QString& scopeKey) const;
    void saveLocalRuntimeOverride(const LocalRuntimeOverride& rec);
    bool deleteLocalRuntimeOverride(const QString& scopeKey);

    // CloudSync v3 Deletion Tombstones (TTL 90 days)
    std::vector<SyncTombstone> listSyncTombstones() const;
    void upsertSyncTombstone(const QString& entityKind, const QString& entityKey, int deletedRev = 0, const QString& deletedAt = {});
    void clearSyncTombstone(const QString& entityKind, const QString& entityKey);
    void pruneExpiredTombstones(int maxAgeDays = 90);

private:
    QSqlDatabase db() const;
    bool ensureColumnExists(QSqlDatabase& database, const QString& table, const QString& column, const QString& alterSql);
    void migrateLegacyMcpSettingsIfNeeded();

    QString dbFilePath_;
    QString connectionName_;
    QString lastError_;
    int txDepth_ = 0;
};

} // namespace af
