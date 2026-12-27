#include "core/ContextEngine.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>
#include <algorithm>
#include <cmath>

namespace af {

namespace {

QString escXmlAttr(QString s) {
    s.replace('"', '\'');
    s.replace('\n', ' ');
    s.replace('\r', ' ');
    return s;
}

QMap<QString, QString> parseXmlAttrs(const QString& attrText) {
    QMap<QString, QString> out;
    static const QRegularExpression reAttr(
        R"RX(([A-Za-z_][A-Za-z0-9_-]*)\s*=\s*(?:"([^"]*)"|'([^']*)'))RX"
    );
    auto it = reAttr.globalMatch(attrText);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString key = m.captured(1).toLower();
        const QString val = m.captured(2).isNull() ? m.captured(3) : m.captured(2);
        out.insert(key, val);
    }
    return out;
}

QStringList splitCsv(const QString& s) {
    QStringList out;
    for (const QString& part : s.split(',', Qt::SkipEmptyParts)) {
        const QString t = part.trimmed();
        if (!t.isEmpty() && !out.contains(t)) out << t;
    }
    return out;
}

std::vector<int> parseTurnList(const QString& spec) {
    std::vector<int> out;
    for (const QString& rawPart : spec.split(',', Qt::SkipEmptyParts)) {
        const QString p = rawPart.trimmed();
        if (p.contains('-')) {
            const QStringList range = p.split('-', Qt::SkipEmptyParts);
            if (range.size() == 2) {
                bool okA = false, okB = false;
                const int a = range[0].trimmed().toInt(&okA);
                const int b = range[1].trimmed().toInt(&okB);
                if (okA && okB && a > 0 && b >= a && (b - a) <= 200) {
                    for (int k = a; k <= b; ++k) {
                        if (std::find(out.begin(), out.end(), k) == out.end()) out.push_back(k);
                    }
                    continue;
                }
            }
        }
        bool ok = false;
        const int n = p.toInt(&ok);
        if (ok && n > 0 && std::find(out.begin(), out.end(), n) == out.end()) {
            out.push_back(n);
        }
    }
    return out;
}

struct TextSpan {
    int start = 0;
    int end = 0;
    QString body;
    bool closed = true;
};

// Locate fenced code block ranges (``` ... ```) so HTML/XML code samples never trigger <graph> parsing
std::vector<std::pair<int, int>> findCodeFenceRanges(const QString& text) {
    std::vector<std::pair<int, int>> ranges;
    int pos = 0;
    while (pos < text.size()) {
        const int open = text.indexOf("```", pos);
        if (open < 0) break;
        const int close = text.indexOf("```", open + 3);
        if (close < 0) {
            ranges.emplace_back(open, text.size());
            break;
        }
        ranges.emplace_back(open, close + 3);
        pos = close + 3;
    }
    return ranges;
}

bool isInsideRanges(int idx, const std::vector<std::pair<int, int>>& ranges) {
    for (const auto& [s, e] : ranges) {
        if (idx >= s && idx < e) return true;
    }
    return false;
}

// Port of XMUDeepLIT/Self-Context native_parser.py graph_spans() + fence-safety
std::vector<TextSpan> findGraphSpans(const QString& text) {
    std::vector<TextSpan> spans;
    const auto fences = findCodeFenceRanges(text);

    static const QRegularExpression reOpen(R"(<graph\b[^>]*>)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reClose(R"(</graph>)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reUnclosedEnd(
        R"(</?tool_call>|<parameter=|<function=|</function>|</parameter>|^\s*Action:)",
        QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption
    );
    static const QRegularExpression reOpElem(
        R"(<(?:node|add|edit|remove)\b[^>]*?(?:/>|>[\s\S]*?</(?:node|add|edit|remove|link|review)>))",
        QRegularExpression::CaseInsensitiveOption
    );
    static const QRegularExpression reOpOpen(
        R"(<(?:node|add|edit|remove)\b)",
        QRegularExpression::CaseInsensitiveOption
    );

    int pos = 0;
    while (pos < text.size()) {
        const auto om = reOpen.match(text, pos);
        if (!om.hasMatch()) break;
        if (isInsideRanges(om.capturedStart(), fences)) {
            pos = om.capturedEnd();
            continue;
        }
        const auto cm = reClose.match(text, om.capturedEnd());
        if (cm.hasMatch() && !isInsideRanges(cm.capturedStart(), fences)) {
            spans.push_back(TextSpan{
                static_cast<int>(om.capturedStart()),
                static_cast<int>(cm.capturedEnd()),
                text.mid(om.capturedEnd(), cm.capturedStart() - om.capturedEnd()),
                true
            });
            pos = cm.capturedEnd();
            continue;
        }
        // Unclosed <graph> block recovery (when model jumps straight into tool call)
        int end = text.size();
        const auto bm = reUnclosedEnd.match(text, om.capturedEnd());
        if (bm.hasMatch()) {
            end = static_cast<int>(bm.capturedStart());
            int lastElemEnd = -1;
            auto it = reOpElem.globalMatch(text.mid(om.capturedEnd(), end - om.capturedEnd()));
            while (it.hasNext()) {
                const auto em = it.next();
                lastElemEnd = static_cast<int>(om.capturedEnd() + em.capturedEnd());
            }
            if (lastElemEnd >= 0) {
                const QString tail = text.mid(lastElemEnd, end - lastElemEnd);
                if (!reOpOpen.match(tail).hasMatch()) {
                    end = lastElemEnd;
                }
            }
        }
        spans.push_back(TextSpan{
            static_cast<int>(om.capturedStart()),
            end,
            text.mid(om.capturedEnd(), end - om.capturedEnd()),
            false
        });
        break;
    }
    return spans;
}

struct ParsedOp {
    QString op;
    QMap<QString, QString> attrs;
    QString content;
};

std::vector<ParsedOp> parseOpsFromBody(const QString& body) {
    std::vector<ParsedOp> ops;
    static const QSet<QString> kKnownOps = {
        "add", "edit", "remove", "link", "review", "fold", "unfold", "restore", "upsert"
    };

    // 1. Primary unified <node op="..."> dialect (and <node ...> fallback -> upsert)
    static const QRegularExpression reNode(
        R"(<node\b([^>]*?)(?:/>|>([\s\S]*?)</(?:node|add|edit|remove|link|review)>))",
        QRegularExpression::CaseInsensitiveOption
    );
    auto it = reNode.globalMatch(body);
    while (it.hasNext()) {
        const auto m = it.next();
        QMap<QString, QString> attrs = parseXmlAttrs(m.captured(1));
        QString op = attrs.take("op").toLower();
        if (op.isEmpty()) op = "upsert";
        if (!kKnownOps.contains(op)) continue;
        ops.push_back(ParsedOp{op, attrs, m.captured(2).trimmed()});
    }
    if (!ops.empty()) return ops;

    // 2. Legacy/fallback <add|edit|remove ...> dialect
    static const QRegularExpression reShort(
        R"(<(add|edit|remove|link|fold|unfold)\b([^>]*?)(?:/>|>([\s\S]*?)</(?:\1|node)>))",
        QRegularExpression::CaseInsensitiveOption
    );
    auto it2 = reShort.globalMatch(body);
    while (it2.hasNext()) {
        const auto m = it2.next();
        ops.push_back(ParsedOp{
            m.captured(1).toLower(),
            parseXmlAttrs(m.captured(2)),
            m.captured(3).trimmed()
        });
    }
    return ops;
}

QString formatTurnNumbersCompact(const std::vector<int>& nums) {
    if (nums.empty()) return "none";
    QStringList parts;
    size_t i = 0;
    while (i < nums.size()) {
        size_t j = i;
        while (j + 1 < nums.size() && nums[j + 1] == nums[j] + 1) ++j;
        if (j > i + 1) parts << QString("%1-%2").arg(nums[i]).arg(nums[j]);
        else if (j == i + 1) parts << QString("%1,%2").arg(nums[i]).arg(nums[j]);
        else parts << QString::number(nums[i]);
        i = j + 1;
    }
    return parts.join(',');
}

// Build a crisp, high-signal digest of tool calls executed in a prior assistant turn
// so follow-up user turns retain concrete commands, file paths, device IDs, and errors.
QString formatPriorStepsDigest(const QJsonArray& steps, int maxSteps, int maxTotalChars) {
    if (steps.isEmpty()) return {};
    const int total = steps.size();
    const int start = qMax(0, total - qMax(1, maxSteps));
    QStringList lines;
    if (start > 0) {
        lines << QString("  ... (%1 earlier tool steps archived in SQLite; call unfold_turn if full logs needed)").arg(start);
    }
    int usedChars = 0;
    for (int i = start; i < total; ++i) {
        const QJsonObject so = steps.at(i).toObject();
        const QString status = so.value("status").toString("completed");
        const QString mark = (status == "failed") ? "×" : "✓";
        const QString label = so.value("nodeLabel").toString().simplified();
        const QString port = so.value("routedPort").toString().trimmed();
        QString rawOut = so.value("rawOutput").toString().simplified();
        if (rawOut.size() > 220) rawOut = rawOut.left(219) + "…";
        QString line = QString("  %1 %2%3")
                           .arg(mark, label, port.isEmpty() ? QString() : QString(" [%1]").arg(port));
        if (!rawOut.isEmpty()) line += QString(" => %1").arg(rawOut);
        if (usedChars + line.size() > maxTotalChars && !lines.isEmpty()) {
            lines << QString("  ... (%1 more steps truncated for budget)").arg(total - i);
            break;
        }
        lines << line;
        usedChars += line.size();
    }
    return lines.join('\n');
}

} // namespace

// ==================== Serialization ====================

QJsonObject WorkingGraphNode::toJson() const {
    QJsonObject obj{
        {"id", id},
        {"type", type},
        {"content", content},
        {"parents", QJsonArray::fromStringList(parents)},
        {"status", status},
        {"source", source},
        {"version", version},
        {"removed", removed}
    };
    if (!extraAttrs.isEmpty()) {
        QJsonObject ea;
        for (auto it = extraAttrs.cbegin(); it != extraAttrs.cend(); ++it) ea.insert(it.key(), it.value());
        obj.insert("extraAttrs", ea);
    }
    return obj;
}

WorkingGraphNode WorkingGraphNode::fromJson(const QJsonObject& obj) {
    WorkingGraphNode n;
    n.id = obj.value("id").toString();
    n.type = obj.value("type").toString("finding");
    n.content = obj.value("content").toString();
    for (const auto& v : obj.value("parents").toArray()) n.parents << v.toString();
    n.status = obj.value("status").toString();
    n.source = obj.value("source").toString();
    n.version = obj.value("version").toInt(1);
    n.removed = obj.value("removed").toBool(false);
    const QJsonObject ea = obj.value("extraAttrs").toObject();
    for (auto it = ea.constBegin(); it != ea.constEnd(); ++it) {
        n.extraAttrs.insert(it.key(), it.value().toString());
    }
    return n;
}

QJsonObject ContextTurn::toJson() const {
    QJsonArray tcArr;
    for (const auto& tc : toolCalls) {
        tcArr.append(QJsonObject{
            {"id", tc.id},
            {"name", tc.name},
            {"args", tc.args},
            {"rawArguments", tc.rawArguments}
        });
    }
    QJsonArray trArr;
    for (const auto& tr : toolResults) {
        trArr.append(QJsonObject{
            {"toolCallId", tr.toolCallId},
            {"toolName", tr.toolName},
            {"content", tr.content}
            // Note: base64 imageDataUrls intentionally omitted from SQLite bloat; text path/summary stays lossless
        });
    }
    return QJsonObject{
        {"assistantText", assistantText},
        {"toolCalls", tcArr},
        {"toolResults", trArr}
    };
}

ContextTurn ContextTurn::fromJson(const QJsonObject& obj, int turnNo, bool folded,
                                  const QString& foldNote, int rawChars, const QString& createdAt) {
    ContextTurn t;
    t.turnNo = turnNo;
    t.folded = folded;
    t.foldNote = foldNote;
    t.rawChars = rawChars;
    t.createdAt = createdAt;
    t.assistantText = obj.value("assistantText").toString();
    for (const auto& v : obj.value("toolCalls").toArray()) {
        const QJsonObject o = v.toObject();
        ToolCallRequest tc;
        tc.id = o.value("id").toString();
        tc.name = o.value("name").toString();
        tc.args = o.value("args").toObject();
        tc.rawArguments = o.value("rawArguments").toString();
        t.toolCalls.push_back(std::move(tc));
    }
    for (const auto& v : obj.value("toolResults").toArray()) {
        const QJsonObject o = v.toObject();
        AgentChatMessage tm;
        tm.role = "tool";
        tm.toolCallId = o.value("toolCallId").toString();
        tm.toolName = o.value("toolName").toString();
        tm.content = o.value("content").toString();
        t.toolResults.push_back(std::move(tm));
    }
    if (t.rawChars <= 0) {
        int c = t.assistantText.size();
        for (const auto& tc : t.toolCalls) c += tc.name.size() + tc.rawArguments.size();
        for (const auto& tr : t.toolResults) c += tr.content.size();
        t.rawChars = c;
    }
    return t;
}

// ==================== Lifecycle & Storage Sync ====================

void ContextEngine::resetInMemory() {
    nodeOrder_.clear();
    nodes_.clear();
    turns_.clear();
    nextTurnNo_ = 1;
    priorSessionMaxTurnNo_ = 0;
    compactionSummary_.clear();
    residualDiff_.clear();
    compactedThroughTurn_ = 0;
    compactionCount_ = 0;
    projectMemories_.clear();
}

void ContextEngine::markPriorSessionBoundary() {
    priorSessionMaxTurnNo_ = turns_.empty() ? 0 : turns_.back().turnNo;
    for (auto& t : turns_) {
        if (t.turnNo <= priorSessionMaxTurnNo_) {
            t.explicitlyUnfolded = false;
        }
    }
}

int ContextEngine::autoFoldBulkyTurns(int keepRecentTurns, int minRawChars) {
    // Collect active turns belonging to the current user prompt (turnNo > priorSessionMaxTurnNo_)
    std::vector<int> currentActive;
    for (const auto& t : turns_) {
        if (t.turnNo <= priorSessionMaxTurnNo_ || t.turnNo <= compactedThroughTurn_) continue;
        if (!t.folded) currentActive.push_back(t.turnNo);
    }
    if (static_cast<int>(currentActive.size()) <= qMax(2, keepRecentTurns)) return 0;

    const int cutoffIdx = static_cast<int>(currentActive.size()) - qMax(2, keepRecentTurns);
    int foldedCount = 0;
    for (int i = 0; i < cutoffIdx; ++i) {
        ContextTurn* t = findTurn(currentActive[static_cast<size_t>(i)]);
        if (!t || t->folded || t->rawChars < minRawChars) continue;
        QStringList callDescs;
        for (const auto& tc : t->toolCalls) {
            QString detail = tc.args.value("path").toString();
            if (detail.isEmpty()) detail = tc.args.value("command").toString().simplified().left(48);
            if (detail.isEmpty()) detail = tc.args.value("url").toString().left(48);
            callDescs << (detail.isEmpty() ? tc.name : QString("%1(%2)").arg(tc.name, detail));
        }
        const QString note = QString("auto-folded bulky turn (%1 chars): %2")
                                 .arg(t->rawChars)
                                 .arg(callDescs.isEmpty() ? QString("tool step") : callDescs.join(", "));
        if (foldTurn(t->turnNo, note)) {
            ++foldedCount;
        }
    }
    return foldedCount;
}

void ContextEngine::loadSession(Storage* storage, const QString& projectId, const QString& threadId, int windowBudgetTokens) {
    resetInMemory();
    storage_ = storage;
    projectId_ = projectId;
    threadId_ = threadId;
    windowBudgetTokens_ = qBound(8192, windowBudgetTokens, 1000000);
    if (!storage_) return;

    if (!projectId_.isEmpty()) {
        projectMemories_ = storage_->listProjectMemories(projectId_, 24);
    }
    if (threadId_.isEmpty()) return;

    if (const auto st = storage_->getContextState(threadId_)) {
        loadGraphJson(st->graphJson);
        compactionSummary_ = st->compactionSummary;
        residualDiff_ = st->residualDiff;
        compactedThroughTurn_ = st->compactedThroughTurn;
        compactionCount_ = st->compactionCount;
    }

    const auto savedTurns = storage_->listContextTurns(threadId_);
    for (const auto& rec : savedTurns) {
        turns_.push_back(ContextTurn::fromJson(rec.rawJson, rec.turnNo, rec.folded,
                                               rec.foldNote, rec.rawChars, rec.createdAt));
        if (rec.turnNo >= nextTurnNo_) nextTurnNo_ = rec.turnNo + 1;
    }
}

QJsonObject ContextEngine::serializeGraphJson() const {
    QJsonArray arr;
    for (const QString& id : nodeOrder_) {
        const auto it = nodes_.constFind(id);
        if (it != nodes_.constEnd()) arr.append(it->toJson());
    }
    return QJsonObject{{"nodes", arr}};
}

void ContextEngine::loadGraphJson(const QJsonObject& obj) {
    nodeOrder_.clear();
    nodes_.clear();
    for (const auto& v : obj.value("nodes").toArray()) {
        WorkingGraphNode n = WorkingGraphNode::fromJson(v.toObject());
        if (n.id.isEmpty()) continue;
        if (!nodes_.contains(n.id)) nodeOrder_.append(n.id);
        nodes_.insert(n.id, std::move(n));
    }
}

void ContextEngine::persistState() {
    if (!storage_ || threadId_.isEmpty()) return;
    ContextStateRecord rec;
    rec.threadId = threadId_;
    rec.graphJson = serializeGraphJson();
    rec.compactionSummary = compactionSummary_;
    rec.residualDiff = residualDiff_;
    rec.compactedThroughTurn = compactedThroughTurn_;
    rec.compactionCount = compactionCount_;
    rec.updatedAt = utcNowIso();
    storage_->saveContextState(rec);
}

// ==================== CJK-Aware Token Estimation ====================

int ContextEngine::estimateTokens(const QString& text) {
    if (text.isEmpty()) return 0;
    int cjk = 0;
    int ascii = 0;
    for (const QChar ch : text) {
        if (ch.unicode() >= 0x2E80) ++cjk;
        else ++ascii;
    }
    // CJK averages ~1.25 chars/token; code/JSON/ASCII averages ~3.2 chars/token (conservative to prevent 64K surprises)
    return static_cast<int>(std::ceil(cjk / 1.25 + ascii / 3.2));
}

int ContextEngine::estimateMessageTokens(const AgentChatMessage& msg) {
    int t = 6 + estimateTokens(msg.content);
    for (const auto& tc : msg.toolCalls) {
        t += 12 + estimateTokens(tc.name) + estimateTokens(tc.rawArguments);
    }
    t += static_cast<int>(msg.imageDataUrls.size()) * 768;
    return t;
}

int ContextEngine::estimateMessagesTokens(const std::vector<AgentChatMessage>& msgs) {
    int total = 0;
    for (const auto& m : msgs) total += estimateMessageTokens(m);
    return total;
}

// ==================== Protocol & Project Memory Prompt ====================

QString ContextEngine::buildContextProtocolPrompt(bool enableSubagentTool, bool enableMemoryTool) {
    QString p = QStringLiteral(
        "\n\n## Self-Context & Reversible Memory Protocol (Universal Context Management)\n"
        "You manage a persistent `<graph>` working memory and can reversibly fold/unfold older tool turns so your context stays crisp and high-signal.\n"
        "Before your normal reply or tool call, you MAY optionally emit a `<graph>...</graph>` block ONLY when you establish an important fact, hit a dead end, or fold/unfold old turns (otherwise omit `<graph>` completely):\n"
        "```xml\n"
        "<graph>\n"
        "  <node op=\"add\" id=\"f1\" type=\"finding\" source=\"src/ui/hud.js:99\">btn-upgrade is null before tower selection</node>\n"
        "  <node op=\"add\" id=\"d1\" type=\"deadend\">regex patch failed due to CRLF</node>\n"
        "  <node op=\"edit\" id=\"f1\" status=\"fixed\">added null guard on btn-upgrade</node>\n"
        "  <node op=\"remove\" id=\"d1\"/>\n"
        "  <node op=\"fold\" turns=\"1,2\">explored workspace layout and package.json -> recorded in f1</node>\n"
        "</graph>\n"
        "```\n"
        "- Node types: `goal`, `subgoal`, `finding`, `hypothesis`, `deadend`, `plan`, `answer`. Keep each node crisp (1 line, include `file:line` or symbol names).\n"
        "- **Reversible Whole-Turn Fold**: Once an older turn's large file reads or shell logs are captured in `<graph>` (or proved irrelevant), fold it with `<node op=\"fold\" turns=\"1,2\">brief summary</node>`. All raw tool outputs remain 100% lossless in SQLite.\n"
        "- **Lossless Unfold**: To recover exact original output from any folded or compacted turn without re-running tools, emit `<node op=\"unfold\" turns=\"2\"/>` or call the `unfold_turn` tool.\n"
        "- Under `<graph>` you will see live `[Context Status: ...]` with token usage and turn numbers. Proactively fold old bulky turns when usage rises above 50%.\n"
    );
    if (enableSubagentTool) {
        p += QStringLiteral(
            "- **Isolated Sub-Agent (`spawn_subagent`)**: For heavy read-only exploration (auditing multiple files, searching large codebases, tracing bugs across modules), delegate to `spawn_subagent` so bulky reads stay isolated in a fresh context and only the crisp answer enters your main window.\n"
        );
    }
    if (enableMemoryTool) {
        p += QStringLiteral(
            "- **Cross-Session Project Memory (`save_project_memory`)**: When you discover a durable project-specific build command, architecture invariant, or subtle pitfall worth remembering in future conversations, save a 1-line note via `save_project_memory`.\n"
        );
    }
    return p;
}

QString ContextEngine::formatProjectMemoriesSection() const {
    if (projectMemories_.empty()) return {};
    QStringList lines;
    lines << "## Project Experience Memory (Cross-Session Residual)";
    for (const auto& m : projectMemories_) {
        lines << QString("- [%1]%2 %3")
                     .arg(m.category, m.pinned ? " [pinned]" : "", m.content);
    }
    return lines.join('\n');
}

// ==================== Graph & Fold/Unfold Application ====================

GraphOpResult ContextEngine::applyModelReply(const QString& rawAssistantText) {
    GraphOpResult res;
    const auto spans = findGraphSpans(rawAssistantText);

    // 1. Parse ops from every <graph> block (or bare <node op="..."> if model forgot wrapper)
    std::vector<ParsedOp> ops;
    if (!spans.empty()) {
        for (const auto& sp : spans) {
            auto sub = parseOpsFromBody(sp.body);
            ops.insert(ops.end(), sub.begin(), sub.end());
        }
    } else {
        static const QRegularExpression reBareOp(
            R"(<node\b[^>]*\bop\s*=[^>]*?(?:/>|>[\s\S]*?</node>))",
            QRegularExpression::CaseInsensitiveOption
        );
        const auto fences = findCodeFenceRanges(rawAssistantText);
        auto it = reBareOp.globalMatch(rawAssistantText);
        while (it.hasNext()) {
            const auto m = it.next();
            if (isInsideRanges(m.capturedStart(), fences)) continue;
            auto sub = parseOpsFromBody(m.captured(0));
            ops.insert(ops.end(), sub.begin(), sub.end());
        }
    }

    // 2. Strip <graph> blocks (outside code fences) from user-facing text
    if (spans.empty()) {
        res.strippedText = rawAssistantText;
        if (!ops.empty()) {
            static const QRegularExpression reStripBare(
                R"([ \t]*<node\b[^>]*\bop\s*=[^>]*?(?:/>|>[\s\S]*?</node>)[ \t]*\n?)",
                QRegularExpression::CaseInsensitiveOption
            );
            res.strippedText.remove(reStripBare);
        }
    } else {
        QString cleaned;
        int pos = 0;
        for (const auto& sp : spans) {
            cleaned += rawAssistantText.mid(pos, sp.start - pos);
            pos = sp.end;
        }
        cleaned += rawAssistantText.mid(pos);
        // Strip stray closing </graph> tags ONLY outside fenced code blocks
        const auto cleanedFences = findCodeFenceRanges(cleaned);
        static const QRegularExpression reStrayClose(R"(</graph>\s*)", QRegularExpression::CaseInsensitiveOption);
        QString finalClean;
        int cpos = 0;
        auto scIt = reStrayClose.globalMatch(cleaned);
        while (scIt.hasNext()) {
            const auto sm = scIt.next();
            if (isInsideRanges(sm.capturedStart(), cleanedFences)) continue;
            finalClean += cleaned.mid(cpos, sm.capturedStart() - cpos);
            cpos = sm.capturedEnd();
        }
        finalClean += cleaned.mid(cpos);
        res.strippedText = finalClean;
    }
    while (res.strippedText.startsWith('\n') || res.strippedText.startsWith('\r')) {
        res.strippedText.remove(0, 1);
    }

    // 3. Apply each parsed operation
    bool anyStateChange = false;
    for (const auto& p : ops) {
        const QString id = p.attrs.value("id").isEmpty() ? p.attrs.value("target") : p.attrs.value("id");

        if (p.op == "add" || p.op == "upsert") {
            const QString nodeId = id.isEmpty() ? QString("n%1").arg(nodeOrder_.size() + 1) : id;
            const bool existed = nodes_.contains(nodeId) && !nodes_[nodeId].removed;
            WorkingGraphNode node = nodes_.contains(nodeId) ? nodes_[nodeId] : WorkingGraphNode{};
            node.id = nodeId;
            node.removed = false;
            if (p.attrs.contains("type")) node.type = p.attrs.value("type");
            if (p.attrs.contains("parents")) node.parents = splitCsv(p.attrs.value("parents"));
            if (p.attrs.contains("status")) node.status = p.attrs.value("status");
            if (p.attrs.contains("source")) node.source = p.attrs.value("source");
            if (!p.content.isEmpty()) node.content = p.content.left(420);
            for (auto it = p.attrs.cbegin(); it != p.attrs.cend(); ++it) {
                if (it.key() == "id" || it.key() == "target" || it.key() == "type" ||
                    it.key() == "parents" || it.key() == "status" || it.key() == "source") {
                    continue;
                }
                node.extraAttrs.insert(it.key(), it.value());
            }
            if (existed) {
                ++node.version;
                ++res.nodesEdited;
            } else {
                if (!nodeOrder_.contains(nodeId)) nodeOrder_.append(nodeId);
                ++res.nodesAdded;
            }
            nodes_.insert(nodeId, std::move(node));
            res.graphMutated = true;
            anyStateChange = true;
        } else if (p.op == "edit") {
            if (id.isEmpty() || !nodes_.contains(id)) {
                res.errors << QString("edit: node '%1' not found").arg(id);
                continue;
            }
            auto& node = nodes_[id];
            node.removed = false;
            if (p.attrs.contains("type")) node.type = p.attrs.value("type");
            if (p.attrs.contains("parents")) node.parents = splitCsv(p.attrs.value("parents"));
            if (p.attrs.contains("status")) node.status = p.attrs.value("status");
            if (p.attrs.contains("source")) node.source = p.attrs.value("source");
            if (!p.content.isEmpty()) node.content = p.content.left(420);
            ++node.version;
            ++res.nodesEdited;
            res.graphMutated = true;
            anyStateChange = true;
        } else if (p.op == "link") {
            if (id.isEmpty() || !nodes_.contains(id)) {
                res.errors << QString("link: node '%1' not found").arg(id);
                continue;
            }
            auto& node = nodes_[id];
            for (const QString& par : splitCsv(p.attrs.value("parents"))) {
                if (!node.parents.contains(par)) node.parents << par;
            }
            ++node.version;
            ++res.nodesEdited;
            res.graphMutated = true;
            anyStateChange = true;
        } else if (p.op == "remove") {
            if (id.isEmpty() || !nodes_.contains(id)) {
                res.errors << QString("remove: node '%1' not found").arg(id);
                continue;
            }
            nodes_[id].removed = true;
            ++res.nodesRemoved;
            res.graphMutated = true;
            anyStateChange = true;
        } else if (p.op == "restore") {
            if (id.isEmpty() || !nodes_.contains(id)) {
                res.errors << QString("restore: node '%1' not found").arg(id);
                continue;
            }
            nodes_[id].removed = false;
            ++res.nodesEdited;
            res.graphMutated = true;
            anyStateChange = true;
        } else if (p.op == "fold") {
            const QString turnSpec = p.attrs.value("turns").isEmpty() ? p.attrs.value("turn") : p.attrs.value("turns");
            const auto turnNums = parseTurnList(turnSpec);
            const QString note = p.content.left(400);
            for (int tn : turnNums) {
                QString err;
                if (foldTurn(tn, note, &err)) {
                    res.foldedTurns.push_back(tn);
                    anyStateChange = true;
                } else if (!err.isEmpty()) {
                    res.errors << err;
                }
            }
        } else if (p.op == "unfold") {
            const QString turnSpec = p.attrs.value("turns").isEmpty() ? p.attrs.value("turn") : p.attrs.value("turns");
            const auto turnNums = parseTurnList(turnSpec);
            for (int tn : turnNums) {
                QString err;
                if (unfoldTurn(tn, &err)) {
                    res.unfoldedTurns.push_back(tn);
                    anyStateChange = true;
                } else if (!err.isEmpty()) {
                    res.errors << err;
                }
            }
        }
    }

    if (anyStateChange) persistState();
    return res;
}

// ==================== Lossless Turn Storage & Fold/Unfold ====================

ContextTurn* ContextEngine::findTurn(int turnNo) {
    for (auto& t : turns_) {
        if (t.turnNo == turnNo) return &t;
    }
    return nullptr;
}

const ContextTurn* ContextEngine::findTurn(int turnNo) const {
    for (const auto& t : turns_) {
        if (t.turnNo == turnNo) return &t;
    }
    return nullptr;
}

int ContextEngine::beginTurn(const QString& cleanedAssistantText, const std::vector<ToolCallRequest>& toolCalls) {
    ContextTurn t;
    t.turnNo = nextTurnNo_++;
    t.assistantText = cleanedAssistantText;
    t.toolCalls = toolCalls;
    t.createdAt = utcNowIso();
    t.rawChars = cleanedAssistantText.size();
    for (const auto& tc : toolCalls) t.rawChars += tc.name.size() + tc.rawArguments.size();
    turns_.push_back(std::move(t));
    return turns_.back().turnNo;
}

void ContextEngine::appendToolResultToTurn(int turnNo, const AgentChatMessage& toolMsg) {
    ContextTurn* t = findTurn(turnNo);
    if (!t) return;
    t->toolResults.push_back(toolMsg);
    t->rawChars += toolMsg.content.size();
}

void ContextEngine::commitTurnToStorage(int turnNo) {
    if (!storage_ || threadId_.isEmpty()) return;
    const ContextTurn* t = findTurn(turnNo);
    if (!t) return;
    ContextTurnRecord rec;
    rec.threadId = threadId_;
    rec.turnNo = t->turnNo;
    rec.rawJson = t->toJson();
    rec.folded = t->folded;
    rec.foldNote = t->foldNote;
    rec.rawChars = t->rawChars;
    rec.createdAt = t->createdAt;
    storage_->saveContextTurn(rec);
}

bool ContextEngine::foldTurn(int turnNo, const QString& note, QString* errOut) {
    ContextTurn* t = findTurn(turnNo);
    if (!t) {
        if (errOut) *errOut = QString("fold: turn %1 does not exist").arg(turnNo);
        return false;
    }
    t->folded = true;
    t->explicitlyUnfolded = false;
    t->foldNote = note.trimmed().isEmpty() ? QString("(no summary note provided)") : note.trimmed().left(400);
    if (storage_ && !threadId_.isEmpty()) {
        storage_->updateContextTurnFold(threadId_, turnNo, true, t->foldNote);
    }
    return true;
}

bool ContextEngine::unfoldTurn(int turnNo, QString* errOut) {
    ContextTurn* t = findTurn(turnNo);
    if (!t && storage_ && !threadId_.isEmpty()) {
        if (const auto rec = storage_->getContextTurn(threadId_, turnNo)) {
            turns_.push_back(ContextTurn::fromJson(rec->rawJson, rec->turnNo, false, rec->foldNote, rec->rawChars, rec->createdAt));
            std::sort(turns_.begin(), turns_.end(), [](const ContextTurn& a, const ContextTurn& b) {
                return a.turnNo < b.turnNo;
            });
            t = findTurn(turnNo);
        }
    }
    if (!t) {
        if (errOut) *errOut = QString("unfold: turn %1 not found in lossless archive").arg(turnNo);
        return false;
    }
    t->folded = false;
    t->explicitlyUnfolded = true;
    if (storage_ && !threadId_.isEmpty()) {
        storage_->updateContextTurnFold(threadId_, turnNo, false, t->foldNote);
    }
    return true;
}

QString ContextEngine::inspectRawTurn(int turnNo, int maxChars) const {
    const ContextTurn* t = findTurn(turnNo);
    ContextTurn loaded;
    if (!t && storage_ && !threadId_.isEmpty()) {
        if (const auto rec = storage_->getContextTurn(threadId_, turnNo)) {
            loaded = ContextTurn::fromJson(rec->rawJson, rec->turnNo, rec->folded, rec->foldNote, rec->rawChars, rec->createdAt);
            t = &loaded;
        }
    }
    if (!t) {
        return QString("Turn #%1 not found in lossless history archive (available turns: %2).")
            .arg(turnNo)
            .arg(turns_.empty() ? QString("none") : QString("1..%1").arg(turns_.back().turnNo));
    }

    QString out;
    out += QString("=== Lossless Raw Archive: Turn #%1 (%2, %3 chars) ===\n")
               .arg(t->turnNo)
               .arg(t->folded ? "currently folded" : "active")
               .arg(t->rawChars);
    if (!t->assistantText.trimmed().isEmpty()) {
        out += QString("\n[Assistant]\n%1\n").arg(t->assistantText.trimmed());
    }
    for (size_t i = 0; i < t->toolCalls.size(); ++i) {
        const auto& tc = t->toolCalls[i];
        out += QString("\n[Tool Call %1: %2 (id=%3)]\n%4\n")
                   .arg(i + 1)
                   .arg(tc.name, tc.id, tc.rawArguments);
    }
    for (size_t i = 0; i < t->toolResults.size(); ++i) {
        const auto& tr = t->toolResults[i];
        out += QString("\n[Tool Result %1: %2 (call_id=%3)]\n%4\n")
                   .arg(i + 1)
                   .arg(tr.toolName, tr.toolCallId, tr.content);
    }
    if (maxChars > 0 && out.size() > maxChars) {
        const int head = maxChars * 2 / 3;
        const int tail = maxChars - head - 80;
        out = out.left(head)
              + QString("\n\n... [truncated %1 chars of raw turn #%2; raise max_chars if needed] ...\n\n")
                    .arg(out.size() - maxChars)
                    .arg(turnNo)
              + (tail > 0 ? out.right(tail) : QString());
    }
    return out;
}

// ==================== Working Graph XML & Message Assembly ====================

int ContextEngine::activeGraphNodeCount() const {
    int count = 0;
    for (const QString& id : nodeOrder_) {
        const auto it = nodes_.constFind(id);
        if (it != nodes_.constEnd() && !it->removed) ++count;
    }
    return count;
}

void ContextEngine::upsertSystemGraphNode(const QString& id, const QString& type, const QString& content, const QString& source) {
    const QString nid = id.trimmed();
    const QString body = content.trimmed().left(320);
    if (nid.isEmpty() || body.isEmpty()) return;
    if (!nodes_.contains(nid)) {
        nodeOrder_.push_back(nid);
    }
    WorkingGraphNode n = nodes_.value(nid);
    n.id = nid;
    n.type = type.trimmed().isEmpty() ? QString("finding") : type.trimmed();
    n.content = body;
    if (!source.trimmed().isEmpty()) n.source = source.trimmed();
    n.removed = false;
    n.version = qMax(1, n.version + (nodes_.contains(nid) ? 1 : 0));
    nodes_[nid] = n;
    persistState();
}

QString ContextEngine::serializeGraphXml() const {
    QStringList lines;
    lines << "<graph>";
    for (const QString& id : nodeOrder_) {
        const auto it = nodes_.constFind(id);
        if (it == nodes_.constEnd() || it->removed) continue;
        const auto& n = *it;
        QStringList attrs;
        attrs << QString("id=\"%1\"").arg(escXmlAttr(n.id));
        attrs << QString("type=\"%1\"").arg(escXmlAttr(n.type));
        if (!n.parents.isEmpty()) attrs << QString("parents=\"%1\"").arg(escXmlAttr(n.parents.join(',')));
        if (!n.status.isEmpty()) attrs << QString("status=\"%1\"").arg(escXmlAttr(n.status));
        if (!n.source.isEmpty()) attrs << QString("source=\"%1\"").arg(escXmlAttr(n.source));
        for (auto eit = n.extraAttrs.cbegin(); eit != n.extraAttrs.cend(); ++eit) {
            attrs << QString("%1=\"%2\"").arg(eit.key(), escXmlAttr(eit.value()));
        }
        if (n.version > 1) attrs << QString("v=\"%1\"").arg(n.version);
        lines << QString("  <node %1>%2</node>").arg(attrs.join(' '), n.content);
    }
    lines << "</graph>";
    return lines.join('\n');
}

QString ContextEngine::buildTelemetryFooter(const std::vector<AgentChatMessage>& draftMsgs, int staleGraphRounds) const {
    const int used = estimateMessagesTokens(draftMsgs);
    const double ratio = windowBudgetTokens_ > 0 ? (static_cast<double>(used) / windowBudgetTokens_) : 0.0;
    const int pct = qBound(0, static_cast<int>(std::round(ratio * 100.0)), 100);

    std::vector<int> activeNums;
    std::vector<int> foldedNums;
    for (const auto& t : turns_) {
        const bool isPriorArchived = (t.turnNo <= priorSessionMaxTurnNo_ && !t.explicitlyUnfolded);
        const bool isCompactedArchived = (t.turnNo <= compactedThroughTurn_ && !t.explicitlyUnfolded);
        if (isPriorArchived || isCompactedArchived || t.folded) {
            foldedNums.push_back(t.turnNo);
        } else {
            activeNums.push_back(t.turnNo);
        }
    }

    QString footer;
    if (activeGraphNodeCount() > 0) {
        footer += "\n\n" + serializeGraphXml();
    }
    footer += QString("\n\n[Context Status: ~%1 / %2 tokens (%3%) | Active turns: %4 | Folded/Archived turns: %5]")
                  .arg(used)
                  .arg(windowBudgetTokens_)
                  .arg(pct)
                  .arg(formatTurnNumbersCompact(activeNums), formatTurnNumbersCompact(foldedNums));

    if (ratio >= 0.72 && activeNums.size() >= 2) {
        footer += QString("\n[Context Pressure Warning: %1% full. Fold completed turns with <node op=\"fold\" turns=\"...\"/> after recording key facts in <graph>, or auto residual compaction will trigger at 80%.]")
                      .arg(pct);
    }
    if (staleGraphRounds >= 4 && activeNums.size() >= 4) {
        footer += QStringLiteral("\n[Self-Context Hint: Your working graph has not changed for several rounds. Record new findings or fold obsolete turns so context stays sharp.]");
    }
    return footer;
}

QStringList ContextEngine::recentUsedToolNames(int maxTurns) const {
    QStringList out;
    const int n = static_cast<int>(turns_.size());
    const int start = qMax(0, n - qMax(1, maxTurns));
    for (int i = start; i < n; ++i) {
        for (const auto& tc : turns_[static_cast<size_t>(i)].toolCalls) {
            const QString nm = tc.name.trimmed();
            if (!nm.isEmpty() && nm != "search_tools" && !out.contains(nm)) {
                out << nm;
            }
        }
    }
    return out;
}

std::vector<AgentChatMessage> ContextEngine::assembleMessages(
    const QString& systemPrompt,
    const std::vector<ThreadMessage>& priorThreadHistory,
    const AgentChatMessage& currentUserMessage,
    int staleGraphRounds) const {
    std::vector<AgentChatMessage> out;

    // 1. Stable System Prompt (prefix-cache friendly + Qwen/llama.cpp Jinja safe: NEVER emit assistant before first user!)
    AgentChatMessage sys;
    sys.role = "system";
    sys.content = systemPrompt;
    const QString projMem = formatProjectMemoriesSection();
    if (!projMem.isEmpty()) {
        sys.content += "\n\n" + projMem;
    }
    // Embed Residual Compaction Checkpoint inside system so messages[1] is ALWAYS role="user"
    if (compactedThroughTurn_ > 0 && (!compactionSummary_.isEmpty() || !residualDiff_.isEmpty())) {
        sys.content += QString("\n\n=== CONTEXT COMPACTION CHECKPOINT #%1 (Turns 1..%2 compacted; all raw turns remain 100% lossless via unfold_turn) ===\n")
                           .arg(compactionCount_)
                           .arg(compactedThroughTurn_);
        if (!compactionSummary_.trimmed().isEmpty()) {
            sys.content += "\n## Handoff Summary\n" + compactionSummary_.trimmed() + "\n";
        }
        if (!residualDiff_.trimmed().isEmpty()) {
            sys.content += "\n## Residual Diff (High-Fidelity Omissions & Dead Ends)\n" + residualDiff_.trimmed() + "\n";
        }
    }

    // Fallback digest of recent prior SQLite context_turns if priorThreadHistory lacks step details
    bool historyHasStepMeta = false;
    for (const auto& m : priorThreadHistory) {
        if (m.role == "assistant" && !m.meta.value("steps").toArray().isEmpty()) {
            historyHasStepMeta = true;
            break;
        }
    }
    if (!historyHasStepMeta && priorSessionMaxTurnNo_ > compactedThroughTurn_) {
        QStringList turnLines;
        int shown = 0;
        for (int i = static_cast<int>(turns_.size()) - 1; i >= 0 && shown < 10; --i) {
            const auto& t = turns_[static_cast<size_t>(i)];
            if (t.turnNo > priorSessionMaxTurnNo_ || t.turnNo <= compactedThroughTurn_) continue;
            QStringList calls;
            for (size_t k = 0; k < t.toolCalls.size(); ++k) {
                const auto& tc = t.toolCalls[k];
                QString snip;
                if (k < t.toolResults.size()) {
                    snip = t.toolResults[k].content.simplified().left(160);
                }
                calls << QString("%1(%2)%3")
                             .arg(tc.name, tc.rawArguments.simplified().left(90),
                                  snip.isEmpty() ? QString() : QString(" => %1").arg(snip));
            }
            if (!calls.isEmpty()) {
                turnLines.prepend(QString("- [Turn #%1] %2").arg(t.turnNo).arg(calls.join(" ; ")));
                ++shown;
            }
        }
        if (!turnLines.isEmpty()) {
            sys.content += "\n\n## Recent Prior Tool Activity (call unfold_turn(k) for verbatim logs)\n" + turnLines.join('\n');
        }
    }
    out.push_back(std::move(sys));

    // Helper: append plain user/assistant history while guaranteeing strict alternating roles
    // (never system -> assistant, never user -> user, never plain assistant -> assistant)
    auto appendNormalizedHistory = [&out](const QString& role, const QString& text) {
        const QString trimmed = text.trimmed();
        if (trimmed.isEmpty()) return;
        if (role == "assistant" && out.size() == 1 && out.back().role == "system") {
            // Leading assistant message before any user turn: fold into system context so Qwen/Jinja stays valid!
            out[0].content += "\n\n## Earlier Assistant Context\n" + trimmed;
            return;
        }
        if (!out.empty() && out.back().role == role && out.back().toolCalls.empty() && out.back().imageDataUrls.isEmpty()) {
            out.back().content += "\n\n---\n\n" + trimmed;
            return;
        }
        AgentChatMessage cm;
        cm.role = role;
        cm.content = trimmed;
        out.push_back(std::move(cm));
    };

    // 2. Prior Thread History (bounded; preserves BOTH prose AND concrete tool execution digests, even for stopped runs!)
    const int maxPrior = (compactedThroughTurn_ > 0) ? 8 : 18;
    const int histEnd = static_cast<int>(priorThreadHistory.size());
    const int histStart = qMax(0, histEnd - maxPrior);
    const int maxProseChars = (compactedThroughTurn_ > 0) ? 2500 : 5000;
    const int maxStepDigestChars = (compactedThroughTurn_ > 0) ? 1600 : 3200;

    for (int i = histStart; i < histEnd; ++i) {
        const auto& m = priorThreadHistory[static_cast<size_t>(i)];
        if (m.role == "user") {
            QString body = m.content.trimmed().left(maxProseChars);
            const QJsonArray atts = m.meta.value("attachments").toArray();
            if (!atts.isEmpty()) {
                QStringList names;
                for (const auto& v : atts) names << v.toString();
                if (!names.isEmpty()) body += QString("\n[Attachments: %1]").arg(names.join(", "));
            }
            appendNormalizedHistory("user", body);
        } else if (m.role == "assistant") {
            const QJsonArray steps = m.meta.value("steps").toArray();
            const QString digest = formatPriorStepsDigest(steps, 12, maxStepDigestChars);
            const QString prose = m.content.trimmed().left(maxProseChars);
            QString combined;
            if (!digest.isEmpty() && !prose.isEmpty()) {
                combined = QString("<prior_tool_trace count=\"%1\">\n%2\n</prior_tool_trace>\n\n%3")
                               .arg(steps.size())
                               .arg(digest, prose);
            } else if (!digest.isEmpty()) {
                // Critical: stopped / interrupted / max-rounds run with empty final prose MUST NOT be dropped!
                combined = QString("[Previous assistant turn stopped/interrupted after %1 tool call(s); trace below:]\n<prior_tool_trace count=\"%1\">\n%2\n</prior_tool_trace>")
                               .arg(steps.size())
                               .arg(digest);
            } else {
                combined = prose;
            }
            appendNormalizedHistory("assistant", combined);
        }
    }

    // 3. Prior completed turns explicitly unfolded on demand (MUST stay BEFORE currentUserMessage!)
    for (const auto& t : turns_) {
        if (t.turnNo > priorSessionMaxTurnNo_) break;
        if (!t.explicitlyUnfolded) continue;
        if (!out.empty() && out.back().role == "system") {
            AgentChatMessage uStub;
            uStub.role = "user";
            uStub.content = QString("[Restored prior context: Turn #%1]").arg(t.turnNo);
            out.push_back(std::move(uStub));
        }
        AgentChatMessage am;
        am.role = "assistant";
        am.content = t.assistantText;
        am.toolCalls = t.toolCalls;
        out.push_back(std::move(am));
        for (const auto& tr : t.toolResults) {
            out.push_back(tr);
        }
    }

    // 4. Current User Turn (MUST appear AFTER all prior thread history & prior tool turns!)
    // If previous history ended on a dangling user turn (e.g. crash before any reply), insert a neutral assistant
    // turn so strict user/assistant alternation holds across Qwen/Anthropic/Gemini/OpenAI!
    if (!out.empty() && out.back().role == "user") {
        AgentChatMessage bridge;
        bridge.role = "assistant";
        bridge.content = "[上一条用户消息未产生回复]";
        out.push_back(std::move(bridge));
    }
    out.push_back(currentUserMessage);

    // 5. Active Turn History F_t created DURING THIS user turn (turnNo > priorSessionMaxTurnNo_)
    bool hasCurrentTurnActivity = false;
    for (const auto& t : turns_) {
        if (t.turnNo <= priorSessionMaxTurnNo_) continue;
        if (t.turnNo <= compactedThroughTurn_ && !t.explicitlyUnfolded) {
            continue;
        }
        hasCurrentTurnActivity = true;
        if (t.folded) {
            AgentChatMessage stub;
            stub.role = "assistant";
            stub.content = QString("[Turn %1 folded] %2 [Original assistant text, tool calls & results hidden; restore losslessly with <node op=\"unfold\" turns=\"%1\"/> or unfold_turn(%1).]")
                               .arg(t.turnNo)
                               .arg(t.foldNote);
            out.push_back(std::move(stub));
            continue;
        }
        // Verbatim lossless turn
        AgentChatMessage am;
        am.role = "assistant";
        am.content = t.assistantText;
        am.toolCalls = t.toolCalls;
        out.push_back(std::move(am));
        for (const auto& tr : t.toolResults) {
            out.push_back(tr);
        }
    }

    // 6. Append live <graph> + Context Telemetry footer onto the tail user/tool message
    if (hasCurrentTurnActivity || activeGraphNodeCount() > 0 || !turns_.empty()) {
        const QString footer = buildTelemetryFooter(out, staleGraphRounds);
        if (!out.empty() && (out.back().role == "tool" || out.back().role == "user")) {
            out.back().content += footer;
        } else {
            AgentChatMessage tail;
            tail.role = "user";
            tail.content = footer.trimmed();
            out.push_back(std::move(tail));
        }
    }

    return out;
}

// ==================== Telemetry & High-Watermark Compaction ====================

ContextTelemetry ContextEngine::computeTelemetry(const std::vector<AgentChatMessage>& assembled) const {
    ContextTelemetry tm;
    tm.estimatedTokens = estimateMessagesTokens(assembled);
    tm.windowBudgetTokens = windowBudgetTokens_;
    tm.usageRatio = windowBudgetTokens_ > 0 ? (static_cast<double>(tm.estimatedTokens) / windowBudgetTokens_) : 0.0;
    tm.totalTurns = static_cast<int>(turns_.size());
    tm.compactedThroughTurn = compactedThroughTurn_;
    tm.compactionCount = compactionCount_;
    tm.graphNodeCount = activeGraphNodeCount();
    tm.projectMemoryCount = static_cast<int>(projectMemories_.size());

    for (const auto& t : turns_) {
        tm.rawCharsTotal += t.rawChars;
        const bool isPriorArchived = (t.turnNo <= priorSessionMaxTurnNo_ && !t.explicitlyUnfolded);
        const bool isCompactedArchived = (t.turnNo <= compactedThroughTurn_ && !t.explicitlyUnfolded);
        if (isPriorArchived || isCompactedArchived) {
            ++tm.foldedTurns;
        } else if (t.folded) {
            ++tm.foldedTurns;
            tm.activeCharsTotal += t.foldNote.size() + 80;
        } else {
            ++tm.activeTurns;
            tm.activeCharsTotal += t.rawChars;
        }
    }
    return tm;
}

int ContextEngine::computeCompactionCutoffTurn(int keepRecentTurns) const {
    std::vector<int> uncompacted;
    for (const auto& t : turns_) {
        if (t.turnNo > compactedThroughTurn_) uncompacted.push_back(t.turnNo);
    }
    if (static_cast<int>(uncompacted.size()) <= qMax(1, keepRecentTurns)) return 0;
    const size_t cutIdx = uncompacted.size() - static_cast<size_t>(qMax(1, keepRecentTurns)) - 1;
    return uncompacted[cutIdx];
}

bool ContextEngine::shouldTriggerAutoCompaction(const std::vector<AgentChatMessage>& assembled, int keepRecentTurns) const {
    const int used = estimateMessagesTokens(assembled);
    if (used < static_cast<int>(windowBudgetTokens_ * 0.80)) return false;
    return computeCompactionCutoffTurn(keepRecentTurns) > compactedThroughTurn_;
}

// ==================== 2-Stage REMORY-Style Residual Compaction ====================

QString ContextEngine::buildCompactionSliceText(int throughTurn, int maxChars) const {
    QString out;
    if (compactedThroughTurn_ > 0 && (!compactionSummary_.isEmpty() || !residualDiff_.isEmpty())) {
        out += QString("[Previous Checkpoint 1..%1]\nSummary:\n%2\nResidual:\n%3\n\n")
                   .arg(compactedThroughTurn_)
                   .arg(compactionSummary_.left(4000), residualDiff_.left(4000));
    }
    for (const auto& t : turns_) {
        if (t.turnNo <= compactedThroughTurn_ || t.turnNo > throughTurn) continue;
        out += QString("=== [Turn #%1] ===\n").arg(t.turnNo);
        if (!t.assistantText.trimmed().isEmpty()) {
            out += "Assistant: " + t.assistantText.trimmed().left(2400) + "\n";
        }
        for (const auto& tc : t.toolCalls) {
            out += QString("ToolCall %1: %2\n").arg(tc.name, tc.rawArguments.left(1800));
        }
        for (const auto& tr : t.toolResults) {
            out += QString("ToolResult %1: %2\n").arg(tr.toolName, tr.content.left(3200));
        }
        out += "\n";
    }
    if (maxChars > 0 && out.size() > maxChars) {
        const int head = maxChars / 2;
        const int tail = maxChars - head - 80;
        out = out.left(head) + "\n... [middle slice trimmed for compactor budget] ...\n" + out.right(tail);
    }
    return out;
}

QString ContextEngine::buildStage1SummarySystemPrompt() {
    return QStringLiteral(
        "You are Stage-1 Skeleton Compactor. Produce a concise, structured handoff summary so the agent can continue WITHOUT repeating failed attempts.\n"
        "You MUST include these 4 short sections:\n"
        "## Goal & Completed Milestones\n"
        "- Overall objective and verified progress so far\n"
        "## Failed Attempts & Dead Ends (DO NOT REPEAT)\n"
        "- Specific approaches, commands, or hypotheses that already failed and WHY\n"
        "## Prerequisite Reality Check\n"
        "- Critically check whether the current approach's core prerequisites actually hold (e.g. hardware mode, OS permissions, external account/server blockers). If the current path looks fundamentally blocked, say so explicitly and recommend asking the user or pivoting.\n"
        "## Next Concrete Step\n"
        "- Exact next action (or question to ask the user via `ask_user`)\n"
        "Keep it crisp and factual (<= 550 words). Do not invent facts."
    );
}

QString ContextEngine::buildStage1SummaryUserPrompt(const QString& rawSliceText, const QString& currentGraphXml) {
    QString u = "Create the Stage-1 handoff summary for the following raw tool-use history:\n\n";
    if (!currentGraphXml.trimmed().isEmpty()) {
        u += "Current Working Graph:\n" + currentGraphXml + "\n\n";
    }
    u += "Raw History Slice:\n" + rawSliceText;
    return u;
}

QString ContextEngine::buildStage2ResidualSystemPrompt() {
    return QStringLiteral(
        "You are Stage-2 Residual Memory Auditor (inspired by REMORY: Residual = Full History - Summary).\n"
        "Your ONLY job is to compare RAW HISTORY against STAGE-1 SUMMARY and extract critical high-fidelity details that the summary OMITTED or blurred.\n"
        "Output ONLY compact bullet lists (<= 450 words) using these exact sections:\n"
        "## Exact Symbols, IDs & Locations\n"
        "- Exact file paths, line numbers, device/USB IDs, port numbers, CLI flags, exact error codes/messages.\n"
        "## Disproved Dead Ends & Lossless Turn Pointers\n"
        "- Exact failed attempts and `[Turn #k]` pointers so the agent can call `unfold_turn(k)` without re-running tools.\n"
        "## Verified Environment Facts\n"
        "- 1 to 3 durable, verified facts about this project or host environment worth saving to cross-session project memory (prefix each with `- [fact] `). Omit if none.\n"
        "Do NOT repeat narrative already stated in Stage-1 Summary."
    );
}

QString ContextEngine::buildStage2ResidualUserPrompt(const QString& rawSliceText, const QString& stage1Summary) {
    return QString("=== STAGE-1 SUMMARY ===\n%1\n\n=== RAW HISTORY ===\n%2\n\nExtract ONLY the high-fidelity Residual Diff omitted from Stage-1 Summary:")
        .arg(stage1Summary, rawSliceText);
}

void ContextEngine::installCompactionCheckpoint(int throughTurn, const QString& summary, const QString& residualDiff) {
    if (throughTurn <= compactedThroughTurn_ && !turns_.empty()) {
        throughTurn = qMax(throughTurn, compactedThroughTurn_);
    }
    compactedThroughTurn_ = throughTurn;
    compactionSummary_ = summary.trimmed();
    residualDiff_ = residualDiff.trimmed();
    ++compactionCount_;

    for (auto& t : turns_) {
        if (t.turnNo <= compactedThroughTurn_) {
            t.folded = true;
            t.explicitlyUnfolded = false;
            if (t.foldNote.isEmpty()) t.foldNote = QString("compacted into checkpoint #%1").arg(compactionCount_);
            if (storage_ && !threadId_.isEmpty()) {
                storage_->updateContextTurnFold(threadId_, t.turnNo, true, t.foldNote);
            }
        }
    }

    // Harness-side automatic <graph> sync so the working graph NEVER freezes across long pure-tool-call loops!
    {
        const QString ckptNodeId = QString("ckpt_%1").arg(compactionCount_);
        WorkingGraphNode gn;
        gn.id = ckptNodeId;
        gn.type = "finding";
        gn.status = QString("turns_1_%1").arg(compactedThroughTurn_);
        gn.source = QString("compaction#%1").arg(compactionCount_);
        gn.content = compactionSummary_.simplified().left(320);
        if (!gn.content.isEmpty()) {
            if (!nodes_.contains(ckptNodeId)) nodeOrder_.append(ckptNodeId);
            nodes_.insert(ckptNodeId, std::move(gn));
        }
    }

    // Automatically distill verified environment facts (`- [fact] ...`) into cross-session project_memories!
    if (!residualDiff_.isEmpty() && !projectId_.isEmpty()) {
        static const QRegularExpression reFact(R"(^\s*[-*]\s*\[fact\]\s*(.+)$)", QRegularExpression::MultilineOption | QRegularExpression::CaseInsensitiveOption);
        auto it = reFact.globalMatch(residualDiff_);
        int savedCnt = 0;
        while (it.hasNext() && savedCnt < 3) {
            const QString fact = it.next().captured(1).trimmed();
            if (fact.size() >= 10) {
                saveProjectMemory("environment", fact, false);
                ++savedCnt;
            }
        }
    }

    persistState();
}

ProjectMemoryRecord ContextEngine::saveProjectMemory(const QString& category, const QString& content, bool pinned) {
    ProjectMemoryRecord rec;
    rec.projectId = projectId_;
    rec.category = category.trimmed().isEmpty() ? QString("pitfall") : category.trimmed();
    rec.content = content.trimmed().left(320);
    rec.sourceThreadId = threadId_;
    rec.pinned = pinned;
    if (storage_ && !projectId_.isEmpty()) {
        rec = storage_->saveProjectMemory(rec);
        projectMemories_ = storage_->listProjectMemories(projectId_, 24);
    } else {
        rec.id = generateId("pmem");
        rec.createdAt = utcNowIso();
        rec.updatedAt = rec.createdAt;
        projectMemories_.insert(projectMemories_.begin(), rec);
    }
    return rec;
}

QString ContextEngine::formatStatusReport(const ContextTelemetry& tm) const {
    const int pct = qBound(0, static_cast<int>(std::round(tm.usageRatio * 100.0)), 100);
    QStringList lines;
    lines << QString("上下文窗口估算：~%1 / %2 tokens（%3%）").arg(tm.estimatedTokens).arg(tm.windowBudgetTokens).arg(pct);
    lines << QString("无损轮次归档：共 %1 轮（活跃 %2 轮 · 已折叠/压缩 %3 轮 · 已压缩至第 %4 轮 · 累计残差压缩 %5 次）")
                 .arg(tm.totalTurns).arg(tm.activeTurns).arg(tm.foldedTurns)
                 .arg(tm.compactedThroughTurn).arg(tm.compactionCount);
    if (tm.rawCharsTotal > 0) {
        const int savedPct = qMax(0, static_cast<int>(std::round((1.0 - static_cast<double>(tm.activeCharsTotal) / tm.rawCharsTotal) * 100.0)));
        lines << QString("历史载荷压缩：%1 → %2 字符（节省 %3%，原始记录 100% 留底 SQLite 可无损 unfold）")
                     .arg(tm.rawCharsTotal).arg(tm.activeCharsTotal).arg(savedPct);
    }

    lines << "";
    if (activeGraphNodeCount() > 0) {
        lines << QString("工作图 <graph>（%1 个活跃节点）：").arg(activeGraphNodeCount());
        for (const QString& id : nodeOrder_) {
            const auto it = nodes_.constFind(id);
            if (it == nodes_.constEnd() || it->removed) continue;
            lines << QString("• [%1:%2]%3 %4")
                         .arg(it->id, it->type,
                              it->source.isEmpty() ? QString() : QString(" (%1)").arg(it->source),
                              it->content);
        }
    } else {
        lines << "工作图 <graph>：当前为空（长任务中模型会自动写入关键发现与死胡同）。";
    }

    if (!compactionSummary_.isEmpty() || !residualDiff_.isEmpty()) {
        lines << "";
        lines << QString("残差压缩检查点 #%1（覆盖 1..%2 轮）：").arg(compactionCount_).arg(compactedThroughTurn_);
        if (!compactionSummary_.isEmpty()) lines << "【阶段1 · 骨架摘要】\n" + compactionSummary_.left(900);
        if (!residualDiff_.isEmpty()) lines << "【阶段2 · 残差补漏】\n" + residualDiff_.left(900);
    }

    lines << "";
    if (!projectMemories_.empty()) {
        lines << QString("跨会话项目经验记忆（%1 条，换任意模型自动继承）：").arg(projectMemories_.size());
        for (const auto& m : projectMemories_) {
            lines << QString("• [%1] %2").arg(m.category, m.content);
        }
    } else {
        lines << "跨会话项目经验记忆：暂无（遇到项目级构建命令或陷阱时自动沉淀，或可让智能体调用 save_project_memory）。";
    }

    lines << "";
    lines << "快捷指令：`/compact` 手动执行两阶段残差压缩 · `/context` 查看上下文状态 · `/forget` 清空本项目经验记忆";
    return lines.join('\n');
}

} // namespace af
