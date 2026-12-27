#pragma once

#include <QColor>
#include <QJsonArray>
#include <QJsonObject>
#include <QPointF>
#include <QString>
#include <QStringList>
#include <vector>

namespace af {

enum class NodeType {
    Start,
    Orchestrator,
    Agent,
    Critic,
    Condition,
    Loop,
    Tool,
    HumanGate,
    Output
};

QString nodeTypeToString(NodeType t);
NodeType nodeTypeFromString(const QString& s);
bool isPromptNodeType(NodeType t);

struct PortMeta {
    QString id;
    QString label;
    QColor color;
};

struct NodeMeta {
    NodeType type = NodeType::Agent;
    QString category; // "agents" | "control" | "tools"
    QString displayName;
    QString shortDesc;
    QString badgeIcon;
    QColor color;
    QColor softBg;
    QColor border;
    bool hasInput = true;
    std::vector<PortMeta> outputs;
};

struct InnerBlockMeta {
    QString kind;
    QString badge;
    QString label;
    QColor color;
    QColor bg;
    QString placeholder;
};

struct ProviderPreset {
    QString name;
    QString providerType; // "openai_compat" | "gemini" | "anthropic"
    QString baseUrl;
    QString defaultModel;
};

const std::vector<NodeMeta>& allNodeMetas();
const NodeMeta& nodeMeta(NodeType type);
const std::vector<InnerBlockMeta>& innerBlockMetas();
const InnerBlockMeta& innerBlockMeta(const QString& kind);
const std::vector<ProviderPreset>& providerPresets();

QString generateId(const QString& prefix);
QString utcNowIso();
QString maskSecret(const QString& secret);

// ==================== Domain Value Structs (Pure RAII, Zero Raw Pointers) ====================

struct ThinkingBlock {
    QString id;
    QString kind = "thinking"; // role | goal | thinking | input_guide | boundary | output_protocol | example
    QString title;
    QString content;
    bool enabled = true;

    QJsonObject toJson() const;
    static ThinkingBlock fromJson(const QJsonObject& obj);
};

struct JsonFieldSpec {
    QString name;
    QString type = "string"; // string | boolean | number | array | object
    QString desc;

    QJsonObject toJson() const;
    static JsonFieldSpec fromJson(const QJsonObject& obj);
};

struct ConditionRule {
    QString id;
    QString field = "prev.json.passed";
    QString op = "=="; // == | != | > | >= | < | <= | contains | not_contains | truthy | falsy
    QString value = "true";

    QJsonObject toJson() const;
    static ConditionRule fromJson(const QJsonObject& obj);
};

struct WireFirewall {
    QString label;
    QString color = "#64748B";
    bool stripThinking = false;
    QString delimiter = "===交付===";
    bool zeroHistory = false;
    QString whitelistFields; // comma-separated
    QString dropFields;      // comma-separated
    QString framingPrefix;

    QJsonObject toJson() const;
    static WireFirewall fromJson(const QJsonObject& obj);
};

struct NodeSpec {
    QString id;
    NodeType type = NodeType::Agent;
    QPointF position{0.0, 0.0};

    QString label;
    QString agentSlug;
    QString description;

    // Start
    QString defaultInput;

    // Prompt / Agent / Critic / Orchestrator
    QString promptMode = "blocks"; // "blocks" | "raw"
    QString rawPrompt;
    std::vector<ThinkingBlock> blocks;
    bool zeroHistory = false;
    QString outputMode = "text"; // "text" | "delimiter" | "json"
    QString outputDelimiter = "===交付===";
    std::vector<JsonFieldSpec> jsonFields;
    QString userPromptTemplate;

    // Model Routing
    QString providerId;
    QString modelOverride;
    double temperature = 0.7;
    int maxTokens = 2048;

    // Orchestrator
    QString orchestratorMode = "rule"; // "rule" | "llm"
    int maxRetries = 3;

    // Critic Sandbox
    int sandboxRejectRounds = 1;

    // Condition
    QString combinator = "all"; // "all" | "any"
    std::vector<ConditionRule> rules;

    // Loop
    QString loopMode = "fixed"; // "fixed" | "list"
    int loopCount = 3;
    QString itemsPath = "prev.json.items";
    int maxIterations = 10;

    // Tool
    QString toolMode = "python_check"; // "python_check" | "http_request" | "text_transform"
    int minChars = 0;
    int maxChars = 5000;
    QString forbiddenWords;
    bool mustBeJson = false;
    QString httpMethod = "POST";
    QString httpUrl;
    QString httpBody = "{\"text\": \"{{prev.deliverable}}\"}";
    QString transformTemplate = "{{prev.deliverable}}";

    // Human Gate
    QString gatePrompt = "请审阅当前阶段产出，决定放行继续还是附意见打回：";
    bool sandboxAutoApprove = false;

    QJsonObject toJson() const;
    static NodeSpec fromJson(const QJsonObject& obj);
};

struct WireSpec {
    QString id;
    QString sourceNodeId;
    QString sourcePort = "out";
    QString targetNodeId;
    QString targetPort = "in";
    WireFirewall firewall;

    QJsonObject toJson() const;
    static WireSpec fromJson(const QJsonObject& obj);
};

struct WorkflowGraph {
    std::vector<NodeSpec> nodes;
    std::vector<WireSpec> wires;

    const NodeSpec* findNode(const QString& id) const;
    NodeSpec* findNode(const QString& id);
    const WireSpec* findWire(const QString& id) const;
    WireSpec* findWire(const QString& id);

    QJsonObject toJson() const;
    static WorkflowGraph fromJson(const QJsonObject& obj);
};

struct WorkflowRecord {
    QString id;
    QString name;
    QString description;
    WorkflowGraph graph;
    QString createdAt;
    QString updatedAt;
};

struct BlueprintSpec {
    QString id;
    QString name;
    QString description;
    NodeType nodeType = NodeType::Agent;
    QString color = "#4F46E5";
    NodeSpec nodeTemplate;
    QString createdAt;
    QString updatedAt;
};

struct ProviderConfig {
    QString id;
    QString name;
    QString providerType = "openai_compat"; // openai_compat | gemini | anthropic
    QString baseUrl;
    QString apiKey;
    QString defaultModel;
    bool isDefault = false;
    QString createdAt;
    QString updatedAt;
};

struct StepRecord {
    int stepIndex = 0;
    QString nodeId;
    NodeType nodeType = NodeType::Agent;
    QString nodeLabel;
    int iteration = 1;
    QString status = "completed";
    QString incomingWireId;
    QStringList firewallLog;
    QJsonObject rawInput;
    QJsonObject filteredInput;
    QString promptRendered;
    QString rawOutput;
    QString imagePath; // Optional local PNG screenshot captured by browser_inspect / computer_use / view_image
    QJsonObject parsedOutput;
    QString routedPort;
    int tokensIn = 0;
    int tokensOut = 0;
    int durationMs = 0;
    QString createdAt;
};

struct RunRecord {
    QString id;
    QString workflowId;
    QString workflowName;
    QString mode = "sandbox"; // "sandbox" | "live"
    QString status = "running"; // running | waiting_human | completed | failed | stopped
    QJsonObject inputData;
    QJsonObject finalOutput;
    int totalSteps = 0;
    int tokensIn = 0;
    int tokensOut = 0;
    QString error;
    QString startedAt;
    QString finishedAt;
    std::vector<StepRecord> steps;
};

struct HumanWaitPayload {
    QString kind = "approval"; // "approval" | "ask_user" | "supervisor"
    QString nodeId;
    QString nodeLabel;
    QString prompt;
    QString preview;
    QStringList options;
    QJsonObject lastVerdict;
};

struct HumanDecision {
    bool approved = true;
    QString feedback;
    QString editedText;
};

struct ProjectRecord {
    QString id;
    QString name;
    QString workspacePath;
    QString createdAt;
    QString updatedAt;
};

struct ThreadRecord {
    QString id;
    QString projectId;
    QString title;
    QString workflowId;
    QString runMode = "sandbox"; // "sandbox" | "live"
    QString createdAt;
    QString updatedAt;
};

struct ThreadMessage {
    QString id;
    QString threadId;
    QString role = "user";   // "user" | "assistant" | "system"
    QString kind = "text";   // "text" | "run" | "patch" | "audit"
    QString content;
    QJsonObject meta;
    QString createdAt;
};

// Universal Context Self-Management & Residual Memory Records (persisted in SQLite)
struct ContextTurnRecord {
    QString threadId;
    int turnNo = 0;
    QJsonObject rawJson;     // Full lossless turn: assistantText, toolCalls[], toolResults[]
    bool folded = false;
    QString foldNote;
    int rawChars = 0;
    QString createdAt;
};

struct ContextStateRecord {
    QString threadId;
    QJsonObject graphJson;        // Editable working graph (Self-Context)
    QString compactionSummary;    // Stage-1 skeleton handoff summary
    QString residualDiff;         // Stage-2 decoupled residual diff (REMORY-style high-fidelity omissions)
    int compactedThroughTurn = 0; // All turns <= this have been folded into checkpoint (still restorable via unfold_turn)
    int compactionCount = 0;
    QString updatedAt;
};

struct ProjectMemoryRecord {
    QString id;
    QString projectId;
    QString category = "pitfall"; // "pitfall" | "convention" | "command" | "architecture"
    QString content;
    QString sourceThreadId;
    bool pinned = false;
    QString createdAt;
    QString updatedAt;
};

// Rich typed context chip attached in the composer (Files, Folders, Skills, URLs, Live Browser, @Nodes)
struct ComposerContextItem {
    QString kind;   // "file" | "folder" | "skill" | "url" | "browser" | "node"
    QString label;  // short chip text
    QString value;  // absolute path, URL, or nodeId
    QString extra;  // optional summary / source label
};

struct SkillEntry {
    QString name;
    QString description;
    QString filePath;
    QString source;      // "已安装" | "工作区" | "插件" | "全局" | "导入"
    QString installDir;  // Root folder under <dataDir>/skills/<slug> if user-installed (enables 1-click uninstall)
    QString sourceUrl;   // Optional GitHub URL or origin recorded in .agentflow_origin.json
};

struct McpServerConfig {
    QString id;
    QString name;
    QString transport = "stdio"; // "stdio" | "http"
    QString commandOrUrl;
    QString args;                // Human-readable joined args (backward compatible)
    QStringList argsList;        // Exact argv array (preferred when non-empty)
    QString cwd;                 // Optional working directory for stdio server
    QString envJson;             // Optional JSON object {"KEY":"VALUE"} (DPAPI-protected at rest)
    QString headersJson;         // Optional JSON object {"Authorization":"Bearer ..."} for HTTP (DPAPI-protected at rest)
    QString sourceUrl;           // Optional origin (GitHub URL / "json" / "local")
    QString installDir;          // Optional installed extension directory under <dataDir>/extensions/
    QString approvalOverride = "inherit"; // "inherit" | "auto" | "ask" | "deny"
    bool enabled = true;
};

// Cached tool schema discovered from a connected MCP server via tools/list
struct McpCachedTool {
    QString serverId;
    QString serverName;
    QString toolName;            // Original MCP tool name (e.g. "open_binary")
    QString qualifiedName;       // LLM-safe unique name (e.g. "mcp__rea__open_binary", <=64 chars)
    QString description;
    QJsonObject inputSchema;
    QString safetyLevel = "workspace_write"; // "readonly" (readOnlyHint) | "workspace_write" | "high_risk" (destructiveHint)
};

// User-registered Custom Tool persisted in SQLite (CLI/PowerShell or HTTP/Webhook)
struct CustomToolRecord {
    QString id;
    QString name;                      // snake_case identifier used by LLM tool calling
    QString titleZh;                   // human-friendly title
    QString description;               // capability description indexed by search_tools
    QString category = "custom";       // "custom" | "workspace" | "system" | "web" | "context"
    QStringList tags;                  // extra search keywords (Chinese/English)
    QString kind = "shell";            // "shell" | "http"
    QString commandTemplate;           // shell: command template with {{arg}} placeholders + AF_TOOL_ARGS_JSON env
    QString httpMethod = "GET";        // http: GET | POST | PUT | DELETE
    QString httpUrlTemplate;           // http: URL with {{arg}} placeholders
    QString httpHeadersJson;           // http: JSON object of headers
    QString httpBodyTemplate;          // http: optional request body template
    QString paramsSchemaJson;          // JSON Schema object for tool parameters
    QString safetyLevel = "readonly";  // "readonly" | "workspace_write" | "high_risk"
    int timeoutMs = 30000;
    bool enabled = true;
    bool alwaysLoaded = false;         // false = zero-preload on-demand discovery (default)
    QString approvalOverride = "inherit"; // "inherit" | "auto" | "ask" | "deny"
    QString createdAt;
    QString updatedAt;
};

// Per-tool management policy override (for built-in tools, persisted in app_settings)
struct ToolPolicyRecord {
    bool enabled = true;
    bool alwaysLoaded = false;            // false = agent self-discovers via search_tools (zero preload!)
    QString approvalOverride = "inherit"; // "inherit" | "auto" | "ask" | "deny"
};

NodeSpec createDefaultNode(NodeType type, const QPointF& pos = QPointF(240, 180));

} // namespace af
