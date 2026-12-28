#include "core/AiArchitect.h"
#include "core/PromptCompiler.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMap>
#include <QQueue>
#include <QSet>
#include <algorithm>
#include <cmath>

namespace af {

// ==================== Config Persistence ====================

AiArchitectConfig AiArchitectConfig::load(const Storage& storage) {
    AiArchitectConfig c;
    c.driver = storage.getSetting("ai_driver", "api");
    c.providerId = storage.getSetting("ai_provider_id", "");
    c.modelOverride = storage.getSetting("ai_model_override", "");
    c.cliCommand = storage.getSetting("ai_cli_command", "codex exec --skip-git-repo-check -");
    c.bridgeEnabled = storage.getSetting("bridge_enabled", "1") != "0";
    c.bridgePort = storage.getSetting("bridge_port", "47890").toInt();
    if (c.bridgePort < 1024 || c.bridgePort > 65535) c.bridgePort = 47890;
    return c;
}

void AiArchitectConfig::save(Storage& storage) const {
    storage.setSetting("ai_driver", driver);
    storage.setSetting("ai_provider_id", providerId);
    storage.setSetting("ai_model_override", modelOverride);
    storage.setSetting("ai_cli_command", cliCommand);
    storage.setSetting("bridge_enabled", bridgeEnabled ? "1" : "0");
    storage.setSetting("bridge_port", QString::number(bridgePort));
}

// ==================== Value Struct Serialization ====================

QJsonObject AuditIssue::toJson() const {
    return {
        {"id", id},
        {"severity", severity},
        {"category", category},
        {"nodeId", nodeId},
        {"wireId", wireId},
        {"title", title},
        {"reason", reason},
        {"suggestion", suggestion}
    };
}

AuditIssue AuditIssue::fromJson(const QJsonObject& o) {
    AuditIssue a;
    a.id = o.value("id").toString(generateId("iss"));
    a.severity = o.value("severity").toString("warn");
    a.category = o.value("category").toString("prompt");
    a.nodeId = o.value("nodeId").toString(o.value("node_id").toString());
    a.wireId = o.value("wireId").toString(o.value("wire_id").toString());
    a.title = o.value("title").toString();
    a.reason = o.value("reason").toString();
    a.suggestion = o.value("suggestion").toString();
    return a;
}

QJsonObject StaticAuditReport::toJson() const {
    QJsonArray arr;
    for (const auto& i : issues) arr.append(i.toJson());
    return {{"score", score}, {"issues", arr}};
}

bool GraphPatch::hasGraphChanges() const {
    if (mode == "replace" && !replacementGraph.nodes.empty()) return true;
    return !upsertNodes.empty() || !removeNodeIds.empty() || !upsertWires.empty() || !removeWireIds.empty() || autoLayout;
}

QJsonObject GraphPatch::toJson() const {
    QJsonArray issArr, upNArr, rmNArr, upWArr, rmWArr;
    for (const auto& i : issues) issArr.append(i.toJson());
    for (const auto& n : upsertNodes) upNArr.append(n.toJson());
    for (const auto& id : removeNodeIds) rmNArr.append(id);
    for (const auto& w : upsertWires) upWArr.append(w.toJson());
    for (const auto& id : removeWireIds) rmWArr.append(id);
    return {
        {"mode", mode},
        {"workflowName", workflowName},
        {"summary", summary},
        {"reasoning", reasoning},
        {"scoreBefore", scoreBefore},
        {"scoreAfter", scoreAfter},
        {"issues", issArr},
        {"graph", replacementGraph.toJson()},
        {"upsertNodes", upNArr},
        {"removeNodeIds", rmNArr},
        {"upsertWires", upWArr},
        {"removeWireIds", rmWArr},
        {"autoLayout", autoLayout}
    };
}

// Hydrate an AI-generated partial node JSON object cleanly on top of either an existing node or a fresh default node
static NodeSpec parseHydratedNode(const QJsonObject& obj, const WorkflowGraph& baseGraph) {
    const QString id = obj.value("id").toString().trimmed();
    const NodeSpec* existing = id.isEmpty() ? nullptr : baseGraph.findNode(id);
    const NodeType type = obj.contains("type")
                              ? nodeTypeFromString(obj.value("type").toString())
                              : (existing ? existing->type : NodeType::Agent);

    NodeSpec n = existing ? *existing : createDefaultNode(type, QPointF(0, 0));
    n.id = id.isEmpty() ? generateId("n") : id;
    n.type = type;

    if (obj.contains("label")) n.label = obj.value("label").toString();
    if (obj.contains("agentSlug")) n.agentSlug = obj.value("agentSlug").toString();
    if (obj.contains("description")) n.description = obj.value("description").toString();
    if (obj.contains("position")) {
        const QJsonObject pos = obj.value("position").toObject();
        n.position = QPointF(pos.value("x").toDouble(), pos.value("y").toDouble());
    }
    if (obj.contains("defaultInput")) n.defaultInput = obj.value("defaultInput").toString();
    if (obj.contains("promptMode")) n.promptMode = obj.value("promptMode").toString("blocks");
    if (obj.contains("rawPrompt")) n.rawPrompt = obj.value("rawPrompt").toString();
    if (obj.contains("zeroHistory")) n.zeroHistory = obj.value("zeroHistory").toBool();
    if (obj.contains("outputMode")) n.outputMode = obj.value("outputMode").toString();
    if (obj.contains("outputDelimiter")) n.outputDelimiter = obj.value("outputDelimiter").toString();
    if (obj.contains("userPromptTemplate")) n.userPromptTemplate = obj.value("userPromptTemplate").toString();
    if (obj.contains("orchestratorMode")) n.orchestratorMode = obj.value("orchestratorMode").toString();
    if (obj.contains("maxRetries")) n.maxRetries = qBound(1, obj.value("maxRetries").toInt(3), 20);
    if (obj.contains("sandboxRejectRounds")) n.sandboxRejectRounds = qBound(0, obj.value("sandboxRejectRounds").toInt(1), 5);
    if (obj.contains("temperature")) n.temperature = obj.value("temperature").toDouble(0.7);
    if (obj.contains("maxTokens")) n.maxTokens = obj.value("maxTokens").toInt(2048);
    if (obj.contains("combinator")) n.combinator = obj.value("combinator").toString("all");
    if (obj.contains("loopMode")) n.loopMode = obj.value("loopMode").toString("fixed");
    if (obj.contains("loopCount")) n.loopCount = obj.value("loopCount").toInt(3);
    if (obj.contains("itemsPath")) n.itemsPath = obj.value("itemsPath").toString();
    if (obj.contains("maxIterations")) n.maxIterations = obj.value("maxIterations").toInt(10);
    if (obj.contains("toolMode")) n.toolMode = obj.value("toolMode").toString();
    if (obj.contains("minChars")) n.minChars = obj.value("minChars").toInt(0);
    if (obj.contains("maxChars")) n.maxChars = obj.value("maxChars").toInt(5000);
    if (obj.contains("forbiddenWords")) n.forbiddenWords = obj.value("forbiddenWords").toString();
    if (obj.contains("mustBeJson")) n.mustBeJson = obj.value("mustBeJson").toBool();
    if (obj.contains("httpMethod")) n.httpMethod = obj.value("httpMethod").toString("POST");
    if (obj.contains("httpUrl")) n.httpUrl = obj.value("httpUrl").toString();
    if (obj.contains("httpBody")) n.httpBody = obj.value("httpBody").toString();
    if (obj.contains("transformTemplate")) n.transformTemplate = obj.value("transformTemplate").toString();
    if (obj.contains("gatePrompt")) n.gatePrompt = obj.value("gatePrompt").toString();
    if (obj.contains("sandboxAutoApprove")) n.sandboxAutoApprove = obj.value("sandboxAutoApprove").toBool();
    if (obj.contains("outputExpectJson") || obj.contains("output_expect_json")) {
        n.outputExpectJson = obj.value("outputExpectJson").toBool(obj.value("output_expect_json").toBool());
    }
    if (obj.contains("outputVar") || obj.contains("output_var")) {
        n.outputVar = obj.value("outputVar").toString(obj.value("output_var").toString()).trimmed();
    }
    if (obj.contains("enableTools") || obj.contains("enable_tools")) {
        n.enableTools = obj.value("enableTools").toBool(obj.value("enable_tools").toBool());
    }
    if (obj.contains("toolScopeMode") || obj.contains("tool_scope_mode")) {
        n.toolScopeMode = obj.value("toolScopeMode").toString(obj.value("tool_scope_mode").toString("none"));
    }
    if (obj.contains("allowedPlugins") || obj.contains("allowed_plugins")) {
        n.allowedPlugins.clear();
        const QJsonArray arr = obj.contains("allowedPlugins") ? obj.value("allowedPlugins").toArray() : obj.value("allowed_plugins").toArray();
        for (const auto& av : arr) if (!av.toString().trimmed().isEmpty()) n.allowedPlugins << av.toString().trimmed();
    }
    if (obj.contains("allowedTools") || obj.contains("allowed_tools")) {
        n.allowedTools.clear();
        const QJsonArray arr = obj.contains("allowedTools") ? obj.value("allowedTools").toArray() : obj.value("allowed_tools").toArray();
        for (const auto& av : arr) {
            if (av.isObject()) { ToolRef tr = ToolRef::fromJson(av.toObject()); if (!tr.isEmpty()) n.allowedTools.push_back(std::move(tr)); }
            else if (av.isString() && !av.toString().trimmed().isEmpty()) {
                ToolRef tr; tr.toolName = av.toString().trimmed(); tr.kind = tr.toolName.startsWith("mcp__") ? "mcp" : "builtin";
                n.allowedTools.push_back(std::move(tr));
            }
        }
    }
    if (obj.contains("maxToolRounds") || obj.contains("max_tool_rounds")) {
        n.maxToolRounds = qBound(1, obj.value("maxToolRounds").toInt(obj.value("max_tool_rounds").toInt(8)), 30);
    }
    if (obj.contains("readOnlyToolsOnly") || obj.contains("read_only_tools_only")) {
        n.readOnlyToolsOnly = obj.value("readOnlyToolsOnly").toBool(obj.value("read_only_tools_only").toBool(n.type == NodeType::Critic));
    }
    if (obj.contains("loopJoinSeparator") || obj.contains("loop_join_separator")) {
        n.loopJoinSeparator = obj.contains("loopJoinSeparator") ? obj.value("loopJoinSeparator").toString("\n\n") : obj.value("loop_join_separator").toString("\n\n");
    }
    if (obj.contains("targetToolRef") || obj.contains("target_tool_ref")) {
        const QJsonObject ro = obj.contains("targetToolRef") ? obj.value("targetToolRef").toObject() : obj.value("target_tool_ref").toObject();
        n.targetToolRef = ToolRef::fromJson(ro);
    }
    if (obj.contains("targetToolName") || obj.contains("target_tool_name")) {
        n.targetToolName = obj.value("targetToolName").toString(obj.value("target_tool_name").toString()).trimmed();
    }
    if (obj.contains("toolArgsTemplate") || obj.contains("tool_args_template")) {
        n.toolArgsTemplate = obj.value("toolArgsTemplate").toString(obj.value("tool_args_template").toString("{}"));
    }
    if (obj.contains("toolTimeoutMs") || obj.contains("tool_timeout_ms")) {
        n.toolTimeoutMs = qBound(3000, obj.value("toolTimeoutMs").toInt(obj.value("tool_timeout_ms").toInt(60000)), 180000);
    }
    if (obj.contains("onToolError") || obj.contains("on_tool_error")) {
        n.onToolError = obj.value("onToolError").toString(obj.value("on_tool_error").toString("route_fail"));
    }
    if (obj.contains("outputBinding") || obj.contains("output_binding")) {
        n.outputBinding = obj.value("outputBinding").toString(obj.value("output_binding").toString("attach_var_preserve_deliverable"));
    }
    if (obj.contains("resultCheck") || obj.contains("result_check")) {
        n.resultCheck = obj.value("resultCheck").toString(obj.value("result_check").toString("auto_semantic"));
    }
    if (obj.contains("successPath") || obj.contains("success_path")) {
        n.successPath = obj.value("successPath").toString(obj.value("success_path").toString()).trimmed();
    }
    if (obj.contains("inputFields") || obj.contains("input_fields")) {
        n.inputFields.clear();
        const QJsonArray arr = obj.contains("inputFields") ? obj.value("inputFields").toArray() : obj.value("input_fields").toArray();
        for (const auto& fv : arr) if (fv.isObject()) n.inputFields.push_back(StartInputField::fromJson(fv.toObject()));
    }

    if (obj.contains("blocks") && obj.value("blocks").isArray()) {
        n.blocks.clear();
        for (const auto& bv : obj.value("blocks").toArray()) {
            const QJsonObject bo = bv.toObject();
            ThinkingBlock tb;
            tb.id = bo.value("id").toString().trimmed();
            if (tb.id.isEmpty()) tb.id = generateId("blk");
            tb.kind = bo.value("kind").toString("thinking");
            tb.title = bo.value("title").toString(innerBlockMeta(tb.kind).label);
            tb.content = bo.value("content").toString();
            tb.enabled = bo.value("enabled").toBool(true);
            if (!tb.content.trimmed().isEmpty()) n.blocks.push_back(std::move(tb));
        }
    }

    if (obj.contains("jsonFields") && obj.value("jsonFields").isArray()) {
        n.jsonFields.clear();
        for (const auto& fv : obj.value("jsonFields").toArray()) {
            n.jsonFields.push_back(JsonFieldSpec::fromJson(fv.toObject()));
        }
    }

    if (obj.contains("rules") && obj.value("rules").isArray()) {
        n.rules.clear();
        for (const auto& rv : obj.value("rules").toArray()) {
            n.rules.push_back(ConditionRule::fromJson(rv.toObject()));
        }
    }

    if (n.description.size() > 14) n.description = n.description.left(12);
    return n;
}

static WireSpec parseHydratedWire(const QJsonObject& obj) {
    WireSpec w = WireSpec::fromJson(obj);
    if (w.id.trimmed().isEmpty()) w.id = generateId("w");
    // Also support shorthand top-level firewall fields if model put them flat
    if (obj.contains("label") && w.firewall.label.isEmpty()) w.firewall.label = obj.value("label").toString();
    if (obj.contains("stripThinking")) w.firewall.stripThinking = obj.value("stripThinking").toBool();
    if (obj.contains("zeroHistory")) w.firewall.zeroHistory = obj.value("zeroHistory").toBool();
    if (obj.contains("delimiter")) w.firewall.delimiter = obj.value("delimiter").toString("===交付===");
    if (obj.contains("whitelistFields")) w.firewall.whitelistFields = obj.value("whitelistFields").toString();
    if (obj.contains("dropFields")) w.firewall.dropFields = obj.value("dropFields").toString();
    if (obj.contains("framingPrefix")) w.firewall.framingPrefix = obj.value("framingPrefix").toString();
    if (w.sourcePort.isEmpty()) w.sourcePort = "out";
    if (w.targetPort.isEmpty()) w.targetPort = "in";
    return w;
}

GraphPatch GraphPatch::fromJson(const QJsonObject& o, const WorkflowGraph& baseGraph) {
    GraphPatch p;
    p.mode = o.value("mode").toString("patch").toLower();
    p.workflowName = o.value("workflowName").toString(o.value("workflow_name").toString());
    p.summary = o.value("summary").toString();
    p.reasoning = o.value("reasoning").toString();
    p.scoreBefore = o.value("scoreBefore").toInt(o.value("score_before").toInt(-1));
    p.scoreAfter = o.value("scoreAfter").toInt(o.value("score_after").toInt(-1));
    p.autoLayout = o.value("autoLayout").toBool(o.value("auto_layout").toBool(false));

    for (const auto& iv : o.value("issues").toArray()) {
        p.issues.push_back(AuditIssue::fromJson(iv.toObject()));
    }

    // Handle full replacement graph
    const QJsonObject gObj = o.contains("graph") ? o.value("graph").toObject()
                           : (o.contains("replacementGraph") ? o.value("replacementGraph").toObject() : QJsonObject());
    if (!gObj.isEmpty() && gObj.value("nodes").isArray()) {
        p.mode = "replace";
        for (const auto& nv : gObj.value("nodes").toArray()) {
            p.replacementGraph.nodes.push_back(parseHydratedNode(nv.toObject(), WorkflowGraph{}));
        }
        for (const auto& wv : gObj.value("wires").toArray()) {
            WireSpec w = parseHydratedWire(wv.toObject());
            if (!w.sourceNodeId.isEmpty() && !w.targetNodeId.isEmpty()) {
                p.replacementGraph.wires.push_back(std::move(w));
            }
        }
        p.autoLayout = true;
    }

    // Handle incremental patch fields
    for (const auto& nv : o.value("upsertNodes").toArray()) {
        p.upsertNodes.push_back(parseHydratedNode(nv.toObject(), baseGraph));
    }
    for (const auto& idv : o.value("removeNodeIds").toArray()) {
        const QString id = idv.toString().trimmed();
        if (!id.isEmpty()) p.removeNodeIds << id;
    }
    for (const auto& wv : o.value("upsertWires").toArray()) {
        WireSpec w = parseHydratedWire(wv.toObject());
        if (!w.sourceNodeId.isEmpty() && !w.targetNodeId.isEmpty()) {
            p.upsertWires.push_back(std::move(w));
        }
    }
    for (const auto& idv : o.value("removeWireIds").toArray()) {
        const QString id = idv.toString().trimmed();
        if (!id.isEmpty()) p.removeWireIds << id;
    }

    return p;
}

// ==================== Smart Layered Auto-Layout Engine ====================

static bool isFeedbackWire(const WireSpec& w) {
    return w.sourcePort == "verdict" || w.sourcePort == "retry" || w.sourcePort == "reject";
}

void AiArchitect::autoLayoutGraph(WorkflowGraph& graph) {
    if (graph.nodes.empty()) return;

    // Special clean triangular polish for classic 4-node Master + Producer + Critic + Output
    if (graph.nodes.size() == 4) {
        NodeSpec* master = nullptr;
        NodeSpec* prod = nullptr;
        NodeSpec* critic = nullptr;
        NodeSpec* out = nullptr;
        for (auto& n : graph.nodes) {
            if (n.type == NodeType::Orchestrator && !master) master = &n;
            else if (n.type == NodeType::Agent && !prod) prod = &n;
            else if (n.type == NodeType::Critic && !critic) critic = &n;
            else if (n.type == NodeType::Output && !out) out = &n;
        }
        if (master && prod && critic && out) {
            master->position = QPointF(340, 120);
            out->position = QPointF(730, 120);
            prod->position = QPointF(170, 340);
            critic->position = QPointF(530, 340);
            return;
        }
    }

    QMap<QString, int> idxOf;
    for (int i = 0; i < static_cast<int>(graph.nodes.size()); ++i) {
        idxOf.insert(graph.nodes[i].id, i);
    }

    // Build forward adjacency ignoring explicit feedback/return arcs so BFS gives clean left-to-right layers
    QMap<QString, QStringList> fwd;
    QMap<QString, int> inDeg;
    for (const auto& n : graph.nodes) inDeg[n.id] = 0;

    for (const auto& w : graph.wires) {
        if (!idxOf.contains(w.sourceNodeId) || !idxOf.contains(w.targetNodeId)) continue;
        if (w.sourceNodeId == w.targetNodeId) continue;
        if (isFeedbackWire(w)) continue;
        fwd[w.sourceNodeId].append(w.targetNodeId);
        inDeg[w.targetNodeId] += 1;
    }

    QMap<QString, int> col;
    QQueue<QString> q;
    for (const auto& n : graph.nodes) {
        if (inDeg[n.id] == 0 || n.type == NodeType::Start) {
            col[n.id] = 0;
            q.enqueue(n.id);
        }
    }
    if (q.isEmpty()) {
        col[graph.nodes.front().id] = 0;
        q.enqueue(graph.nodes.front().id);
    }

    int guard = 0;
    while (!q.isEmpty() && guard < 1000) {
        ++guard;
        const QString u = q.dequeue();
        const int nextCol = col[u] + 1;
        for (const QString& v : fwd.value(u)) {
            if (!col.contains(v) || (col[v] < nextCol && nextCol < 14)) {
                col[v] = nextCol;
                q.enqueue(v);
            }
        }
    }

    // Any unvisited nodes get appended cleanly
    int maxCol = 0;
    for (auto it = col.constBegin(); it != col.constEnd(); ++it) maxCol = qMax(maxCol, it.value());
    for (const auto& n : graph.nodes) {
        if (!col.contains(n.id)) col[n.id] = maxCol + 1;
    }

    // Push Output nodes cleanly to the rightmost column
    maxCol = 0;
    for (const auto& n : graph.nodes) {
        if (n.type != NodeType::Output) maxCol = qMax(maxCol, col[n.id]);
    }
    for (const auto& n : graph.nodes) {
        if (n.type == NodeType::Output) col[n.id] = qMax(col[n.id], maxCol + 1);
    }

    // Group by column and lay out vertically centered with crisp breathing room
    QMap<int, QList<int>> byCol;
    for (int i = 0; i < static_cast<int>(graph.nodes.size()); ++i) {
        byCol[col[graph.nodes[i].id]].append(i);
    }

    constexpr qreal kColSpacing = 330.0;
    constexpr qreal kRowSpacing = 178.0;
    constexpr qreal kOriginX = 120.0;
    constexpr qreal kCenterY = 260.0;

    for (auto it = byCol.begin(); it != byCol.end(); ++it) {
        auto& rows = it.value();
        // Sort Critics slightly below Agents within the same column for crisp downward feedback visuals
        std::stable_sort(rows.begin(), rows.end(), [&](int a, int b) {
            auto rank = [](NodeType t) {
                switch (t) {
                    case NodeType::Start: return 0;
                    case NodeType::Orchestrator: return 1;
                    case NodeType::Loop: return 2;
                    case NodeType::Agent: return 3;
                    case NodeType::Tool: return 4;
                    case NodeType::Critic: return 5;
                    case NodeType::Condition: return 6;
                    case NodeType::HumanGate: return 7;
                    case NodeType::Output: return 8;
                }
                return 9;
            };
            return rank(graph.nodes[a].type) < rank(graph.nodes[b].type);
        });

        const qreal totalH = (rows.size() - 1) * kRowSpacing;
        const qreal startY = kCenterY - totalH * 0.5;
        for (int r = 0; r < rows.size(); ++r) {
            graph.nodes[rows[r]].position = QPointF(kOriginX + it.key() * kColSpacing, startY + r * kRowSpacing);
        }
    }
}

WorkflowGraph AiArchitect::applyGraphPatch(const WorkflowGraph& current, const GraphPatch& patch) {
    if (patch.mode == "replace" && !patch.replacementGraph.nodes.empty()) {
        WorkflowGraph next = patch.replacementGraph;
        // Check if coordinates look uninitialized or overlapping
        bool needsLayout = patch.autoLayout;
        if (!needsLayout && next.nodes.size() >= 2) {
            for (size_t i = 0; i < next.nodes.size() && !needsLayout; ++i) {
                for (size_t j = i + 1; j < next.nodes.size(); ++j) {
                    const QPointF d = next.nodes[i].position - next.nodes[j].position;
                    if (std::hypot(d.x(), d.y()) < 140.0) {
                        needsLayout = true;
                        break;
                    }
                }
            }
        }
        if (needsLayout) autoLayoutGraph(next);
        return next;
    }

    WorkflowGraph next = current;

    // 1. Remove nodes & dangling wires
    if (!patch.removeNodeIds.isEmpty()) {
        QSet<QString> rmSet(patch.removeNodeIds.begin(), patch.removeNodeIds.end());
        next.nodes.erase(std::remove_if(next.nodes.begin(), next.nodes.end(),
                                        [&](const NodeSpec& n) { return rmSet.contains(n.id); }),
                         next.nodes.end());
        next.wires.erase(std::remove_if(next.wires.begin(), next.wires.end(),
                                        [&](const WireSpec& w) { return rmSet.contains(w.sourceNodeId) || rmSet.contains(w.targetNodeId); }),
                         next.wires.end());
    }

    // 2. Remove wires
    if (!patch.removeWireIds.isEmpty()) {
        QSet<QString> rmW(patch.removeWireIds.begin(), patch.removeWireIds.end());
        next.wires.erase(std::remove_if(next.wires.begin(), next.wires.end(),
                                        [&](const WireSpec& w) { return rmW.contains(w.id); }),
                         next.wires.end());
    }

    // 3. Upsert nodes
    bool addedNewNodeWithoutPos = false;
    for (NodeSpec incoming : patch.upsertNodes) {
        if (auto* existing = next.findNode(incoming.id)) {
            const QPointF oldPos = existing->position;
            *existing = incoming;
            if (existing->position.isNull() && !oldPos.isNull()) existing->position = oldPos;
        } else {
            if (incoming.position.isNull()) {
                addedNewNodeWithoutPos = true;
                // Place gently beside right-most existing node before optional layout
                qreal maxX = 140.0;
                qreal avgY = 240.0;
                if (!next.nodes.empty()) {
                    qreal sumY = 0.0;
                    for (const auto& ex : next.nodes) {
                        maxX = qMax(maxX, ex.position.x());
                        sumY += ex.position.y();
                    }
                    avgY = sumY / next.nodes.size();
                    incoming.position = QPointF(maxX + 310.0, avgY);
                } else {
                    incoming.position = QPointF(300.0, 220.0);
                }
            }
            next.nodes.push_back(std::move(incoming));
        }
    }

    // 4. Upsert wires (only keep wires whose endpoints exist)
    for (const auto& w : patch.upsertWires) {
        if (!next.findNode(w.sourceNodeId) || !next.findNode(w.targetNodeId)) continue;
        bool updated = false;
        for (auto& ex : next.wires) {
            if (ex.id == w.id ||
                (ex.sourceNodeId == w.sourceNodeId && ex.targetNodeId == w.targetNodeId && ex.sourcePort == w.sourcePort)) {
                ex = w;
                updated = true;
                break;
            }
        }
        if (!updated) next.wires.push_back(w);
    }

    if (patch.autoLayout || (addedNewNodeWithoutPos && patch.upsertNodes.size() >= 2)) {
        autoLayoutGraph(next);
    }
    return next;
}

// ==================== 0-Token Static Quality Audit & Instant Auto-Fix ====================

StaticAuditReport AiArchitect::runStaticAudit(const WorkflowGraph& graph, const AuditEnvironmentContext* envCtx) {
    StaticAuditReport rep;
    int penalty = 0;

    auto addIssue = [&](const QString& sev, const QString& cat, const QString& nid, const QString& wid,
                        const QString& title, const QString& reason, const QString& sug, int pen) {
        AuditIssue i;
        i.id = generateId("aud");
        i.severity = sev;
        i.category = cat;
        i.nodeId = nid;
        i.wireId = wid;
        i.title = title;
        i.reason = reason;
        i.suggestion = sug;
        rep.issues.push_back(std::move(i));
        penalty += pen;
    };

    if (graph.nodes.empty()) {
        addIssue("error", "contract", "", "", "画布为空", "当前没有任何节点。", "在宏观层输入一句话自动生成完整工作流。", 60);
        rep.score = 40;
        return rep;
    }

    QMap<QString, int> inCount, outCount;
    for (const auto& w : graph.wires) {
        inCount[w.targetNodeId] += 1;
        outCount[w.sourceNodeId] += 1;
    }

    static const QStringList kRuleSmellWords = {
        "严禁使用以下词", "禁词表", "黑名单", "禁用词清单", "绝对不能出现以下词"
    };

    // 1. Node-level prompt & configuration checks
    for (const auto& n : graph.nodes) {
        if (graph.nodes.size() > 1 && inCount.value(n.id) == 0 && outCount.value(n.id) == 0) {
            addIssue("warn", "contract", n.id, "",
                     QString("孤立节点：%1").arg(n.label),
                     "该节点既无上游输入也无下游输出，运行时永远不会被执行。",
                     "将其接入主流程或删除多余节点。", 8);
        }

        if (isPromptNodeType(n.type)) {
            const QString compiled = compileBlocksToMarkdown(n).trimmed();
            if (compiled.size() < 20) {
                addIssue("error", "prompt", n.id, "",
                         QString("提示词空洞：%1").arg(n.label),
                         "该节点的思考积木几乎为空，模型只能靠猜测发挥，输出极不稳定。",
                         "在微观层或效果层为其补全角色视角、核心思考提问与输出协议。", 16);
            } else {
                // Check for rigid rule-blacklist smells (ignore negated anti-blacklist phrasing like "不背禁词表")
                for (const QString& smell : kRuleSmellWords) {
                    const int pos = compiled.indexOf(smell);
                    if (pos >= 0) {
                        const QString ctxBefore = compiled.mid(qMax(0, pos - 8), qMin(8, pos));
                        if (ctxBefore.contains("不") || ctxBefore.contains("非") || ctxBefore.contains("无") || ctxBefore.contains("拒")) {
                            continue;
                        }
                        addIssue("warn", "prompt", n.id, "",
                                 QString("存在死板规则黑名单腔：%1").arg(n.label),
                                 QString("检测到“%1”，容易诱发机械回避和生硬补丁句。").arg(smell),
                                 "改为纯思维引导：引导模型代入角色感官与本质判断，而非背禁词表。", 7);
                        break;
                    }
                }
            }

            if (n.type == NodeType::Critic && !n.zeroHistory) {
                addIssue("warn", "firewall", n.id, "",
                         QString("审校红队未开零历史隔离：%1").arg(n.label),
                         "如果红队带着上游历史草稿记忆审校，很容易产生盲点与放水。",
                         "开启该红队节点的 zeroHistory（零历史隔离）。", 9);
            }
            if (n.type == NodeType::Critic && n.enableTools && !n.readOnlyToolsOnly) {
                addIssue("warn", "firewall", n.id, "",
                         QString("红队挂载了非只读工具：%1").arg(n.label),
                         "零历史红队审校节点不应拥有写入或修改数据库/文件的工具权限。",
                         "勾选 readOnlyToolsOnly（仅只读工具）守住盲审边界。", 12);
            }
            if (n.zeroHistory && !n.userPromptTemplate.trimmed().isEmpty()) {
                static const QRegularExpression reVarRef(R"(\{\{\s*(?:vars|nodes)\.([A-Za-z0-9_\-]+))");
                QSet<QString> allowedKeys;
                for (const auto& w : graph.wires) {
                    if (w.targetNodeId != n.id) continue;
                    for (const QString& wk : w.firewall.whitelistFields.split(QRegularExpression("[,，\\s]+"), Qt::SkipEmptyParts)) {
                        QString k = wk.trimmed();
                        if (k.startsWith("vars.")) k = k.mid(5);
                        else if (k.startsWith("nodes.")) k = k.mid(6);
                        allowedKeys.insert(k);
                    }
                }
                auto mit = reVarRef.globalMatch(n.userPromptTemplate);
                while (mit.hasNext()) {
                    const QString refKey = mit.next().captured(1);
                    if (!allowedKeys.contains(refKey)) {
                        addIssue("error", "firewall", n.id, "",
                                 QString("零历史节点越权引用黑板变量：%1").arg(n.label),
                                 QString("节点提示词引用了未在入边白名单放行的 vars/nodes.%1，运行时将被零历史防火墙裁剪为空。").arg(refKey),
                                 "删除该引用，或在入边防火墙 whitelistFields 显式放行。", 14);
                        break;
                    }
                }
            }
        }

        if (n.type == NodeType::Tool && (n.toolMode == "mcp_tool" || n.toolMode == "library_tool")) {
            const QString tpl = n.toolArgsTemplate.trimmed();
            if (!tpl.isEmpty()) {
                QJsonParseError pe{};
                const QJsonDocument d = QJsonDocument::fromJson(tpl.toUtf8(), &pe);
                if (pe.error != QJsonParseError::NoError || !d.isObject()) {
                    addIssue("error", "contract", n.id, "",
                             QString("工具参数模板不是合法 JSON：%1").arg(n.label),
                             QString("toolArgsTemplate 语法错误：%1").arg(pe.errorString()),
                             "改为合法 JSON 对象并使用 \"{{int:...}}\" / \"{{json:...}}\" 宏绑定。", 16);
                }
            }
            if (envCtx) {
                if (n.toolMode == "mcp_tool") {
                    const QString plgSlug = n.targetToolRef.pluginSlug;
                    if (!plgSlug.isEmpty() && envCtx->pluginEnabledBySlug.contains(plgSlug) && !envCtx->pluginEnabledBySlug.value(plgSlug)) {
                        addIssue("error", "contract", n.id, "",
                                 QString("依赖插件已停用：%1 (%2)").arg(n.label, plgSlug),
                                 "该工具节点引用的插件当前处于停用状态，运行将会失败。",
                                 "前往工具库「插件」页一键启用该插件。", 16);
                    } else if (!n.targetToolRef.toolName.isEmpty()) {
                        const QString key = QString("%1:%2:%3").arg(n.targetToolRef.pluginSlug, n.targetToolRef.serverKey, n.targetToolRef.toolName);
                        if (!envCtx->enabledMcpToolKeys.contains(key) && !envCtx->enabledMcpToolKeys.contains(n.targetToolName)) {
                            addIssue("warn", "contract", n.id, "",
                                     QString("未同步或缺失 MCP 工具：%1").arg(n.targetToolRef.toolName),
                                     "当前缓存中未找到该已启用 MCP 工具，请确认所属插件已安装并完成工具同步。",
                                     "在工具库点击「同步工具」或检查插件安装状态。", 10);
                        }
                    }
                }
            }
        }

        if (n.type == NodeType::Condition) {
            bool hasFalseWire = false;
            for (const auto& w : graph.wires) {
                if (w.sourceNodeId == n.id && w.sourcePort == "false") { hasFalseWire = true; break; }
            }
            if (!hasFalseWire) {
                addIssue("warn", "loop", n.id, "",
                         QString("条件节点未连接 false 异常出口：%1").arg(n.label),
                         "v2.1 引擎采用 Fail-Closed 策略，条件不满足且未连 false 出口将直接报错终止运行。",
                         "将 false 出口连向人工介入或返修节点。", 8);
            }
        }

        if (n.type == NodeType::Orchestrator) {
            bool hasDispatch = false, hasPass = false;
            for (const auto& w : graph.wires) {
                if (w.sourceNodeId == n.id) {
                    if (w.sourcePort == "dispatch") hasDispatch = true;
                    if (w.sourcePort == "pass") hasPass = true;
                }
            }
            if (!hasDispatch || !hasPass) {
                addIssue("error", "loop", n.id, "",
                         QString("总控出口不完整：%1").arg(n.label),
                         "总控节点应同时具备「调度(dispatch)」和「通过(pass)」两条路径以闭合裁决循环。",
                         "补齐缺失的调度或通过连线。", 14);
            }
            bool hasSupervisorCritic = false;
            for (const auto& w : graph.wires) {
                if (w.targetNodeId == n.id) {
                    if (const NodeSpec* src = graph.findNode(w.sourceNodeId)) {
                        if (src->type == NodeType::Critic && src->zeroHistory) {
                            hasSupervisorCritic = true;
                            break;
                        }
                    }
                }
            }
            if ((n.maxRetries < 0) || (n.maxRetries == 0 && !hasSupervisorCritic) || n.maxRetries > 15) {
                addIssue("warn", "loop", n.id, "",
                         QString("总控重派上限风险：%1").arg(n.label),
                         "重派轮次配置异常，可能触发死循环或无法收敛。",
                         "将 maxRetries 设为 2～5 轮，或接入零历史旁侧监工节点动态管控空转。", 8);
            }
        }
    }

    // 2. Wire-level firewall & contract consistency checks
    for (const auto& w : graph.wires) {
        const NodeSpec* src = graph.findNode(w.sourceNodeId);
        const NodeSpec* dst = graph.findNode(w.targetNodeId);
        if (!src || !dst) continue;

        if (dst->type == NodeType::Critic) {
            if (src->outputMode == "delimiter" && !w.firewall.stripThinking) {
                addIssue("error", "firewall", dst->id, w.id,
                         QString("送审连线未剥离思考单：%1 → %2").arg(src->label, dst->label),
                         "上游输出了内部思考单，但送审连线未开启「剥离思考单」，红队会直接看到草稿被带偏！",
                         "开启该连线的 stripThinking 并对齐上游分隔符。", 15);
            }
            if (!w.firewall.zeroHistory) {
                addIssue("warn", "firewall", dst->id, w.id,
                         QString("送审连线未截断上游历史：%1 → %2").arg(src->label, dst->label),
                         "送审连线建议开启 zeroHistory，确保伴生红队处于完全零历史独立视角。",
                         "在连线防火墙开启 zeroHistory。", 8);
            }
        }

        if (w.firewall.stripThinking && src->outputMode == "delimiter" &&
            !src->outputDelimiter.trimmed().isEmpty() &&
            w.firewall.delimiter.trimmed() != src->outputDelimiter.trimmed()) {
            addIssue("error", "contract", src->id, w.id,
                     QString("分隔符契约不一致：%1 → %2").arg(src->label, dst->label),
                     QString("上游输出分隔符为「%1」，而连线剥离分隔符为「%2」，会导致切分静默失效。")
                         .arg(src->outputDelimiter, w.firewall.delimiter),
                     "统一两端分隔符。", 14);
        }

        if (src->type == NodeType::Critic && !w.firewall.dropFields.contains("rewrite_example")) {
            addIssue("tip", "firewall", src->id, w.id,
                     QString("红队回传未屏蔽代写字段：%1 → %2").arg(src->label, dst->label),
                     "在连线 dropFields 屏蔽 rewrite_example 可从机制上杜绝红队偷塞代写句。",
                     "在连线防火墙 dropFields 中加入 rewrite_example。", 4);
        }
    }

    rep.score = qBound(15, 100 - penalty, 100);
    return rep;
}

GraphPatch AiArchitect::buildStaticAutoFixPatch(const WorkflowGraph& graph) {
    GraphPatch patch;
    patch.mode = "patch";
    const StaticAuditReport before = runStaticAudit(graph);
    patch.scoreBefore = before.score;
    patch.issues = before.issues;

    QMap<QString, NodeSpec> modNodes;
    QMap<QString, WireSpec> modWires;

    for (const auto& n : graph.nodes) {
        if (n.type == NodeType::Critic && !n.zeroHistory) {
            NodeSpec copy = n;
            copy.zeroHistory = true;
            modNodes.insert(copy.id, copy);
        }
        if (n.type == NodeType::Orchestrator && (n.maxRetries <= 0 || n.maxRetries > 15)) {
            NodeSpec copy = n;
            copy.maxRetries = 3;
            modNodes.insert(copy.id, copy);
        }
    }

    for (const auto& w : graph.wires) {
        const NodeSpec* src = graph.findNode(w.sourceNodeId);
        const NodeSpec* dst = graph.findNode(w.targetNodeId);
        if (!src || !dst) continue;
        WireSpec copy = w;
        bool changed = false;

        if (dst->type == NodeType::Critic) {
            if (src->outputMode == "delimiter" && !copy.firewall.stripThinking) {
                copy.firewall.stripThinking = true;
                copy.firewall.delimiter = src->outputDelimiter.isEmpty() ? "===交付===" : src->outputDelimiter;
                changed = true;
            }
            if (!copy.firewall.zeroHistory) {
                copy.firewall.zeroHistory = true;
                changed = true;
            }
        }
        if (copy.firewall.stripThinking && src->outputMode == "delimiter" &&
            !src->outputDelimiter.trimmed().isEmpty() &&
            copy.firewall.delimiter.trimmed() != src->outputDelimiter.trimmed()) {
            copy.firewall.delimiter = src->outputDelimiter.trimmed();
            changed = true;
        }
        if (src->type == NodeType::Critic && !copy.firewall.dropFields.contains("rewrite_example")) {
            copy.firewall.dropFields = copy.firewall.dropFields.trimmed().isEmpty()
                                           ? QString("rewrite_example")
                                           : (copy.firewall.dropFields + ", rewrite_example");
            changed = true;
        }
        if (changed) modWires.insert(copy.id, copy);
    }

    for (const auto& n : modNodes) patch.upsertNodes.push_back(n);
    for (const auto& w : modWires) patch.upsertWires.push_back(w);

    const WorkflowGraph afterGraph = applyGraphPatch(graph, patch);
    patch.scoreAfter = runStaticAudit(afterGraph).score;
    patch.summary = patch.hasGraphChanges()
                        ? QString("确定性防火墙与契约自动修复：%1 个节点、%2 条连线（静态分 %3 → %4）")
                              .arg(patch.upsertNodes.size())
                              .arg(patch.upsertWires.size())
                              .arg(patch.scoreBefore)
                              .arg(patch.scoreAfter)
                        : QString("静态结构体检完成（%1 分），未发现需硬修复的防火墙/契约断链。").arg(before.score);
    return patch;
}

// ==================== Prompt Builders for the 3 Layers ====================

static QString compactGraphSummaryJson(const WorkflowGraph& g) {
    return QString::fromUtf8(QJsonDocument(g.toJson()).toJson(QJsonDocument::Indented));
}

static QString commonSchemaSpec() {
    return QStringLiteral(R"(【AgentFlow Harness 画布数据结构契约】
节点类型 type 只能从以下 9 种中选择：
- start（入口，输出口 out）
- orchestrator（总控裁决，输出口 dispatch[调度]、pass[通过]；字段 orchestratorMode="rule"|"llm", maxRetries=3）
- agent（思考型执行 Agent，输出口 out；推荐 outputMode="delimiter", outputDelimiter="===交付==="）
- critic（伴生红队/审校官，输出口 verdict[回主控]、pass[放行]、reject[打回]；强烈建议 zeroHistory=true, outputMode="json", jsonFields 含 passed/verdict/questions/keep_good_points）
- condition（条件分支，输出口 true/false）
- loop（循环迭代，输出口 item/done）
- tool（确定性工具/0-Token安检，输出口 out）
- human_gate（人工审批卡点，输出口 approve/reject）
- output（终稿输出，无输出口）

每个 Prompt 节点（orchestrator/agent/critic）的 blocks 思考积木数组元素格式：
{"kind":"role|goal|thinking|input_guide|boundary|output_protocol|example", "title":"简短标题", "content":"纯粹思维引导内容（禁止偷懒写死板黑名单禁词表，要引导角色代入、独立判断与本质追问）", "enabled":true}

每条连线 wire 格式：
{"id":"w_xxx","sourceNodeId":"...","sourcePort":"...","targetNodeId":"...","targetPort":"in","firewall":{"label":"简短动词如调度/送审/结果回主控/通过","stripThinking":true/false,"delimiter":"===交付===","zeroHistory":true/false,"whitelistFields":"","dropFields":"rewrite_example","framingPrefix":""}}

【铁律】
1. 你必须只输出一个合法 JSON 对象（不要在 JSON 外面加多余解释）。
2. 所有节点 label 保持 3～8 字清爽中文，description 保持 2～6 字极简短语（适配极简画布卡片）。
3. 思考积木必须写扎实、可执行、真人思考质感，严禁空话敷衍，严禁给红队留代写后门。
)");
}

static QString buildMacroSystemPrompt() {
    return QStringLiteral(R"(你是 AgentFlow Harness 的「第一层 · 宏观架构师」。
你的职责：根据用户的一句话目标，一次性设计并交付一套高水准、闭环严密、防火墙完备的多 Agent 协作工作流（含全部节点、扎实思考积木、清晰输出协议与连线防火墙）。

)") + commonSchemaSpec() + QStringLiteral(R"(
【返回 JSON 格式】
- 若用户要求从头新建/整套重构，使用 mode="replace" 并提供完整 graph；
- 若用户要求在现有画布上做宏观扩展（如新增一个阶段或并行终审），可使用 mode="patch"（提供 upsertNodes / upsertWires / removeNodeIds / removeWireIds，设 autoLayout=true）。
{
  "mode": "replace" | "patch",
  "workflowName": "简短工作流名称（可选）",
  "summary": "一句话总结本次架构设计与关键亮点",
  "reasoning": "简述为什么这样拆节点、设防火墙与闭环",
  "autoLayout": true,
  "graph": { "nodes": [...], "wires": [...] },
  "upsertNodes": [...],
  "removeNodeIds": [...],
  "upsertWires": [...],
  "removeWireIds": [...]
}
)");
}

static QString buildMicroSystemPrompt(bool challengeMode) {
    QString head = challengeMode
        ? QStringLiteral(R"(你是 AgentFlow Harness 的「第二层 · 微观节点对抗挑战专家」。
你的职责：以零历史毒舌 Prompt 架构师视角，单独审视并“对抗挑战”用户锁定的这一个节点！
逐项拷问它当前的思考积木是否存在：
1. 空话套话或死板规则黑名单腔（缺乏角色感官代入与第一性原理思考）；
2. 角色边界模糊、输出契约与上下游连线脱节；
3. 防跑偏思考不足或红队偷塞代写句风险。
然后直接产出该节点升级重构后的完整 blocks、outputMode/jsonFields 及必要连线调整！)")
        : QStringLiteral(R"(你是 AgentFlow Harness 的「第二层 · 微观节点精准雕琢师」。
你的职责：严格围绕用户锁定的这一个节点，按指令做外科手术级精准微调（重写思考积木、调整输出协议/模型参数，或按要求为其增配伴生红队/辅助节点并接好防火墙连线）。严禁误删或破坏无关节点！)");

    return head + "\n\n" + commonSchemaSpec() + QStringLiteral(R"(
【返回 JSON 格式】
始终使用 mode="patch"（只提交修改的节点和需要新增/修改的连线；若未新增节点设 autoLayout=false，若新增了伴生红队等新节点设 autoLayout=true）：
{
  "mode": "patch",
  "summary": "一句话说明对目标节点做了哪些精准升级",
  "reasoning": "点出原节点的核心短板与本次升级思路",
  "issues": [
    {"severity":"error|warn|tip","category":"prompt|firewall|contract","nodeId":"目标节点ID","title":"挑出的问题","reason":"为什么这是硬伤","suggestion":"已如何重构"}
  ],
  "autoLayout": false,
  "upsertNodes": [ { "id": "必须保留目标节点原id", ... } ],
  "removeNodeIds": [],
  "upsertWires": [],
  "removeWireIds": []
}
)");
}

static QString buildQualitySystemPrompt() {
    return QStringLiteral(R"(你是 AgentFlow Harness 的「第三层 · 效果层提示词打磨与全局质检大师」。
你的唯一目标：全面扫描整个工作流所有节点的提示词（思考积木）、信息防火墙与最近运行实测轨迹，找出一切削弱产出质量、引发 AI 味/规则僵化/防火墙泄漏/契约断链的病根，并直接给出把提示词磨到 95+ 分完美的精准增量 Patch！

【六维必检清单】
1. 思维引导纯度：是否用第一人称角色代入、本质追问、减法提纯，而非死板黑名单/禁词清单？
2. 信息防火墙严密性：送审线是否剥离思考单 + 零历史隔离？红队回传是否屏蔽 rewrite_example？
3. 上下游契约闭环：分隔符、JSON 字段名、条件判断路径是否 100% 对齐？
4. 环路与裁决完备性：是否有死循环隐患或总控缺出口？
5. 提示词信噪比：砍掉所有重复废话、互相打架的指示、空洞形容词！
6. 结合实测运行轨迹（若提供）：如果运行记录或用户吐槽暴露了真实翻车点，必须定位到具体节点与具体思考积木做根治！

)") + commonSchemaSpec() + QStringLiteral(R"(
【返回 JSON 格式】
{
  "mode": "patch",
  "scoreBefore": 0到100整数,
  "scoreAfter": 0到100整数（应用你的 Patch 后的预估分）,
  "summary": "一句话总结本次扫描发现与优化提升",
  "reasoning": "简述最致命的 1～3 个根因及改法",
  "issues": [
    {"severity":"error|warn|tip","category":"prompt|firewall|loop|contract|clarity","nodeId":"...","wireId":"...","title":"简短问题标题","reason":"具体病根","suggestion":"具体改法"}
  ],
  "autoLayout": false,
  "upsertNodes": [ /* 只列出需要优化的节点，必须保留原 id 且给出优化后完整的 blocks */ ],
  "removeNodeIds": [],
  "upsertWires": [ /* 只列出需要修防火墙/契约的连线，保留原 id */ ],
  "removeWireIds": []
}
)");
}

// ==================== AiArchitect Lifecycle & Dispatch ====================

AiArchitect::AiArchitect(Storage* storage, LlmClient* llm, QObject* parent)
    : QObject(parent), storage_(storage), llm_(llm) {}

AiArchitect::~AiArchitect() {
    cancel();
}

void AiArchitect::cleanupActiveProcess() {
    if (activeTimeout_) {
        activeTimeout_->stop();
        activeTimeout_->deleteLater();
        activeTimeout_ = nullptr;
    }
    if (activeProc_) {
        if (activeProc_->state() != QProcess::NotRunning) {
            activeProc_->kill();
            activeProc_->waitForFinished(500);
        }
        activeProc_->deleteLater();
        activeProc_ = nullptr;
    }
}

void AiArchitect::cancel() {
    ++reqToken_;
    busy_ = false;
    cleanupActiveProcess();
}

void AiArchitect::runMacro(const WorkflowGraph& current, const QString& workflowName, const QString& instruction, const AiArchitectConfig& cfg) {
    const QString userPrompt = QString(
        "【当前工作流名称】%1\n"
        "【当前画布状态 JSON】\n%2\n\n"
        "【用户宏观指令】\n%3\n\n"
        "请直接输出符合契约的单一 JSON 对象。"
    ).arg(workflowName, compactGraphSummaryJson(current), instruction);

    dispatchPrompt(AiLayer::Macro, buildMacroSystemPrompt(), userPrompt, current, cfg,
                   /*autoApply=*/true, 1, 1, {}, std::nullopt);
}

void AiArchitect::runMicro(const WorkflowGraph& current, const QString& targetNodeId, const QString& instruction, bool challengeMode, const AiArchitectConfig& cfg) {
    const NodeSpec* target = current.findNode(targetNodeId);
    if (!target) {
        ArchitectResult r;
        r.ok = false;
        r.layer = AiLayer::Micro;
        r.error = "请先在画布上点击选中一个目标节点。";
        emit finished(r);
        return;
    }

    QJsonArray relatedWires;
    QJsonArray neighborNodes;
    QSet<QString> neighborIds;
    for (const auto& w : current.wires) {
        if (w.sourceNodeId == targetNodeId || w.targetNodeId == targetNodeId) {
            relatedWires.append(w.toJson());
            const QString otherId = (w.sourceNodeId == targetNodeId) ? w.targetNodeId : w.sourceNodeId;
            if (!neighborIds.contains(otherId)) {
                neighborIds.insert(otherId);
                if (const auto* nb = current.findNode(otherId)) {
                    neighborNodes.append(QJsonObject{
                        {"id", nb->id},
                        {"type", nodeTypeToString(nb->type)},
                        {"label", nb->label},
                        {"description", nb->description},
                        {"outputMode", nb->outputMode},
                        {"outputDelimiter", nb->outputDelimiter}
                    });
                }
            }
        }
    }

    const QString effectiveInstr = instruction.trimmed().isEmpty()
        ? (challengeMode ? "请对这个节点发起零历史深度对抗挑战，指出它当前提示词和思考积木的所有短板，并直接给出重构后的最佳版本。"
                         : "请优化这个节点的思考积木，使其更自然、更精准、更有深度。")
        : instruction.trimmed();

    const QString userPrompt = QString(
        "【目标锁定节点（必须保留 id=\"%1\"）】\n%2\n\n"
        "【该节点当前编译出的完整提示词】\n%3\n\n"
        "【直接相邻节点摘要】\n%4\n\n"
        "【与该节点相连的连线与防火墙】\n%5\n\n"
        "【用户微观指令】\n%6\n\n"
        "请直接输出符合契约的单一 JSON Patch 对象。"
    ).arg(target->id,
          QString::fromUtf8(QJsonDocument(target->toJson()).toJson(QJsonDocument::Indented)),
          compileBlocksToMarkdown(*target),
          QString::fromUtf8(QJsonDocument(neighborNodes).toJson(QJsonDocument::Indented)),
          QString::fromUtf8(QJsonDocument(relatedWires).toJson(QJsonDocument::Indented)),
          effectiveInstr);

    dispatchPrompt(AiLayer::Micro, buildMicroSystemPrompt(challengeMode), userPrompt, current, cfg,
                   /*autoApply=*/true, 1, 1, {}, std::nullopt);
}

static QString buildQualityUserPrompt(const WorkflowGraph& current,
                                      const QString& instruction,
                                      const std::optional<RunRecord>& latestRun,
                                      int round) {
    const StaticAuditReport staticRep = AiArchitect::runStaticAudit(current);

    QString compiledPrompts;
    for (const auto& n : current.nodes) {
        if (!isPromptNodeType(n.type)) continue;
        compiledPrompts += QString("\n--- 节点 [%1] %2 (%3) ---\n%4\n")
                               .arg(n.id, n.label, nodeTypeToString(n.type), compileBlocksToMarkdown(n));
    }

    QString runSection = "（无近期运行轨迹）";
    if (latestRun.has_value() && !latestRun->steps.empty()) {
        QJsonArray stepSummaries;
        const int maxSteps = qMin(static_cast<int>(latestRun->steps.size()), 12);
        for (int i = 0; i < maxSteps; ++i) {
            const auto& s = latestRun->steps[i];
            stepSummaries.append(QJsonObject{
                {"step", s.stepIndex},
                {"nodeId", s.nodeId},
                {"nodeLabel", s.nodeLabel},
                {"iteration", s.iteration},
                {"routedPort", s.routedPort},
                {"firewallLog", QJsonArray::fromStringList(s.firewallLog)},
                {"outputPreview", s.rawOutput.left(420)}
            });
        }
        runSection = QString("模式：%1 | 状态：%2 | 步骤轨迹：\n%3")
                         .arg(latestRun->mode, latestRun->status,
                              QString::fromUtf8(QJsonDocument(stepSummaries).toJson(QJsonDocument::Indented)));
    }

    const QString userFocus = instruction.trimmed().isEmpty()
        ? QString("这是第 %1 轮效果层全面扫描：请把所有节点的提示词（思考积木）、输出契约与连线防火墙打磨到极致完美（目标 ≥95 分）。").arg(round)
        : QString("【用户效果反馈 / 优化目标（第 %1 轮）】\n%2").arg(round).arg(instruction.trimmed());

    return QString(
        "【当前工作流完整 JSON】\n%1\n\n"
        "【全部 Prompt 节点当前编译后提示词】\n%2\n\n"
        "【0-Token 静态结构初检结果（%3 分）】\n%4\n\n"
        "【最近一次运行轨迹】\n%5\n\n"
        "%6\n\n"
        "请输出单一 JSON 对象（包含 scoreBefore / scoreAfter / issues / upsertNodes / upsertWires）。"
    ).arg(compactGraphSummaryJson(current),
          compiledPrompts,
          QString::number(staticRep.score),
          QString::fromUtf8(QJsonDocument(staticRep.toJson()).toJson(QJsonDocument::Indented)),
          runSection,
          userFocus);
}

void AiArchitect::runQuality(const WorkflowGraph& current,
                             const QString& instruction,
                             const std::optional<RunRecord>& latestRun,
                             bool autoPolishLoop,
                             const AiArchitectConfig& cfg) {
    const QString userPrompt = buildQualityUserPrompt(current, instruction, latestRun, 1);
    dispatchPrompt(AiLayer::Quality, buildQualitySystemPrompt(), userPrompt, current, cfg,
                   /*autoApply=*/autoPolishLoop, 1, autoPolishLoop ? 3 : 1, instruction, latestRun);
}

void AiArchitect::dispatchPrompt(AiLayer layer,
                                 const QString& systemPrompt,
                                 const QString& userPrompt,
                                 const WorkflowGraph& baseGraph,
                                 const AiArchitectConfig& cfg,
                                 bool autoApply,
                                 int polishRound,
                                 int maxPolishRounds,
                                 const QString& qualityInstruction,
                                 const std::optional<RunRecord>& latestRun) {
    cancel();
    busy_ = true;
    const quint64 token = ++reqToken_;

    const QString layerLabel = (layer == AiLayer::Macro) ? "宏观层"
                             : (layer == AiLayer::Micro) ? "微观层"
                             : (maxPolishRounds > 1 ? QString("效果层 · 自动打磨第 %1/%2 轮").arg(polishRound).arg(maxPolishRounds)
                                                    : QString("效果层 · 提示词扫描"));
    emit statusUpdated(QString("%1：正在通过 %2 深度思考…").arg(layerLabel, cfg.driver == "cli" ? "外部 CLI" : "大模型 API"));

    auto onDone = [this, token, layer, baseGraph, cfg, autoApply, polishRound, maxPolishRounds, qualityInstruction, latestRun](
                      bool ok, const QString& text, const QString& err, int ms, const QString& engineLabel) {
        if (token != reqToken_) return;
        busy_ = false;

        ArchitectResult res;
        res.layer = layer;
        res.autoApply = autoApply;
        res.rawReply = text;
        res.durationMs = ms;
        res.engineUsed = engineLabel;
        res.polishRound = polishRound;

        if (!ok) {
            res.ok = false;
            res.error = err;
            emit finished(res);
            return;
        }

        const QJsonValue parsed = extractJsonBlock(text);
        if (!parsed.isObject()) {
            res.ok = false;
            res.error = "模型返回内容未包含合法 JSON Patch，请重试或切换推理能力更强的模型。";
            emit finished(res);
            return;
        }

        res.patch = GraphPatch::fromJson(parsed.toObject(), baseGraph);
        res.ok = true;

        // If Quality Auto-Polish loop has more rounds and score is not yet >= 92 and patch actually made changes
        const bool hasErrors = std::any_of(res.patch.issues.begin(), res.patch.issues.end(),
                                           [](const AuditIssue& i) { return i.severity == "error"; });
        const bool shouldContinueLoop = (layer == AiLayer::Quality && autoApply &&
                                         polishRound < maxPolishRounds &&
                                         res.patch.hasGraphChanges() &&
                                         (res.patch.scoreAfter < 92 || hasErrors));

        if (shouldContinueLoop) {
            emit roundPatchReady(res);
            const WorkflowGraph nextGraph = applyGraphPatch(baseGraph, res.patch);
            const QString nextPrompt = buildQualityUserPrompt(nextGraph, qualityInstruction, latestRun, polishRound + 1);
            dispatchPrompt(layer, buildQualitySystemPrompt(), nextPrompt, nextGraph, cfg,
                           true, polishRound + 1, maxPolishRounds, qualityInstruction, latestRun);
            return;
        }

        emit finished(res);
    };

    if (cfg.driver == "cli") {
        dispatchViaCli(systemPrompt, userPrompt, cfg, token, std::move(onDone));
    } else {
        dispatchViaApi(systemPrompt, userPrompt, cfg, token, std::move(onDone));
    }
}

void AiArchitect::dispatchViaApi(const QString& systemPrompt,
                                 const QString& userPrompt,
                                 const AiArchitectConfig& cfg,
                                 quint64 token,
                                 std::function<void(bool, const QString&, const QString&, int, const QString&)> done) {
    if (!storage_ || !llm_) {
        done(false, "", "内部引擎未就绪。", 0, "API");
        return;
    }
    const auto provOpt = storage_->getProvider(cfg.providerId);
    if (!provOpt.has_value()) {
        done(false, "", "尚未配置模型 API（点右上「设置 → 模型 API 配置」添加，或在「AI 编排引擎」切到外部 CLI 模式）。", 0, "API");
        return;
    }

    const ProviderConfig prov = *provOpt;
    const QString model = cfg.modelOverride.trimmed().isEmpty() ? prov.defaultModel : cfg.modelOverride.trimmed();
    const QString label = QString("%1 / %2").arg(prov.name, model);

    llm_->sendChat(prov, systemPrompt, userPrompt, model, 0.25, 4096, 120000,
                   [this, token, label, cb = std::move(done)](LlmResponse r) mutable {
                       if (token != reqToken_) return;
                       cb(r.ok, r.text, r.error, r.durationMs, label);
                   });
}

void AiArchitect::dispatchViaCli(const QString& systemPrompt,
                                 const QString& userPrompt,
                                 const AiArchitectConfig& cfg,
                                 quint64 token,
                                 std::function<void(bool, const QString&, const QString&, int, const QString&)> done) {
    const QString cmdLine = cfg.cliCommand.trimmed();
    if (cmdLine.isEmpty()) {
        done(false, "", "外部 CLI 命令为空，请在「设置 → AI 编排引擎」中填写（如 codex exec --skip-git-repo-check - 或 claude -p）。", 0, "CLI");
        return;
    }

    cleanupActiveProcess();

    auto* proc = new QProcess(this);
    activeProc_ = proc;

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    activeTimeout_ = timer;

    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();

    auto finishedFlag = std::make_shared<bool>(false);
    auto cbShared = std::make_shared<std::function<void(bool, const QString&, const QString&, int, const QString&)>>(std::move(done));

    auto completeOnce = [this, token, proc, timer, elapsed, finishedFlag, cbShared, cmdLine](bool ok, const QString& out, const QString& err) {
        if (*finishedFlag) return;
        *finishedFlag = true;
        if (timer) {
            timer->stop();
            timer->deleteLater();
        }
        if (proc) {
            proc->deleteLater();
        }
        if (token != reqToken_) return;
        (*cbShared)(ok, out, err, static_cast<int>(elapsed->elapsed()), QString("CLI (%1)").arg(cmdLine.section(' ', 0, 0)));
    };

    connect(timer, &QTimer::timeout, this, [proc, completeOnce]() {
        if (proc && proc->state() != QProcess::NotRunning) proc->kill();
        completeOnce(false, "", "外部 CLI 执行超时（150 秒），请检查 CLI 登录状态或网络。");
    });

    connect(proc, &QProcess::errorOccurred, this, [proc, completeOnce](QProcess::ProcessError e) {
        if (e == QProcess::FailedToStart) {
            completeOnce(false, "", QString("无法启动外部 CLI：%1（请确认命令在系统 PATH 中可用）").arg(proc ? proc->errorString() : QString()));
        }
    });

    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [proc, completeOnce](int exitCode, QProcess::ExitStatus status) {
                const QString out = proc ? QString::fromUtf8(proc->readAllStandardOutput()).trimmed() : QString();
                const QString err = proc ? QString::fromUtf8(proc->readAllStandardError()).trimmed() : QString();
                if (status != QProcess::NormalExit || (exitCode != 0 && out.isEmpty())) {
                    completeOnce(false, out, err.isEmpty() ? QString("外部 CLI 退出码 %1").arg(exitCode) : err.left(320));
                } else {
                    completeOnce(true, out, "");
                }
            });

#ifdef Q_OS_WIN
    proc->start("cmd.exe", {"/C", cmdLine});
#else
    proc->start("/bin/sh", {"-c", cmdLine});
#endif
    timer->start(150000);

    const QByteArray payload = (systemPrompt + "\n\n====================\n\n" + userPrompt).toUtf8();
    proc->write(payload);
    proc->closeWriteChannel();
}

} // namespace af
