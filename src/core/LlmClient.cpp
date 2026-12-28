#include "core/LlmClient.h"

#include <QElapsedTimer>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QMap>
#include <QNetworkReply>
#include <QNetworkRequest>
#include <QPointer>
#include <QRegularExpression>
#include <QTimer>
#include <QUrl>
#include <QUrlQuery>

namespace af {

namespace {

bool splitDataUrl(const QString& dataUrl, QString& mimeOut, QString& base64Out) {
    if (!dataUrl.startsWith("data:")) return false;
    const int comma = dataUrl.indexOf(',');
    if (comma <= 5) return false;
    const QString header = dataUrl.mid(5, comma - 5);
    const int semi = header.indexOf(';');
    mimeOut = (semi > 0) ? header.left(semi) : header;
    if (mimeOut.isEmpty()) mimeOut = "image/png";
    base64Out = dataUrl.mid(comma + 1);
    return !base64Out.isEmpty();
}

QJsonObject parseArgsObject(const QString& raw) {
    const QJsonDocument doc = QJsonDocument::fromJson(raw.trimmed().toUtf8());
    if (doc.isObject()) return doc.object();
    return QJsonObject{};
}

// Graceful fallback for local/open-weights models (Qwen/Hermes/Ollama) that occasionally emit
// <tool_call>{"name":"...","arguments":{...}}</tool_call> in plain text when native tool parsing is absent.
void extractFallbackXmlToolCalls(QString& text, std::vector<ToolCallRequest>& outCalls) {
    if (!outCalls.empty() || !text.contains("<tool_call>")) return;
    static const QRegularExpression re("<tool_call>\\s*(\\{[\\s\\S]*?\\})\\s*</tool_call>");
    QRegularExpressionMatchIterator it = re.globalMatch(text);
    int idx = 0;
    while (it.hasNext()) {
        const QRegularExpressionMatch m = it.next();
        const QJsonDocument d = QJsonDocument::fromJson(m.captured(1).toUtf8());
        if (!d.isObject()) continue;
        const QJsonObject obj = d.object();
        const QString name = obj.value("name").toString().trimmed();
        if (name.isEmpty()) continue;
        ToolCallRequest tc;
        tc.id = QString("call_xml_%1").arg(++idx);
        tc.name = name;
        const QJsonValue av = obj.value("arguments");
        if (av.isObject()) {
            tc.args = av.toObject();
            tc.rawArguments = QString::fromUtf8(QJsonDocument(tc.args).toJson(QJsonDocument::Compact));
        } else if (av.isString()) {
            tc.rawArguments = av.toString();
            tc.args = parseArgsObject(tc.rawArguments);
        }
        outCalls.push_back(std::move(tc));
    }
    if (!outCalls.empty()) {
        text.remove(re);
        text = text.trimmed();
    }
}

} // namespace

LlmClient::LlmClient(QObject* parent)
    : QObject(parent), nam_(new QNetworkAccessManager(this)) {}

QJsonObject LlmClient::buildOpenAiTurnBody(const std::vector<AgentChatMessage>& messages,
                                           const std::vector<ToolSpecDef>& tools,
                                           const QString& model, double temperature, int maxTokens) {
    QJsonArray msgs;
    for (const auto& m : messages) {
        if (m.role == "system") {
            msgs.append(QJsonObject{{"role", "system"}, {"content", m.content}});
        } else if (m.role == "user") {
            if (m.imageDataUrls.isEmpty()) {
                msgs.append(QJsonObject{{"role", "user"}, {"content", m.content}});
            } else {
                QJsonArray parts;
                if (!m.content.isEmpty()) {
                    parts.append(QJsonObject{{"type", "text"}, {"text", m.content}});
                }
                for (const QString& url : m.imageDataUrls) {
                    parts.append(QJsonObject{
                        {"type", "image_url"},
                        {"image_url", QJsonObject{{"url", url}}}
                    });
                }
                msgs.append(QJsonObject{{"role", "user"}, {"content", parts}});
            }
        } else if (m.role == "assistant") {
            QJsonObject obj{{"role", "assistant"}};
            if (!m.content.isEmpty() || m.toolCalls.empty()) {
                obj["content"] = m.content;
            } else {
                obj["content"] = QJsonValue::Null;
            }
            if (!m.toolCalls.empty()) {
                QJsonArray tcs;
                for (const auto& tc : m.toolCalls) {
                    const QString rawArgs = tc.rawArguments.isEmpty()
                                                ? QString::fromUtf8(QJsonDocument(tc.args).toJson(QJsonDocument::Compact))
                                                : tc.rawArguments;
                    tcs.append(QJsonObject{
                        {"id", tc.id},
                        {"type", "function"},
                        {"function", QJsonObject{{"name", tc.name}, {"arguments", rawArgs}}}
                    });
                }
                obj["tool_calls"] = tcs;
            }
            msgs.append(obj);
        } else if (m.role == "tool") {
            msgs.append(QJsonObject{
                {"role", "tool"},
                {"tool_call_id", m.toolCallId},
                {"content", m.content}
            });
            // OpenAI Chat Completions doesn't allow image_url inside role=tool on all gateways;
            // if a tool returned an image (view_image), follow with a compact user multimodal turn.
            if (!m.imageDataUrls.isEmpty()) {
                QJsonArray parts;
                parts.append(QJsonObject{{"type", "text"}, {"text", QString("Image loaded by tool %1:").arg(m.toolName)}});
                for (const QString& url : m.imageDataUrls) {
                    parts.append(QJsonObject{
                        {"type", "image_url"},
                        {"image_url", QJsonObject{{"url", url}}}
                    });
                }
                msgs.append(QJsonObject{{"role", "user"}, {"content", parts}});
            }
        }
    }

    QJsonObject root{
        {"model", model},
        {"messages", msgs},
        {"temperature", temperature},
        {"max_tokens", maxTokens}
    };

    if (!tools.empty()) {
        QJsonArray tArr;
        for (const auto& t : tools) {
            tArr.append(QJsonObject{
                {"type", "function"},
                {"function", QJsonObject{
                    {"name", t.name},
                    {"description", t.description},
                    {"parameters", t.parametersSchema}
                }}
            });
        }
        root["tools"] = tArr;
        root["tool_choice"] = "auto";
    }
    return root;
}

QJsonObject LlmClient::buildAnthropicTurnBody(const std::vector<AgentChatMessage>& messages,
                                              const std::vector<ToolSpecDef>& tools,
                                              const QString& model, double temperature, int maxTokens) {
    QStringList sysParts;
    QJsonArray outMsgs;

    auto appendToUserTurn = [&outMsgs](const QJsonObject& block) {
        if (!outMsgs.isEmpty() && outMsgs.last().toObject().value("role").toString() == "user") {
            QJsonObject last = outMsgs.last().toObject();
            QJsonArray content = last.value("content").toArray();
            content.append(block);
            last["content"] = content;
            outMsgs[outMsgs.size() - 1] = last;
        } else {
            outMsgs.append(QJsonObject{{"role", "user"}, {"content", QJsonArray{block}}});
        }
    };

    for (const auto& m : messages) {
        if (m.role == "system") {
            if (!m.content.trimmed().isEmpty()) sysParts << m.content;
        } else if (m.role == "user") {
            if (!m.content.isEmpty()) {
                appendToUserTurn(QJsonObject{{"type", "text"}, {"text", m.content}});
            }
            for (const QString& url : m.imageDataUrls) {
                QString mime, b64;
                if (splitDataUrl(url, mime, b64)) {
                    appendToUserTurn(QJsonObject{
                        {"type", "image"},
                        {"source", QJsonObject{{"type", "base64"}, {"media_type", mime}, {"data", b64}}}
                    });
                }
            }
        } else if (m.role == "assistant") {
            QJsonArray blocks;
            if (!m.content.isEmpty()) {
                blocks.append(QJsonObject{{"type", "text"}, {"text", m.content}});
            }
            for (const auto& tc : m.toolCalls) {
                blocks.append(QJsonObject{
                    {"type", "tool_use"},
                    {"id", tc.id},
                    {"name", tc.name},
                    {"input", tc.args}
                });
            }
            if (!blocks.isEmpty()) {
                outMsgs.append(QJsonObject{{"role", "assistant"}, {"content", blocks}});
            }
        } else if (m.role == "tool") {
            if (m.imageDataUrls.isEmpty()) {
                appendToUserTurn(QJsonObject{
                    {"type", "tool_result"},
                    {"tool_use_id", m.toolCallId},
                    {"content", m.content}
                });
            } else {
                QJsonArray inner;
                inner.append(QJsonObject{{"type", "text"}, {"text", m.content}});
                for (const QString& url : m.imageDataUrls) {
                    QString mime, b64;
                    if (splitDataUrl(url, mime, b64)) {
                        inner.append(QJsonObject{
                            {"type", "image"},
                            {"source", QJsonObject{{"type", "base64"}, {"media_type", mime}, {"data", b64}}}
                        });
                    }
                }
                appendToUserTurn(QJsonObject{
                    {"type", "tool_result"},
                    {"tool_use_id", m.toolCallId},
                    {"content", inner}
                });
            }
        }
    }

    QJsonObject root{
        {"model", model},
        {"max_tokens", maxTokens},
        {"temperature", temperature},
        {"messages", outMsgs}
    };
    if (!sysParts.isEmpty()) root["system"] = sysParts.join("\n\n");

    if (!tools.empty()) {
        QJsonArray tArr;
        for (const auto& t : tools) {
            tArr.append(QJsonObject{
                {"name", t.name},
                {"description", t.description},
                {"input_schema", t.parametersSchema}
            });
        }
        root["tools"] = tArr;
    }
    return root;
}

QJsonObject LlmClient::buildGeminiTurnBody(const std::vector<AgentChatMessage>& messages,
                                           const std::vector<ToolSpecDef>& tools,
                                           double temperature, int maxTokens) {
    QStringList sysParts;
    QJsonArray contents;

    auto appendToRole = [&contents](const QString& gRole, const QJsonObject& part) {
        if (!contents.isEmpty() && contents.last().toObject().value("role").toString() == gRole) {
            QJsonObject last = contents.last().toObject();
            QJsonArray parts = last.value("parts").toArray();
            parts.append(part);
            last["parts"] = parts;
            contents[contents.size() - 1] = last;
        } else {
            contents.append(QJsonObject{{"role", gRole}, {"parts", QJsonArray{part}}});
        }
    };

    for (const auto& m : messages) {
        if (m.role == "system") {
            if (!m.content.trimmed().isEmpty()) sysParts << m.content;
        } else if (m.role == "user") {
            if (!m.content.isEmpty()) appendToRole("user", QJsonObject{{"text", m.content}});
            for (const QString& url : m.imageDataUrls) {
                QString mime, b64;
                if (splitDataUrl(url, mime, b64)) {
                    appendToRole("user", QJsonObject{
                        {"inlineData", QJsonObject{{"mimeType", mime}, {"data", b64}}}
                    });
                }
            }
        } else if (m.role == "assistant") {
            if (!m.content.isEmpty()) appendToRole("model", QJsonObject{{"text", m.content}});
            for (const auto& tc : m.toolCalls) {
                appendToRole("model", QJsonObject{
                    {"functionCall", QJsonObject{{"name", tc.name}, {"args", tc.args}}}
                });
            }
        } else if (m.role == "tool") {
            appendToRole("user", QJsonObject{
                {"functionResponse", QJsonObject{
                    {"name", m.toolName},
                    {"response", QJsonObject{{"output", m.content}}}
                }}
            });
            for (const QString& url : m.imageDataUrls) {
                QString mime, b64;
                if (splitDataUrl(url, mime, b64)) {
                    appendToRole("user", QJsonObject{
                        {"inlineData", QJsonObject{{"mimeType", mime}, {"data", b64}}}
                    });
                }
            }
        }
    }

    QJsonObject root{
        {"contents", contents},
        {"generationConfig", QJsonObject{{"temperature", temperature}, {"maxOutputTokens", maxTokens}}}
    };
    if (!sysParts.isEmpty()) {
        root["systemInstruction"] = QJsonObject{{"parts", QJsonArray{QJsonObject{{"text", sysParts.join("\n\n")}}}}};
    }
    if (!tools.empty()) {
        QJsonArray decls;
        for (const auto& t : tools) {
            decls.append(QJsonObject{
                {"name", t.name},
                {"description", t.description},
                {"parameters", t.parametersSchema}
            });
        }
        root["tools"] = QJsonArray{QJsonObject{{"functionDeclarations", decls}}};
    }
    return root;
}

AgentTurnResponse LlmClient::parseTurnResponse(const QString& providerType, const QByteArray& raw, const QString& model) {
    AgentTurnResponse res;
    res.modelUsed = model;
    const QString ptype = providerType.trimmed().toLower();
    const QJsonObject data = QJsonDocument::fromJson(raw).object();

    if (ptype == "gemini") {
        const QJsonArray cands = data.value("candidates").toArray();
        if (!cands.isEmpty()) {
            const QJsonObject c0 = cands.at(0).toObject();
            res.finishReason = c0.value("finishReason").toString();
            const QJsonArray parts = c0.value("content").toObject().value("parts").toArray();
            int idx = 0;
            for (const auto& pv : parts) {
                const QJsonObject p = pv.toObject();
                if (p.contains("text")) res.assistantText += p.value("text").toString();
                if (p.contains("functionCall")) {
                    const QJsonObject fc = p.value("functionCall").toObject();
                    ToolCallRequest tc;
                    tc.id = QString("call_gem_%1").arg(++idx);
                    tc.name = fc.value("name").toString();
                    tc.args = fc.value("args").toObject();
                    tc.rawArguments = QString::fromUtf8(QJsonDocument(tc.args).toJson(QJsonDocument::Compact));
                    res.toolCalls.push_back(std::move(tc));
                }
            }
        }
        const QJsonObject um = data.value("usageMetadata").toObject();
        res.tokensIn = um.value("promptTokenCount").toInt();
        res.tokensOut = um.value("candidatesTokenCount").toInt();
        res.ok = true;
    } else if (ptype == "anthropic") {
        res.finishReason = data.value("stop_reason").toString();
        const QJsonArray blocks = data.value("content").toArray();
        for (const auto& bv : blocks) {
            const QJsonObject b = bv.toObject();
            const QString bt = b.value("type").toString();
            if (bt == "text") {
                res.assistantText += b.value("text").toString();
            } else if (bt == "tool_use") {
                ToolCallRequest tc;
                tc.id = b.value("id").toString();
                if (tc.id.isEmpty()) tc.id = generateId("toolu");
                tc.name = b.value("name").toString();
                tc.args = b.value("input").toObject();
                tc.rawArguments = QString::fromUtf8(QJsonDocument(tc.args).toJson(QJsonDocument::Compact));
                res.toolCalls.push_back(std::move(tc));
            }
        }
        const QJsonObject um = data.value("usage").toObject();
        res.tokensIn = um.value("input_tokens").toInt();
        res.tokensOut = um.value("output_tokens").toInt();
        res.ok = true;
    } else {
        const QJsonArray choices = data.value("choices").toArray();
        if (!choices.isEmpty()) {
            const QJsonObject ch0 = choices.at(0).toObject();
            res.finishReason = ch0.value("finish_reason").toString();
            const QJsonObject msg = ch0.value("message").toObject();
            if (msg.value("content").isString()) {
                res.assistantText = msg.value("content").toString();
            }
            const QJsonArray tcs = msg.value("tool_calls").toArray();
            int idx = 0;
            for (const auto& tcv : tcs) {
                const QJsonObject o = tcv.toObject();
                const QJsonObject fn = o.value("function").toObject();
                ToolCallRequest tc;
                tc.id = o.value("id").toString();
                if (tc.id.isEmpty()) tc.id = QString("call_%1").arg(++idx);
                tc.name = fn.value("name").toString();
                if (fn.value("arguments").isString()) {
                    tc.rawArguments = fn.value("arguments").toString();
                    tc.args = parseArgsObject(tc.rawArguments);
                } else if (fn.value("arguments").isObject()) {
                    tc.args = fn.value("arguments").toObject();
                    tc.rawArguments = QString::fromUtf8(QJsonDocument(tc.args).toJson(QJsonDocument::Compact));
                }
                if (!tc.name.isEmpty()) res.toolCalls.push_back(std::move(tc));
            }
            if (res.assistantText.trimmed().isEmpty() && res.toolCalls.empty() && msg.value("reasoning_content").isString()) {
                res.assistantText = msg.value("reasoning_content").toString().trimmed();
            }
        }
        extractFallbackXmlToolCalls(res.assistantText, res.toolCalls);
        const QJsonObject um = data.value("usage").toObject();
        res.tokensIn = um.value("prompt_tokens").toInt();
        res.tokensOut = um.value("completion_tokens").toInt();
        res.ok = true;
    }

    return res;
}

void LlmClient::abortByTag(quint64 cancelTag) {
    if (cancelTag == 0) return;
    const auto list = taggedReplies_.values(cancelTag);
    taggedReplies_.remove(cancelTag);
    for (const QPointer<QNetworkReply>& r : list) {
        if (r && r->isRunning()) {
            r->setProperty("af_cancelled", true);
            r->abort();
        }
    }
}

void LlmClient::sendAgentTurn(
    const ProviderConfig& provider,
    const std::vector<AgentChatMessage>& messages,
    const std::vector<ToolSpecDef>& tools,
    const QString& modelOverride,
    double temperature,
    int maxTokens,
    int timeoutMs,
    std::function<void(AgentTurnResponse)> callback,
    std::function<void(const LlmStreamDelta&)> onProgress,
    quint64 cancelTag
) {
    const QString ptype = provider.providerType.trimmed().toLower();
    QString baseUrl = provider.baseUrl.trimmed();
    while (baseUrl.endsWith('/')) baseUrl.chop(1);
    const QString model = modelOverride.trimmed().isEmpty() ? provider.defaultModel.trimmed() : modelOverride.trimmed();

    if (baseUrl.isEmpty() || model.isEmpty()) {
        AgentTurnResponse r;
        r.ok = false;
        r.error = "模型 Provider 缺少 Base URL 或 Model 名称";
        if (callback) callback(std::move(r));
        return;
    }

    QNetworkRequest req;
    req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    QByteArray bodyBytes;
    const bool useOpenAiSse = (ptype != "gemini" && ptype != "anthropic" && static_cast<bool>(onProgress));

    if (ptype == "gemini") {
        QString urlStr = baseUrl.contains("/models/") ? baseUrl : QString("%1/models/%2:generateContent").arg(baseUrl, model);
        QUrl url(urlStr);
        if (!provider.apiKey.isEmpty()) {
            QUrlQuery q(url);
            q.addQueryItem("key", provider.apiKey);
            url.setQuery(q);
        }
        req.setUrl(url);
        bodyBytes = QJsonDocument(buildGeminiTurnBody(messages, tools, temperature, maxTokens)).toJson(QJsonDocument::Compact);
    } else if (ptype == "anthropic") {
        const QString urlStr = baseUrl.endsWith("/messages") ? baseUrl : baseUrl + "/messages";
        req.setUrl(QUrl(urlStr));
        req.setRawHeader("x-api-key", provider.apiKey.toUtf8());
        req.setRawHeader("anthropic-version", "2023-06-01");
        bodyBytes = QJsonDocument(buildAnthropicTurnBody(messages, tools, model, temperature, maxTokens)).toJson(QJsonDocument::Compact);
    } else {
        const QString urlStr = baseUrl.endsWith("/chat/completions") ? baseUrl : baseUrl + "/chat/completions";
        req.setUrl(QUrl(urlStr));
        if (!provider.apiKey.isEmpty()) {
            req.setRawHeader("Authorization", ("Bearer " + provider.apiKey).toUtf8());
        }
        QJsonObject bodyObj = buildOpenAiTurnBody(messages, tools, model, temperature, maxTokens);
        if (useOpenAiSse) {
            bodyObj["stream"] = true;
            bodyObj["stream_options"] = QJsonObject{{"include_usage", true}};
            req.setRawHeader("Accept", "text/event-stream");
        }
        bodyBytes = QJsonDocument(bodyObj).toJson(QJsonDocument::Compact);
    }

    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();

    struct SseState {
        QByteArray rawFallback;
        QByteArray lineBuf;
        bool sawSseData = false;
        QString content;
        QString reasoning;
        QString finishReason;
        int tokensIn = 0;
        int tokensOut = 0;
        int chunkCount = 0;
        qint64 lastEmitMs = 0;
        struct PartialTool {
            QString id;
            QString name;
            QString args;
        };
        QMap<int, PartialTool> toolMap;
    };
    auto sse = std::make_shared<SseState>();

    QNetworkReply* reply = nam_->post(req, bodyBytes);
    if (cancelTag != 0) {
        taggedReplies_.insert(cancelTag, QPointer<QNetworkReply>(reply));
        connect(reply, &QObject::destroyed, this, [this, cancelTag, reply]() {
            taggedReplies_.remove(cancelTag, QPointer<QNetworkReply>(reply));
        });
    }
    auto* timeoutTimer = new QTimer(reply); // strictly owned by reply
    timeoutTimer->setSingleShot(true);
    QPointer<QNetworkReply> safeReply(reply);
    const int idleLimitMs = qMax(15000, timeoutMs);

    connect(timeoutTimer, &QTimer::timeout, reply, [safeReply]() {
        if (safeReply && safeReply->isRunning()) {
            safeReply->setProperty("af_timed_out", true);
            safeReply->abort();
        }
    });
    timeoutTimer->start(idleLimitMs);

    auto processSseLine = [sse](const QByteArray& rawLine) {
        const QByteArray line = rawLine.trimmed();
        if (!line.startsWith("data:")) return;
        const QByteArray payload = line.mid(5).trimmed();
        if (payload.isEmpty() || payload == "[DONE]") {
            sse->sawSseData = true;
            return;
        }
        const QJsonDocument doc = QJsonDocument::fromJson(payload);
        if (!doc.isObject()) return;
        sse->sawSseData = true;
        ++sse->chunkCount;

        const QJsonObject root = doc.object();
        const QJsonObject um = root.value("usage").toObject();
        if (!um.isEmpty()) {
            sse->tokensIn = um.value("prompt_tokens").toInt(sse->tokensIn);
            sse->tokensOut = um.value("completion_tokens").toInt(sse->tokensOut);
        }
        const QJsonArray choices = root.value("choices").toArray();
        if (choices.isEmpty()) return;
        const QJsonObject ch0 = choices.at(0).toObject();
        const QString fr = ch0.value("finish_reason").toString();
        if (!fr.isEmpty()) sse->finishReason = fr;

        const QJsonObject delta = ch0.value("delta").toObject();
        if (delta.value("content").isString()) {
            sse->content += delta.value("content").toString();
        }
        if (delta.value("reasoning_content").isString()) {
            sse->reasoning += delta.value("reasoning_content").toString();
        }
        const QJsonArray tcs = delta.value("tool_calls").toArray();
        for (const auto& tcv : tcs) {
            const QJsonObject o = tcv.toObject();
            const int idx = o.value("index").toInt(0);
            auto& slot = sse->toolMap[idx];
            if (o.value("id").isString() && !o.value("id").toString().isEmpty()) {
                slot.id = o.value("id").toString();
            }
            const QJsonObject fn = o.value("function").toObject();
            if (fn.value("name").isString() && !fn.value("name").toString().isEmpty()) {
                slot.name += fn.value("name").toString();
            }
            if (fn.value("arguments").isString()) {
                slot.args += fn.value("arguments").toString();
            }
        }
    };

    if (useOpenAiSse) {
        connect(reply, &QNetworkReply::readyRead, this, [safeReply, timeoutTimer, idleLimitMs, sse, elapsed, processSseLine, progressCb = onProgress]() {
            if (!safeReply) return;
            const QByteArray chunk = safeReply->readAll();
            if (chunk.isEmpty()) return;

            // Reset idle timeout on EVERY incoming token chunk — never abort active streaming!
            timeoutTimer->start(idleLimitMs);

            if (!sse->sawSseData && sse->rawFallback.size() < 262144) {
                sse->rawFallback.append(chunk);
            }
            sse->lineBuf.append(chunk);
            int nl = -1;
            while ((nl = sse->lineBuf.indexOf('\n')) >= 0) {
                const QByteArray line = sse->lineBuf.left(nl);
                sse->lineBuf.remove(0, nl + 1);
                processSseLine(line);
            }

            if (progressCb && sse->sawSseData) {
                const qint64 nowMs = elapsed->elapsed();
                if (nowMs - sse->lastEmitMs >= 80) {
                    sse->lastEmitMs = nowMs;
                    const QString sec = QString::number(nowMs / 1000.0, 'f', 0);
                    LlmStreamDelta d;
                    if (!sse->toolMap.isEmpty()) {
                        const auto& lastTool = sse->toolMap.last();
                        const QString tName = lastTool.name.isEmpty() ? QString("工具") : lastTool.name;
                        QString targetHint;
                        static const QRegularExpression pathRe("\"path\"\\s*:\\s*\"([^\"]{1,90})\"");
                        static const QRegularExpression cmdRe("\"command\"\\s*:\\s*\"([^\"]{1,70})\"");
                        const auto pm = pathRe.match(lastTool.args);
                        if (pm.hasMatch()) {
                            targetHint = " · " + pm.captured(1);
                        } else {
                            const auto cm = cmdRe.match(lastTool.args);
                            if (cm.hasMatch()) targetHint = " · " + cm.captured(1);
                        }
                        d.phase = "tool";
                        d.statusLine = QString("正在生成 %1%2（%3 字符 · %4s）")
                                           .arg(tName, targetHint)
                                           .arg(lastTool.args.size())
                                           .arg(sec);
                        QString tail = lastTool.args.right(1000);
                        tail.replace("\\n", "\n");
                        tail.replace("\\t", "  ");
                        tail.replace("\\\"", "\"");
                        d.previewText = tail;
                    } else if (!sse->content.isEmpty()) {
                        d.phase = "content";
                        d.statusLine = QString("正在流式输出回复（%1 字符 · %2s）").arg(sse->content.size()).arg(sec);
                        d.previewText = sse->content;
                    } else {
                        d.phase = "thinking";
                        d.statusLine = QString("正在思考（%1 字符 · %2s）").arg(sse->reasoning.size()).arg(sec);
                        d.previewText = sse->reasoning.right(1000);
                    }
                    progressCb(d);
                }
            }
        });
    }

    connect(reply, &QNetworkReply::finished, this, [safeReply, timeoutTimer, elapsed, ptype, model, useOpenAiSse, sse, processSseLine, cb = std::move(callback)]() mutable {
        if (!safeReply) return;
        timeoutTimer->stop();

        AgentTurnResponse res;
        res.durationMs = static_cast<int>(elapsed->elapsed());
        res.modelUsed = model;

        const QByteArray tail = safeReply->readAll();
        const int httpStatus = safeReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();

        if (useOpenAiSse && !tail.isEmpty()) {
            if (!sse->sawSseData && sse->rawFallback.size() < 262144) sse->rawFallback.append(tail);
            sse->lineBuf.append(tail);
        }
        if (useOpenAiSse && !sse->lineBuf.isEmpty()) {
            for (const QByteArray& ln : sse->lineBuf.split('\n')) processSseLine(ln);
        }

        if (safeReply->property("af_timed_out").toBool()) {
            res.ok = false;
            res.error = useOpenAiSse ? "模型接口空闲超时（长时间无新 token 返回）" : "模型接口请求超时";
        } else if (safeReply->error() != QNetworkReply::NoError || httpStatus >= 400) {
            const QByteArray errBody = useOpenAiSse ? (sse->rawFallback.isEmpty() ? tail : sse->rawFallback) : tail;
            res.ok = false;
            res.error = QString("接口请求失败 (HTTP %1): %2")
                            .arg(httpStatus)
                            .arg(errBody.isEmpty() ? safeReply->errorString() : QString::fromUtf8(errBody.left(420)));
        } else if (useOpenAiSse && sse->sawSseData) {
            res.ok = true;
            res.assistantText = sse->content;
            res.finishReason = sse->finishReason;
            res.tokensIn = sse->tokensIn;
            res.tokensOut = sse->tokensOut;
            int idx = 0;
            for (auto it = sse->toolMap.cbegin(); it != sse->toolMap.cend(); ++it) {
                const auto& pt = it.value();
                if (pt.name.trimmed().isEmpty()) continue;
                ToolCallRequest tc;
                tc.id = pt.id.isEmpty() ? QString("call_%1").arg(++idx) : pt.id;
                tc.name = pt.name.trimmed();
                tc.rawArguments = pt.args;
                tc.args = parseArgsObject(pt.args);
                res.toolCalls.push_back(std::move(tc));
            }
            extractFallbackXmlToolCalls(res.assistantText, res.toolCalls);
            if (res.assistantText.trimmed().isEmpty() && res.toolCalls.empty() && !sse->reasoning.trimmed().isEmpty()) {
                res.assistantText = sse->reasoning.trimmed();
            }
        } else {
            const QByteArray fullRaw = useOpenAiSse ? sse->rawFallback : tail;
            res = parseTurnResponse(ptype, fullRaw, model);
            res.durationMs = static_cast<int>(elapsed->elapsed());
        }

        safeReply->deleteLater();
        if (cb) cb(std::move(res));
    });
}

void LlmClient::sendChat(
    const ProviderConfig& provider,
    const QString& systemPrompt,
    const QString& userPrompt,
    const QString& modelOverride,
    double temperature,
    int maxTokens,
    int timeoutMs,
    std::function<void(LlmResponse)> callback
) {
    std::vector<AgentChatMessage> msgs;
    if (!systemPrompt.isEmpty()) {
        AgentChatMessage sm;
        sm.role = "system";
        sm.content = systemPrompt;
        msgs.push_back(std::move(sm));
    }
    AgentChatMessage um;
    um.role = "user";
    um.content = userPrompt.isEmpty() ? QString("请开始执行任务。") : userPrompt;
    msgs.push_back(std::move(um));

    sendAgentTurn(provider, msgs, {}, modelOverride, temperature, maxTokens, timeoutMs,
                  [cb = std::move(callback)](AgentTurnResponse tr) {
                      LlmResponse r;
                      r.ok = tr.ok;
                      r.text = tr.assistantText;
                      r.finishReason = tr.finishReason;
                      r.error = tr.error;
                      r.tokensIn = tr.tokensIn;
                      r.tokensOut = tr.tokensOut;
                      r.durationMs = tr.durationMs;
                      r.modelUsed = tr.modelUsed;
                      if (cb) cb(std::move(r));
                  });
}

void LlmClient::testProvider(const ProviderConfig& provider, std::function<void(LlmResponse)> callback) {
    sendChat(
        provider,
        "You are a connectivity probe. Reply with one short word: OK.",
        "ping",
        {},
        0.0,
        256,
        25000,
        std::move(callback)
    );
}

void LlmClient::sendHttpRequest(
    const QString& method,
    const QString& url,
    const QString& body,
    int timeoutMs,
    std::function<void(HttpResponse)> callback
) {
    QNetworkRequest req{QUrl(url)};
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "AgentFlowHarness/2.2");
    if (method.trimmed().toUpper() != "GET") {
        req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
    }

    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();

    QNetworkReply* reply = nullptr;
    const QString m = method.trimmed().toUpper();
    if (m == "GET") reply = nam_->get(req);
    else if (m == "PUT") reply = nam_->put(req, body.toUtf8());
    else if (m == "DELETE") reply = nam_->deleteResource(req);
    else reply = nam_->post(req, body.toUtf8());

    auto* timeoutTimer = new QTimer(reply);
    timeoutTimer->setSingleShot(true);
    QPointer<QNetworkReply> safeReply(reply);

    connect(timeoutTimer, &QTimer::timeout, reply, [safeReply]() {
        if (safeReply && safeReply->isRunning()) {
            safeReply->setProperty("af_timed_out", true);
            safeReply->abort();
        }
    });
    timeoutTimer->start(qMax(2000, timeoutMs));

    connect(reply, &QNetworkReply::finished, this, [safeReply, timeoutTimer, elapsed, cb = std::move(callback)]() mutable {
        if (!safeReply) return;
        timeoutTimer->stop();

        HttpResponse res;
        res.durationMs = static_cast<int>(elapsed->elapsed());
        res.statusCode = safeReply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        res.body = QString::fromUtf8(safeReply->readAll().left(262144));
        if (safeReply->property("af_timed_out").toBool()) {
            res.ok = false;
            res.error = "HTTP 请求超时";
        } else if (safeReply->error() != QNetworkReply::NoError) {
            res.ok = false;
            res.error = safeReply->errorString();
        } else {
            res.ok = true;
        }
        safeReply->deleteLater();
        if (cb) cb(std::move(res));
    });
}

} // namespace af
