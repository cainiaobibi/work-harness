#include "core/Models.h"

#include <QDateTime>
#include <QRandomGenerator>
#include <QUuid>

namespace af {

QString nodeTypeToString(NodeType t) {
    switch (t) {
        case NodeType::Start: return "start";
        case NodeType::Orchestrator: return "orchestrator";
        case NodeType::Agent: return "agent";
        case NodeType::Critic: return "critic";
        case NodeType::Condition: return "condition";
        case NodeType::Loop: return "loop";
        case NodeType::Tool: return "tool";
        case NodeType::HumanGate: return "human_gate";
        case NodeType::Output: return "output";
    }
    return "agent";
}

NodeType nodeTypeFromString(const QString& s) {
    if (s == "start") return NodeType::Start;
    if (s == "orchestrator") return NodeType::Orchestrator;
    if (s == "agent") return NodeType::Agent;
    if (s == "critic") return NodeType::Critic;
    if (s == "condition") return NodeType::Condition;
    if (s == "loop") return NodeType::Loop;
    if (s == "tool") return NodeType::Tool;
    if (s == "human_gate") return NodeType::HumanGate;
    if (s == "output") return NodeType::Output;
    return NodeType::Agent;
}

bool isPromptNodeType(NodeType t) {
    return t == NodeType::Orchestrator || t == NodeType::Agent || t == NodeType::Critic;
}

const std::vector<NodeMeta>& allNodeMetas() {
    static const std::vector<NodeMeta> metas = {
        {
            NodeType::Orchestrator, "agents", "总控裁决",
            "发起调度与最终裁决", "",
            QColor("#F79009"), QColor("#FFFAEB"), QColor("#EAECF0"), true,
            {
                {"dispatch", "发起调度", QColor("#155EEF")},
                {"retry", "打回重派", QColor("#F04438")},
                {"pass", "直接通过", QColor("#12B76A")},
                {"escalate", "超限升级", QColor("#F79009")},
            }
        },
        {
            NodeType::Agent, "agents", "思考型 Agent",
            "积木拼装思考与产出", "",
            QColor("#155EEF"), QColor("#EFF4FF"), QColor("#EAECF0"), true,
            {
                {"out", "交付内容", QColor("#155EEF")},
            }
        },
        {
            NodeType::Critic, "agents", "零历史红队",
            "隔离草稿、只问不代写", "",
            QColor("#F04438"), QColor("#FEF3F2"), QColor("#EAECF0"), true,
            {
                {"verdict", "上报结果", QColor("#F79009")},
                {"pass", "直接放行", QColor("#12B76A")},
                {"reject", "直接打回", QColor("#F04438")},
            }
        },
        {
            NodeType::Start, "control", "开始",
            "注入初始任务并启动", "",
            QColor("#12B76A"), QColor("#ECFDF3"), QColor("#EAECF0"), false,
            {
                {"out", "输出", QColor("#155EEF")},
            }
        },
        {
            NodeType::Condition, "control", "条件分支",
            "IF / ELSE 判断走向", "",
            QColor("#06AED4"), QColor("#ECFDFF"), QColor("#EAECF0"), true,
            {
                {"true", "IF 满足", QColor("#12B76A")},
                {"false", "ELSE 否则", QColor("#F04438")},
            }
        },
        {
            NodeType::Loop, "control", "循环迭代",
            "重复或遍历列表汇总", "",
            QColor("#7A5AF8"), QColor("#F4F3FF"), QColor("#EAECF0"), true,
            {
                {"body", "循环体", QColor("#7A5AF8")},
                {"done", "全部完成", QColor("#12B76A")},
            }
        },
        {
            NodeType::HumanGate, "control", "人工审批",
            "暂停等待审阅放行", "",
            QColor("#EE46BC"), QColor("#FDF2FA"), QColor("#EAECF0"), true,
            {
                {"approve", "审批放行", QColor("#12B76A")},
                {"reject", "打回修改", QColor("#F04438")},
            }
        },
        {
            NodeType::Output, "control", "结束输出",
            "定格最终交付成果", "",
            QColor("#0E9384"), QColor("#F0FDF9"), QColor("#EAECF0"), true,
            {}
        },
        {
            NodeType::Tool, "tools", "工具校验",
            "0-Token 规则与 HTTP", "",
            QColor("#2E90FA"), QColor("#EFF8FF"), QColor("#EAECF0"), true,
            {
                {"pass", "通过", QColor("#12B76A")},
                {"fail", "失败", QColor("#F04438")},
            }
        }
    };
    return metas;
}

const NodeMeta& nodeMeta(NodeType type) {
    for (const auto& m : allNodeMetas()) {
        if (m.type == type) return m;
    }
    return allNodeMetas()[1];
}

const std::vector<InnerBlockMeta>& innerBlockMetas() {
    static const std::vector<InnerBlockMeta> list = {
        {"role", "", "角色视角", QColor("#7A5AF8"), QColor("#FFFFFF"), "你是谁？站在什么立场和感官视角看眼前任务？"},
        {"goal", "", "核心目标", QColor("#155EEF"), QColor("#FFFFFF"), "这一步不可替代的核心产出是什么？"},
        {"thinking", "", "思考提问", QColor("#2E90FA"), QColor("#FFFFFF"), "动笔或审校前先自问一句大白话（纯思考引导，不堆死板禁词）…"},
        {"input_guide", "", "输入关注", QColor("#06AED4"), QColor("#FFFFFF"), "重点读取上游送来的哪些事实与锚点？"},
        {"boundary", "", "隔离边界", QColor("#F79009"), QColor("#FFFFFF"), "绝不越权做什么？绝不偷看或代写什么？"},
        {"output_protocol", "", "交付约定", QColor("#12B76A"), QColor("#FFFFFF"), "交付给下游时应保持什么体量与纯净结构？"},
        {"example", "", "标杆参照", QColor("#EE46BC"), QColor("#FFFFFF"), "写完后对照哪类真实人类标杆读感核查一遍？"},
    };
    return list;
}

const InnerBlockMeta& innerBlockMeta(const QString& kind) {
    for (const auto& m : innerBlockMetas()) {
        if (m.kind == kind) return m;
    }
    return innerBlockMetas()[2];
}

const std::vector<ProviderPreset>& providerPresets() {
    static const std::vector<ProviderPreset> presets = {
        {"OpenAI (官方)", "openai_compat", "https://api.openai.com/v1", "gpt-4o-mini"},
        {"DeepSeek", "openai_compat", "https://api.deepseek.com/v1", "deepseek-chat"},
        {"Google Gemini", "gemini", "https://generativelanguage.googleapis.com/v1beta", "gemini-2.5-flash"},
        {"Anthropic Claude", "anthropic", "https://api.anthropic.com/v1", "claude-3-7-sonnet-latest"},
        {"通义千问 DashScope", "openai_compat", "https://dashscope.aliyuncs.com/compatible-mode/v1", "qwen-plus"},
        {"硅基流动 SiliconFlow", "openai_compat", "https://api.siliconflow.cn/v1", "deepseek-ai/DeepSeek-V3"},
        {"本地 Ollama", "openai_compat", "http://127.0.0.1:11434/v1", "qwen2.5:14b"},
    };
    return presets;
}

QString generateId(const QString& prefix) {
    const QString raw = QUuid::createUuid().toString(QUuid::Id128).left(10);
    return prefix + "_" + raw;
}

QString utcNowIso() {
    return QDateTime::currentDateTimeUtc().toString(Qt::ISODate);
}

QString maskSecret(const QString& secret) {
    if (secret.isEmpty()) return {};
    if (secret.size() <= 8) return QString(secret.size(), QChar(0x2022));
    return secret.left(4) + "••••" + secret.right(4);
}

// ==================== JSON Serialization ====================

QJsonObject ThinkingBlock::toJson() const {
    return {
        {"id", id},
        {"kind", kind},
        {"title", title},
        {"content", content},
        {"enabled", enabled}
    };
}

ThinkingBlock ThinkingBlock::fromJson(const QJsonObject& obj) {
    ThinkingBlock b;
    b.id = obj.value("id").toString(generateId("blk"));
    b.kind = obj.value("kind").toString("thinking");
    b.title = obj.value("title").toString();
    b.content = obj.value("content").toString();
    b.enabled = obj.value("enabled").toBool(true);
    return b;
}

QJsonObject JsonFieldSpec::toJson() const {
    return {{"name", name}, {"type", type}, {"desc", desc}};
}

JsonFieldSpec JsonFieldSpec::fromJson(const QJsonObject& obj) {
    JsonFieldSpec f;
    f.name = obj.value("name").toString();
    f.type = obj.value("type").toString("string");
    f.desc = obj.value("desc").toString();
    return f;
}

QJsonObject ConditionRule::toJson() const {
    return {{"id", id}, {"field", field}, {"op", op}, {"value", value}};
}

ConditionRule ConditionRule::fromJson(const QJsonObject& obj) {
    ConditionRule r;
    r.id = obj.value("id").toString(generateId("rule"));
    r.field = obj.value("field").toString("prev.json.passed");
    r.op = obj.value("op").toString(obj.value("operator").toString("=="));
    r.value = obj.value("value").toString("true");
    return r;
}

QJsonObject StartInputField::toJson() const {
    return {
        {"name", name},
        {"label", label},
        {"type", type},
        {"default_value", defaultValue},
        {"required", required}
    };
}

StartInputField StartInputField::fromJson(const QJsonObject& obj) {
    StartInputField f;
    f.name = obj.value("name").toString().trimmed();
    f.label = obj.value("label").toString(f.name);
    f.type = obj.value("type").toString("string").trimmed().toLower();
    if (f.type != "integer" && f.type != "number" && f.type != "boolean") f.type = "string";
    f.defaultValue = obj.value("default_value").toString(obj.value("default").toString());
    f.required = obj.value("required").toBool(false);
    return f;
}

QJsonObject ToolRef::toJson() const {
    return {
        {"kind", kind},
        {"plugin_slug", pluginSlug},
        {"server_key", serverKey},
        {"tool_name", toolName}
    };
}

ToolRef ToolRef::fromJson(const QJsonObject& obj) {
    ToolRef r;
    r.kind = obj.value("kind").toString().trimmed().toLower();
    r.pluginSlug = obj.value("plugin_slug").toString(obj.value("pluginSlug").toString()).trimmed();
    r.serverKey = obj.value("server_key").toString(obj.value("serverKey").toString()).trimmed();
    r.toolName = obj.value("tool_name").toString(obj.value("toolName").toString()).trimmed();
    return r;
}

QJsonObject WireFirewall::toJson() const {
    return {
        {"label", label},
        {"color", color},
        {"strip_thinking", stripThinking},
        {"delimiter", delimiter},
        {"zero_history", zeroHistory},
        {"whitelist_fields", whitelistFields},
        {"drop_fields", dropFields},
        {"framing_prefix", framingPrefix}
    };
}

WireFirewall WireFirewall::fromJson(const QJsonObject& obj) {
    WireFirewall fw;
    fw.label = obj.value("label").toString();
    fw.color = obj.value("color").toString("#64748B");
    fw.stripThinking = obj.value("strip_thinking").toBool(false);
    fw.delimiter = obj.value("delimiter").toString("===交付===");
    fw.zeroHistory = obj.value("zero_history").toBool(false);
    fw.whitelistFields = obj.value("whitelist_fields").toString();
    fw.dropFields = obj.value("drop_fields").toString();
    fw.framingPrefix = obj.value("framing_prefix").toString();
    return fw;
}

QJsonObject NodeSpec::toJson() const {
    QJsonArray blkArr;
    for (const auto& b : blocks) blkArr.append(b.toJson());
    QJsonArray jfArr;
    for (const auto& f : jsonFields) jfArr.append(f.toJson());
    QJsonArray rArr;
    for (const auto& r : rules) rArr.append(r.toJson());
    QJsonArray inFieldsArr;
    for (const auto& f : inputFields) inFieldsArr.append(f.toJson());
    QJsonArray allowedPluginsArr;
    for (const auto& p : allowedPlugins) allowedPluginsArr.append(p);
    QJsonArray allowedToolsArr;
    for (const auto& t : allowedTools) allowedToolsArr.append(t.toJson());

    return {
        {"id", id},
        {"type", nodeTypeToString(type)},
        {"x", position.x()},
        {"y", position.y()},
        {"label", label},
        {"agent_slug", agentSlug},
        {"description", description},
        {"default_input", defaultInput},
        {"input_fields", inFieldsArr},
        {"output_var", outputVar},
        {"prompt_mode", promptMode},
        {"raw_prompt", rawPrompt},
        {"blocks", blkArr},
        {"zero_history", zeroHistory},
        {"output_mode", outputMode},
        {"output_delimiter", outputDelimiter},
        {"json_fields", jfArr},
        {"user_prompt_template", userPromptTemplate},
        {"enable_tools", enableTools},
        {"tool_scope_mode", toolScopeMode},
        {"allowed_plugins", allowedPluginsArr},
        {"allowed_tools", allowedToolsArr},
        {"max_tool_rounds", maxToolRounds},
        {"read_only_tools_only", readOnlyToolsOnly},
        {"provider_id", providerId},
        {"model_override", modelOverride},
        {"temperature", temperature},
        {"max_tokens", maxTokens},
        {"orchestrator_mode", orchestratorMode},
        {"max_retries", maxRetries},
        {"sandbox_reject_rounds", sandboxRejectRounds},
        {"combinator", combinator},
        {"rules", rArr},
        {"loop_mode", loopMode},
        {"loop_count", loopCount},
        {"items_path", itemsPath},
        {"max_iterations", maxIterations},
        {"loop_join_separator", loopJoinSeparator},
        {"tool_mode", toolMode},
        {"min_chars", minChars},
        {"max_chars", maxChars},
        {"forbidden_words", forbiddenWords},
        {"must_be_json", mustBeJson},
        {"http_method", httpMethod},
        {"http_url", httpUrl},
        {"http_body", httpBody},
        {"transform_template", transformTemplate},
        {"target_tool_ref", targetToolRef.toJson()},
        {"target_tool_name", targetToolName},
        {"tool_args_template", toolArgsTemplate},
        {"tool_timeout_ms", toolTimeoutMs},
        {"on_tool_error", onToolError},
        {"output_binding", outputBinding},
        {"result_check", resultCheck},
        {"success_path", successPath},
        {"gate_prompt", gatePrompt},
        {"sandbox_auto_approve", sandboxAutoApprove},
        {"output_expect_json", outputExpectJson}
    };
}

NodeSpec NodeSpec::fromJson(const QJsonObject& obj) {
    NodeSpec n;
    n.id = obj.value("id").toString(generateId("n"));
    n.type = nodeTypeFromString(obj.value("type").toString("agent"));
    n.position = QPointF(obj.value("x").toDouble(0.0), obj.value("y").toDouble(0.0));
    n.label = obj.value("label").toString(nodeMeta(n.type).displayName);
    n.agentSlug = obj.value("agent_slug").toString();
    n.description = obj.value("description").toString();
    n.defaultInput = obj.value("default_input").toString();
    for (const auto& v : obj.value("input_fields").toArray()) {
        if (v.isObject()) n.inputFields.push_back(StartInputField::fromJson(v.toObject()));
    }
    n.outputVar = obj.value("output_var").toString().trimmed();
    n.promptMode = obj.value("prompt_mode").toString("blocks");
    n.rawPrompt = obj.value("raw_prompt").toString();
    for (const auto& v : obj.value("blocks").toArray()) {
        n.blocks.push_back(ThinkingBlock::fromJson(v.toObject()));
    }
    n.zeroHistory = obj.value("zero_history").toBool(false);
    n.outputMode = obj.value("output_mode").toString("text");
    n.outputDelimiter = obj.value("output_delimiter").toString("===交付===");
    for (const auto& v : obj.value("json_fields").toArray()) {
        n.jsonFields.push_back(JsonFieldSpec::fromJson(v.toObject()));
    }
    n.userPromptTemplate = obj.value("user_prompt_template").toString();
    n.enableTools = obj.value("enable_tools").toBool(false);
    n.toolScopeMode = obj.value("tool_scope_mode").toString("none");
    for (const auto& v : obj.value("allowed_plugins").toArray()) {
        const QString ps = v.toString().trimmed();
        if (!ps.isEmpty()) n.allowedPlugins << ps;
    }
    for (const auto& v : obj.value("allowed_tools").toArray()) {
        if (v.isObject()) {
            ToolRef tr = ToolRef::fromJson(v.toObject());
            if (!tr.isEmpty()) n.allowedTools.push_back(std::move(tr));
        } else if (v.isString() && !v.toString().trimmed().isEmpty()) {
            ToolRef tr;
            tr.toolName = v.toString().trimmed();
            tr.kind = tr.toolName.startsWith("mcp__") ? "mcp" : "builtin";
            n.allowedTools.push_back(std::move(tr));
        }
    }
    n.maxToolRounds = qBound(1, obj.value("max_tool_rounds").toInt(8), 30);
    n.readOnlyToolsOnly = obj.contains("read_only_tools_only")
                              ? obj.value("read_only_tools_only").toBool(false)
                              : (n.type == NodeType::Critic);
    n.providerId = obj.value("provider_id").toString();
    n.modelOverride = obj.value("model_override").toString();
    n.temperature = obj.value("temperature").toDouble(0.7);
    n.maxTokens = obj.value("max_tokens").toInt(n.enableTools ? 8192 : 2048);
    n.orchestratorMode = obj.value("orchestrator_mode").toString("rule");
    n.maxRetries = obj.value("max_retries").toInt(3);
    n.sandboxRejectRounds = obj.value("sandbox_reject_rounds").toInt(1);
    n.combinator = obj.value("combinator").toString("all");
    for (const auto& v : obj.value("rules").toArray()) {
        n.rules.push_back(ConditionRule::fromJson(v.toObject()));
    }
    n.loopMode = obj.value("loop_mode").toString("fixed");
    n.loopCount = obj.value("loop_count").toInt(3);
    n.itemsPath = obj.value("items_path").toString("prev.json.items");
    n.maxIterations = obj.value("max_iterations").toInt(10);
    n.loopJoinSeparator = obj.contains("loop_join_separator")
                              ? obj.value("loop_join_separator").toString("\n\n")
                              : QString("\n\n");
    n.toolMode = obj.value("tool_mode").toString("python_check");
    n.minChars = obj.value("min_chars").toInt(0);
    n.maxChars = obj.value("max_chars").toInt(5000);
    n.forbiddenWords = obj.value("forbidden_words").toString();
    n.mustBeJson = obj.value("must_be_json").toBool(false);
    n.httpMethod = obj.value("http_method").toString("POST");
    n.httpUrl = obj.value("http_url").toString();
    n.httpBody = obj.value("http_body").toString("{\"text\": \"{{prev.deliverable}}\"}");
    n.transformTemplate = obj.value("transform_template").toString("{{prev.deliverable}}");
    if (obj.value("target_tool_ref").isObject()) {
        n.targetToolRef = ToolRef::fromJson(obj.value("target_tool_ref").toObject());
    }
    n.targetToolName = obj.value("target_tool_name").toString().trimmed();
    n.toolArgsTemplate = obj.value("tool_args_template").toString("{}");
    n.toolTimeoutMs = qBound(3000, obj.value("tool_timeout_ms").toInt(60000), 180000);
    n.onToolError = obj.value("on_tool_error").toString("route_fail");
    n.outputBinding = obj.value("output_binding").toString("attach_var_preserve_deliverable");
    n.resultCheck = obj.value("result_check").toString("auto_semantic");
    n.successPath = obj.value("success_path").toString().trimmed();
    n.gatePrompt = obj.value("gate_prompt").toString("请审阅当前阶段产出，决定放行继续还是附意见打回：");
    n.sandboxAutoApprove = obj.value("sandbox_auto_approve").toBool(false);
    n.outputExpectJson = obj.value("output_expect_json").toBool(false);
    return n;
}

QJsonObject WireSpec::toJson() const {
    return {
        {"id", id},
        {"source_node_id", sourceNodeId},
        {"source_port", sourcePort},
        {"target_node_id", targetNodeId},
        {"target_port", targetPort},
        {"firewall", firewall.toJson()}
    };
}

WireSpec WireSpec::fromJson(const QJsonObject& obj) {
    WireSpec w;
    w.id = obj.value("id").toString(generateId("e"));
    w.sourceNodeId = obj.value("source_node_id").toString();
    w.sourcePort = obj.value("source_port").toString("out");
    w.targetNodeId = obj.value("target_node_id").toString();
    w.targetPort = obj.value("target_port").toString("in");
    w.firewall = WireFirewall::fromJson(obj.value("firewall").toObject());
    return w;
}

const NodeSpec* WorkflowGraph::findNode(const QString& id) const {
    for (const auto& n : nodes) {
        if (n.id == id) return &n;
    }
    return nullptr;
}

NodeSpec* WorkflowGraph::findNode(const QString& id) {
    for (auto& n : nodes) {
        if (n.id == id) return &n;
    }
    return nullptr;
}

const WireSpec* WorkflowGraph::findWire(const QString& id) const {
    for (const auto& w : wires) {
        if (w.id == id) return &w;
    }
    return nullptr;
}

WireSpec* WorkflowGraph::findWire(const QString& id) {
    for (auto& w : wires) {
        if (w.id == id) return &w;
    }
    return nullptr;
}

QJsonObject WorkflowGraph::toJson() const {
    QJsonArray nArr;
    for (const auto& n : nodes) nArr.append(n.toJson());
    QJsonArray wArr;
    for (const auto& w : wires) wArr.append(w.toJson());
    return {{"nodes", nArr}, {"wires", wArr}};
}

WorkflowGraph WorkflowGraph::fromJson(const QJsonObject& obj) {
    WorkflowGraph g;
    for (const auto& v : obj.value("nodes").toArray()) {
        g.nodes.push_back(NodeSpec::fromJson(v.toObject()));
    }
    for (const auto& v : obj.value("wires").toArray()) {
        g.wires.push_back(WireSpec::fromJson(v.toObject()));
    }
    return g;
}

NodeSpec createDefaultNode(NodeType type, const QPointF& pos) {
    const auto& meta = nodeMeta(type);
    const int num = QRandomGenerator::global()->bounded(10, 99);

    NodeSpec n;
    n.id = generateId("n");
    n.type = type;
    n.position = pos;
    n.label = meta.displayName;
    n.description = meta.shortDesc;

    switch (type) {
        case NodeType::Start:
            n.defaultInput = "围绕核心目标产出一份逻辑严密、细节扎实的高质量方案。";
            break;
        case NodeType::Orchestrator:
            n.agentSlug = QString("orchestrator-%1").arg(num);
            n.orchestratorMode = "rule";
            n.maxRetries = 3;
            n.temperature = 0.3;
            n.blocks = {
                {generateId("blk"), "role", "角色与视角", "你是整条工作流的唯一纯调度总控中枢与信息防火墙，只做调度与最终裁决，绝不越权代写。", true},
                {generateId("blk"), "boundary", "裁决与防火墙边界", "收到红队对抗结果后：未通过则只将追问与保留亮点重新派发回产出节点；通过则直接放行至下一阶段。", true}
            };
            break;
        case NodeType::Agent:
            n.agentSlug = QString("agent-%1").arg(num);
            n.outputMode = "delimiter";
            n.outputDelimiter = "===交付===";
            n.temperature = 0.7;
            n.blocks = {
                {generateId("blk"), "role", "角色与视角", "你是专注本环节的资深思考型专家，用真实人类思维而非模板腔完成任务。", true},
                {generateId("blk"), "thinking", "思考提问 ①：代入与因果", "站在真实当事人/使用者立场：此刻最自然、最有说服力的推进方式是什么？", true},
                {generateId("blk"), "thinking", "思考提问 ②：减法提纯", "把多余废话与解释补丁砍掉后，留下的内容是否更利落顺口？", true}
            };
            break;
        case NodeType::Critic:
            n.agentSlug = QString("red-team-%1").arg(num);
            n.zeroHistory = true;
            n.readOnlyToolsOnly = true;
            n.outputMode = "json";
            n.temperature = 0.3;
            n.sandboxRejectRounds = 1;
            n.jsonFields = {
                {"passed", "boolean", "是否无实质硬伤、建议直接通过"},
                {"score", "number", "0~10 客观质量分"},
                {"audit_notes", "string", "一句话诚实总评"},
                {"keep_good_points", "array", "修改时必须保留的亮点"},
                {"questions", "array", "1~3 个直击病根的追问（严禁代写答案）"}
            };
            n.blocks = {
                {generateId("blk"), "role", "角色与视角", "你是挑剔、诚实、零历史隔离的伴生对抗红队，不背禁词黑名单，只凭真实体验与逆向逻辑揪出真硬伤。", true},
                {generateId("blk"), "thinking", "对抗追问：逆向逻辑反推", "从结果倒推回去，每一个关键动作与判断是否经得起常识还原？有没有多余套话或生硬补丁？", true},
                {generateId("blk"), "boundary", "铁律：只问不代写、结果报主控", "严禁替产出 Agent 递现成改写句；将结构化对抗结果上报总控主 Agent 裁决。", true}
            };
            break;
        case NodeType::Condition:
            n.combinator = "all";
            n.rules = {{generateId("rule"), "prev.json.passed", "==", "true"}};
            break;
        case NodeType::Loop:
            n.loopMode = "fixed";
            n.loopCount = 3;
            n.itemsPath = "prev.json.items";
            break;
        case NodeType::Tool:
            n.toolMode = "python_check";
            n.minChars = 10;
            n.maxChars = 5000;
            break;
        case NodeType::HumanGate:
            n.gatePrompt = "请审阅当前阶段产出，决定放行继续还是附意见打回：";
            n.sandboxAutoApprove = false;
            break;
        case NodeType::Output:
            break;
    }
    return n;
}

} // namespace af
