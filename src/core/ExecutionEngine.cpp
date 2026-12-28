#include "core/ExecutionEngine.h"
#include "core/McpClient.h"
#include "core/PluginManager.h"
#include "core/PromptCompiler.h"
#include "core/ToolLibrary.h"

#include <QDir>
#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QTimer>

namespace af {

namespace {

constexpr int kMaxStepFieldChars = 65536; // 64 KB cap per SQLite run_steps persisted text field

QString capStepString(const QString& s) {
    if (s.size() <= kMaxStepFieldChars) return s;
    return CodexToolRunner::truncateMiddle(s, kMaxStepFieldChars);
}

QJsonObject capStepJson(const QJsonObject& obj) {
    const QByteArray compact = QJsonDocument(obj).toJson(QJsonDocument::Compact);
    if (compact.size() <= kMaxStepFieldChars) return obj;
    return QJsonObject{
        {"_truncated", true},
        {"_orig_bytes", compact.size()},
        {"preview", QString::fromUtf8(compact.left(8192))}
    };
}

bool isPluginWorkflowMutatingBuiltin(const QString& toolName) {
    return toolName == "shell_command" || toolName == "write_file" ||
           toolName == "apply_patch" || toolName == "computer_use";
}

bool isTransientLlmError(const QString& err) {
    return err.contains("429") || err.contains("502") || err.contains("503") ||
           err.contains("504") || err.contains("timeout", Qt::CaseInsensitive) ||
           err.contains("Connection", Qt::CaseInsensitive);
}

} // namespace

ExecutionEngine::ExecutionEngine(Storage* storage, LlmClient* llmClient, QObject* parent)
    : QObject(parent),
      storage_(storage),
      llmClient_(llmClient),
      toolRunner_(new CodexToolRunner(llmClient, storage, this)) {}

ExecutionEngine::~ExecutionEngine() {
    stopRun();
}

std::vector<const WireSpec*> ExecutionEngine::outgoingWires(const QString& nodeId, const QString& port) const {
    std::vector<const WireSpec*> exact;
    std::vector<const WireSpec*> fallback;
    for (const auto& w : workflow_.graph.wires) {
        if (w.sourceNodeId != nodeId) continue;
        if (port.isEmpty() || w.sourcePort == port) exact.push_back(&w);
        else if (w.sourcePort == "out") fallback.push_back(&w);
    }
    return exact.empty() ? fallback : exact;
}

QString ExecutionEngine::buildUserPrompt(const NodeSpec& node, const QJsonObject& filteredInput, const QJsonObject& ctx) const {
    if (!node.userPromptTemplate.trimmed().isEmpty()) {
        return renderTemplate(node.userPromptTemplate, ctx);
    }
    QStringList parts;
    const QString prefix = filteredInput.value("framing_prefix").toString().trimmed();
    if (!prefix.isEmpty()) parts << prefix;

    const QString deliv = filteredInput.value("deliverable").toString().trimmed();
    const QString txt = filteredInput.value("text").toString().trimmed();
    if (!deliv.isEmpty()) parts << deliv;
    else if (!txt.isEmpty()) parts << txt;
    else if (filteredInput.value("json").isObject() && !filteredInput.value("json").toObject().isEmpty()) {
        parts << QString::fromUtf8(QJsonDocument(filteredInput.value("json").toObject()).toJson(QJsonDocument::Indented));
    } else {
        parts << inputData_.value("text").toString("请开始执行任务。");
    }
    return parts.join("\n\n").trimmed();
}

bool ExecutionEngine::evaluateSemanticToolSuccess(const NodeSpec& node, const ToolExecResult& res, QString& reasonOut) {
    if (!res.ok) {
        reasonOut = res.error.isEmpty() ? res.output.left(280) : res.error;
        return false;
    }
    const QString rc = node.resultCheck.trimmed().toLower();
    if (rc == "transport_only") return true;

    if (rc == "custom_path" && !node.successPath.trimmed().isEmpty()) {
        if (!res.structuredJson.isObject()) {
            reasonOut = QString("工具输出非 JSON 对象，无法校验 success_path='%1'").arg(node.successPath);
            return false;
        }
        const QJsonValue v = resolveJsonPath(res.structuredJson.toObject(), node.successPath);
        const bool ok = v.isBool() ? v.toBool() : (!v.isUndefined() && !v.isNull() && v.toString().toLower() != "false" && v.toString() != "0");
        if (!ok) reasonOut = QString("自定义校验失败（%1 = false）").arg(node.successPath);
        return ok;
    }

    // Default auto_semantic check (closes R2-E1: isError:false with passed:false/ok:false/committed:false!)
    if (res.structuredJson.isObject()) {
        const QJsonObject obj = res.structuredJson.toObject();
        if (obj.contains("ok") && obj.value("ok").isBool() && !obj.value("ok").toBool()) {
            reasonOut = obj.value("error").toString("工具语义返回 ok=false");
            return false;
        }
        if (obj.contains("passed") && obj.value("passed").isBool() && !obj.value("passed").toBool()) {
            reasonOut = QString("工具校验未通过（passed=false）%1")
                            .arg(obj.contains("violations")
                                     ? QString::fromUtf8(QJsonDocument(obj.value("violations").toArray()).toJson(QJsonDocument::Compact)).left(260)
                                     : QString());
            return false;
        }
        if (obj.contains("committed") && obj.value("committed").isBool() && !obj.value("committed").toBool()) {
            reasonOut = QString("数据库原子落库被拒绝（committed=false）%1")
                            .arg(obj.contains("delta_errors")
                                     ? QString::fromUtf8(QJsonDocument(obj.value("delta_errors").toArray()).toJson(QJsonDocument::Compact)).left(260)
                                     : obj.value("error").toString());
            return false;
        }
    }
    return true;
}

void ExecutionEngine::startRun(const WorkflowRecord& workflow,
                               const QString& mode,
                               const QJsonObject& inputData,
                               int maxSteps,
                               const ExecutionRunEnv& env) {
    if (running_) stopRun();

    ++runToken_;
    workflow_ = workflow;
    mode_ = mode;
    env_ = env;
    if (!workflow.sourcePluginId.trimmed().isEmpty()) {
        env_.isPluginWorkflow = true;
        if (storage_) {
            if (const auto p = storage_->getPlugin(workflow.sourcePluginId)) {
                env_.sourcePluginTrustTier = p->trustTier;
            }
        }
    }
    // Fix P0-B1: maxSteps == 0 means unlimited (NEVER clamp 0 to 5!)
    maxSteps_ = (maxSteps <= 0) ? 0 : qBound(5, maxSteps, 500);
    stepIndex_ = 0;
    running_ = true;
    waitKind_ = WaitKind::None;

    inputData_ = inputData;
    vars_ = QJsonObject{};
    nodesOutputs_ = QJsonObject{};
    lastDeliverable_ = inputData.value("text").toString();
    lastVerdict_ = QJsonObject{};
    lastStepError_.clear();
    loopCtx_ = QJsonObject{{"active", false}, {"index", 0}, {"total", 0}, {"item", ""}, {"item_text", ""}, {"prev_result", ""}, {"prev_tail", ""}};
    nodeVisits_.clear();
    orchRetries_.clear();
    loopStates_.clear();
    pendingToolExec_.reset();
    activeAgentSession_.reset();

    const NodeSpec* startNode = nullptr;
    for (const auto& n : workflow_.graph.nodes) {
        if (n.type == NodeType::Start) {
            startNode = &n;
            break;
        }
    }
    if (!startNode && !workflow_.graph.nodes.empty()) {
        QSet<QString> hasIncoming;
        for (const auto& w : workflow_.graph.wires) hasIncoming.insert(w.targetNodeId);
        for (const auto& n : workflow_.graph.nodes) {
            if (!hasIncoming.contains(n.id)) {
                startNode = &n;
                break;
            }
        }
        if (!startNode) startNode = &workflow_.graph.nodes.front();
    }

    runId_ = storage_ ? storage_->createRun(workflow_.id, workflow_.name, mode_, inputData_) : generateId("run");
    emit runStarted(runId_);

    if (!startNode) {
        finishRun("failed", {}, "画布为空，请至少拖入一个「起点」与执行积木。");
        return;
    }

    currentNodeId_ = startNode->id;
    incomingWireId_.clear();
    currentPayload_ = QJsonObject{
        {"text", lastDeliverable_},
        {"deliverable", lastDeliverable_},
        {"json", inputData_}
    };

    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);
    QTimer::singleShot(20, this, [self, tok]() {
        if (self && self->running_ && self->runToken_ == tok) self->stepNext();
    });
}

void ExecutionEngine::stopRun() {
    if (!running_) return;
    const uint64_t oldTok = runToken_;
    ++runToken_;
    running_ = false;
    waitKind_ = WaitKind::None;
    pendingToolExec_.reset();
    activeAgentSession_.reset();
    if (llmClient_) llmClient_->abortByTag(oldTok);
    if (toolRunner_) toolRunner_->cancel();
    if (storage_ && !runId_.isEmpty()) {
        storage_->updateRunStatus(runId_, "stopped", QJsonObject{{"final_deliverable", lastDeliverable_}, {"vars", vars_}});
    }
    emit runFinished(runId_, "stopped", {}, QJsonObject{{"final_deliverable", lastDeliverable_}, {"vars", vars_}});
}

void ExecutionEngine::submitHumanDecision(const HumanDecision& decision) {
    if (!running_ || waitKind_ == WaitKind::None) return;

    const WaitKind kind = waitKind_;
    waitKind_ = WaitKind::None;
    if (storage_ && !runId_.isEmpty()) {
        storage_->updateRunStatus(runId_, "running");
    }

    // ==================== Branch A: HumanGate Node ====================
    if (kind == WaitKind::HumanGateNode) {
        QJsonValue varVal = QJsonValue(QJsonValue::Undefined);
        QString effectiveText = lastDeliverable_;
        if (!decision.editedText.trimmed().isEmpty()) {
            effectiveText = decision.editedText;
            // If outputExpectJson is set and user approved, validate JSON cleanly before accepting!
            if (decision.approved && pendingHumanNode_.outputExpectJson) {
                QJsonParseError pe{};
                const QJsonDocument d = QJsonDocument::fromJson(effectiveText.toUtf8(), &pe);
                if (pe.error != QJsonParseError::NoError || (!d.isObject() && !d.isArray())) {
                    // Re-enter wait state with explicit validation error instead of silently losing edits!
                    waitKind_ = WaitKind::HumanGateNode;
                    if (storage_ && !runId_.isEmpty()) storage_->updateRunStatus(runId_, "waiting_human");
                    HumanWaitPayload wp;
                    wp.kind = "human_gate";
                    wp.nodeId = pendingHumanNode_.id;
                    wp.nodeLabel = pendingHumanNode_.label;
                    wp.prompt = QString("JSON 格式校验失败（%1），请修正后再次放行：").arg(pe.errorString());
                    wp.preview = effectiveText;
                    wp.lastVerdict = lastVerdict_;
                    emit humanWaitRequested(wp);
                    return;
                }
                varVal = d.isObject() ? QJsonValue(d.object()) : QJsonValue(d.array());
            } else {
                varVal = effectiveText;
            }
            lastDeliverable_ = effectiveText;
        } else if (!pendingHumanNode_.outputVar.trimmed().isEmpty()) {
            if (pendingHumanNode_.outputExpectJson) {
                const QJsonDocument d = QJsonDocument::fromJson(lastDeliverable_.toUtf8());
                varVal = d.isObject() ? QJsonValue(d.object()) : (d.isArray() ? QJsonValue(d.array()) : QJsonValue(lastDeliverable_));
            } else {
                varVal = lastDeliverable_;
            }
        }

        const QString routedPort = decision.approved ? "approve" : "reject";
        const QString rawOut = QString("👤 人工决策：%1%2")
                                   .arg(decision.approved ? "审批放行" : "附意见打回")
                                   .arg(decision.feedback.trimmed().isEmpty() ? QString() : QString("（批注：%1）").arg(decision.feedback.trimmed()));
        QJsonArray qs;
        if (!decision.feedback.trimmed().isEmpty()) qs.append(decision.feedback.trimmed());
        const QJsonObject parsed{{"approved", decision.approved}, {"feedback", decision.feedback.trimmed()}};
        const QJsonObject nextPayload{
            {"text", (!decision.approved && !decision.feedback.trimmed().isEmpty()) ? decision.feedback.trimmed() : lastDeliverable_},
            {"deliverable", lastDeliverable_},
            {"json", QJsonObject{{"passed", decision.approved}, {"feedback", decision.feedback.trimmed()}, {"questions", qs}}}
        };

        finishCurrentStep(
            pendingHumanNode_, pendingHumanIteration_, pendingHumanRawIn_, pendingHumanFilteredIn_, pendingHumanFwLog_,
            {}, rawOut, parsed, routedPort, nextPayload, 0, 0,
            static_cast<int>(pendingHumanTimer_.elapsed()), varVal,
            decision.approved ? QString() : QString("人工审批打回：%1").arg(decision.feedback));
        return;
    }

    // ==================== Branch B: Deterministic Tool Node L2 Approval ====================
    if (kind == WaitKind::ToolNodeApproval) {
        auto exec = pendingToolExec_;
        pendingToolExec_.reset();
        if (!exec) return;
        if (decision.approved) {
            emit nodeLogAppended(exec->node.id, exec->node.label, "✅ 已获人工批准，正在执行工具…", false);
            runPreparedToolNode(exec);
        } else {
            ToolExecResult rej;
            rej.ok = false;
            rej.durationMs = static_cast<int>(exec->timer.elapsed());
            rej.error = decision.feedback.trimmed().isEmpty()
                            ? QString("用户拒绝执行工具：%1").arg(exec->displayLabel)
                            : QString("用户拒绝执行工具（%1）：%2").arg(exec->displayLabel, decision.feedback.trimmed());
            rej.output = rej.error;
            completeToolNodeResult(exec, rej);
        }
        return;
    }

    // ==================== Branch C: Agent / Critic Mid-Turn Tool Call Approval ====================
    if (kind == WaitKind::AgentToolApproval) {
        auto sess = activeAgentSession_;
        if (!sess || sess->pendingToolIdx >= sess->pendingToolCalls.size()) return;
        const ToolCallRequest call = sess->pendingToolCalls[sess->pendingToolIdx];
        if (decision.approved) {
            emit nodeLogAppended(sess->node.id, sess->node.label,
                                 QString("✅ 已批准执行工具：%1").arg(call.name), false);
            executeCurrentAgentNodeToolCall(true);
        } else {
            ToolExecResult denied;
            denied.ok = false;
            denied.error = decision.feedback.trimmed().isEmpty()
                               ? QString("用户拒绝执行工具 '%1'").arg(call.name)
                               : QString("用户拒绝执行工具 '%1'（意见：%2）").arg(call.name, decision.feedback.trimmed());
            denied.output = "User denied tool call: " + denied.error;
            recordAgentNodeToolResultAndAdvance(call, denied);
        }
    }
}

void ExecutionEngine::stepNext() {
    if (!running_) return;
    if (maxSteps_ > 0 && stepIndex_ >= maxSteps_) {
        finishRun("failed", {}, QString("已触发防死循环熔断上限（max_steps=%1），请检查连线回路或重试上限。").arg(maxSteps_));
        return;
    }

    const NodeSpec* nodePtr = workflow_.graph.findNode(currentNodeId_);
    if (!nodePtr) {
        finishRun("completed", QJsonObject{{"final_deliverable", lastDeliverable_}, {"last_verdict", lastVerdict_}, {"vars", vars_}});
        return;
    }

    const NodeSpec node = *nodePtr;
    ++stepIndex_;
    const int iteration = nodeVisits_.value(node.id, 0) + 1;
    nodeVisits_[node.id] = iteration;

    const QJsonObject rawInput = currentPayload_;
    const WireSpec* inWire = workflow_.graph.findWire(incomingWireId_);
    FirewallResult fwRes;
    if (inWire) {
        fwRes = applyWireFirewall(rawInput, inWire->firewall);
    } else {
        fwRes.filteredPayload = rawInput;
    }

    // Enforce R2-S7: zeroHistory node or wire strictly prunes ctx["vars"] & ctx["nodes"] to whitelistFields!
    const bool enforceZeroHistory = node.zeroHistory || (inWire && inWire->firewall.zeroHistory);
    QJsonObject visibleVars = vars_;
    QJsonObject visibleNodes = nodesOutputs_;
    if (enforceZeroHistory) {
        const QString wl = inWire ? inWire->firewall.whitelistFields : QString();
        visibleVars = filterObjectByWhitelist(vars_, wl);
        visibleNodes = filterObjectByWhitelist(nodesOutputs_, wl);
        if (!vars_.isEmpty()) {
            fwRes.auditLog << QString("🛡️ 零历史黑板隔离：vars 已裁剪（放行 %1/%2 项）").arg(visibleVars.size()).arg(vars_.size());
        }
    }

    emit stepStarted(stepIndex_, node.id, node.label, iteration, incomingWireId_);
    emit nodeLogAppended(node.id, node.label,
                         QString("▶ 开始执行（第 %1 轮 · 步骤 #%2）").arg(iteration).arg(stepIndex_), false);
    if (!fwRes.auditLog.isEmpty()) {
        emit nodeLogAppended(node.id, node.label, QString("防火墙：%1").arg(fwRes.auditLog.join(" · ")), false);
    }

    const QJsonObject ctx{
        {"input", inputData_},
        {"vars", visibleVars},
        {"prev", fwRes.filteredPayload},
        {"nodes", visibleNodes},
        {"loop", loopCtx_},
        {"state", QJsonObject{{"last_deliverable", lastDeliverable_}, {"iteration", iteration}, {"step_index", stepIndex_}}}
    };

    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);

    // ==================== 1. START ====================
    if (node.type == NodeType::Start) {
        // Hydrate declared StartInputField defaults & coerce typed inputs
        for (const auto& f : node.inputFields) {
            if (f.name.trimmed().isEmpty()) continue;
            if (!inputData_.contains(f.name) && !f.defaultValue.isEmpty()) {
                if (f.type == "integer") inputData_.insert(f.name, f.defaultValue.toLongLong());
                else if (f.type == "number") inputData_.insert(f.name, f.defaultValue.toDouble());
                else if (f.type == "boolean") inputData_.insert(f.name, f.defaultValue.toLower() == "true" || f.defaultValue == "1");
                else inputData_.insert(f.name, f.defaultValue);
            }
        }
        QString txt = inputData_.value("text").toString().trimmed();
        if (txt.isEmpty()) txt = node.defaultInput.trimmed();
        if (txt.isEmpty()) txt = "请围绕核心目标产出一份高质量方案。";
        inputData_["text"] = txt;
        lastDeliverable_ = txt;
        const QJsonObject parsed{{"text", txt}, {"deliverable", txt}, {"json", inputData_}};
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, txt, parsed, "out", parsed, 0, 0, 5, inputData_);
        return;
    }

    // ==================== 2. OUTPUT ====================
    if (node.type == NodeType::Output) {
        const QString finalTxt = !lastDeliverable_.isEmpty()
                                     ? lastDeliverable_
                                     : fwRes.filteredPayload.value("deliverable").toString(fwRes.filteredPayload.value("text").toString());
        const QJsonObject parsed{{"final_deliverable", finalTxt}, {"last_verdict", lastVerdict_}, {"vars", vars_}};
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, finalTxt, parsed, "", parsed, 0, 0, 5);
        return;
    }

    // ==================== 3. ORCHESTRATOR / MASTER RULER ====================
    if (node.type == NodeType::Orchestrator) {
        const QJsonObject prevJson = fwRes.filteredPayload.value("json").toObject();
        const bool hasVerdict = prevJson.contains("passed");

        if (node.orchestratorMode == "llm" && mode_ != "dry_run") {
            const auto provOpt = storage_ ? storage_->getProvider(node.providerId) : std::nullopt;
            if (!provOpt) {
                finishRun("failed", {}, "实机运行模式需要先点击右上角「模型配置」添加至少一个可用 API。");
                return;
            }
            const QString sysPrompt = compileBlocksToMarkdown(node);
            QStringList availPorts;
            for (const auto& w : workflow_.graph.wires) {
                if (w.sourceNodeId == node.id && !availPorts.contains(w.sourcePort)) availPorts << w.sourcePort;
            }
            const QString userPrompt = QString("可用路由出口：%1\n当前已重派轮次：%2 / 上限 %3\n上游信息：\n%4\n\n请返回严格 JSON：{\"route\":\"出口名\",\"reason\":\"裁决理由\",\"instruction\":\"发给下一节点的指令\"}")
                                           .arg(availPorts.join(", "))
                                           .arg(orchRetries_.value(node.id, 0))
                                           .arg(node.maxRetries)
                                           .arg(buildUserPrompt(node, fwRes.filteredPayload, ctx));
            const QString rendered = QString("[SYSTEM]\n%1\n\n[USER]\n%2").arg(sysPrompt, userPrompt);

            llmClient_->sendChat(*provOpt, sysPrompt, userPrompt, node.modelOverride, node.temperature, node.maxTokens, 120000,
                [self, tok, node, iteration, rawInput, fwRes, rendered, availPorts](LlmResponse res) {
                    if (!self || !self->running_ || self->runToken_ != tok) return;
                    if (!res.ok) { self->finishRun("failed", {}, res.error); return; }
                    const QJsonObject dec = extractJsonBlock(res.text).toObject();
                    const QString route = dec.value("route").toString(availPorts.isEmpty() ? QString("out") : availPorts.first());
                    if (route == "retry") self->orchRetries_[node.id] = self->orchRetries_.value(node.id, 0) + 1;
                    else if (route == "pass") self->orchRetries_[node.id] = 0; // Reset retry budget on pass!
                    const QString instr = dec.value("instruction").toString();
                    const QJsonObject nextP{
                        {"text", instr.isEmpty() ? self->lastDeliverable_ : instr},
                        {"deliverable", route == "pass" ? self->lastDeliverable_ : (instr.isEmpty() ? fwRes.filteredPayload.value("text").toString() : instr)},
                        {"json", dec}
                    };
                    self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, res.text, dec, route, nextP, res.tokensIn, res.tokensOut, res.durationMs, dec);
                });
            return;
        }

        const int delayMs = (mode_ == "dry_run") ? 180 : 10;
        QTimer::singleShot(delayMs, this, [self, tok, node, iteration, rawInput, fwRes, prevJson, hasVerdict, delayMs]() {
            if (!self || !self->running_ || self->runToken_ != tok) return;

            QString route;
            QString rawOut;
            QJsonObject parsed;
            QJsonObject nextP;
            QString errMsg;

            if (!hasVerdict) {
                route = "dispatch";
                rawOut = QString("👑 总控发起首轮调度 → 派发核心任务（上限重试 %1 轮）").arg(node.maxRetries);
                parsed = QJsonObject{{"decision", "dispatch"}, {"reason", rawOut}, {"round", 1}};
                const QString taskTxt = fwRes.filteredPayload.value("deliverable").toString(self->lastDeliverable_);
                nextP = QJsonObject{{"text", taskTxt}, {"deliverable", taskTxt}, {"json", fwRes.filteredPayload.value("json").toObject()}};
            } else {
                const bool passed = prevJson.value("passed").toBool(false);
                const double score = prevJson.value("score").toDouble(0.0);
                self->lastVerdict_ = prevJson;

                if (passed) {
                    route = "pass";
                    self->orchRetries_[node.id] = 0; // Reset retries cleanly on pass (P0-B1)!
                    rawOut = QString("✅ 总控裁决：直接通过（评分 %1），放行终稿进入下一阶段！").arg(QString::number(score, 'f', 1));
                    parsed = QJsonObject{{"decision", "pass"}, {"score", score}, {"deliverable", self->lastDeliverable_}};
                    nextP = QJsonObject{{"text", self->lastDeliverable_}, {"deliverable", self->lastDeliverable_}, {"json", prevJson}};
                } else {
                    const int used = self->orchRetries_.value(node.id, 0) + 1;
                    self->orchRetries_[node.id] = used;
                    if (used <= node.maxRetries) {
                        const bool hasRetryWire = !self->outgoingWires(node.id, "retry").empty();
                        route = hasRetryWire ? "retry" : "dispatch";

                        const QJsonArray keepPts = prevJson.value("keep_good_points").toArray();
                        QJsonArray qs = prevJson.value("questions").toArray();
                        if (qs.isEmpty()) {
                            for (const auto& iv : prevJson.value("issues").toArray()) {
                                for (const auto& qv : iv.toObject().value("questions").toArray()) qs.append(qv);
                            }
                        }
                        QStringList qLines;
                        for (const auto& qv : qs) qLines << ("- " + qv.toString());

                        const QJsonObject retryBrief{
                            {"round", used + 1},
                            {"original_task", self->inputData_.value("text").toString()},
                            {"previous_deliverable", self->lastDeliverable_},
                            {"keep_good_points", keepPts},
                            {"questions", qs}
                        };
                        rawOut = QString("↺ 总控裁决：不通过（评分 %1），第 %2/%3 次重新派发（仅递红队追问与保留亮点）")
                                     .arg(QString::number(score, 'f', 1)).arg(used).arg(node.maxRetries);
                        parsed = QJsonObject{{"decision", "retry"}, {"retry_round", used}, {"json", retryBrief}};
                        const QString msg = QString("【总控打回重磨 · 第 %1 轮】\n原任务：%2\n保留亮点：%3\n请直面红队追问从根源修正（严禁硬塞解释补丁）：\n%4")
                                                .arg(used + 1)
                                                .arg(self->inputData_.value("text").toString())
                                                .arg(QString::fromUtf8(QJsonDocument(keepPts).toJson(QJsonDocument::Compact)))
                                                .arg(qLines.join('\n'));
                        nextP = QJsonObject{{"text", msg}, {"deliverable", self->lastDeliverable_}, {"json", retryBrief}};
                    } else {
                        route = "escalate";
                        self->orchRetries_[node.id] = 0;
                        errMsg = QString("总控连续打回 %1 轮仍未过关，触发超限升级").arg(node.maxRetries);
                        rawOut = "⚠️ " + errMsg;
                        parsed = QJsonObject{{"decision", "escalate"}, {"json", prevJson}};
                        nextP = QJsonObject{{"text", rawOut + "\n\n当前产出：\n" + self->lastDeliverable_}, {"deliverable", self->lastDeliverable_}, {"json", prevJson}};
                    }
                }
            }
            self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, parsed, route, nextP, 0, 0, delayMs, parsed, errMsg);
        });
        return;
    }

    // ==================== 4. THINKING AGENT (Single-Turn OR Autonomous Tool-Loop) ====================
    if (node.type == NodeType::Agent) {
        const QString sysPrompt = compileBlocksToMarkdown(node);
        const QString userPrompt = buildUserPrompt(node, fwRes.filteredPayload, ctx);
        const QString rendered = QString("[SYSTEM]\n%1\n\n[USER]\n%2").arg(sysPrompt, userPrompt);

        if (mode_ != "dry_run") {
            const auto provOpt = storage_ ? storage_->getProvider(node.providerId) : std::nullopt;
            if (!provOpt) {
                finishRun("failed", {}, "实机运行模式需要先点击右上角「模型配置」添加至少一个可用 API。");
                return;
            }
            if (node.enableTools) {
                startAgentToolLoop(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, sysPrompt, userPrompt, *provOpt);
                return;
            }
            llmClient_->sendChat(*provOpt, sysPrompt, userPrompt, node.modelOverride, node.temperature, node.maxTokens, 120000,
                [self, tok, node, iteration, rawInput, fwRes, rendered](LlmResponse res) {
                    if (!self || !self->running_ || self->runToken_ != tok) return;
                    if (!res.ok) { self->finishRun("failed", {}, res.error); return; }
                    self->finalizeAgentNodeOutput(res.text, node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, res.tokensIn, res.tokensOut, res.durationMs);
                });
        } else {
            QTimer::singleShot(220, this, [self, tok, node, iteration, rawInput, fwRes, rendered]() {
                if (!self || !self->running_ || self->runToken_ != tok) return;
                const QString topic = self->inputData_.value("text").toString("通用核心任务").left(72);
                const bool inLoop = self->loopCtx_.value("active").toBool(false);
                const QString loopTag = inLoop
                                            ? QString("（循环第 %1/%2 项：%3）")
                                                  .arg(self->loopCtx_.value("index").toInt())
                                                  .arg(self->loopCtx_.value("total").toInt())
                                                  .arg(self->loopCtx_.value("item_text").toString().left(48))
                                            : QString();
                QString raw;
                if (node.outputMode == "json" || node.outputMode == "delimiter_json") {
                    QJsonObject obj;
                    for (const auto& f : node.jsonFields) {
                        if (f.type == "array") obj[f.name] = QJsonArray{QJsonObject{{"scene_no", 1}, {"goal", "开场切入"}}, QJsonObject{{"scene_no", 2}, {"goal", "冲突爆发"}}};
                        else if (f.type == "boolean") obj[f.name] = true;
                        else if (f.type == "number") obj[f.name] = 9.0;
                        else obj[f.name] = QString("[%1·第%2轮] %3%4").arg(node.label).arg(iteration).arg(topic, loopTag);
                    }
                    if (obj.isEmpty()) {
                        obj["title"] = QString("[%1·第%2轮] 标题").arg(node.label).arg(iteration);
                        obj["items"] = QJsonArray{QJsonObject{{"scene_no", 1}, {"goal", "场次一"}}, QJsonObject{{"scene_no", 2}, {"goal", "场次二"}}};
                    }
                    const QString js = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
                    if (node.outputMode == "delimiter_json") {
                        const QString delim = node.outputDelimiter.trimmed().isEmpty() ? QString("===交付===") : node.outputDelimiter.trimmed();
                        raw = QString("【内部思考单】\n代入视角理顺结构。\n\n%1\n%2").arg(delim, js);
                    } else {
                        raw = js;
                    }
                } else {
                    const QString delim = node.outputDelimiter.trimmed().isEmpty() ? QString("===交付===") : node.outputDelimiter.trimmed();
                    const QString think = QString("【内部思考单 · 第%1轮】\n围绕「%2」%3 推演因果。").arg(iteration).arg(topic, loopTag);
                    const QString body = QString("[%1 · 第%2轮]%3 围绕「%4」完成纯净正文交付。").arg(node.label).arg(iteration).arg(loopTag, topic);
                    raw = (node.outputMode == "delimiter") ? QString("%1\n\n%2\n%3").arg(think, delim, body) : body;
                }
                self->finalizeAgentNodeOutput(raw, node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, 0, 0, 220);
            });
        }
        return;
    }

    // ==================== 5. ZERO-HISTORY CRITIC / RED TEAM (Optional Read-Only Tool-Loop) ====================
    if (node.type == NodeType::Critic) {
        const QString sysPrompt = compileBlocksToMarkdown(node);
        const QString userPrompt = buildUserPrompt(node, fwRes.filteredPayload, ctx);
        const QString rendered = QString("[SYSTEM]\n%1\n\n[USER]\n%2").arg(sysPrompt, userPrompt);

        if (mode_ != "dry_run") {
            const auto provOpt = storage_ ? storage_->getProvider(node.providerId) : std::nullopt;
            if (!provOpt) {
                finishRun("failed", {}, "实机运行模式需要先点击右上角「模型配置」添加至少一个可用 API。");
                return;
            }
            if (node.enableTools) {
                startAgentToolLoop(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, sysPrompt, userPrompt, *provOpt);
                return;
            }
            llmClient_->sendChat(*provOpt, sysPrompt, userPrompt, node.modelOverride, node.temperature, node.maxTokens, 120000,
                [self, tok, node, iteration, rawInput, fwRes, rendered](LlmResponse res) {
                    if (!self || !self->running_ || self->runToken_ != tok) return;
                    if (!res.ok) { self->finishRun("failed", {}, res.error); return; }
                    self->finalizeAgentNodeOutput(res.text, node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, res.tokensIn, res.tokensOut, res.durationMs);
                });
        } else {
            QTimer::singleShot(220, this, [self, tok, node, iteration, rawInput, fwRes, rendered]() {
                if (!self || !self->running_ || self->runToken_ != tok) return;
                const bool passed = iteration > node.sandboxRejectRounds;
                QJsonObject verdict;
                if (!passed) {
                    verdict = QJsonObject{
                        {"passed", false},
                        {"score", 6.8},
                        {"audit_notes", QString("第 %1 轮零历史红队对抗：发现首版 1 处逻辑过渡偏快，建议打回重磨。").arg(iteration)},
                        {"keep_good_points", QJsonArray{"主线目标明确，切入干脆"}},
                        {"questions", QJsonArray{"站在当事人真实处境下，这一步转折凭什么必然发生？"}}
                    };
                } else {
                    verdict = QJsonObject{
                        {"passed", true},
                        {"score", 9.2},
                        {"audit_notes", QString("第 %1 轮零历史红队对抗：因果扎实无硬伤，果断放行！").arg(iteration)},
                        {"keep_good_points", QJsonArray{"逻辑严丝合缝", "节奏流畅零多余补丁"}},
                        {"questions", QJsonArray{}},
                        {"state_delta", QJsonObject{}}
                    };
                }
                self->finalizeAgentNodeOutput(QString::fromUtf8(QJsonDocument(verdict).toJson(QJsonDocument::Indented)),
                                              node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, 0, 0, 220);
            });
        }
        return;
    }

    // ==================== 6. CONDITION (SCRATCH IF / ELSE) ====================
    if (node.type == NodeType::Condition) {
        bool matched = true;
        QJsonArray ruleLogs;
        if (node.rules.empty()) {
            matched = resolveJsonPath(ctx, "prev.json.passed").toBool(false);
        } else {
            matched = (node.combinator != "any");
            for (const auto& r : node.rules) {
                const bool ok = evaluateCondition(ctx, r);
                ruleLogs.append(QJsonObject{{"field", r.field}, {"op", r.op}, {"value", r.value}, {"matched", ok}});
                if (node.combinator == "any") matched = matched || ok;
                else matched = matched && ok;
            }
        }
        const QString route = matched ? "true" : "false";
        const QString rawOut = QString("🔀 条件分岔判断：%1 → 走「%2」出口").arg(matched ? "满足 (True)" : "不满足 (False)", route);
        const QString errMsg = matched ? QString() : QString("条件分支「%1」不满足（false 出口未连线）").arg(node.label);
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut,
                          QJsonObject{{"matched", matched}, {"rules", ruleLogs}}, route, fwRes.filteredPayload, 0, 0, 10,
                          QJsonValue(matched), errMsg);
        return;
    }

    // ==================== 7. LOOP (STRUCTURED QJsonValue ITEMS + PREV TAIL + CONFIGURABLE SEPARATOR) ====================
    if (node.type == NodeType::Loop) {
        if (!loopStates_.contains(node.id)) {
            LoopState st;
            if (node.loopMode == "list") {
                const QJsonValue arrVal = resolveJsonPath(ctx, node.itemsPath);
                if (arrVal.isArray()) {
                    for (const auto& v : arrVal.toArray()) {
                        st.items.push_back(v);
                        if (static_cast<int>(st.items.size()) >= qMax(1, node.maxIterations)) break;
                    }
                }
                if (st.items.empty()) {
                    const QString src = fwRes.filteredPayload.value("deliverable").toString(fwRes.filteredPayload.value("text").toString());
                    for (const QString& ln : src.split('\n', Qt::SkipEmptyParts)) {
                        if (!ln.trimmed().isEmpty()) st.items.push_back(ln.trimmed());
                        if (static_cast<int>(st.items.size()) >= qMax(1, node.maxIterations)) break;
                    }
                }
                if (st.items.empty()) st.items.push_back(QString("子任务 1"));
            } else {
                const int cnt = qBound(1, node.loopCount, 30);
                for (int i = 1; i <= cnt; ++i) st.items.push_back(QString("第 %1 项子任务").arg(i));
            }
            loopStates_[node.id] = std::move(st);
        } else {
            loopStates_[node.id].results << lastDeliverable_;
        }

        // Reset retry counters on every loop iteration advance so Scene 3 never inherits Scene 1's retries (P0-B1)!
        orchRetries_.clear();

        auto& lst = loopStates_[node.id];
        lst.index += 1;
        const int total = static_cast<int>(lst.items.size());
        if (lst.index <= total) {
            const QJsonValue curVal = lst.items.at(static_cast<size_t>(lst.index - 1));
            QString curText;
            if (curVal.isString()) curText = curVal.toString();
            else if (curVal.isObject()) curText = QString::fromUtf8(QJsonDocument(curVal.toObject()).toJson(QJsonDocument::Indented));
            else if (curVal.isArray()) curText = QString::fromUtf8(QJsonDocument(curVal.toArray()).toJson(QJsonDocument::Indented));
            else curText = curVal.toVariant().toString();

            const QString prevRes = lst.results.isEmpty() ? QString() : lst.results.last();
            const QString prevTail = prevRes.right(350);

            loopCtx_ = QJsonObject{
                {"active", true},
                {"index", lst.index},
                {"total", total},
                {"item", curVal},
                {"item_text", curText},
                {"prev_result", prevRes},
                {"prev_tail", prevTail}
            };
            const QString rawOut = QString("🔁 进入循环第 %1/%2 项：%3").arg(lst.index).arg(total).arg(curText.left(90));
            const QJsonObject nextP{{"text", curText}, {"deliverable", curText}, {"json", loopCtx_}};
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, loopCtx_, "body", nextP, 0, 0, 15);
        } else {
            const QString sep = node.loopJoinSeparator.isNull() ? QString("\n\n") : node.loopJoinSeparator;
            const QString joined = lst.results.join(sep);
            if (!joined.isEmpty()) lastDeliverable_ = joined;
            loopCtx_ = QJsonObject{{"active", false}, {"index", total}, {"total", total}, {"item", ""}, {"item_text", ""}, {"prev_result", ""}, {"prev_tail", ""}};
            QJsonArray resArr;
            for (const auto& s : lst.results) resArr.append(s);
            loopStates_.remove(node.id);
            const QJsonObject parsed{{"total", total}, {"results", resArr}, {"deliverable", lastDeliverable_}};
            const QJsonObject nextP{{"text", lastDeliverable_}, {"deliverable", lastDeliverable_}, {"json", parsed}};
            const QString rawOut = QString("✅ 循环全部完成（共 %1 项），已按设定分隔符拼合。").arg(total);
            // Per NodeType contract (R2-E4): Loop stores joined QString into vars[outputVar]!
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, parsed, "done", nextP, 0, 0, 15, lastDeliverable_);
        }
        return;
    }

    // ==================== 8. TOOL (0-TOKEN CHECK / HTTP / TRANSFORM / MCP_TOOL / LIBRARY_TOOL) ====================
    if (node.type == NodeType::Tool) {
        if (node.toolMode == "mcp_tool" || node.toolMode == "library_tool") {
            executeToolNodeAsync(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, ctx);
            return;
        }
        const QString targetTxt = fwRes.filteredPayload.value("deliverable").toString(lastDeliverable_);
        if (node.toolMode == "http_request") {
            const QString url = renderTemplate(node.httpUrl, ctx);
            const QString body = renderTemplate(node.httpBody, ctx);
            if (mode_ == "dry_run" || url.trimmed().isEmpty()) {
                const QJsonObject mock{{"dry_run_mock", true}, {"method", node.httpMethod}, {"url", url}, {"status", 200}};
                const QString rawOut = QString::fromUtf8(QJsonDocument(mock).toJson(QJsonDocument::Indented));
                const bool repl = (node.outputBinding == "replace_deliverable");
                if (repl) lastDeliverable_ = rawOut;
                finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, mock, "pass",
                                  QJsonObject{{"text", rawOut}, {"deliverable", lastDeliverable_}, {"json", mock}}, 0, 0, 80, mock);
            } else if (mode_ == "sandbox" && !url.contains("127.0.0.1") && !url.contains("localhost")) {
                const QJsonObject blocked{{"ok", false}, {"sandbox_blocked", true}, {"url", url}, {"error", "当前处于「沙盒环境」，已隔离外网 HTTP 请求；如需直接访问外网请切换为「本机环境」。"}};
                const QString rawOut = QString::fromUtf8(QJsonDocument(blocked).toJson(QJsonDocument::Indented));
                finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, blocked, "fail",
                                  QJsonObject{{"text", rawOut}, {"deliverable", lastDeliverable_}, {"json", blocked}}, 0, 0, 15, blocked, blocked.value("error").toString());
            } else {
                llmClient_->sendHttpRequest(node.httpMethod, url, body, 30000, [self, tok, node, iteration, rawInput, fwRes](HttpResponse hr) {
                    if (!self || !self->running_ || self->runToken_ != tok) return;
                    const QJsonObject parsed{{"ok", hr.ok}, {"status_code", hr.statusCode}, {"error", hr.error}, {"body", hr.body}};
                    const QString route = hr.ok ? "pass" : "fail";
                    if (node.outputBinding == "replace_deliverable" && hr.ok) self->lastDeliverable_ = hr.body;
                    self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, hr.body, parsed, route,
                                            QJsonObject{{"text", hr.body}, {"deliverable", self->lastDeliverable_}, {"json", parsed}}, 0, 0, hr.durationMs, parsed, hr.error);
                });
            }
            return;
        }
        if (node.toolMode == "text_transform") {
            const QString resTxt = renderTemplate(node.transformTemplate, ctx);
            if (node.outputBinding == "replace_deliverable" || node.outputVar.trimmed().isEmpty()) {
                lastDeliverable_ = resTxt;
            }
            const QJsonObject nextP{{"text", resTxt}, {"deliverable", lastDeliverable_}, {"json", QJsonObject{{"text", resTxt}}}};
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, resTxt, nextP, "pass", nextP, 0, 0, 10, resTxt);
            return;
        }

        // Default: 0-Token deterministic check
        QJsonArray violations;
        QString compact = targetTxt;
        compact.remove(QRegularExpression("\\s+"));
        const int chars = compact.size();
        if (node.minChars > 0 && chars < node.minChars) violations.append(QString("字数不足：%1 < %2").arg(chars).arg(node.minChars));
        if (node.maxChars > 0 && chars > node.maxChars) violations.append(QString("字数超限：%1 > %2").arg(chars).arg(node.maxChars));
        const QStringList forbs = node.forbiddenWords.split(QRegularExpression("[,，\\n]+"), Qt::SkipEmptyParts);
        for (const QString& w : forbs) {
            if (!w.trimmed().isEmpty() && targetTxt.contains(w.trimmed())) {
                violations.append(QString("命中禁用词：%1").arg(w.trimmed()));
            }
        }
        if (node.mustBeJson && extractJsonBlock(targetTxt).isUndefined()) {
            violations.append("内容不是合法 JSON");
        }
        const bool passed = violations.isEmpty();
        const QJsonObject parsed{{"passed", passed}, {"char_count", chars}, {"violations", violations}};
        const QString rawOut = QString::fromUtf8(QJsonDocument(parsed).toJson(QJsonDocument::Indented));
        const QString route = passed ? "pass" : "fail";
        const QString errMsg = passed ? QString() : QString("0-Token 校验未通过：%1").arg(QString::fromUtf8(QJsonDocument(violations).toJson(QJsonDocument::Compact)));
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, parsed, route,
                          QJsonObject{{"text", targetTxt}, {"deliverable", lastDeliverable_}, {"json", parsed}}, 0, 0, 10, parsed, errMsg);
        return;
    }

    // ==================== 9. HUMAN GATE (LIVE PAUSE & RESUME) ====================
    if (node.type == NodeType::HumanGate) {
        if (mode_ == "dry_run" && node.sandboxAutoApprove) {
            QJsonValue vOut = lastDeliverable_;
            if (node.outputExpectJson) {
                const QJsonDocument d = QJsonDocument::fromJson(lastDeliverable_.toUtf8());
                if (d.isObject()) vOut = d.object();
            }
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {},
                              "👤 拓扑空跑自动放行人工审批点", QJsonObject{{"approved", true}}, "approve", fwRes.filteredPayload, 0, 0, 80, vOut);
            return;
        }
        waitKind_ = WaitKind::HumanGateNode;
        pendingHumanNode_ = node;
        pendingHumanIteration_ = iteration;
        pendingHumanRawIn_ = rawInput;
        pendingHumanFilteredIn_ = fwRes.filteredPayload;
        pendingHumanFwLog_ = fwRes.auditLog;
        pendingHumanTimer_.restart();

        if (storage_ && !runId_.isEmpty()) storage_->updateRunStatus(runId_, "waiting_human");
        emit nodeLogAppended(node.id, node.label,
                             QString("⏸ 等待人工确认：%1").arg(node.gatePrompt.isEmpty() ? QString("请在对话区审批放行或打回") : node.gatePrompt),
                             false);
        HumanWaitPayload wp;
        wp.kind = "human_gate";
        wp.nodeId = node.id;
        wp.nodeLabel = node.label;
        wp.prompt = node.gatePrompt;
        wp.preview = lastDeliverable_.isEmpty() ? fwRes.filteredPayload.value("text").toString() : lastDeliverable_;
        wp.lastVerdict = lastVerdict_;
        emit humanWaitRequested(wp);
        return;
    }
}

// ==================== Deterministic Tool Node Execution (mcp_tool & library_tool) ====================

void ExecutionEngine::executeToolNodeAsync(const NodeSpec& node,
                                           int iteration,
                                           const QJsonObject& rawInput,
                                           const QJsonObject& filteredInput,
                                           const QStringList& fwLog,
                                           const QJsonObject& ctx) {
    auto exec = std::make_shared<PendingToolNodeExec>();
    exec->node = node;
    exec->iteration = iteration;
    exec->rawInput = rawInput;
    exec->filteredInput = filteredInput;
    exec->fwLog = fwLog;
    exec->timer.start();

    // 1. Evaluate JSON AST arguments template (100% immune to JSON parameter injection!)
    QString argErr;
    if (!evaluateJsonArgsTemplate(node.toolArgsTemplate, ctx, exec->argsObj, &argErr)) {
        ToolExecResult r;
        r.ok = false;
        r.error = argErr;
        r.output = "Error: " + argErr;
        completeToolNodeResult(exec, r);
        return;
    }

    // 2. Dry-run zero-side-effect preview
    if (mode_ == "dry_run") {
        const QString tLabel = !node.targetToolRef.toolName.isEmpty() ? node.targetToolRef.toolName : node.targetToolName;
        const QJsonObject mock{
            {"ok", true},
            {"dry_run_mock", true},
            {"tool_mode", node.toolMode},
            {"tool", tLabel},
            {"arguments", exec->argsObj}
        };
        ToolExecResult r;
        r.ok = true;
        r.durationMs = 50;
        r.structuredJson = mock;
        r.rawText = QString::fromUtf8(QJsonDocument(mock).toJson(QJsonDocument::Indented));
        r.output = r.rawText;
        completeToolNodeResult(exec, r);
        return;
    }

    // 3. Resolve target tool & run unified L0/L1/L2 safety assessment!
    ToolSafetyAssessment safety;
    const QString argsRaw = QString::fromUtf8(QJsonDocument(exec->argsObj).toJson(QJsonDocument::Compact));

    if (node.toolMode == "mcp_tool") {
        const auto mt = PluginManager::resolveToolRefToMcp(storage_, node.targetToolRef, node.targetToolName);
        if (!mt.has_value()) {
            ToolExecResult r;
            r.ok = false;
            r.error = QString("未找到已启用的 MCP 工具：%1（请确认所属插件及 MCP 已启用并完成工具同步）")
                          .arg(!node.targetToolRef.toolName.isEmpty() ? node.targetToolRef.toolName : node.targetToolName);
            r.output = "Error: " + r.error;
            completeToolNodeResult(exec, r);
            return;
        }
        exec->toolKind = "mcp";
        exec->serverId = mt->serverId;
        exec->resolvedToolName = mt->toolName;
        exec->displayLabel = QString("MCP:%1/%2").arg(mt->serverName, mt->toolName);

        QString approvalOv = "inherit";
        QString trustTier = "untrusted";
        if (storage_) {
            if (const auto srv = storage_->getMcpServer(mt->serverId)) {
                approvalOv = srv->approvalOverride;
                if (!srv->pluginId.isEmpty()) {
                    if (const auto p = storage_->getPlugin(srv->pluginId)) trustTier = p->trustTier;
                }
            }
        }
        safety = CodexToolRunner::assessMcpToolSafety(
            *mt, approvalOv, ToolCallRequest{"t", mt->qualifiedName, exec->argsObj, argsRaw},
            env_.approvalPolicy, mode_, trustTier);
    } else {
        const QString tName = !node.targetToolRef.toolName.isEmpty() ? node.targetToolRef.toolName : node.targetToolName;
        const auto resolved = ToolLibrary::resolveExecutableTool(storage_, tName);
        if (!resolved.has_value()) {
            ToolExecResult r;
            r.ok = false;
            r.error = QString("工具库中未找到已启用工具：%1").arg(tName);
            r.output = "Error: " + r.error;
            completeToolNodeResult(exec, r);
            return;
        }
        exec->resolvedToolName = resolved->name;
        exec->displayLabel = resolved->name;
        if (resolved->customRecord.has_value()) {
            exec->toolKind = "custom";
            exec->customRec = resolved->customRecord;
            safety = CodexToolRunner::assessCustomToolSafety(
                *resolved->customRecord, ToolCallRequest{"t", resolved->name, exec->argsObj, argsRaw},
                env_.approvalPolicy, mode_);
        } else {
            exec->toolKind = "builtin";
            QStringList readRoots = PluginManager::activePluginSkillReadOnlyRoots(storage_);
            const QStringList protRoots = PluginManager::linkedWriteProtectedRoots(storage_);
            safety = CodexToolRunner::assessSafety(
                ToolCallRequest{"t", resolved->name, exec->argsObj, argsRaw},
                env_.workspacePath, env_.approvalPolicy, mode_, readRoots, protRoots);
            // Untrusted plugin workflow invoking mutating builtin via Tool node ALWAYS requires approval (P0-A1)!
            if (env_.isPluginWorkflow && env_.sourcePluginTrustTier == "untrusted" &&
                isPluginWorkflowMutatingBuiltin(resolved->name) && safety.decision == ApprovalDecision::Allow) {
                safety.decision = ApprovalDecision::RequireApproval;
                safety.reason = QString("来自三方插件画布的高权限工具（%1）必须经人工审批").arg(resolved->name);
            }
        }
    }

    if (safety.decision == ApprovalDecision::Deny) {
        ToolExecResult r;
        r.ok = false;
        r.error = "安全拦截：" + safety.reason;
        r.output = r.error;
        completeToolNodeResult(exec, r);
        return;
    }

    if (safety.decision == ApprovalDecision::RequireApproval) {
        waitKind_ = WaitKind::ToolNodeApproval;
        pendingToolExec_ = exec;
        if (storage_ && !runId_.isEmpty()) storage_->updateRunStatus(runId_, "waiting_human");
        emit nodeLogAppended(node.id, node.label, QString("⏸ 工具调用等待审批：%1").arg(exec->displayLabel), false);

        HumanWaitPayload wp;
        wp.kind = "tool_approval";
        wp.nodeId = node.id;
        wp.nodeLabel = node.label;
        wp.prompt = QString("画布节点「%1」请求执行工具：%2（%3）").arg(node.label, exec->displayLabel, safety.reason);
        wp.preview = safety.preview.isEmpty() ? argsRaw.left(500) : safety.preview;
        emit humanWaitRequested(wp);
        return;
    }

    runPreparedToolNode(exec);
}

void ExecutionEngine::runPreparedToolNode(std::shared_ptr<PendingToolNodeExec> exec) {
    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);
    auto doneCb = [self, tok, exec](ToolExecResult r) {
        if (!self || !self->running_ || self->runToken_ != tok) return;
        self->completeToolNodeResult(exec, r);
    };

    emit nodeLogAppended(exec->node.id, exec->node.label, QString("🔧 调用工具：%1").arg(exec->displayLabel), false);

    if (exec->toolKind == "mcp") {
        McpClientManager::instance().callTool(
            storage_, exec->serverId, exec->resolvedToolName, exec->argsObj,
            env_.workspacePath, env_.dataDir, std::move(doneCb), exec->node.toolTimeoutMs);
    } else if (exec->toolKind == "custom" && exec->customRec.has_value()) {
        toolRunner_->executeCustomTool(*exec->customRec, exec->argsObj, env_.workspacePath, std::move(doneCb), mode_);
    } else {
        const QString rawArgs = QString::fromUtf8(QJsonDocument(exec->argsObj).toJson(QJsonDocument::Compact));
        toolRunner_->execute(ToolCallRequest{"tn", exec->resolvedToolName, exec->argsObj, rawArgs},
                             env_.workspacePath, std::move(doneCb), mode_);
    }
}

void ExecutionEngine::completeToolNodeResult(const std::shared_ptr<PendingToolNodeExec>& exec, const ToolExecResult& res) {
    QString failReason;
    const bool semOk = evaluateSemanticToolSuccess(exec->node, res, failReason);

    const QString textBody = !res.rawText.isEmpty() ? res.rawText : res.output;
    const bool hasStructured = !res.structuredJson.isUndefined() && !res.structuredJson.isNull();
    const QJsonValue varVal = hasStructured ? res.structuredJson : QJsonValue(textBody);

    QJsonObject parsedObj;
    if (res.structuredJson.isObject()) {
        parsedObj = res.structuredJson.toObject();
    } else {
        parsedObj.insert("ok", semOk);
        parsedObj.insert("output", res.output);
        if (res.structuredJson.isArray()) parsedObj.insert("items", res.structuredJson.toArray());
    }
    if (!semOk && !parsedObj.contains("error")) parsedObj.insert("error", failReason);

    if (semOk && exec->node.outputBinding == "replace_deliverable") {
        lastDeliverable_ = textBody;
    }

    const QJsonObject nextP{
        {"text", textBody},
        {"deliverable", lastDeliverable_},
        {"json", parsedObj}
    };

    if (!semOk && exec->node.onToolError == "abort_run") {
        finishRun("failed", QJsonObject{{"final_deliverable", lastDeliverable_}, {"vars", vars_}},
                  QString("工具节点「%1」执行失败：%2").arg(exec->node.label, failReason));
        return;
    }

    finishCurrentStep(
        exec->node, exec->iteration, exec->rawInput, exec->filteredInput, exec->fwLog,
        QString("TOOL: %1\nARGS: %2").arg(exec->displayLabel, QString::fromUtf8(QJsonDocument(exec->argsObj).toJson(QJsonDocument::Compact))),
        res.output, parsedObj, semOk ? "pass" : "fail", nextP,
        0, 0, res.durationMs > 0 ? res.durationMs : static_cast<int>(exec->timer.elapsed()),
        varVal, semOk ? QString() : failReason);
}

// ==================== Autonomous Agent / Critic Tool-Calling Loop ====================

void ExecutionEngine::startAgentToolLoop(const NodeSpec& node,
                                         int iteration,
                                         const QJsonObject& rawInput,
                                         const QJsonObject& filteredInput,
                                         const QStringList& fwLog,
                                         const QString& sysPrompt,
                                         const QString& userPrompt,
                                         const ProviderConfig& provider) {
    auto sess = std::make_shared<AgentNodeTurnSession>();
    sess->node = node;
    sess->iteration = iteration;
    sess->rawInput = rawInput;
    sess->filteredInput = filteredInput;
    sess->fwLog = fwLog;
    sess->sysPrompt = sysPrompt;
    sess->renderedFirstPrompt = QString("[SYSTEM]\n%1\n\n[USER]\n%2").arg(sysPrompt, userPrompt);
    sess->provider = provider;
    sess->timer.start();

    // Build hard allowlist scoped strictly to node.toolScopeMode / allowedPlugins / allowedTools / readOnlyToolsOnly!
    const bool readOnlyOnly = node.readOnlyToolsOnly || (node.type == NodeType::Critic);
    const QSet<QString> allowedPluginSet(node.allowedPlugins.begin(), node.allowedPlugins.end());

    if (storage_) {
        for (const auto& s : storage_->listMcpServers()) {
            sess->mcpApprovalByServer.insert(s.id, s.approvalOverride);
            if (!s.pluginId.isEmpty()) {
                if (const auto p = storage_->getPlugin(s.pluginId)) {
                    sess->mcpTrustByServer.insert(s.id, p->trustTier);
                }
            }
        }
    }

    const auto allItems = ToolLibrary::listAllItems(storage_, env_.workspacePath, env_.dataDir);
    for (const auto& it : allItems) {
        if (!it.schema.has_value() || !it.enabled || it.approvalOverride == "deny") continue;
        if (readOnlyOnly && it.safetyLevel != "readonly") continue;

        bool match = false;
        if (node.toolScopeMode == "on_demand_all") {
            match = true;
        } else if (node.toolScopeMode == "plugin") {
            if (it.mcpTool.has_value() && allowedPluginSet.contains(it.mcpTool->pluginSlug)) match = true;
        } else if (node.toolScopeMode == "whitelist") {
            for (const auto& ref : node.allowedTools) {
                if (it.mcpTool.has_value() && (ref.kind.isEmpty() || ref.kind == "mcp")) {
                    const bool plgOk = ref.pluginSlug.isEmpty() || ref.pluginSlug == it.mcpTool->pluginSlug;
                    const bool srvOk = ref.serverKey.isEmpty() || ref.serverKey == it.mcpTool->serverKey || ref.serverKey == it.mcpTool->serverName;
                    const bool tnOk = ref.toolName == "*" || ref.toolName == it.mcpTool->toolName || ref.toolName == it.mcpTool->qualifiedName;
                    if (plgOk && srvOk && tnOk) { match = true; break; }
                } else if (ref.toolName == it.name) {
                    match = true;
                    break;
                }
            }
            if (!match && it.mcpTool.has_value() && allowedPluginSet.contains(it.mcpTool->pluginSlug)) match = true;
        }
        if (!match) continue;

        sess->scopedAllSpecs.push_back(*it.schema);
        sess->allowedToolNames.insert(it.name);
        if (it.mcpTool.has_value()) sess->mcpByQualName.insert(it.name, *it.mcpTool);
        if (it.customRecord.has_value()) sess->customByName.insert(it.name, *it.customRecord);
    }

    // Mount directly if <= 16 tools; otherwise use scoped search_tools zero-preload!
    if (sess->scopedAllSpecs.size() <= 16 && node.toolScopeMode != "on_demand_all") {
        sess->activeToolSpecs = sess->scopedAllSpecs;
    } else {
        ToolSpecDef searchSpec;
        searchSpec.name = "search_tools";
        searchSpec.description = "Search allowed tools for this canvas node by keyword and activate matching schemas.";
        searchSpec.parametersSchema = QJsonObject{
            {"type", "object"},
            {"properties", QJsonObject{{"query", QJsonObject{{"type", "string"}}}}},
            {"required", QJsonArray{"query"}}
        };
        sess->activeToolSpecs.push_back(searchSpec);
        sess->allowedToolNames.insert("search_tools");
    }

    sess->messages.push_back(AgentChatMessage{"system", sysPrompt, {}, {}, {}, {}});
    sess->messages.push_back(AgentChatMessage{"user", userPrompt, {}, {}, {}, {}});

    activeAgentSession_ = sess;
    requestNextAgentNodeTurn();
}

void ExecutionEngine::requestNextAgentNodeTurn() {
    auto sess = activeAgentSession_;
    if (!sess || !running_) return;

    // Context budget pruning: if message history > 80K chars, fold oldest tool outputs to prevent context_length_exceeded
    int totalChars = 0;
    for (const auto& m : sess->messages) totalChars += m.content.size();
    if (totalChars > 80000) {
        for (size_t i = 2; i + 2 < sess->messages.size() && totalChars > 60000; ++i) {
            if (sess->messages[i].role == "tool" && sess->messages[i].content.size() > 600) {
                const int oldSz = sess->messages[i].content.size();
                sess->messages[i].content = sess->messages[i].content.left(400) + "\n...[已折叠早期工具输出]...";
                totalChars -= (oldSz - sess->messages[i].content.size());
            }
        }
    }

    const bool atLimit = (sess->toolRound >= qBound(1, sess->node.maxToolRounds, 30));
    const std::vector<ToolSpecDef> toolsForTurn = atLimit ? std::vector<ToolSpecDef>{} : sess->activeToolSpecs;
    if (atLimit) {
        sess->messages.push_back(AgentChatMessage{
            "user", "已达到本节点最大工具调用轮数上限，请立即基于已有信息输出最终交付结果，不要再调用任何工具。", {}, {}, {}, {}});
    }

    const int effMaxTokens = qMax(sess->node.maxTokens, 8192);
    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);

    llmClient_->sendAgentTurn(
        sess->provider, sess->messages, toolsForTurn,
        sess->node.modelOverride, sess->node.temperature, effMaxTokens, 120000,
        [self, tok, sess](AgentTurnResponse res) {
            if (!self || !self->running_ || self->runToken_ != tok || self->activeAgentSession_ != sess) return;
            if (!res.ok) {
                if (sess->httpRetriesLeft > 0 && isTransientLlmError(res.error)) {
                    --sess->httpRetriesLeft;
                    emit self->nodeLogAppended(sess->node.id, sess->node.label,
                                               QString("⚠️ 瞬时网络错误，正在自动重试（剩余 %1 次）：%2").arg(sess->httpRetriesLeft).arg(res.error.left(120)), false);
                    QTimer::singleShot(1500, self, [self, tok]() {
                        if (self && self->running_ && self->runToken_ == tok) self->requestNextAgentNodeTurn();
                    });
                    return;
                }
                self->activeAgentSession_.reset();
                self->finishRun("failed", {}, res.error);
                return;
            }

            sess->totalTokensIn += res.tokensIn;
            sess->totalTokensOut += res.tokensOut;

            if (res.toolCalls.empty()) {
                const QString finalTxt = res.assistantText;
                const auto trace = sess->toolCallTrace;
                const int durMs = static_cast<int>(sess->timer.elapsed());
                self->activeAgentSession_.reset();
                self->finalizeAgentNodeOutput(
                    finalTxt, sess->node, sess->iteration, sess->rawInput, sess->filteredInput,
                    sess->fwLog, sess->renderedFirstPrompt, sess->totalTokensIn, sess->totalTokensOut, durMs, trace);
                return;
            }

            // Detect length-truncated tool calls (P1-5)
            if (res.finishReason == "length") {
                sess->messages.push_back(AgentChatMessage{"assistant", res.assistantText, {}, {}, {}, {}});
                sess->messages.push_back(AgentChatMessage{
                    "user", "你上一条工具调用因达到输出长度上限被截断，参数 JSON 不完整。请精简参数后重新发起或直接输出最终结果。", {}, {}, {}, {}});
                ++sess->toolRound;
                self->requestNextAgentNodeTurn();
                return;
            }

            sess->messages.push_back(AgentChatMessage{"assistant", res.assistantText, res.toolCalls, {}, {}, {}});
            sess->pendingToolCalls = res.toolCalls;
            sess->pendingToolIdx = 0;
            ++sess->toolRound;
            self->processNextAgentNodeToolCall();
        },
        [self, tok, nid = sess->node.id, nlbl = sess->node.label](const LlmStreamDelta& d) {
            if (!self || !self->running_ || self->runToken_ != tok) return;
            if (!d.statusLine.isEmpty()) emit self->nodeLogAppended(nid, nlbl, d.statusLine, true);
        },
        tok);
}

void ExecutionEngine::processNextAgentNodeToolCall() {
    auto sess = activeAgentSession_;
    if (!sess || !running_) return;
    if (sess->pendingToolIdx >= sess->pendingToolCalls.size()) {
        requestNextAgentNodeTurn();
        return;
    }

    const ToolCallRequest& call = sess->pendingToolCalls[sess->pendingToolIdx];

    // 1. Strict JSON argument syntax verification (kills silent empty {} parse on truncated JSON!)
    if (!call.rawArguments.trimmed().isEmpty()) {
        QJsonParseError pe{};
        const QJsonDocument adoc = QJsonDocument::fromJson(call.rawArguments.toUtf8(), &pe);
        if (pe.error != QJsonParseError::NoError || !adoc.isObject()) {
            ToolExecResult err;
            err.ok = false;
            err.error = QString("工具参数 JSON 解析失败：%1").arg(pe.errorString());
            err.output = "Error: invalid JSON arguments — " + pe.errorString();
            recordAgentNodeToolResultAndAdvance(call, err);
            return;
        }
    }

    // 2. Hard dispatch allowlist enforcement (model can NEVER guess unlisted tools!)
    if (!sess->allowedToolNames.contains(call.name)) {
        ToolExecResult denied;
        denied.ok = false;
        denied.error = QString("工具 '%1' 不在本节点允许的工具白名单内").arg(call.name);
        denied.output = "Permission denied: " + denied.error;
        recordAgentNodeToolResultAndAdvance(call, denied);
        return;
    }

    // 3. Built-in scoped search_tools discovery
    if (call.name == "search_tools") {
        const QString q = call.args.value("query").toString().trimmed().toLower();
        QStringList matched;
        for (const auto& sp : sess->scopedAllSpecs) {
            if (q.isEmpty() || sp.name.toLower().contains(q) || sp.description.toLower().contains(q)) {
                bool exists = false;
                for (const auto& a : sess->activeToolSpecs) if (a.name == sp.name) { exists = true; break; }
                if (!exists && sess->activeToolSpecs.size() < 24) sess->activeToolSpecs.push_back(sp);
                matched << QString("- %1: %2").arg(sp.name, sp.description.left(90));
                if (matched.size() >= 12) break;
            }
        }
        ToolExecResult sr;
        sr.ok = true;
        sr.output = matched.isEmpty() ? "未找到匹配的本节点允许工具。" : ("已激活以下工具：\n" + matched.join('\n'));
        recordAgentNodeToolResultAndAdvance(call, sr);
        return;
    }

    // 4. Unified L0/L1/L2 Safety Gate
    ToolSafetyAssessment safety;
    if (sess->mcpByQualName.contains(call.name)) {
        const auto& mt = sess->mcpByQualName.value(call.name);
        safety = CodexToolRunner::assessMcpToolSafety(
            mt, sess->mcpApprovalByServer.value(mt.serverId, "inherit"), call,
            env_.approvalPolicy, mode_, sess->mcpTrustByServer.value(mt.serverId, "untrusted"));
    } else if (sess->customByName.contains(call.name)) {
        safety = CodexToolRunner::assessCustomToolSafety(sess->customByName.value(call.name), call, env_.approvalPolicy, mode_);
    } else {
        safety = CodexToolRunner::assessSafety(
            call, env_.workspacePath, env_.approvalPolicy, mode_,
            PluginManager::activePluginSkillReadOnlyRoots(storage_),
            PluginManager::linkedWriteProtectedRoots(storage_));
    }

    if (safety.decision == ApprovalDecision::Deny) {
        ToolExecResult d;
        d.ok = false;
        d.error = safety.reason;
        d.output = "Permission denied: " + safety.reason;
        recordAgentNodeToolResultAndAdvance(call, d);
        return;
    }

    if (safety.decision == ApprovalDecision::RequireApproval) {
        waitKind_ = WaitKind::AgentToolApproval;
        if (storage_ && !runId_.isEmpty()) storage_->updateRunStatus(runId_, "waiting_human");
        emit nodeLogAppended(sess->node.id, sess->node.label,
                             QString("⏸ 节点工具调用等待审批：%1").arg(call.name), false);
        HumanWaitPayload wp;
        wp.kind = "tool_approval";
        wp.nodeId = sess->node.id;
        wp.nodeLabel = sess->node.label;
        wp.prompt = QString("节点「%1」请求执行工具：%2（%3）").arg(sess->node.label, call.name, safety.reason);
        wp.preview = safety.preview.isEmpty() ? call.rawArguments.left(500) : safety.preview;
        emit humanWaitRequested(wp);
        return;
    }

    executeCurrentAgentNodeToolCall(false);
}

void ExecutionEngine::executeCurrentAgentNodeToolCall(bool /*fromApprovalGate*/) {
    auto sess = activeAgentSession_;
    if (!sess || !running_ || sess->pendingToolIdx >= sess->pendingToolCalls.size()) return;
    const ToolCallRequest call = sess->pendingToolCalls[sess->pendingToolIdx];

    emit nodeLogAppended(sess->node.id, sess->node.label,
                         QString("🔧 [轮 %1] %2").arg(sess->toolRound).arg(CodexToolRunner::formatCallSummary(call, env_.workspacePath)),
                         false);

    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);
    auto doneCb = [self, tok, sess, call](ToolExecResult r) {
        if (!self || !self->running_ || self->runToken_ != tok || self->activeAgentSession_ != sess) return;
        self->recordAgentNodeToolResultAndAdvance(call, r);
    };

    if (sess->mcpByQualName.contains(call.name)) {
        const auto& mt = sess->mcpByQualName.value(call.name);
        McpClientManager::instance().callTool(
            storage_, mt.serverId, mt.toolName, call.args, env_.workspacePath, env_.dataDir, std::move(doneCb), 60000);
    } else if (sess->customByName.contains(call.name)) {
        toolRunner_->executeCustomTool(sess->customByName.value(call.name), call.args, env_.workspacePath, std::move(doneCb), mode_);
    } else {
        toolRunner_->execute(call, env_.workspacePath, std::move(doneCb), mode_);
    }
}

void ExecutionEngine::recordAgentNodeToolResultAndAdvance(const ToolCallRequest& call, const ToolExecResult& res) {
    auto sess = activeAgentSession_;
    if (!sess || !running_) return;

    const QString toolText = CodexToolRunner::truncateMiddle(res.output, 16000);
    sess->messages.push_back(AgentChatMessage{"tool", toolText, {}, call.id, call.name, {}});
    sess->toolCallTrace.append(QJsonObject{
        {"round", sess->toolRound},
        {"tool", call.name},
        {"ok", res.ok},
        {"duration_ms", res.durationMs},
        {"preview", res.output.left(320)}
    });

    // Identical-call doom-loop breaker (3 identical failed calls -> force final answer)
    const QString sig = call.name + "::" + call.rawArguments.simplified();
    if (!res.ok && sig == sess->lastCallSig) {
        ++sess->sameFailStreak;
        if (sess->sameFailStreak >= 3) {
            sess->toolRound = sess->node.maxToolRounds; // Trigger clean exit on next turn!
            sess->messages.push_back(AgentChatMessage{
                "user", "同一工具调用已连续失败 3 次，停止重试并基于现有信息给出最终结果。", {}, {}, {}, {}});
        }
    } else if (!res.ok) {
        sess->lastCallSig = sig;
        sess->sameFailStreak = 1;
    } else {
        sess->sameFailStreak = 0;
    }

    ++sess->pendingToolIdx;
    processNextAgentNodeToolCall();
}

void ExecutionEngine::finalizeAgentNodeOutput(const QString& rawText,
                                              const NodeSpec& node,
                                              int iteration,
                                              const QJsonObject& rawInput,
                                              const QJsonObject& filteredInput,
                                              const QStringList& fwLog,
                                              const QString& rendered,
                                              int tokensIn,
                                              int tokensOut,
                                              int durationMs,
                                              const QJsonArray& toolTrace) {
    if (node.type == NodeType::Critic) {
        QJsonObject verdict = extractJsonBlock(rawText).toObject();
        if (verdict.isEmpty()) {
            const bool guessedPass = rawText.contains("true", Qt::CaseInsensitive) && !rawText.contains("false", Qt::CaseInsensitive);
            verdict = QJsonObject{
                {"passed", guessedPass},
                {"score", guessedPass ? 8.6 : 6.5},
                {"audit_notes", rawText.left(200)},
                {"keep_good_points", QJsonArray{}},
                {"questions", QJsonArray{rawText.left(260)}}
            };
        }
        if (!toolTrace.isEmpty()) verdict.insert("_tool_calls", toolTrace);
        const bool passed = verdict.value("passed").toBool(false);
        lastVerdict_ = verdict;

        QString route;
        if (!outgoingWires(node.id, "verdict").empty()) route = "verdict";
        else if (passed && !outgoingWires(node.id, "pass").empty()) route = "pass";
        else if (!passed && !outgoingWires(node.id, "reject").empty()) route = "reject";
        else route = passed ? "pass" : "reject";

        const QJsonObject nextP{
            {"text", QString::fromUtf8(QJsonDocument(verdict).toJson(QJsonDocument::Indented))},
            {"deliverable", lastDeliverable_},
            {"json", verdict}
        };
        finishCurrentStep(node, iteration, rawInput, filteredInput, fwLog, rendered, rawText, verdict, route, nextP,
                          tokensIn, tokensOut, durationMs, verdict,
                          passed ? QString() : verdict.value("audit_notes").toString("红队审校未通过"));
        return;
    }

    // Agent node output parsing: supports text | delimiter | json | delimiter_json!
    QString thinking;
    QString deliverable = rawText.trimmed();
    QJsonObject parsedJson;
    if (node.outputMode == "delimiter" || node.outputMode == "delimiter_json") {
        const QString delim = node.outputDelimiter.trimmed().isEmpty() ? QString("===交付===") : node.outputDelimiter.trimmed();
        const auto sp = splitByDelimiter(rawText, delim);
        thinking = sp.thinkingPart;
        deliverable = sp.deliverablePart;
        if (node.outputMode == "delimiter_json") {
            const auto jv = extractJsonBlock(deliverable);
            if (jv.isObject()) {
                parsedJson = jv.toObject();
                deliverable = QString::fromUtf8(QJsonDocument(parsedJson).toJson(QJsonDocument::Indented));
            }
        }
    } else if (node.outputMode == "json") {
        const auto jv = extractJsonBlock(rawText);
        if (jv.isObject()) {
            parsedJson = jv.toObject();
            deliverable = QString::fromUtf8(QJsonDocument(parsedJson).toJson(QJsonDocument::Indented));
        }
    }

    lastDeliverable_ = deliverable;
    QJsonObject parsed{{"thinking_sheet", thinking}, {"deliverable", deliverable}, {"json", parsedJson}};
    if (!toolTrace.isEmpty()) parsed.insert("tool_calls", toolTrace);
    const QJsonObject nextP{{"text", rawText}, {"thinking_sheet", thinking}, {"deliverable", deliverable}, {"json", parsedJson}};

    // Per NodeType contract (R2-E4): json/delimiter_json writes parsedJson into vars[outputVar]; text/delimiter writes deliverable QString!
    const QJsonValue varVal = (node.outputMode == "json" || node.outputMode == "delimiter_json")
                                  ? QJsonValue(parsedJson)
                                  : QJsonValue(deliverable);

    finishCurrentStep(node, iteration, rawInput, filteredInput, fwLog, rendered, rawText, parsed, "out", nextP,
                      tokensIn, tokensOut, durationMs, varVal);
}

// ==================== Step Completion & Routing ====================

void ExecutionEngine::finishCurrentStep(
    const NodeSpec& node,
    int iteration,
    const QJsonObject& rawInput,
    const QJsonObject& filteredInput,
    const QStringList& fwLog,
    const QString& promptRendered,
    const QString& rawOutput,
    const QJsonObject& parsedOutput,
    const QString& routedPort,
    const QJsonObject& nextPayload,
    int tokensIn,
    int tokensOut,
    int durationMs,
    const QJsonValue& varValueOverride,
    const QString& errorReason
) {
    if (!running_) return;

    if (!errorReason.trimmed().isEmpty()) lastStepError_ = errorReason.trimmed();

    // Write named blackboard variable vars[node.outputVar] per strict NodeType contract
    if (!node.outputVar.trimmed().isEmpty() && !varValueOverride.isUndefined()) {
        vars_.insert(node.outputVar.trimmed(), varValueOverride);
    }

    // Index nodesOutputs_ by BOTH node.id AND stable node.agentSlug!
    const QJsonObject nodeRec{
        {"label", node.label},
        {"iteration", iteration},
        {"raw_output", rawOutput},
        {"deliverable", nextPayload.value("deliverable").toString(rawOutput)},
        {"parsed", parsedOutput}
    };
    nodesOutputs_.insert(node.id, nodeRec);
    if (!node.agentSlug.trimmed().isEmpty()) {
        nodesOutputs_.insert(node.agentSlug.trimmed(), nodeRec);
    }

    // Persist lean capped StepRecord to SQLite (64 KB ceiling per field -> zero 15MB run bloat!)
    StepRecord rec;
    rec.stepIndex = stepIndex_;
    rec.nodeId = node.id;
    rec.nodeType = node.type;
    rec.nodeLabel = node.label;
    rec.iteration = iteration;
    rec.status = (routedPort == "fail" || routedPort == "escalate") ? "failed" : "completed";
    rec.incomingWireId = incomingWireId_;
    rec.firewallLog = fwLog;
    rec.rawInput = capStepJson(rawInput);
    rec.filteredInput = capStepJson(filteredInput);
    rec.promptRendered = capStepString(promptRendered);
    rec.rawOutput = capStepString(rawOutput);
    rec.parsedOutput = capStepJson(parsedOutput);
    rec.routedPort = routedPort;
    rec.tokensIn = tokensIn;
    rec.tokensOut = tokensOut;
    rec.durationMs = durationMs;
    rec.createdAt = utcNowIso();

    if (storage_ && !runId_.isEmpty()) storage_->appendStep(runId_, rec);
    emit nodeLogAppended(node.id, node.label,
                         QString("✓ 第 %1 轮完成（耗时 %2ms · 出口：%3）").arg(iteration).arg(durationMs).arg(routedPort.isEmpty() ? QString("终点") : routedPort),
                         false);
    emit stepCompleted(rec);

    if (node.type == NodeType::Output) {
        finishRun("completed", QJsonObject{{"final_deliverable", lastDeliverable_}, {"last_verdict", lastVerdict_}, {"vars", vars_}});
        return;
    }

    const auto outs = outgoingWires(node.id, routedPort);
    if (outs.empty()) {
        // Fail-Closed invariant (P1-3 & R2-E6): unwired error/false ports NEVER finish green "completed"!
        const bool isErrorExit = (routedPort == "fail" || routedPort == "escalate" || routedPort == "reject" ||
                                  (node.type == NodeType::Condition && routedPort == "false"));
        if (isErrorExit) {
            const QString msg = !errorReason.trimmed().isEmpty()
                                    ? errorReason.trimmed()
                                    : QString("节点「%1」走异常出口 '%2' 且未连接后续处理分支").arg(node.label, routedPort);
            finishRun("failed", QJsonObject{{"final_deliverable", lastDeliverable_}, {"last_verdict", lastVerdict_}, {"vars", vars_}}, msg);
        } else {
            finishRun("completed", QJsonObject{{"final_deliverable", lastDeliverable_}, {"last_verdict", lastVerdict_}, {"vars", vars_}});
        }
        return;
    }

    const WireSpec* nextWire = outs.front();
    currentNodeId_ = nextWire->targetNodeId;
    incomingWireId_ = nextWire->id;
    currentPayload_ = nextPayload;

    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);
    QTimer::singleShot(15, this, [self, tok]() {
        if (self && self->running_ && self->runToken_ == tok) self->stepNext();
    });
}

void ExecutionEngine::finishRun(const QString& status, const QJsonObject& finalOutput, const QString& error) {
    running_ = false;
    waitKind_ = WaitKind::None;
    pendingToolExec_.reset();
    activeAgentSession_.reset();
    if (storage_ && !runId_.isEmpty()) {
        storage_->updateRunStatus(runId_, status, finalOutput, error);
    }
    emit runFinished(runId_, status, error, finalOutput);
}

} // namespace af
