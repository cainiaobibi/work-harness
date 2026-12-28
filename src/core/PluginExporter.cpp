#include "core/PluginExporter.h"
#include "core/PromptCompiler.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRegularExpression>
#include <QSet>

namespace af {

static QString slugify(const QString& input, const QString& fallback) {
    QString s = input.trimmed().toLower();
    s.replace(QRegularExpression("[^a-z0-9\\-_]+"), "-");
    s.replace(QRegularExpression("-+"), "-");
    while (s.startsWith('-')) s.remove(0, 1);
    while (s.endsWith('-')) s.chop(1);
    return s.size() >= 2 ? s : fallback;
}

std::vector<CompiledFile> compileWorkflowToPlugin(const WorkflowRecord& workflow) {
    const QString wfName = workflow.name.trimmed().isEmpty() ? QString("Custom Agent Studio") : workflow.name.trimmed();
    const QString wfDesc = workflow.description.trimmed().isEmpty()
                               ? QString("由织枢 C++ 原生可视化 Agent Harness 编排编译的自定义多 Agent 插件：%1").arg(wfName)
                               : workflow.description.trimmed();
    const QString wfSlug = slugify(wfName, QString("harness-%1").arg(workflow.id.right(6)));

    struct AgentEntry {
        QString nodeId;
        QString slug;
        QString label;
        NodeType type;
    };

    std::vector<AgentEntry> agents;
    QSet<QString> usedSlugs;
    QHash<QString, QString> nodeSlugMap;

    int idx = 0;
    for (const auto& n : workflow.graph.nodes) {
        ++idx;
        if (!isPromptNodeType(n.type)) continue;
        const QString base = !n.agentSlug.trimmed().isEmpty()
                                 ? slugify(n.agentSlug, QString("agent-%1").arg(idx))
                                 : slugify(n.label, QString("%1-%2").arg(nodeTypeToString(n.type)).arg(idx));
        QString slug = base;
        int suffix = 2;
        while (usedSlugs.contains(slug)) slug = QString("%1-%2").arg(base).arg(suffix++);
        usedSlugs.insert(slug);
        nodeSlugMap[n.id] = slug;
        agents.push_back({n.id, slug, n.label, n.type});
    }

    std::vector<CompiledFile> files;

    // 1. plugin.json (Manifest v1 + Antigravity compatible for 100% lossless round-trip!)
    {
        QJsonArray agentArr;
        for (const auto& a : agents) agentArr.append(a.slug);
        const QJsonObject pj{
            {"schema_version", 1},
            {"id", wfSlug},
            {"name", wfSlug},
            {"displayName", wfName},
            {"version", "1.0.0"},
            {"description", wfDesc},
            {"generated_by", "AgentFlow Native C++ Harness"},
            {"skills_dir", "skills"},
            {"workflows_dir", "workflows"},
            {"agents", agentArr}
        };
        files.push_back({"plugin.json", QString::fromUtf8(QJsonDocument(pj).toJson(QJsonDocument::Indented))});
    }

    // 2. rules/AGENTS.md
    {
        QStringList lines;
        lines << QString("# %1 — 多 Agent 编排总控规则").arg(wfName) << "" << wfDesc << "" << "## Agent 角色清单";
        for (const auto& a : agents) {
            const QString roleCn = (a.type == NodeType::Orchestrator) ? "总控裁决" : (a.type == NodeType::Critic ? "零历史红队" : "思考执行");
            lines << QString("- **`%1`**（%2）：%3").arg(a.slug, roleCn, a.label);
        }
        lines << "" << "## 流程连线与信息防火墙总表";
        int wIdx = 0;
        for (const auto& w : workflow.graph.wires) {
            ++wIdx;
            const auto* src = workflow.graph.findNode(w.sourceNodeId);
            const auto* dst = workflow.graph.findNode(w.targetNodeId);
            const QString srcName = src ? src->label : w.sourceNodeId;
            const QString dstName = dst ? dst->label : w.targetNodeId;
            const QString wLabel = w.firewall.label.isEmpty() ? w.sourcePort : w.firewall.label;
            QStringList fwFlags;
            if (w.firewall.stripThinking) fwFlags << QString("剥思考单(%1)").arg(w.firewall.delimiter);
            if (w.firewall.zeroHistory) fwFlags << "零历史隔离";
            if (!w.firewall.whitelistFields.trimmed().isEmpty()) fwFlags << QString("白名单[%1]").arg(w.firewall.whitelistFields.trimmed());
            const QString fwStr = fwFlags.isEmpty() ? QString() : QString(" | 防火墙：%1").arg(fwFlags.join(" / "));
            lines << QString("%1. `%2` --[%3]--> `%4`%5").arg(wIdx).arg(srcName, wLabel, dstName, fwStr);
        }
        files.push_back({"rules/AGENTS.md", lines.join('\n') + "\n"});
    }

    // 3. agents/<slug>.md
    for (const auto& a : agents) {
        const auto* node = workflow.graph.findNode(a.nodeId);
        if (!node) continue;
        QString desc = node->description.trimmed();
        if (desc.isEmpty()) desc = QString("%1（由 AgentFlow 积木自动编译）").arg(a.label);
        desc.replace('\n', ' ');

        QStringList topo;
        topo << "" << "---" << "" << "## 协作拓扑与信息防火墙契约（由画布连线自动编译）";
        for (const auto& w : workflow.graph.wires) {
            if (w.targetNodeId == a.nodeId) {
                const auto* src = workflow.graph.findNode(w.sourceNodeId);
                QStringList fw;
                if (w.firewall.stripThinking) fw << QString("按 `%1` 剥离思考单").arg(w.firewall.delimiter);
                if (w.firewall.zeroHistory) fw << "零历史隔离";
                if (!w.firewall.whitelistFields.trimmed().isEmpty()) fw << QString("仅放行 `%1`").arg(w.firewall.whitelistFields.trimmed());
                topo << QString("- 上游接收：来自 **`%1`** [%2]%3")
                            .arg(src ? src->label : w.sourceNodeId)
                            .arg(w.firewall.label.isEmpty() ? w.sourcePort : w.firewall.label)
                            .arg(fw.isEmpty() ? QString() : QString("（防火墙：%1）").arg(fw.join("；")));
            }
            if (w.sourceNodeId == a.nodeId) {
                const auto* dst = workflow.graph.findNode(w.targetNodeId);
                topo << QString("- 下游交付：出口 `%1` → **`%2`** [%3]")
                            .arg(w.sourcePort)
                            .arg(dst ? dst->label : w.targetNodeId)
                            .arg(w.firewall.label.isEmpty() ? w.sourcePort : w.firewall.label);
            }
        }

        const QString content = QString("---\nname: %1\ndescription: %2\n---\n\n%3\n%4\n")
                                    .arg(a.slug, desc, compileBlocksToMarkdown(*node), topo.join('\n'));
        files.push_back({QString("agents/%1.md").arg(a.slug), content});
    }

    // 4. skills/<wfSlug>/SKILL.md
    {
        QStringList sl;
        sl << "---"
           << QString("name: %1").arg(wfSlug)
           << QString("description: Execute the visual multi-agent workflow '%1' compiled by AgentFlow C++ Harness.").arg(wfName)
           << "---"
           << ""
           << QString("# %1 执行工作流").arg(wfName)
           << ""
           << wfDesc
           << ""
           << "## 执行拓扑";
        int idxW = 0;
        for (const auto& w : workflow.graph.wires) {
            ++idxW;
            const QString s = nodeSlugMap.value(w.sourceNodeId, workflow.graph.findNode(w.sourceNodeId) ? workflow.graph.findNode(w.sourceNodeId)->label : w.sourceNodeId);
            const QString t = nodeSlugMap.value(w.targetNodeId, workflow.graph.findNode(w.targetNodeId) ? workflow.graph.findNode(w.targetNodeId)->label : w.targetNodeId);
            sl << QString("%1. **`%2`** → **`%3`**（%4）").arg(idxW).arg(s, t, w.firewall.label.isEmpty() ? w.sourcePort : w.firewall.label);
        }
        files.push_back({QString("skills/%1/SKILL.md").arg(wfSlug), sl.join('\n') + "\n"});
    }

    // 5. workflows/<wfSlug>.json (Manifest v1 standard) + root workflow.json (backward compatibility)
    {
        const QJsonObject wfJson{
            {"key", wfSlug},
            {"id", workflow.id},
            {"name", wfName},
            {"description", wfDesc},
            {"graph", workflow.graph.toJson()}
        };
        const QString wfText = QString::fromUtf8(QJsonDocument(wfJson).toJson(QJsonDocument::Indented));
        files.push_back({QString("workflows/%1.json").arg(wfSlug), wfText});
        files.push_back({"workflow.json", wfText});
    }

    return files;
}

QStringList exportPluginToDirectory(const WorkflowRecord& workflow, const QString& targetDir, QString* errorOut) {
    QStringList written;
    const auto files = compileWorkflowToPlugin(workflow);
    QDir root(targetDir);
    if (!root.exists() && !root.mkpath(".")) {
        if (errorOut) *errorOut = QString("无法创建导出目录：%1").arg(targetDir);
        return {};
    }

    for (const auto& f : files) {
        const QString absPath = root.filePath(f.relativePath);
        const QFileInfo fi(absPath);
        QDir().mkpath(fi.absolutePath());
        QFile out(absPath);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate | QIODevice::Text)) {
            if (errorOut) *errorOut = QString("写入文件失败：%1").arg(absPath);
            return {};
        }
        out.write(f.content.toUtf8());
        out.close();
        written << absPath;
    }
    return written;
}

} // namespace af
