#include "core/Storage.h"

#include <QDir>
#include <QFileInfo>
#include <QJsonDocument>
#include <QSqlError>
#include <QSqlQuery>

#ifdef Q_OS_WIN
#include <windows.h>
#include <wincrypt.h>
#endif

namespace af {

Storage::Storage(const QString& dbFilePath)
    : dbFilePath_(dbFilePath), connectionName_(generateId("sqlconn")) {}

Storage::~Storage() {
    if (QSqlDatabase::contains(connectionName_)) {
        {
            QSqlDatabase d = QSqlDatabase::database(connectionName_, false);
            if (d.isOpen()) d.close();
        }
        QSqlDatabase::removeDatabase(connectionName_);
    }
}

QSqlDatabase Storage::db() const {
    return QSqlDatabase::database(connectionName_);
}

bool Storage::init() {
    const QFileInfo fi(dbFilePath_);
    QDir().mkpath(fi.absolutePath());

    QSqlDatabase database = QSqlDatabase::addDatabase("QSQLITE", connectionName_);
    database.setDatabaseName(dbFilePath_);
    if (!database.open()) {
        lastError_ = database.lastError().text();
        return false;
    }

    QSqlQuery q(database);
    const QStringList statements = {
        "PRAGMA journal_mode=WAL;",
        "PRAGMA foreign_keys=ON;",
        R"(CREATE TABLE IF NOT EXISTS workflows (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            description TEXT NOT NULL DEFAULT '',
            graph_json TEXT NOT NULL,
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL
        );)",
        R"(CREATE TABLE IF NOT EXISTS blueprints (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            description TEXT NOT NULL DEFAULT '',
            node_type TEXT NOT NULL DEFAULT 'agent',
            color TEXT NOT NULL DEFAULT '#4F46E5',
            template_json TEXT NOT NULL,
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL
        );)",
        R"(CREATE TABLE IF NOT EXISTS providers (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            provider_type TEXT NOT NULL,
            base_url TEXT NOT NULL,
            api_key TEXT NOT NULL DEFAULT '',
            default_model TEXT NOT NULL,
            is_default INTEGER NOT NULL DEFAULT 0,
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL
        );)",
        R"(CREATE TABLE IF NOT EXISTS runs (
            id TEXT PRIMARY KEY,
            workflow_id TEXT NOT NULL,
            workflow_name TEXT NOT NULL,
            mode TEXT NOT NULL DEFAULT 'sandbox',
            status TEXT NOT NULL DEFAULT 'running',
            input_json TEXT NOT NULL DEFAULT '{}',
            final_output_json TEXT NOT NULL DEFAULT '{}',
            total_steps INTEGER NOT NULL DEFAULT 0,
            tokens_in INTEGER NOT NULL DEFAULT 0,
            tokens_out INTEGER NOT NULL DEFAULT 0,
            error TEXT NOT NULL DEFAULT '',
            started_at TEXT NOT NULL,
            finished_at TEXT NOT NULL DEFAULT ''
        );)",
        R"(CREATE TABLE IF NOT EXISTS run_steps (
            id INTEGER PRIMARY KEY AUTOINCREMENT,
            run_id TEXT NOT NULL,
            step_index INTEGER NOT NULL,
            node_id TEXT NOT NULL,
            node_type TEXT NOT NULL,
            node_label TEXT NOT NULL,
            iteration INTEGER NOT NULL DEFAULT 1,
            status TEXT NOT NULL,
            incoming_wire_id TEXT NOT NULL DEFAULT '',
            firewall_log_json TEXT NOT NULL DEFAULT '[]',
            raw_input_json TEXT NOT NULL DEFAULT '{}',
            filtered_input_json TEXT NOT NULL DEFAULT '{}',
            prompt_rendered TEXT NOT NULL DEFAULT '',
            raw_output TEXT NOT NULL DEFAULT '',
            parsed_output_json TEXT NOT NULL DEFAULT '{}',
            routed_port TEXT NOT NULL DEFAULT '',
            tokens_in INTEGER NOT NULL DEFAULT 0,
            tokens_out INTEGER NOT NULL DEFAULT 0,
            duration_ms INTEGER NOT NULL DEFAULT 0,
            created_at TEXT NOT NULL,
            FOREIGN KEY (run_id) REFERENCES runs(id) ON DELETE CASCADE
        );)",
        "CREATE INDEX IF NOT EXISTS idx_run_steps_run_id ON run_steps(run_id, step_index);",
        "CREATE INDEX IF NOT EXISTS idx_runs_wf_id ON runs(workflow_id, started_at DESC);",
        R"(CREATE TABLE IF NOT EXISTS app_settings (
            key TEXT PRIMARY KEY,
            value TEXT NOT NULL DEFAULT ''
        );)",
        R"(CREATE TABLE IF NOT EXISTS projects (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL,
            workspace_path TEXT NOT NULL DEFAULT '',
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL
        );)",
        R"(CREATE TABLE IF NOT EXISTS threads (
            id TEXT PRIMARY KEY,
            project_id TEXT NOT NULL,
            title TEXT NOT NULL,
            workflow_id TEXT NOT NULL DEFAULT '',
            run_mode TEXT NOT NULL DEFAULT 'sandbox',
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL,
            FOREIGN KEY (project_id) REFERENCES projects(id) ON DELETE CASCADE
        );)",
        R"(CREATE TABLE IF NOT EXISTS thread_messages (
            id TEXT PRIMARY KEY,
            thread_id TEXT NOT NULL,
            role TEXT NOT NULL,
            kind TEXT NOT NULL DEFAULT 'text',
            content TEXT NOT NULL DEFAULT '',
            meta_json TEXT NOT NULL DEFAULT '{}',
            created_at TEXT NOT NULL,
            FOREIGN KEY (thread_id) REFERENCES threads(id) ON DELETE CASCADE
        );)",
        "CREATE INDEX IF NOT EXISTS idx_threads_proj ON threads(project_id, updated_at DESC);",
        "CREATE INDEX IF NOT EXISTS idx_tmsgs_thread ON thread_messages(thread_id, created_at ASC);",
        R"(CREATE TABLE IF NOT EXISTS context_turns (
            thread_id TEXT NOT NULL,
            turn_no INTEGER NOT NULL,
            raw_json TEXT NOT NULL DEFAULT '{}',
            folded INTEGER NOT NULL DEFAULT 0,
            fold_note TEXT NOT NULL DEFAULT '',
            raw_chars INTEGER NOT NULL DEFAULT 0,
            created_at TEXT NOT NULL,
            PRIMARY KEY (thread_id, turn_no),
            FOREIGN KEY (thread_id) REFERENCES threads(id) ON DELETE CASCADE
        );)",
        R"(CREATE TABLE IF NOT EXISTS context_state (
            thread_id TEXT PRIMARY KEY,
            graph_json TEXT NOT NULL DEFAULT '{}',
            compaction_summary TEXT NOT NULL DEFAULT '',
            residual_diff TEXT NOT NULL DEFAULT '',
            compacted_through_turn INTEGER NOT NULL DEFAULT 0,
            compaction_count INTEGER NOT NULL DEFAULT 0,
            updated_at TEXT NOT NULL,
            FOREIGN KEY (thread_id) REFERENCES threads(id) ON DELETE CASCADE
        );)",
        R"(CREATE TABLE IF NOT EXISTS project_memories (
            id TEXT PRIMARY KEY,
            project_id TEXT NOT NULL,
            category TEXT NOT NULL DEFAULT 'pitfall',
            content TEXT NOT NULL DEFAULT '',
            source_thread_id TEXT NOT NULL DEFAULT '',
            pinned INTEGER NOT NULL DEFAULT 0,
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL,
            FOREIGN KEY (project_id) REFERENCES projects(id) ON DELETE CASCADE
        );)",
        "CREATE INDEX IF NOT EXISTS idx_ctx_turns_thread ON context_turns(thread_id, turn_no ASC);",
        "CREATE INDEX IF NOT EXISTS idx_proj_mem_proj ON project_memories(project_id, pinned DESC, updated_at DESC);",
        R"(CREATE TABLE IF NOT EXISTS custom_tools (
            id TEXT PRIMARY KEY,
            name TEXT NOT NULL UNIQUE,
            title_zh TEXT NOT NULL DEFAULT '',
            description TEXT NOT NULL DEFAULT '',
            category TEXT NOT NULL DEFAULT 'custom',
            tags_json TEXT NOT NULL DEFAULT '[]',
            kind TEXT NOT NULL DEFAULT 'shell',
            command_template TEXT NOT NULL DEFAULT '',
            http_method TEXT NOT NULL DEFAULT 'GET',
            http_url_template TEXT NOT NULL DEFAULT '',
            http_headers_json TEXT NOT NULL DEFAULT '{}',
            http_body_template TEXT NOT NULL DEFAULT '',
            params_schema_json TEXT NOT NULL DEFAULT '{}',
            safety_level TEXT NOT NULL DEFAULT 'readonly',
            timeout_ms INTEGER NOT NULL DEFAULT 30000,
            enabled INTEGER NOT NULL DEFAULT 1,
            always_loaded INTEGER NOT NULL DEFAULT 0,
            approval_override TEXT NOT NULL DEFAULT 'inherit',
            created_at TEXT NOT NULL,
            updated_at TEXT NOT NULL
        );)"
    };

    for (const QString& sql : statements) {
        if (!q.exec(sql)) {
            lastError_ = q.lastError().text();
            return false;
        }
    }

    // Auto-heal legacy threads accidentally bound to visualization-only "builtin_default_agent"
    // so they always route to the real DefaultAgentEngine (with live tool logs) instead of mock ExecutionEngine!
    {
        QSqlQuery heal(database);
        heal.exec("UPDATE threads SET workflow_id='' WHERE workflow_id='builtin_default_agent'");
        // Also recover any orphaned workflow runs left in 'running' status from prior crashes or forced exits!
        heal.exec("UPDATE runs SET status='interrupted', "
                  "error=CASE WHEN error='' THEN 'Recovered orphaned running state on startup' ELSE error END, "
                  "finished_at=CASE WHEN finished_at='' THEN strftime('%Y-%m-%dT%H:%M:%SZ', 'now') ELSE finished_at END "
                  "WHERE status='running'");
    }

    // Transparently migrate any legacy plaintext provider API keys to DPAPI ciphertext at rest
    {
        QSqlQuery sel(database);
        if (sel.exec("SELECT id, api_key FROM providers WHERE api_key != '' AND api_key NOT LIKE 'dpapi:%'")) {
            std::vector<std::pair<QString, QString>> toMigrate;
            while (sel.next()) {
                toMigrate.emplace_back(sel.value(0).toString(), sel.value(1).toString());
            }
            for (const auto& [pid, plain] : toMigrate) {
                const QString enc = protectSecret(plain);
                if (enc != plain) {
                    QSqlQuery upd(database);
                    upd.prepare("UPDATE providers SET api_key=? WHERE id=?");
                    upd.addBindValue(enc);
                    upd.addBindValue(pid);
                    upd.exec();
                }
            }
        }
    }
    return true;
}

QString Storage::protectSecret(const QString& plain) {
    const QString trimmed = plain.trimmed();
    if (trimmed.isEmpty() || trimmed.startsWith("dpapi:")) return trimmed;
#ifdef Q_OS_WIN
    const QByteArray raw = trimmed.toUtf8();
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(raw.data()));
    inBlob.cbData = static_cast<DWORD>(raw.size());
    DATA_BLOB outBlob{};
    if (CryptProtectData(&inBlob, L"AgentFlowHarnessSecret", nullptr, nullptr, nullptr,
                         CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        const QByteArray cipher(reinterpret_cast<const char*>(outBlob.pbData), static_cast<int>(outBlob.cbData));
        LocalFree(outBlob.pbData);
        return QString("dpapi:") + QString::fromLatin1(cipher.toBase64());
    }
#endif
    return trimmed;
}

QString Storage::unprotectSecret(const QString& stored) {
    const QString trimmed = stored.trimmed();
    if (!trimmed.startsWith("dpapi:")) return trimmed;
#ifdef Q_OS_WIN
    const QByteArray cipher = QByteArray::fromBase64(trimmed.mid(6).toLatin1());
    if (cipher.isEmpty()) return {};
    DATA_BLOB inBlob{};
    inBlob.pbData = reinterpret_cast<BYTE*>(const_cast<char*>(cipher.data()));
    inBlob.cbData = static_cast<DWORD>(cipher.size());
    DATA_BLOB outBlob{};
    if (CryptUnprotectData(&inBlob, nullptr, nullptr, nullptr, nullptr,
                           CRYPTPROTECT_UI_FORBIDDEN, &outBlob)) {
        const QString plain = QString::fromUtf8(reinterpret_cast<const char*>(outBlob.pbData),
                                                static_cast<int>(outBlob.cbData));
        SecureZeroMemory(outBlob.pbData, outBlob.cbData);
        LocalFree(outBlob.pbData);
        return plain;
    }
    return {};
#else
    return trimmed;
#endif
}

QString Storage::getSecretSetting(const QString& key, const QString& defaultValue) const {
    const QString raw = getSetting(key, {});
    if (raw.isEmpty()) return defaultValue;
    const QString dec = unprotectSecret(raw);
    return dec.isEmpty() ? defaultValue : dec;
}

void Storage::setSecretSetting(const QString& key, const QString& plainValue) {
    const QString trimmed = plainValue.trimmed();
    setSetting(key, trimmed.isEmpty() ? QString() : protectSecret(trimmed));
}

static QJsonObject parseObj(const QString& jsonText) {
    return QJsonDocument::fromJson(jsonText.toUtf8()).object();
}

static QString dumpObj(const QJsonObject& obj) {
    return QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Compact));
}

static QString nonNull(const QString& s) {
    return s.isNull() ? QString("") : s;
}

// ==================== Workflows ====================
std::vector<WorkflowRecord> Storage::listWorkflows() const {
    std::vector<WorkflowRecord> out;
    QSqlQuery q(db());
    q.exec("SELECT id, name, description, graph_json, created_at, updated_at FROM workflows ORDER BY updated_at DESC");
    while (q.next()) {
        WorkflowRecord r;
        r.id = q.value(0).toString();
        r.name = q.value(1).toString();
        r.description = q.value(2).toString();
        r.graph = WorkflowGraph::fromJson(parseObj(q.value(3).toString()));
        r.createdAt = q.value(4).toString();
        r.updatedAt = q.value(5).toString();
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<WorkflowRecord> Storage::getWorkflow(const QString& id) const {
    QSqlQuery q(db());
    q.prepare("SELECT id, name, description, graph_json, created_at, updated_at FROM workflows WHERE id=?");
    q.addBindValue(id);
    if (!q.exec() || !q.next()) return std::nullopt;
    WorkflowRecord r;
    r.id = q.value(0).toString();
    r.name = q.value(1).toString();
    r.description = q.value(2).toString();
    r.graph = WorkflowGraph::fromJson(parseObj(q.value(3).toString()));
    r.createdAt = q.value(4).toString();
    r.updatedAt = q.value(5).toString();
    return r;
}

WorkflowRecord Storage::saveWorkflow(WorkflowRecord rec) {
    const QString now = utcNowIso();
    if (rec.id.isEmpty()) rec.id = generateId("wf");
    if (rec.name.trimmed().isEmpty()) rec.name = "未命名 Agent 流程";
    if (rec.createdAt.isEmpty()) {
        if (const auto existing = getWorkflow(rec.id)) rec.createdAt = existing->createdAt;
        else rec.createdAt = now;
    }
    rec.updatedAt = now;

    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO workflows (id, name, description, graph_json, created_at, updated_at)
        VALUES (?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            name=excluded.name,
            description=excluded.description,
            graph_json=excluded.graph_json,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(rec.id);
    q.addBindValue(rec.name.trimmed());
    q.addBindValue(rec.description);
    q.addBindValue(dumpObj(rec.graph.toJson()));
    q.addBindValue(rec.createdAt);
    q.addBindValue(rec.updatedAt);
    q.exec();
    return rec;
}

bool Storage::deleteWorkflow(const QString& id) {
    // Safely detach any thread referencing this workflow back to Default Agent (NEVER lose thread messages!)
    QSqlQuery detach(db());
    detach.prepare("UPDATE threads SET workflow_id='' WHERE workflow_id=?");
    detach.addBindValue(nonNull(id));
    detach.exec();

    QSqlQuery q(db());
    q.prepare("DELETE FROM workflows WHERE id=?");
    q.addBindValue(nonNull(id));
    return q.exec() && q.numRowsAffected() > 0;
}

// ==================== Blueprints ====================
std::vector<BlueprintSpec> Storage::listBlueprints() const {
    std::vector<BlueprintSpec> out;
    QSqlQuery q(db());
    q.exec("SELECT id, name, description, node_type, color, template_json, created_at, updated_at FROM blueprints ORDER BY updated_at DESC");
    while (q.next()) {
        BlueprintSpec bp;
        bp.id = q.value(0).toString();
        bp.name = q.value(1).toString();
        bp.description = q.value(2).toString();
        bp.nodeType = nodeTypeFromString(q.value(3).toString());
        bp.color = q.value(4).toString();
        bp.nodeTemplate = NodeSpec::fromJson(parseObj(q.value(5).toString()));
        bp.createdAt = q.value(6).toString();
        bp.updatedAt = q.value(7).toString();
        out.push_back(std::move(bp));
    }
    return out;
}

BlueprintSpec Storage::saveBlueprint(BlueprintSpec bp) {
    const QString now = utcNowIso();
    if (bp.id.isEmpty()) bp.id = generateId("bp");
    if (bp.name.trimmed().isEmpty()) bp.name = "自定义积木";
    if (bp.createdAt.isEmpty()) bp.createdAt = now;
    bp.updatedAt = now;

    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO blueprints (id, name, description, node_type, color, template_json, created_at, updated_at)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            name=excluded.name,
            description=excluded.description,
            node_type=excluded.node_type,
            color=excluded.color,
            template_json=excluded.template_json,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(bp.id);
    q.addBindValue(bp.name.trimmed());
    q.addBindValue(bp.description);
    q.addBindValue(nodeTypeToString(bp.nodeType));
    q.addBindValue(bp.color);
    q.addBindValue(dumpObj(bp.nodeTemplate.toJson()));
    q.addBindValue(bp.createdAt);
    q.addBindValue(bp.updatedAt);
    q.exec();
    return bp;
}

bool Storage::deleteBlueprint(const QString& id) {
    QSqlQuery q(db());
    q.prepare("DELETE FROM blueprints WHERE id=?");
    q.addBindValue(id);
    return q.exec() && q.numRowsAffected() > 0;
}

// ==================== Providers ====================
std::vector<ProviderConfig> Storage::listProviders() const {
    std::vector<ProviderConfig> out;
    QSqlQuery q(db());
    q.exec("SELECT id, name, provider_type, base_url, api_key, default_model, is_default, created_at, updated_at FROM providers ORDER BY is_default DESC, updated_at DESC");
    while (q.next()) {
        ProviderConfig p;
        p.id = q.value(0).toString();
        p.name = q.value(1).toString();
        p.providerType = q.value(2).toString();
        p.baseUrl = q.value(3).toString();
        p.apiKey = unprotectSecret(q.value(4).toString());
        p.defaultModel = q.value(5).toString();
        p.isDefault = q.value(6).toInt() != 0;
        p.createdAt = q.value(7).toString();
        p.updatedAt = q.value(8).toString();
        out.push_back(std::move(p));
    }
    return out;
}

std::optional<ProviderConfig> Storage::getProvider(const QString& id) const {
    QSqlQuery q(db());
    if (!id.isEmpty()) {
        q.prepare("SELECT id, name, provider_type, base_url, api_key, default_model, is_default, created_at, updated_at FROM providers WHERE id=?");
        q.addBindValue(id);
    } else {
        q.prepare("SELECT id, name, provider_type, base_url, api_key, default_model, is_default, created_at, updated_at FROM providers ORDER BY is_default DESC, updated_at DESC LIMIT 1");
    }
    if (!q.exec() || !q.next()) return std::nullopt;
    ProviderConfig p;
    p.id = q.value(0).toString();
    p.name = q.value(1).toString();
    p.providerType = q.value(2).toString();
    p.baseUrl = q.value(3).toString();
    p.apiKey = unprotectSecret(q.value(4).toString());
    p.defaultModel = q.value(5).toString();
    p.isDefault = q.value(6).toInt() != 0;
    p.createdAt = q.value(7).toString();
    p.updatedAt = q.value(8).toString();
    return p;
}

ProviderConfig Storage::saveProvider(ProviderConfig cfg) {
    const QString now = utcNowIso();
    if (cfg.id.isEmpty()) cfg.id = generateId("prov");
    if (const auto existing = getProvider(cfg.id)) {
        if (cfg.apiKey.isEmpty()) cfg.apiKey = existing->apiKey;
        if (cfg.createdAt.isEmpty()) cfg.createdAt = existing->createdAt;
    } else {
        cfg.createdAt = now;
    }
    cfg.updatedAt = now;
    while (cfg.baseUrl.endsWith('/')) cfg.baseUrl.chop(1);

    QSqlQuery countQ(db());
    countQ.exec("SELECT COUNT(*) FROM providers");
    if (countQ.next() && countQ.value(0).toInt() == 0) cfg.isDefault = true;

    if (cfg.isDefault) {
        QSqlQuery resetQ(db());
        resetQ.exec("UPDATE providers SET is_default=0");
    }

    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO providers (id, name, provider_type, base_url, api_key, default_model, is_default, created_at, updated_at)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            name=excluded.name,
            provider_type=excluded.provider_type,
            base_url=excluded.base_url,
            api_key=excluded.api_key,
            default_model=excluded.default_model,
            is_default=excluded.is_default,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(nonNull(cfg.id));
    q.addBindValue(nonNull(cfg.name.trimmed()));
    q.addBindValue(nonNull(cfg.providerType));
    q.addBindValue(nonNull(cfg.baseUrl.trimmed()));
    q.addBindValue(nonNull(protectSecret(cfg.apiKey.trimmed())));
    q.addBindValue(nonNull(cfg.defaultModel.trimmed()));
    q.addBindValue(cfg.isDefault ? 1 : 0);
    q.addBindValue(nonNull(cfg.createdAt));
    q.addBindValue(nonNull(cfg.updatedAt));
    q.exec();
    return cfg;
}

bool Storage::deleteProvider(const QString& id) {
    QSqlQuery q(db());
    q.prepare("DELETE FROM providers WHERE id=?");
    q.addBindValue(id);
    return q.exec() && q.numRowsAffected() > 0;
}

// ==================== Runs & Steps ====================
QString Storage::createRun(const QString& workflowId, const QString& workflowName, const QString& mode, const QJsonObject& inputData) {
    const QString rid = generateId("run");
    QSqlQuery q(db());
    q.prepare("INSERT INTO runs (id, workflow_id, workflow_name, mode, status, input_json, started_at) VALUES (?, ?, ?, ?, 'running', ?, ?)");
    q.addBindValue(rid);
    q.addBindValue(workflowId);
    q.addBindValue(workflowName);
    q.addBindValue(mode);
    q.addBindValue(dumpObj(inputData));
    q.addBindValue(utcNowIso());
    q.exec();
    return rid;
}

void Storage::appendStep(const QString& runId, const StepRecord& s) {
    QJsonArray fwArr;
    for (const auto& ln : s.firewallLog) fwArr.append(ln);

    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO run_steps (
            run_id, step_index, node_id, node_type, node_label, iteration, status,
            incoming_wire_id, firewall_log_json, raw_input_json, filtered_input_json,
            prompt_rendered, raw_output, parsed_output_json, routed_port,
            tokens_in, tokens_out, duration_ms, created_at
        ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
    )");
    q.addBindValue(nonNull(runId));
    q.addBindValue(s.stepIndex);
    q.addBindValue(nonNull(s.nodeId));
    q.addBindValue(nodeTypeToString(s.nodeType));
    q.addBindValue(nonNull(s.nodeLabel));
    q.addBindValue(s.iteration);
    q.addBindValue(nonNull(s.status.isEmpty() ? QString("completed") : s.status));
    q.addBindValue(nonNull(s.incomingWireId));
    q.addBindValue(QString::fromUtf8(QJsonDocument(fwArr).toJson(QJsonDocument::Compact)));
    q.addBindValue(dumpObj(s.rawInput));
    q.addBindValue(dumpObj(s.filteredInput));
    q.addBindValue(nonNull(s.promptRendered));
    q.addBindValue(nonNull(s.rawOutput));
    q.addBindValue(dumpObj(s.parsedOutput));
    q.addBindValue(nonNull(s.routedPort));
    q.addBindValue(s.tokensIn);
    q.addBindValue(s.tokensOut);
    q.addBindValue(s.durationMs);
    q.addBindValue(s.createdAt.isEmpty() ? utcNowIso() : s.createdAt);
    if (!q.exec()) {
        lastError_ = "appendStep: " + q.lastError().text();
    }

    QSqlQuery u(db());
    u.prepare("UPDATE runs SET total_steps = total_steps + 1, tokens_in = tokens_in + ?, tokens_out = tokens_out + ? WHERE id = ?");
    u.addBindValue(s.tokensIn);
    u.addBindValue(s.tokensOut);
    u.addBindValue(runId);
    u.exec();
}

void Storage::updateRunStatus(const QString& runId, const QString& status, const QJsonObject& finalOutput, const QString& error) {
    const bool done = (status == "completed" || status == "failed" || status == "stopped" || status == "interrupted");
    QSqlQuery q(db());
    q.prepare(R"(
        UPDATE runs SET
            status = ?,
            final_output_json = CASE WHEN ? != '{}' THEN ? ELSE final_output_json END,
            error = ?,
            finished_at = CASE WHEN ? != '' THEN ? ELSE finished_at END
        WHERE id = ?
    )");
    const QString outStr = dumpObj(finalOutput);
    const QString finStr = done ? utcNowIso() : QString("");
    q.addBindValue(nonNull(status));
    q.addBindValue(outStr);
    q.addBindValue(outStr);
    q.addBindValue(nonNull(error));
    q.addBindValue(finStr);
    q.addBindValue(finStr);
    q.addBindValue(nonNull(runId));
    if (!q.exec()) {
        lastError_ = "updateRunStatus: " + q.lastError().text();
    }
}

std::vector<RunRecord> Storage::listRuns(const QString& workflowId, int limit) const {
    std::vector<RunRecord> out;
    QSqlQuery q(db());
    if (!workflowId.isEmpty()) {
        q.prepare("SELECT id, workflow_id, workflow_name, mode, status, input_json, final_output_json, total_steps, tokens_in, tokens_out, error, started_at, finished_at FROM runs WHERE workflow_id=? ORDER BY started_at DESC LIMIT ?");
        q.addBindValue(workflowId);
        q.addBindValue(limit);
    } else {
        q.prepare("SELECT id, workflow_id, workflow_name, mode, status, input_json, final_output_json, total_steps, tokens_in, tokens_out, error, started_at, finished_at FROM runs ORDER BY started_at DESC LIMIT ?");
        q.addBindValue(limit);
    }
    q.exec();
    while (q.next()) {
        RunRecord r;
        r.id = q.value(0).toString();
        r.workflowId = q.value(1).toString();
        r.workflowName = q.value(2).toString();
        r.mode = q.value(3).toString();
        r.status = q.value(4).toString();
        r.inputData = parseObj(q.value(5).toString());
        r.finalOutput = parseObj(q.value(6).toString());
        r.totalSteps = q.value(7).toInt();
        r.tokensIn = q.value(8).toInt();
        r.tokensOut = q.value(9).toInt();
        r.error = q.value(10).toString();
        r.startedAt = q.value(11).toString();
        r.finishedAt = q.value(12).toString();
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<RunRecord> Storage::getRun(const QString& runId) const {
    QSqlQuery q(db());
    q.prepare("SELECT id, workflow_id, workflow_name, mode, status, input_json, final_output_json, total_steps, tokens_in, tokens_out, error, started_at, finished_at FROM runs WHERE id=?");
    q.addBindValue(runId);
    if (!q.exec() || !q.next()) return std::nullopt;

    RunRecord r;
    r.id = q.value(0).toString();
    r.workflowId = q.value(1).toString();
    r.workflowName = q.value(2).toString();
    r.mode = q.value(3).toString();
    r.status = q.value(4).toString();
    r.inputData = parseObj(q.value(5).toString());
    r.finalOutput = parseObj(q.value(6).toString());
    r.totalSteps = q.value(7).toInt();
    r.tokensIn = q.value(8).toInt();
    r.tokensOut = q.value(9).toInt();
    r.error = q.value(10).toString();
    r.startedAt = q.value(11).toString();
    r.finishedAt = q.value(12).toString();

    QSqlQuery sq(db());
    sq.prepare("SELECT step_index, node_id, node_type, node_label, iteration, status, incoming_wire_id, firewall_log_json, raw_input_json, filtered_input_json, prompt_rendered, raw_output, parsed_output_json, routed_port, tokens_in, tokens_out, duration_ms, created_at FROM run_steps WHERE run_id=? ORDER BY step_index ASC");
    sq.addBindValue(runId);
    sq.exec();
    while (sq.next()) {
        StepRecord s;
        s.stepIndex = sq.value(0).toInt();
        s.nodeId = sq.value(1).toString();
        s.nodeType = nodeTypeFromString(sq.value(2).toString());
        s.nodeLabel = sq.value(3).toString();
        s.iteration = sq.value(4).toInt();
        s.status = sq.value(5).toString();
        s.incomingWireId = sq.value(6).toString();
        const QJsonArray fwArr = QJsonDocument::fromJson(sq.value(7).toString().toUtf8()).array();
        for (const auto& v : fwArr) s.firewallLog << v.toString();
        s.rawInput = parseObj(sq.value(8).toString());
        s.filteredInput = parseObj(sq.value(9).toString());
        s.promptRendered = sq.value(10).toString();
        s.rawOutput = sq.value(11).toString();
        s.parsedOutput = parseObj(sq.value(12).toString());
        s.routedPort = sq.value(13).toString();
        s.tokensIn = sq.value(14).toInt();
        s.tokensOut = sq.value(15).toInt();
        s.durationMs = sq.value(16).toInt();
        s.createdAt = sq.value(17).toString();
        r.steps.push_back(std::move(s));
    }
    return r;
}

QString Storage::getSetting(const QString& key, const QString& defaultValue) const {
    QSqlQuery q(db());
    q.prepare("SELECT value FROM app_settings WHERE key=?");
    q.addBindValue(key);
    if (q.exec() && q.next()) return q.value(0).toString();
    return defaultValue;
}

void Storage::setSetting(const QString& key, const QString& value) {
    QSqlQuery q(db());
    q.prepare("INSERT INTO app_settings (key, value) VALUES (?, ?) "
              "ON CONFLICT(key) DO UPDATE SET value=excluded.value");
    q.addBindValue(nonNull(key));
    q.addBindValue(nonNull(value));
    q.exec();
}

// ==================== Projects ====================
std::vector<ProjectRecord> Storage::listProjects() const {
    std::vector<ProjectRecord> out;
    QSqlQuery q(db());
    if (!q.exec("SELECT id, name, workspace_path, created_at, updated_at FROM projects ORDER BY created_at ASC")) return out;
    while (q.next()) {
        out.push_back({q.value(0).toString(), q.value(1).toString(), q.value(2).toString(),
                       q.value(3).toString(), q.value(4).toString()});
    }
    return out;
}

ProjectRecord Storage::saveProject(ProjectRecord proj) {
    const QString now = utcNowIso();
    if (proj.id.isEmpty()) proj.id = generateId("proj");
    if (proj.createdAt.isEmpty()) proj.createdAt = now;
    proj.updatedAt = now;

    // CRITICAL: NEVER use INSERT OR REPLACE on parent tables with ON DELETE CASCADE children!
    // SQLite executes REPLACE as DELETE + INSERT, which silently cascade-wipes threads & messages.
    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO projects (id, name, workspace_path, created_at, updated_at)
        VALUES (?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            name=excluded.name,
            workspace_path=excluded.workspace_path,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(nonNull(proj.id));
    q.addBindValue(nonNull(proj.name));
    q.addBindValue(nonNull(proj.workspacePath));
    q.addBindValue(nonNull(proj.createdAt));
    q.addBindValue(nonNull(proj.updatedAt));
    q.exec();
    return proj;
}

bool Storage::deleteProject(const QString& id) {
    QSqlQuery q(db());
    q.prepare("DELETE FROM projects WHERE id=?");
    q.addBindValue(id);
    return q.exec();
}

// ==================== Threads ====================
std::vector<ThreadRecord> Storage::listThreads(const QString& projectId) const {
    std::vector<ThreadRecord> out;
    QSqlQuery q(db());
    if (projectId.isEmpty()) {
        q.prepare("SELECT id, project_id, title, workflow_id, run_mode, created_at, updated_at FROM threads ORDER BY updated_at DESC");
    } else {
        q.prepare("SELECT id, project_id, title, workflow_id, run_mode, created_at, updated_at FROM threads WHERE project_id=? ORDER BY updated_at DESC");
        q.addBindValue(projectId);
    }
    if (!q.exec()) return out;
    while (q.next()) {
        out.push_back({q.value(0).toString(), q.value(1).toString(), q.value(2).toString(),
                       q.value(3).toString(), q.value(4).toString(), q.value(5).toString(), q.value(6).toString()});
    }
    return out;
}

std::optional<ThreadRecord> Storage::getThread(const QString& id) const {
    QSqlQuery q(db());
    q.prepare("SELECT id, project_id, title, workflow_id, run_mode, created_at, updated_at FROM threads WHERE id=?");
    q.addBindValue(id);
    if (!q.exec() || !q.next()) return std::nullopt;
    return ThreadRecord{q.value(0).toString(), q.value(1).toString(), q.value(2).toString(),
                        q.value(3).toString(), q.value(4).toString(), q.value(5).toString(), q.value(6).toString()};
}

ThreadRecord Storage::saveThread(ThreadRecord thread) {
    const QString now = utcNowIso();
    if (thread.id.isEmpty()) thread.id = generateId("thr");
    if (thread.createdAt.isEmpty()) thread.createdAt = now;
    thread.updatedAt = now;

    // CRITICAL: Must use ON CONFLICT DO UPDATE (never INSERT OR REPLACE), otherwise
    // SQLite's DELETE+INSERT cascade-deletes all thread_messages, context_turns & context_state!
    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO threads (id, project_id, title, workflow_id, run_mode, created_at, updated_at)
        VALUES (?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            project_id=excluded.project_id,
            title=excluded.title,
            workflow_id=excluded.workflow_id,
            run_mode=excluded.run_mode,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(nonNull(thread.id));
    q.addBindValue(nonNull(thread.projectId));
    q.addBindValue(nonNull(thread.title));
    q.addBindValue(nonNull(thread.workflowId));
    q.addBindValue(nonNull(thread.runMode));
    q.addBindValue(nonNull(thread.createdAt));
    q.addBindValue(nonNull(thread.updatedAt));
    q.exec();
    return thread;
}

bool Storage::deleteThread(const QString& id) {
    QSqlQuery q(db());
    q.prepare("DELETE FROM threads WHERE id=?");
    q.addBindValue(id);
    return q.exec();
}

// ==================== Thread Messages ====================
std::vector<ThreadMessage> Storage::listThreadMessages(const QString& threadId) const {
    std::vector<ThreadMessage> out;
    QSqlQuery q(db());
    q.prepare("SELECT id, thread_id, role, kind, content, meta_json, created_at FROM thread_messages WHERE thread_id=? ORDER BY created_at ASC, rowid ASC");
    q.addBindValue(threadId);
    if (!q.exec()) return out;
    while (q.next()) {
        out.push_back({q.value(0).toString(), q.value(1).toString(), q.value(2).toString(),
                       q.value(3).toString(), q.value(4).toString(), parseObj(q.value(5).toString()),
                       q.value(6).toString()});
    }
    return out;
}

ThreadMessage Storage::appendThreadMessage(ThreadMessage msg) {
    if (msg.id.isEmpty()) msg.id = generateId("tmsg");
    if (msg.createdAt.isEmpty()) msg.createdAt = utcNowIso();

    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO thread_messages (id, thread_id, role, kind, content, meta_json, created_at)
        VALUES (?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            role=excluded.role,
            kind=excluded.kind,
            content=excluded.content,
            meta_json=excluded.meta_json
    )");
    q.addBindValue(nonNull(msg.id));
    q.addBindValue(nonNull(msg.threadId));
    q.addBindValue(nonNull(msg.role));
    q.addBindValue(nonNull(msg.kind));
    q.addBindValue(nonNull(msg.content));
    q.addBindValue(nonNull(dumpObj(msg.meta)));
    q.addBindValue(nonNull(msg.createdAt));
    q.exec();

    // Touch thread updated_at so most active thread floats to top of Codex sidebar
    QSqlQuery tq(db());
    tq.prepare("UPDATE threads SET updated_at=? WHERE id=?");
    tq.addBindValue(msg.createdAt);
    tq.addBindValue(msg.threadId);
    tq.exec();
    return msg;
}

bool Storage::clearThreadMessages(const QString& threadId) {
    QSqlQuery q(db());
    q.prepare("DELETE FROM thread_messages WHERE thread_id=?");
    q.addBindValue(threadId);
    const bool ok = q.exec();
    clearThreadContext(threadId);
    return ok;
}

// ==================== Universal Context & Residual Memory ====================

std::vector<ContextTurnRecord> Storage::listContextTurns(const QString& threadId) const {
    std::vector<ContextTurnRecord> out;
    if (threadId.isEmpty()) return out;
    QSqlQuery q(db());
    q.prepare("SELECT thread_id, turn_no, raw_json, folded, fold_note, raw_chars, created_at "
              "FROM context_turns WHERE thread_id=? ORDER BY turn_no ASC");
    q.addBindValue(threadId);
    if (!q.exec()) return out;
    while (q.next()) {
        ContextTurnRecord r;
        r.threadId = q.value(0).toString();
        r.turnNo = q.value(1).toInt();
        r.rawJson = parseObj(q.value(2).toString());
        r.folded = q.value(3).toInt() != 0;
        r.foldNote = q.value(4).toString();
        r.rawChars = q.value(5).toInt();
        r.createdAt = q.value(6).toString();
        out.push_back(std::move(r));
    }
    return out;
}

std::optional<ContextTurnRecord> Storage::getContextTurn(const QString& threadId, int turnNo) const {
    if (threadId.isEmpty() || turnNo <= 0) return std::nullopt;
    QSqlQuery q(db());
    q.prepare("SELECT thread_id, turn_no, raw_json, folded, fold_note, raw_chars, created_at "
              "FROM context_turns WHERE thread_id=? AND turn_no=?");
    q.addBindValue(threadId);
    q.addBindValue(turnNo);
    if (!q.exec() || !q.next()) return std::nullopt;
    ContextTurnRecord r;
    r.threadId = q.value(0).toString();
    r.turnNo = q.value(1).toInt();
    r.rawJson = parseObj(q.value(2).toString());
    r.folded = q.value(3).toInt() != 0;
    r.foldNote = q.value(4).toString();
    r.rawChars = q.value(5).toInt();
    r.createdAt = q.value(6).toString();
    return r;
}

bool Storage::saveContextTurn(const ContextTurnRecord& rec) {
    if (rec.threadId.isEmpty() || rec.turnNo <= 0) return false;
    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO context_turns (thread_id, turn_no, raw_json, folded, fold_note, raw_chars, created_at)
        VALUES (?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(thread_id, turn_no) DO UPDATE SET
            raw_json=excluded.raw_json,
            folded=excluded.folded,
            fold_note=excluded.fold_note,
            raw_chars=excluded.raw_chars
    )");
    q.addBindValue(nonNull(rec.threadId));
    q.addBindValue(rec.turnNo);
    q.addBindValue(nonNull(dumpObj(rec.rawJson)));
    q.addBindValue(rec.folded ? 1 : 0);
    q.addBindValue(nonNull(rec.foldNote));
    q.addBindValue(rec.rawChars);
    q.addBindValue(rec.createdAt.isEmpty() ? utcNowIso() : rec.createdAt);
    if (!q.exec()) {
        lastError_ = "saveContextTurn: " + q.lastError().text();
        return false;
    }
    return true;
}

bool Storage::updateContextTurnFold(const QString& threadId, int turnNo, bool folded, const QString& foldNote) {
    if (threadId.isEmpty() || turnNo <= 0) return false;
    QSqlQuery q(db());
    q.prepare("UPDATE context_turns SET folded=?, fold_note=? WHERE thread_id=? AND turn_no=?");
    q.addBindValue(folded ? 1 : 0);
    q.addBindValue(nonNull(foldNote));
    q.addBindValue(nonNull(threadId));
    q.addBindValue(turnNo);
    return q.exec();
}

bool Storage::clearThreadContext(const QString& threadId) {
    if (threadId.isEmpty()) return false;
    QSqlQuery q1(db());
    q1.prepare("DELETE FROM context_turns WHERE thread_id=?");
    q1.addBindValue(threadId);
    const bool ok1 = q1.exec();

    QSqlQuery q2(db());
    q2.prepare("DELETE FROM context_state WHERE thread_id=?");
    q2.addBindValue(threadId);
    const bool ok2 = q2.exec();
    return ok1 && ok2;
}

std::optional<ContextStateRecord> Storage::getContextState(const QString& threadId) const {
    if (threadId.isEmpty()) return std::nullopt;
    QSqlQuery q(db());
    q.prepare("SELECT thread_id, graph_json, compaction_summary, residual_diff, "
              "compacted_through_turn, compaction_count, updated_at "
              "FROM context_state WHERE thread_id=?");
    q.addBindValue(threadId);
    if (!q.exec() || !q.next()) return std::nullopt;
    ContextStateRecord r;
    r.threadId = q.value(0).toString();
    r.graphJson = parseObj(q.value(1).toString());
    r.compactionSummary = q.value(2).toString();
    r.residualDiff = q.value(3).toString();
    r.compactedThroughTurn = q.value(4).toInt();
    r.compactionCount = q.value(5).toInt();
    r.updatedAt = q.value(6).toString();
    return r;
}

bool Storage::saveContextState(const ContextStateRecord& rec) {
    if (rec.threadId.isEmpty()) return false;
    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO context_state (thread_id, graph_json, compaction_summary, residual_diff,
                                   compacted_through_turn, compaction_count, updated_at)
        VALUES (?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(thread_id) DO UPDATE SET
            graph_json=excluded.graph_json,
            compaction_summary=excluded.compaction_summary,
            residual_diff=excluded.residual_diff,
            compacted_through_turn=excluded.compacted_through_turn,
            compaction_count=excluded.compaction_count,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(nonNull(rec.threadId));
    q.addBindValue(nonNull(dumpObj(rec.graphJson)));
    q.addBindValue(nonNull(rec.compactionSummary));
    q.addBindValue(nonNull(rec.residualDiff));
    q.addBindValue(rec.compactedThroughTurn);
    q.addBindValue(rec.compactionCount);
    q.addBindValue(rec.updatedAt.isEmpty() ? utcNowIso() : rec.updatedAt);
    if (!q.exec()) {
        lastError_ = "saveContextState: " + q.lastError().text();
        return false;
    }
    return true;
}

std::vector<ProjectMemoryRecord> Storage::listProjectMemories(const QString& projectId, int limit) const {
    std::vector<ProjectMemoryRecord> out;
    if (projectId.isEmpty()) return out;
    QSqlQuery q(db());
    q.prepare("SELECT id, project_id, category, content, source_thread_id, pinned, created_at, updated_at "
              "FROM project_memories WHERE project_id=? ORDER BY pinned DESC, updated_at DESC LIMIT ?");
    q.addBindValue(projectId);
    q.addBindValue(qMax(1, limit));
    if (!q.exec()) return out;
    while (q.next()) {
        ProjectMemoryRecord r;
        r.id = q.value(0).toString();
        r.projectId = q.value(1).toString();
        r.category = q.value(2).toString();
        r.content = q.value(3).toString();
        r.sourceThreadId = q.value(4).toString();
        r.pinned = q.value(5).toInt() != 0;
        r.createdAt = q.value(6).toString();
        r.updatedAt = q.value(7).toString();
        out.push_back(std::move(r));
    }
    return out;
}

ProjectMemoryRecord Storage::saveProjectMemory(ProjectMemoryRecord rec) {
    const QString now = utcNowIso();
    if (rec.id.isEmpty()) rec.id = generateId("pmem");
    if (rec.category.trimmed().isEmpty()) rec.category = "pitfall";
    if (rec.createdAt.isEmpty()) rec.createdAt = now;
    rec.updatedAt = now;

    // Deduplicate identical memory content inside the same project
    if (!rec.projectId.isEmpty() && !rec.content.trimmed().isEmpty()) {
        QSqlQuery check(db());
        check.prepare("SELECT id, created_at FROM project_memories WHERE project_id=? AND content=? LIMIT 1");
        check.addBindValue(rec.projectId);
        check.addBindValue(rec.content.trimmed());
        if (check.exec() && check.next()) {
            rec.id = check.value(0).toString();
            rec.createdAt = check.value(1).toString();
        }
    }

    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO project_memories (id, project_id, category, content, source_thread_id, pinned, created_at, updated_at)
        VALUES (?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            category=excluded.category,
            content=excluded.content,
            source_thread_id=excluded.source_thread_id,
            pinned=excluded.pinned,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(nonNull(rec.id));
    q.addBindValue(nonNull(rec.projectId));
    q.addBindValue(nonNull(rec.category.trimmed()));
    q.addBindValue(nonNull(rec.content.trimmed()));
    q.addBindValue(nonNull(rec.sourceThreadId));
    q.addBindValue(rec.pinned ? 1 : 0);
    q.addBindValue(nonNull(rec.createdAt));
    q.addBindValue(nonNull(rec.updatedAt));
    q.exec();
    return rec;
}

bool Storage::deleteProjectMemory(const QString& id) {
    QSqlQuery q(db());
    q.prepare("DELETE FROM project_memories WHERE id=?");
    q.addBindValue(id);
    return q.exec() && q.numRowsAffected() > 0;
}

bool Storage::clearProjectMemories(const QString& projectId) {
    if (projectId.isEmpty()) return false;
    QSqlQuery q(db());
    q.prepare("DELETE FROM project_memories WHERE project_id=?");
    q.addBindValue(projectId);
    return q.exec();
}

// ==================== Standalone Tool Library — Custom Tools ====================
namespace {

CustomToolRecord rowToCustomTool(const QSqlQuery& q) {
    CustomToolRecord r;
    r.id = q.value(0).toString();
    r.name = q.value(1).toString();
    r.titleZh = q.value(2).toString();
    r.description = q.value(3).toString();
    r.category = q.value(4).toString();
    const QJsonArray tagsArr = QJsonDocument::fromJson(q.value(5).toString().toUtf8()).array();
    for (const auto& v : tagsArr) {
        const QString s = v.toString().trimmed();
        if (!s.isEmpty()) r.tags << s;
    }
    r.kind = q.value(6).toString();
    r.commandTemplate = q.value(7).toString();
    r.httpMethod = q.value(8).toString();
    r.httpUrlTemplate = q.value(9).toString();
    r.httpHeadersJson = q.value(10).toString();
    r.httpBodyTemplate = q.value(11).toString();
    r.paramsSchemaJson = q.value(12).toString();
    r.safetyLevel = q.value(13).toString();
    r.timeoutMs = q.value(14).toInt();
    r.enabled = q.value(15).toInt() != 0;
    r.alwaysLoaded = q.value(16).toInt() != 0;
    r.approvalOverride = q.value(17).toString();
    r.createdAt = q.value(18).toString();
    r.updatedAt = q.value(19).toString();
    if (r.category.isEmpty()) r.category = "custom";
    if (r.kind != "http") r.kind = "shell";
    if (r.httpMethod.isEmpty()) r.httpMethod = "GET";
    if (r.safetyLevel.isEmpty()) r.safetyLevel = "readonly";
    if (r.approvalOverride.isEmpty()) r.approvalOverride = "inherit";
    if (r.timeoutMs <= 0) r.timeoutMs = 30000;
    return r;
}

} // namespace

std::vector<CustomToolRecord> Storage::listCustomTools() const {
    std::vector<CustomToolRecord> out;
    QSqlQuery q(db());
    q.exec("SELECT id, name, title_zh, description, category, tags_json, kind, command_template, "
           "http_method, http_url_template, http_headers_json, http_body_template, params_schema_json, "
           "safety_level, timeout_ms, enabled, always_loaded, approval_override, created_at, updated_at "
           "FROM custom_tools ORDER BY updated_at DESC");
    while (q.next()) {
        out.push_back(rowToCustomTool(q));
    }
    return out;
}

std::optional<CustomToolRecord> Storage::getCustomTool(const QString& id) const {
    if (id.isEmpty()) return std::nullopt;
    QSqlQuery q(db());
    q.prepare("SELECT id, name, title_zh, description, category, tags_json, kind, command_template, "
              "http_method, http_url_template, http_headers_json, http_body_template, params_schema_json, "
              "safety_level, timeout_ms, enabled, always_loaded, approval_override, created_at, updated_at "
              "FROM custom_tools WHERE id=?");
    q.addBindValue(id);
    if (!q.exec() || !q.next()) return std::nullopt;
    return rowToCustomTool(q);
}

std::optional<CustomToolRecord> Storage::getCustomToolByName(const QString& name) const {
    if (name.trimmed().isEmpty()) return std::nullopt;
    QSqlQuery q(db());
    q.prepare("SELECT id, name, title_zh, description, category, tags_json, kind, command_template, "
              "http_method, http_url_template, http_headers_json, http_body_template, params_schema_json, "
              "safety_level, timeout_ms, enabled, always_loaded, approval_override, created_at, updated_at "
              "FROM custom_tools WHERE LOWER(name)=LOWER(?)");
    q.addBindValue(name.trimmed());
    if (!q.exec() || !q.next()) return std::nullopt;
    return rowToCustomTool(q);
}

CustomToolRecord Storage::saveCustomTool(CustomToolRecord rec) {
    const QString now = utcNowIso();
    if (rec.id.isEmpty()) rec.id = generateId("tool");
    rec.name = rec.name.trimmed();
    if (rec.name.isEmpty()) rec.name = rec.id;
    if (rec.titleZh.trimmed().isEmpty()) rec.titleZh = rec.name;
    if (rec.category.trimmed().isEmpty()) rec.category = "custom";
    if (rec.kind != "http") rec.kind = "shell";
    if (rec.httpMethod.trimmed().isEmpty()) rec.httpMethod = "GET";
    if (rec.safetyLevel.trimmed().isEmpty()) rec.safetyLevel = "readonly";
    if (rec.approvalOverride.trimmed().isEmpty()) rec.approvalOverride = "inherit";
    rec.timeoutMs = qBound(1000, rec.timeoutMs, 120000);
    if (rec.createdAt.isEmpty()) {
        if (const auto ex = getCustomTool(rec.id)) rec.createdAt = ex->createdAt;
        else rec.createdAt = now;
    }
    rec.updatedAt = now;

    QJsonArray tagsArr;
    for (const QString& t : rec.tags) {
        if (!t.trimmed().isEmpty()) tagsArr.append(t.trimmed());
    }
    const QString tagsJson = QString::fromUtf8(QJsonDocument(tagsArr).toJson(QJsonDocument::Compact));

    QSqlQuery q(db());
    q.prepare(R"(
        INSERT INTO custom_tools (
            id, name, title_zh, description, category, tags_json, kind, command_template,
            http_method, http_url_template, http_headers_json, http_body_template, params_schema_json,
            safety_level, timeout_ms, enabled, always_loaded, approval_override, created_at, updated_at
        ) VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?)
        ON CONFLICT(id) DO UPDATE SET
            name=excluded.name,
            title_zh=excluded.title_zh,
            description=excluded.description,
            category=excluded.category,
            tags_json=excluded.tags_json,
            kind=excluded.kind,
            command_template=excluded.command_template,
            http_method=excluded.http_method,
            http_url_template=excluded.http_url_template,
            http_headers_json=excluded.http_headers_json,
            http_body_template=excluded.http_body_template,
            params_schema_json=excluded.params_schema_json,
            safety_level=excluded.safety_level,
            timeout_ms=excluded.timeout_ms,
            enabled=excluded.enabled,
            always_loaded=excluded.always_loaded,
            approval_override=excluded.approval_override,
            updated_at=excluded.updated_at
    )");
    q.addBindValue(nonNull(rec.id));
    q.addBindValue(nonNull(rec.name));
    q.addBindValue(nonNull(rec.titleZh.trimmed()));
    q.addBindValue(nonNull(rec.description.trimmed()));
    q.addBindValue(nonNull(rec.category.trimmed()));
    q.addBindValue(tagsJson);
    q.addBindValue(nonNull(rec.kind));
    q.addBindValue(nonNull(rec.commandTemplate));
    q.addBindValue(nonNull(rec.httpMethod.trimmed().toUpper()));
    q.addBindValue(nonNull(rec.httpUrlTemplate.trimmed()));
    q.addBindValue(nonNull(rec.httpHeadersJson.trimmed().isEmpty() ? QString("{}") : rec.httpHeadersJson.trimmed()));
    q.addBindValue(nonNull(rec.httpBodyTemplate));
    q.addBindValue(nonNull(rec.paramsSchemaJson.trimmed().isEmpty() ? QString("{\"type\":\"object\",\"properties\":{}}") : rec.paramsSchemaJson.trimmed()));
    q.addBindValue(nonNull(rec.safetyLevel));
    q.addBindValue(rec.timeoutMs);
    q.addBindValue(rec.enabled ? 1 : 0);
    q.addBindValue(rec.alwaysLoaded ? 1 : 0);
    q.addBindValue(nonNull(rec.approvalOverride));
    q.addBindValue(nonNull(rec.createdAt));
    q.addBindValue(nonNull(rec.updatedAt));
    if (!q.exec()) {
        lastError_ = "saveCustomTool: " + q.lastError().text();
    }
    return rec;
}

bool Storage::deleteCustomTool(const QString& id) {
    QSqlQuery q(db());
    q.prepare("DELETE FROM custom_tools WHERE id=?");
    q.addBindValue(id);
    return q.exec() && q.numRowsAffected() > 0;
}

} // namespace af
