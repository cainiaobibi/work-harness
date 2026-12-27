#include "core/ExecutionEngine.h"
#include "core/PromptCompiler.h"

#include <QJsonArray>
#include <QJsonDocument>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>

namespace af {

ExecutionEngine::ExecutionEngine(Storage* storage, LlmClient* llmClient, QObject* parent)
    : QObject(parent), storage_(storage), llmClient_(llmClient) {}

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

void ExecutionEngine::startRun(const WorkflowRecord& workflow, const QString& mode, const QJsonObject& inputData, int maxSteps) {
    if (running_) stopRun();

    ++runToken_;
    workflow_ = workflow;
    mode_ = mode;
    maxSteps_ = qBound(5, maxSteps, 200);
    stepIndex_ = 0;
    running_ = true;
    waitingHuman_ = false;

    inputData_ = inputData;
    nodesOutputs_ = QJsonObject{};
    lastDeliverable_ = inputData.value("text").toString();
    lastVerdict_ = QJsonObject{};
    loopCtx_ = QJsonObject{{"active", false}, {"index", 0}, {"total", 0}, {"item", ""}};
    nodeVisits_.clear();
    orchRetries_.clear();
    loopStates_.clear();

    // Locate entry node (Start node or first root)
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

    runId_ = storage_->createRun(workflow_.id, workflow_.name, mode_, inputData_);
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
    QTimer::singleShot(30, this, [self, tok]() {
        if (self && self->running_ && self->runToken_ == tok) self->stepNext();
    });
}

void ExecutionEngine::stopRun() {
    if (!running_) return;
    ++runToken_;
    running_ = false;
    waitingHuman_ = false;
    storage_->updateRunStatus(runId_, "stopped", QJsonObject{{"last_deliverable", lastDeliverable_}});
    emit runFinished(runId_, "stopped", {}, QJsonObject{{"last_deliverable", lastDeliverable_}});
}

void ExecutionEngine::submitHumanDecision(const HumanDecision& decision) {
    if (!running_ || !waitingHuman_) return;
    waitingHuman_ = false;

    if (!decision.editedText.trimmed().isEmpty()) {
        lastDeliverable_ = decision.editedText;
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
        pendingHumanNode_,
        pendingHumanIteration_,
        pendingHumanRawIn_,
        pendingHumanFilteredIn_,
        pendingHumanFwLog_,
        {},
        rawOut,
        parsed,
        routedPort,
        nextPayload,
        0,
        0,
        static_cast<int>(pendingHumanTimer_.elapsed())
    );
}

void ExecutionEngine::stepNext() {
    if (!running_) return;
    if (maxSteps_ > 0 && stepIndex_ >= maxSteps_) {
        finishRun("failed", {}, QString("已触发防死循环熔断上限（max_steps=%1），请检查连线回路或重试上限。").arg(maxSteps_));
        return;
    }

    const NodeSpec* nodePtr = workflow_.graph.findNode(currentNodeId_);
    if (!nodePtr) {
        finishRun("completed", QJsonObject{{"final_deliverable", lastDeliverable_}, {"last_verdict", lastVerdict_}});
        return;
    }

    const NodeSpec node = *nodePtr; // value copy so async callbacks stay 100% memory-safe!
    ++stepIndex_;
    const int iteration = nodeVisits_.value(node.id, 0) + 1;
    nodeVisits_[node.id] = iteration;

    const QJsonObject rawInput = currentPayload_;
    FirewallResult fwRes;
    if (const WireSpec* wire = workflow_.graph.findWire(incomingWireId_)) {
        fwRes = applyWireFirewall(rawInput, wire->firewall);
    } else {
        fwRes.filteredPayload = rawInput;
    }

    emit stepStarted(stepIndex_, node.id, node.label, iteration, incomingWireId_);
    emit nodeLogAppended(node.id, node.label,
                         QString("▶ 开始执行（第 %1 轮 · 步骤 #%2）").arg(iteration).arg(stepIndex_), false);
    if (!fwRes.auditLog.isEmpty()) {
        emit nodeLogAppended(node.id, node.label, QString("防火墙：%1").arg(fwRes.auditLog.join(" · ")), false);
    }

    const QJsonObject ctx{
        {"input", inputData_},
        {"prev", fwRes.filteredPayload},
        {"nodes", nodesOutputs_},
        {"loop", loopCtx_},
        {"state", QJsonObject{{"last_deliverable", lastDeliverable_}, {"iteration", iteration}, {"step_index", stepIndex_}}}
    };

    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);

    // ==================== 1. START ====================
    if (node.type == NodeType::Start) {
        QString txt = inputData_.value("text").toString().trimmed();
        if (txt.isEmpty()) txt = node.defaultInput.trimmed();
        if (txt.isEmpty()) txt = "请围绕核心目标产出一份高质量方案。";
        inputData_["text"] = txt;
        lastDeliverable_ = txt;
        const QJsonObject parsed{{"text", txt}, {"deliverable", txt}, {"json", inputData_}};
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, txt, parsed, "out", parsed, 0, 0, 5);
        return;
    }

    // ==================== 2. OUTPUT ====================
    if (node.type == NodeType::Output) {
        const QString finalTxt = !lastDeliverable_.isEmpty()
                                     ? lastDeliverable_
                                     : fwRes.filteredPayload.value("deliverable").toString(fwRes.filteredPayload.value("text").toString());
        const QJsonObject parsed{{"final_deliverable", finalTxt}, {"last_verdict", lastVerdict_}};
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, finalTxt, parsed, "", parsed, 0, 0, 5);
        return;
    }

    // ==================== 3. ORCHESTRATOR / MASTER RULER ====================
    if (node.type == NodeType::Orchestrator) {
        const QJsonObject prevJson = fwRes.filteredPayload.value("json").toObject();
        const bool hasVerdict = prevJson.contains("passed");

        if (node.orchestratorMode == "llm" && mode_ != "dry_run") {
            const auto provOpt = storage_->getProvider(node.providerId);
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
                    if (!res.ok) {
                        self->finishRun("failed", {}, res.error);
                        return;
                    }
                    const QJsonObject dec = extractJsonBlock(res.text).toObject();
                    const QString route = dec.value("route").toString(availPorts.isEmpty() ? QString("out") : availPorts.first());
                    if (route == "retry") self->orchRetries_[node.id] = self->orchRetries_.value(node.id, 0) + 1;
                    const QString instr = dec.value("instruction").toString();
                    const QJsonObject nextP{
                        {"text", instr.isEmpty() ? self->lastDeliverable_ : instr},
                        {"deliverable", route == "pass" ? self->lastDeliverable_ : (instr.isEmpty() ? fwRes.filteredPayload.value("text").toString() : instr)},
                        {"json", dec}
                    };
                    self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, res.text, dec, route, nextP, res.tokensIn, res.tokensOut, res.durationMs);
                });
            return;
        }

        // Clean deterministic Master Dispatcher & Verdict Ruler (both Sandbox & Live!)
        const int delayMs = (mode_ == "dry_run") ? 240 : 15;
        QTimer::singleShot(delayMs, this, [self, tok, node, iteration, rawInput, fwRes, prevJson, hasVerdict, delayMs]() {
            if (!self || !self->running_ || self->runToken_ != tok) return;

            QString route;
            QString rawOut;
            QJsonObject parsed;
            QJsonObject nextP;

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
                                     .arg(QString::number(score, 'f', 1))
                                     .arg(used)
                                     .arg(node.maxRetries);
                        parsed = QJsonObject{{"decision", "retry"}, {"retry_round", used}, {"json", retryBrief}};
                        const QString msg = QString("【总控打回重磨 · 第 %1 轮】\n原任务：%2\n保留亮点：%3\n请直面红队追问从根源修正（严禁硬塞解释补丁）：\n%4")
                                                .arg(used + 1)
                                                .arg(self->inputData_.value("text").toString())
                                                .arg(QString::fromUtf8(QJsonDocument(keepPts).toJson(QJsonDocument::Compact)))
                                                .arg(qLines.join('\n'));
                        nextP = QJsonObject{{"text", msg}, {"deliverable", self->lastDeliverable_}, {"json", retryBrief}};
                    } else {
                        route = "escalate";
                        rawOut = QString("⚠️ 总控裁决：已连续打回 %1 轮仍未过关，触发超限升级分岔！").arg(node.maxRetries);
                        parsed = QJsonObject{{"decision", "escalate"}, {"json", prevJson}};
                        nextP = QJsonObject{{"text", rawOut + "\n\n当前产出：\n" + self->lastDeliverable_}, {"deliverable", self->lastDeliverable_}, {"json", prevJson}};
                    }
                }
            }

            self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, parsed, route, nextP, 0, 0, delayMs);
        });
        return;
    }

    // ==================== 4. THINKING AGENT ====================
    if (node.type == NodeType::Agent) {
        const QString sysPrompt = compileBlocksToMarkdown(node);
        const QString userPrompt = buildUserPrompt(node, fwRes.filteredPayload, ctx);
        const QString rendered = QString("[SYSTEM]\n%1\n\n[USER]\n%2").arg(sysPrompt, userPrompt);

        auto handleAgentText = [self, tok, node, iteration, rawInput, fwRes, rendered](const QString& rawText, int tIn, int tOut, int durMs) {
            if (!self || !self->running_ || self->runToken_ != tok) return;
            QString thinking;
            QString deliverable = rawText.trimmed();
            QJsonObject parsedJson;

            if (node.outputMode == "delimiter") {
                const QString delim = node.outputDelimiter.trimmed().isEmpty() ? QString("===交付===") : node.outputDelimiter.trimmed();
                const auto sp = splitByDelimiter(rawText, delim);
                thinking = sp.thinkingPart;
                deliverable = sp.deliverablePart;
            } else if (node.outputMode == "json") {
                const auto jv = extractJsonBlock(rawText);
                if (jv.isObject()) {
                    parsedJson = jv.toObject();
                    deliverable = QString::fromUtf8(QJsonDocument(parsedJson).toJson(QJsonDocument::Indented));
                }
            }

            self->lastDeliverable_ = deliverable;
            const QJsonObject parsed{{"thinking_sheet", thinking}, {"deliverable", deliverable}, {"json", parsedJson}};
            const QJsonObject nextP{{"text", rawText}, {"thinking_sheet", thinking}, {"deliverable", deliverable}, {"json", parsedJson}};
            self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, rawText, parsed, "out", nextP, tIn, tOut, durMs);
        };

        if (mode_ != "dry_run") {
            const auto provOpt = storage_->getProvider(node.providerId);
            if (!provOpt) {
                finishRun("failed", {}, "实机运行模式需要先点击右上角「模型配置」添加至少一个可用 API。");
                return;
            }
            llmClient_->sendChat(*provOpt, sysPrompt, userPrompt, node.modelOverride, node.temperature, node.maxTokens, 120000,
                [self, tok, handleAgentText](LlmResponse res) {
                    if (!self || !self->running_ || self->runToken_ != tok) return;
                    if (!res.ok) {
                        self->finishRun("failed", {}, res.error);
                        return;
                    }
                    handleAgentText(res.text, res.tokensIn, res.tokensOut, res.durationMs);
                });
        } else {
            QTimer::singleShot(340, this, [self, tok, node, iteration, fwRes, handleAgentText]() {
                if (!self || !self->running_ || self->runToken_ != tok) return;
                const QString topic = self->inputData_.value("text").toString("通用核心任务").left(72);
                const bool inLoop = self->loopCtx_.value("active").toBool(false);
                const QString loopTag = inLoop
                                            ? QString("（循环第 %1/%2 项：%3）")
                                                  .arg(self->loopCtx_.value("index").toInt())
                                                  .arg(self->loopCtx_.value("total").toInt())
                                                  .arg(self->loopCtx_.value("item").toString())
                                            : QString();

                QString raw;
                if (node.outputMode == "json") {
                    QJsonObject obj;
                    for (const auto& f : node.jsonFields) {
                        if (f.type == "array") obj[f.name] = QJsonArray{"拆解项 1：核心破局", "拆解项 2：关键落地"};
                        else if (f.type == "boolean") obj[f.name] = true;
                        else if (f.type == "number") obj[f.name] = 9.0;
                        else obj[f.name] = QString("[%1·第%2轮] %3%4").arg(node.label).arg(iteration).arg(topic, loopTag);
                    }
                    if (obj.isEmpty()) obj["summary"] = QString("[%1·第%2轮] 沙盒结构化交付：%3%4").arg(node.label).arg(iteration).arg(topic, loopTag);
                    raw = QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented));
                } else {
                    const QString delim = node.outputDelimiter.trimmed().isEmpty() ? QString("===交付===") : node.outputDelimiter.trimmed();
                    QString think, body;
                    if (iteration == 1) {
                        think = QString("【内部思考单 · 第1轮】\n1. 代入视角：围绕「%1」%2 快速立住核心结构。\n2. 策略：先交付初稿交给伴生红队挑刺检验。").arg(topic, loopTag);
                        body = QString("[%1 · 第1轮初稿]%2\n围绕「%3」产出第一版完整方案：核心路径已明确，待红队零历史对抗查漏。").arg(node.label, loopTag, topic);
                    } else {
                        think = QString("【内部思考单 · 第%1轮返修】\n1. 已消化总控转交的红队追问并完整保留高亮部分。\n2. 从根源补实因果与细节，删去冗余解释。").arg(iteration);
                        body = QString("[%1 · 第%2轮精修定稿]%3\n已直面红队追问对「%4」完成深度精修：角色动机自然、因果闭环扎实、零多余补丁，可直接放行交付。").arg(node.label).arg(iteration).arg(loopTag, topic);
                    }
                    raw = (node.outputMode == "delimiter") ? QString("%1\n\n%2\n%3").arg(think, delim, body) : body;
                }
                handleAgentText(raw, 0, 0, 340);
            });
        }
        return;
    }

    // ==================== 5. ZERO-HISTORY CRITIC / RED TEAM ====================
    if (node.type == NodeType::Critic) {
        const QString sysPrompt = compileBlocksToMarkdown(node);
        const QString userPrompt = buildUserPrompt(node, fwRes.filteredPayload, ctx);
        const QString rendered = QString("[SYSTEM]\n%1\n\n[USER]\n%2").arg(sysPrompt, userPrompt);

        auto handleCriticText = [self, tok, node, iteration, rawInput, fwRes, rendered](const QString& rawText, int tIn, int tOut, int durMs) {
            if (!self || !self->running_ || self->runToken_ != tok) return;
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
            const bool passed = verdict.value("passed").toBool(false);
            self->lastVerdict_ = verdict;

            // Support BOTH Triangular Master Verdict ('verdict' port) AND Direct 2-Node Loop ('pass' / 'reject')!
            QString route;
            if (!self->outgoingWires(node.id, "verdict").empty()) route = "verdict";
            else if (passed && !self->outgoingWires(node.id, "pass").empty()) route = "pass";
            else if (!passed && !self->outgoingWires(node.id, "reject").empty()) route = "reject";
            else route = passed ? "pass" : "reject";

            const QJsonObject nextP{
                {"text", QString::fromUtf8(QJsonDocument(verdict).toJson(QJsonDocument::Indented))},
                {"deliverable", self->lastDeliverable_},
                {"json", verdict}
            };
            self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, rendered, rawText, verdict, route, nextP, tIn, tOut, durMs);
        };

        if (mode_ != "dry_run") {
            const auto provOpt = storage_->getProvider(node.providerId);
            if (!provOpt) {
                finishRun("failed", {}, "实机运行模式需要先点击右上角「模型配置」添加至少一个可用 API。");
                return;
            }
            llmClient_->sendChat(*provOpt, sysPrompt, userPrompt, node.modelOverride, node.temperature, node.maxTokens, 120000,
                [self, tok, handleCriticText](LlmResponse res) {
                    if (!self || !self->running_ || self->runToken_ != tok) return;
                    if (!res.ok) {
                        self->finishRun("failed", {}, res.error);
                        return;
                    }
                    handleCriticText(res.text, res.tokensIn, res.tokensOut, res.durationMs);
                });
        } else {
            QTimer::singleShot(340, this, [self, tok, node, iteration, handleCriticText]() {
                if (!self || !self->running_ || self->runToken_ != tok) return;
                const bool passed = iteration > node.sandboxRejectRounds;
                QJsonObject verdict;
                if (!passed) {
                    verdict = QJsonObject{
                        {"passed", false},
                        {"score", 6.8},
                        {"audit_notes", QString("第 %1 轮零历史红队对抗：发现首版 1 处逻辑过渡偏快，建议打回重磨。").arg(iteration)},
                        {"keep_good_points", QJsonArray{"主线目标明确，切入干脆"}},
                        {"questions", QJsonArray{
                            "站在当事人真实处境与利益下，这一步转折凭什么必然发生而非硬推？",
                            "如果把多余的解释铺陈砍掉，直接落到具体动作与结果上会不会更利落？"
                        }}
                    };
                } else {
                    verdict = QJsonObject{
                        {"passed", true},
                        {"score", 9.2},
                        {"audit_notes", QString("第 %1 轮零历史红队对抗：首轮追问已全部消化，因果扎实无硬伤，果断放行！").arg(iteration)},
                        {"keep_good_points", QJsonArray{"逻辑严丝合缝", "节奏流畅零多余补丁"}},
                        {"questions", QJsonArray{}}
                    };
                }
                handleCriticText(QString::fromUtf8(QJsonDocument(verdict).toJson(QJsonDocument::Indented)), 0, 0, 340);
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
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, QJsonObject{{"matched", matched}, {"rules", ruleLogs}}, route, fwRes.filteredPayload, 0, 0, 15);
        return;
    }

    // ==================== 7. LOOP (SCRATCH REPEAT / FOREACH) ====================
    if (node.type == NodeType::Loop) {
        if (!loopStates_.contains(node.id)) {
            LoopState st;
            if (node.loopMode == "list") {
                const QJsonValue arrVal = resolveJsonPath(ctx, node.itemsPath);
                if (arrVal.isArray()) {
                    for (const auto& v : arrVal.toArray()) st.items << v.toString();
                }
                if (st.items.isEmpty()) {
                    const QString src = fwRes.filteredPayload.value("deliverable").toString(fwRes.filteredPayload.value("text").toString());
                    for (const QString& ln : src.split('\n', Qt::SkipEmptyParts)) {
                        if (!ln.trimmed().isEmpty()) st.items << ln.trimmed();
                        if (st.items.size() >= qMax(1, node.maxIterations)) break;
                    }
                }
                if (st.items.isEmpty()) st.items << "子任务 1";
            } else {
                const int cnt = qBound(1, node.loopCount, 20);
                for (int i = 1; i <= cnt; ++i) st.items << QString("第 %1 项子任务").arg(i);
            }
            loopStates_[node.id] = std::move(st);
        } else {
            loopStates_[node.id].results << lastDeliverable_;
        }

        auto& lst = loopStates_[node.id];
        lst.index += 1;
        const int total = lst.items.size();
        if (lst.index <= total) {
            const QString curItem = lst.items.at(lst.index - 1);
            loopCtx_ = QJsonObject{{"active", true}, {"index", lst.index}, {"total", total}, {"item", curItem}};
            const QString rawOut = QString("🔁 进入循环第 %1/%2 项：%3").arg(lst.index).arg(total).arg(curItem);
            const QJsonObject nextP{{"text", curItem}, {"deliverable", curItem}, {"json", loopCtx_}};
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, loopCtx_, "body", nextP, 0, 0, 20);
        } else {
            const QString joined = lst.results.join("\n\n---\n\n");
            if (!joined.isEmpty()) lastDeliverable_ = joined;
            loopCtx_ = QJsonObject{{"active", false}, {"index", total}, {"total", total}, {"item", ""}};
            QJsonArray resArr;
            for (const auto& s : lst.results) resArr.append(s);
            loopStates_.remove(node.id);
            const QJsonObject parsed{{"total", total}, {"results", resArr}, {"deliverable", lastDeliverable_}};
            const QJsonObject nextP{{"text", lastDeliverable_}, {"deliverable", lastDeliverable_}, {"json", parsed}};
            const QString rawOut = QString("✅ 循环全部完成（共 %1 项），已自动汇总拼合。").arg(total);
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, parsed, "done", nextP, 0, 0, 20);
        }
        return;
    }

    // ==================== 8. TOOL / 0-TOKEN DETERMINISTIC CHECK ====================
    if (node.type == NodeType::Tool) {
        const QString targetTxt = fwRes.filteredPayload.value("deliverable").toString(lastDeliverable_);
        if (node.toolMode == "http_request") {
            const QString url = renderTemplate(node.httpUrl, ctx);
            const QString body = renderTemplate(node.httpBody, ctx);
            if (mode_ == "dry_run" || url.trimmed().isEmpty()) {
                const QJsonObject mock{{"dry_run_mock", true}, {"method", node.httpMethod}, {"url", url}, {"status", 200}};
                const QString rawOut = QString::fromUtf8(QJsonDocument(mock).toJson(QJsonDocument::Indented));
                finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, mock, "pass", QJsonObject{{"text", rawOut}, {"deliverable", rawOut}, {"json", mock}}, 0, 0, 120);
            } else if (mode_ == "sandbox" && !url.contains("127.0.0.1") && !url.contains("localhost")) {
                const QJsonObject blocked{{"ok", false}, {"sandbox_blocked", true}, {"url", url}, {"error", "当前处于「沙盒环境」，已隔离外网 HTTP 请求；如需直接访问外网请切换为「本机环境」。"}};
                const QString rawOut = QString::fromUtf8(QJsonDocument(blocked).toJson(QJsonDocument::Indented));
                finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, blocked, "fail", QJsonObject{{"text", rawOut}, {"deliverable", rawOut}, {"json", blocked}}, 0, 0, 15);
            } else {
                llmClient_->sendHttpRequest(node.httpMethod, url, body, 30000, [self, tok, node, iteration, rawInput, fwRes](HttpResponse hr) {
                    if (!self || !self->running_ || self->runToken_ != tok) return;
                    const QJsonObject parsed{{"ok", hr.ok}, {"status_code", hr.statusCode}, {"error", hr.error}, {"body", hr.body}};
                    const QString route = hr.ok ? "pass" : "fail";
                    self->finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, hr.body, parsed, route, QJsonObject{{"text", hr.body}, {"deliverable", hr.body}, {"json", parsed}}, 0, 0, hr.durationMs);
                });
            }
            return;
        }
        if (node.toolMode == "text_transform") {
            const QString resTxt = renderTemplate(node.transformTemplate, ctx);
            lastDeliverable_ = resTxt;
            const QJsonObject nextP{{"text", resTxt}, {"deliverable", resTxt}, {"json", QJsonObject{{"text", resTxt}}}};
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, resTxt, nextP, "pass", nextP, 0, 0, 10);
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
        finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, rawOut, parsed, route, QJsonObject{{"text", targetTxt}, {"deliverable", targetTxt}, {"json", parsed}}, 0, 0, 10);
        return;
    }

    // ==================== 9. HUMAN GATE (LIVE PAUSE & RESUME) ====================
    if (node.type == NodeType::HumanGate) {
        if (mode_ == "dry_run" && node.sandboxAutoApprove) {
            finishCurrentStep(node, iteration, rawInput, fwRes.filteredPayload, fwRes.auditLog, {}, "👤 拓扑空跑自动放行人工审批点", QJsonObject{{"approved", true}}, "approve", fwRes.filteredPayload, 0, 0, 150);
            return;
        }
        waitingHuman_ = true;
        pendingHumanNode_ = node;
        pendingHumanIteration_ = iteration;
        pendingHumanRawIn_ = rawInput;
        pendingHumanFilteredIn_ = fwRes.filteredPayload;
        pendingHumanFwLog_ = fwRes.auditLog;
        pendingHumanTimer_.restart();

        storage_->updateRunStatus(runId_, "waiting_human");
        emit nodeLogAppended(node.id, node.label,
                             QString("⏸ 等待人工确认：%1").arg(node.gatePrompt.isEmpty() ? QString("请在对话区审批放行或打回") : node.gatePrompt),
                             false);
        HumanWaitPayload wp;
        wp.nodeId = node.id;
        wp.nodeLabel = node.label;
        wp.prompt = node.gatePrompt;
        wp.preview = lastDeliverable_.isEmpty() ? fwRes.filteredPayload.value("text").toString() : lastDeliverable_;
        wp.lastVerdict = lastVerdict_;
        emit humanWaitRequested(wp);
        return;
    }
}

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
    int durationMs
) {
    if (!running_) return;

    nodesOutputs_[node.id] = QJsonObject{
        {"label", node.label},
        {"iteration", iteration},
        {"raw_output", rawOutput},
        {"deliverable", nextPayload.value("deliverable").toString(rawOutput)},
        {"parsed", parsedOutput}
    };

    StepRecord rec;
    rec.stepIndex = stepIndex_;
    rec.nodeId = node.id;
    rec.nodeType = node.type;
    rec.nodeLabel = node.label;
    rec.iteration = iteration;
    rec.status = "completed";
    rec.incomingWireId = incomingWireId_;
    rec.firewallLog = fwLog;
    rec.rawInput = rawInput;
    rec.filteredInput = filteredInput;
    rec.promptRendered = promptRendered;
    rec.rawOutput = rawOutput;
    rec.parsedOutput = parsedOutput;
    rec.routedPort = routedPort;
    rec.tokensIn = tokensIn;
    rec.tokensOut = tokensOut;
    rec.durationMs = durationMs;
    rec.createdAt = utcNowIso();

    storage_->appendStep(runId_, rec);
    {
        QString preview = rawOutput.trimmed();
        preview.replace('\r', ' ');
        preview.replace('\n', ' ');
        if (preview.size() > 180) preview = preview.left(179) + "…";
        emit nodeLogAppended(node.id, node.label,
                             QString("✓ 第 %1 轮完成（%2ms%3）%4")
                                 .arg(iteration)
                                 .arg(durationMs)
                                 .arg(routedPort.isEmpty() ? QString() : QString(" · 路由 → %1").arg(routedPort))
                                 .arg(preview.isEmpty() ? QString() : QString("\n%1").arg(preview)),
                             false);
    }
    emit stepCompleted(rec);

    if (node.type == NodeType::Output) {
        finishRun("completed", parsedOutput);
        return;
    }

    const auto outs = outgoingWires(node.id, routedPort);
    if (outs.empty()) {
        finishRun("completed", QJsonObject{{"final_deliverable", lastDeliverable_}, {"last_node", node.label}, {"last_verdict", lastVerdict_}});
        return;
    }

    const WireSpec* nextWire = outs.front();
    incomingWireId_ = nextWire->id;
    currentNodeId_ = nextWire->targetNodeId;
    currentPayload_ = nextPayload;

    const uint64_t tok = runToken_;
    QPointer<ExecutionEngine> self(this);
    QTimer::singleShot(40, this, [self, tok]() {
        if (self && self->running_ && self->runToken_ == tok) self->stepNext();
    });
}

void ExecutionEngine::finishRun(const QString& status, const QJsonObject& finalOutput, const QString& error) {
    running_ = false;
    waitingHuman_ = false;
    storage_->updateRunStatus(runId_, status, finalOutput, error);
    emit runFinished(runId_, status, error, finalOutput);
}

} // namespace af
