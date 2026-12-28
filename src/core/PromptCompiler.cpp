#include "core/PromptCompiler.h"

#include <QJsonDocument>
#include <QRegularExpression>

namespace af {

QString compileBlocksToMarkdown(const NodeSpec& node) {
    if (node.promptMode == "raw" && !node.rawPrompt.trimmed().isEmpty()) {
        return node.rawPrompt.trimmed();
    }

    QStringList lines;
    lines << QString("# %1").arg(node.label.isEmpty() ? nodeMeta(node.type).displayName : node.label);
    if (!node.description.trimmed().isEmpty()) {
        lines << "" << node.description.trimmed();
    }

    for (const auto& blk : node.blocks) {
        if (!blk.enabled) continue;
        const QString body = blk.content.trimmed();
        if (body.isEmpty()) continue;
        const QString title = blk.title.trimmed().isEmpty() ? innerBlockMeta(blk.kind).label : blk.title.trimmed();
        lines << "" << QString("## %1").arg(title) << body;
    }

    if (node.zeroHistory) {
        lines << ""
              << "## 零历史信息隔离"
              << "你是零历史独立审校/执行节点：仅依据本次收到的客观输入独立判断，绝不臆测上游内部草稿或未提供的上下文。";
    }

    if (node.outputMode == "delimiter") {
        const QString delim = node.outputDelimiter.trimmed().isEmpty() ? QString("===交付===") : node.outputDelimiter.trimmed();
        lines << ""
              << "## 交付分隔符协议"
              << QString("先在前面写出极简思考单，随后另起一行输出 `%1`，在 `%1` 之后只放可直接交给下游的纯净内容。").arg(delim);
    } else if (node.outputMode == "delimiter_json") {
        const QString delim = node.outputDelimiter.trimmed().isEmpty() ? QString("===交付===") : node.outputDelimiter.trimmed();
        lines << ""
              << "## 分隔符 + 结构化 JSON 交付协议"
              << QString("先在前面写出极简思考单，随后另起一行输出 `%1`，在 `%1` 之后只放严格合法的 JSON 对象（绝不夹带额外解释）。").arg(delim);
        if (!node.jsonFields.empty()) {
            for (const auto& f : node.jsonFields) {
                if (f.name.trimmed().isEmpty()) continue;
                lines << QString("- `%1` (%2)：%3").arg(f.name.trimmed(), f.type, f.desc.trimmed());
            }
        }
    } else if (node.outputMode == "json" && !node.jsonFields.empty()) {
        lines << ""
              << "## 结构化 JSON 输出协议"
              << "请返回严格合法的 JSON 对象，包含以下字段：";
        for (const auto& f : node.jsonFields) {
            if (f.name.trimmed().isEmpty()) continue;
            lines << QString("- `%1` (%2)：%3").arg(f.name.trimmed(), f.type, f.desc.trimmed());
        }
    }

    return lines.join('\n').trimmed();
}

QJsonValue resolveJsonPath(const QJsonObject& ctx, const QString& path) {
    const QString trimmed = path.trimmed();
    if (trimmed.isEmpty()) return QJsonValue();

    QJsonValue cur = ctx;
    const QStringList parts = trimmed.split('.', Qt::SkipEmptyParts);
    for (const QString& part : parts) {
        if (cur.isObject()) {
            const QJsonObject obj = cur.toObject();
            if (!obj.contains(part)) return QJsonValue();
            cur = obj.value(part);
        } else if (cur.isArray()) {
            bool ok = false;
            const int idx = part.toInt(&ok);
            const QJsonArray arr = cur.toArray();
            if (!ok || idx < 0 || idx >= arr.size()) return QJsonValue();
            cur = arr.at(idx);
        } else {
            return QJsonValue();
        }
    }
    return cur;
}

static QString jsonValueToString(const QJsonValue& val) {
    if (val.isUndefined() || val.isNull()) return {};
    if (val.isString()) return val.toString();
    if (val.isBool()) return val.toBool() ? "true" : "false";
    if (val.isDouble()) return QString::number(val.toDouble());
    if (val.isObject()) {
        return QString::fromUtf8(QJsonDocument(val.toObject()).toJson(QJsonDocument::Indented));
    }
    if (val.isArray()) {
        return QString::fromUtf8(QJsonDocument(val.toArray()).toJson(QJsonDocument::Indented));
    }
    return {};
}

QString renderTemplate(const QString& tpl, const QJsonObject& ctx) {
    if (tpl.isEmpty()) return {};
    static const QRegularExpression rx(R"(\{\{\s*([^{}]+?)\s*\}\})");
    QString out;
    int lastPos = 0;
    auto it = rx.globalMatch(tpl);
    while (it.hasNext()) {
        const auto m = it.next();
        out += tpl.mid(lastPos, m.capturedStart() - lastPos);
        const QString expr = m.captured(1).trimmed();
        out += jsonValueToString(resolveJsonPath(ctx, expr));
        lastPos = m.capturedEnd();
    }
    out += tpl.mid(lastPos);
    return out;
}

static bool evalAstValue(const QJsonValue& node,
                         const QJsonObject& ctx,
                         QJsonValue& outVal,
                         bool& omitKey,
                         QString* errorOut) {
    omitKey = false;
    if (node.isObject()) {
        QJsonObject outObj;
        const QJsonObject inObj = node.toObject();
        for (auto it = inObj.begin(); it != inObj.end(); ++it) {
            QJsonValue cv;
            bool skip = false;
            if (!evalAstValue(it.value(), ctx, cv, skip, errorOut)) return false;
            if (!skip) outObj.insert(it.key(), cv);
        }
        outVal = outObj;
        return true;
    }
    if (node.isArray()) {
        QJsonArray outArr;
        for (const auto& iv : node.toArray()) {
            QJsonValue cv;
            bool skip = false;
            if (!evalAstValue(iv, ctx, cv, skip, errorOut)) return false;
            if (!skip) outArr.append(cv);
        }
        outVal = outArr;
        return true;
    }
    if (!node.isString()) {
        outVal = node;
        return true;
    }

    const QString s = node.toString();
    // Whole-value typed macro: "{{opt:int:input.chapter_no}}" or "{{json:vars.lore_verdict.state_delta}}"
    static const QRegularExpression reTyped(R"RX(\A\{\{\s*(opt:)?(str|int|num|bool|json):([^{}]+?)\s*\}\}\z)RX");
    const auto mt = reTyped.match(s.trimmed());
    if (mt.hasMatch()) {
        const bool isOpt = !mt.captured(1).isEmpty();
        const QString typ = mt.captured(2);
        const QString path = mt.captured(3).trimmed();
        const QJsonValue v = resolveJsonPath(ctx, path);
        const bool missing = v.isUndefined() || v.isNull() || (v.isString() && v.toString().trimmed().isEmpty() && typ != "str");
        if (missing) {
            if (isOpt) {
                omitKey = true;
                return true;
            }
            if (typ == "str") {
                outVal = QString();
                return true;
            }
            if (errorOut) *errorOut = QString("参数绑定缺失必填值：%1 (%2)").arg(path, typ);
            return false;
        }
        if (typ == "str") {
            if (isOpt && v.isString() && v.toString().isEmpty()) { omitKey = true; return true; }
            outVal = jsonValueToString(v);
            return true;
        }
        if (typ == "json") {
            // Directly splice already-parsed QJsonValue (NEVER re-parse raw untrusted strings -> zero JSON injection!)
            outVal = v;
            return true;
        }
        if (typ == "int") {
            if (v.isDouble()) {
                outVal = static_cast<qint64>(v.toDouble());
                return true;
            }
            bool ok = false;
            const qint64 iv = v.toString().trimmed().toLongLong(&ok);
            if (!ok) {
                if (errorOut) *errorOut = QString("参数 '%1' 无法转换为整数：%2").arg(path, v.toString().left(40));
                return false;
            }
            outVal = iv;
            return true;
        }
        if (typ == "num") {
            if (v.isDouble()) { outVal = v.toDouble(); return true; }
            bool ok = false;
            const double dv = v.toString().trimmed().toDouble(&ok);
            if (!ok) {
                if (errorOut) *errorOut = QString("参数 '%1' 无法转换为数字：%2").arg(path, v.toString().left(40));
                return false;
            }
            outVal = dv;
            return true;
        }
        if (typ == "bool") {
            if (v.isBool()) { outVal = v.toBool(); return true; }
            const QString low = v.toString().trimmed().toLower();
            if (low == "true" || low == "1" || low == "yes") { outVal = true; return true; }
            if (low == "false" || low == "0" || low == "no") { outVal = false; return true; }
            if (errorOut) *errorOut = QString("参数 '%1' 无法转换为布尔值：%2").arg(path, low.left(32));
            return false;
        }
    }

    // Embedded string interpolation -> always produces a safely JSON-serialized QJsonValue(QString)
    outVal = renderTemplate(s, ctx);
    return true;
}

bool evaluateJsonArgsTemplate(const QString& tplJson,
                              const QJsonObject& ctx,
                              QJsonObject& outArgs,
                              QString* errorOut) {
    outArgs = QJsonObject{};
    const QString trimmed = tplJson.trimmed();
    if (trimmed.isEmpty() || trimmed == "{}") return true;

    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(trimmed.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        if (errorOut) *errorOut = QString("toolArgsTemplate 不是合法 JSON 对象：%1").arg(pe.errorString());
        return false;
    }

    QJsonValue res;
    bool skip = false;
    if (!evalAstValue(doc.object(), ctx, res, skip, errorOut)) return false;
    outArgs = res.toObject();
    return true;
}

QJsonObject filterObjectByWhitelist(const QJsonObject& obj, const QString& whitelistFields) {
    QJsonObject filtered;
    const QStringList allowed = whitelistFields.split(QRegularExpression("[,，\\s]+"), Qt::SkipEmptyParts);
    if (allowed.isEmpty()) return filtered;
    for (const QString& rawKey : allowed) {
        QString k = rawKey.trimmed();
        if (k.startsWith("vars.")) k = k.mid(5);
        else if (k.startsWith("nodes.")) k = k.mid(6);
        if (obj.contains(k)) filtered.insert(k, obj.value(k));
    }
    return filtered;
}

DelimiterSplit splitByDelimiter(const QString& text, const QString& delimiter) {
    DelimiterSplit res;
    if (text.isEmpty() || delimiter.isEmpty()) {
        res.deliverablePart = text.trimmed();
        return res;
    }
    const int idx = text.indexOf(delimiter);
    if (idx >= 0) {
        res.thinkingPart = text.left(idx).trimmed();
        res.deliverablePart = text.mid(idx + delimiter.size()).trimmed();
        res.didSplit = true;
    } else {
        res.deliverablePart = text.trimmed();
    }
    return res;
}

FirewallResult applyWireFirewall(const QJsonObject& payload, const WireFirewall& fw) {
    FirewallResult res;
    res.filteredPayload = payload;

    // 1. Strip internal thinking sheet
    if (fw.stripThinking) {
        const QString delim = fw.delimiter.trimmed().isEmpty() ? QString("===交付===") : fw.delimiter.trimmed();
        const QString text = res.filteredPayload.value("text").toString();
        const auto sp = splitByDelimiter(text, delim);
        if (sp.didSplit) {
            res.filteredPayload["text"] = sp.deliverablePart;
            res.filteredPayload["deliverable"] = sp.deliverablePart;
            res.filteredPayload.remove("thinking_sheet");
            res.auditLog << QString("✂️ 已按 `%1` 剥离内部思考单（拦截 %2 字，仅放行 %3 字纯净交付）")
                                .arg(delim)
                                .arg(sp.thinkingPart.size())
                                .arg(sp.deliverablePart.size());
        } else if (res.filteredPayload.contains("thinking_sheet")) {
            const int removed = res.filteredPayload.value("thinking_sheet").toString().size();
            res.filteredPayload.remove("thinking_sheet");
            res.auditLog << QString("✂️ 已剥离独立思考单字段（拦截 %1 字）").arg(removed);
        }
    }

    // 2. Zero-history isolation
    if (fw.zeroHistory) {
        QStringList dropped;
        for (const char* k : {"history", "thinking_sheet", "raw_drafts", "upstream_trace"}) {
            if (res.filteredPayload.contains(k)) {
                res.filteredPayload.remove(k);
                dropped << QString::fromLatin1(k);
            }
        }
        res.filteredPayload["zero_history_isolated"] = true;
        res.auditLog << QString("🔒 已开启零历史隔离%1").arg(dropped.isEmpty() ? QString() : QString("（拦截：%1）").arg(dropped.join(", ")));
    }

    // 3. JSON whitelist fields
    static const QRegularExpression splitRx(R"([,，\s]+)");
    const QStringList wl = fw.whitelistFields.split(splitRx, Qt::SkipEmptyParts);
    if (!wl.isEmpty() && res.filteredPayload.value("json").isObject()) {
        const QJsonObject orig = res.filteredPayload.value("json").toObject();
        QJsonObject kept;
        QStringList blocked;
        for (const QString& k : wl) {
            if (orig.contains(k)) kept[k] = orig.value(k);
        }
        for (auto it = orig.begin(); it != orig.end(); ++it) {
            if (!kept.contains(it.key())) blocked << it.key();
        }
        res.filteredPayload["json"] = kept;
        const QString dumped = QString::fromUtf8(QJsonDocument(kept).toJson(QJsonDocument::Indented));
        res.filteredPayload["text"] = dumped;
        res.filteredPayload["deliverable"] = dumped;
        res.auditLog << QString("🎯 字段白名单放行 [%1]%2")
                            .arg(wl.join(", "))
                            .arg(blocked.isEmpty() ? QString() : QString("（已拦截：%1）").arg(blocked.join(", ")));
    }

    // 4. Drop sensitive fields
    const QStringList drops = fw.dropFields.split(splitRx, Qt::SkipEmptyParts);
    if (!drops.isEmpty() && res.filteredPayload.value("json").isObject()) {
        QJsonObject obj = res.filteredPayload.value("json").toObject();
        QStringList removed;
        for (const QString& k : drops) {
            if (obj.contains(k)) {
                obj.remove(k);
                removed << k;
            }
        }
        if (!removed.isEmpty()) {
            res.filteredPayload["json"] = obj;
            res.auditLog << QString("🚫 已屏蔽敏感字段：%1").arg(removed.join(", "));
        }
    }

    // 5. Framing prefix
    const QString prefix = fw.framingPrefix.trimmed();
    if (!prefix.isEmpty()) {
        res.filteredPayload["framing_prefix"] = prefix;
        res.auditLog << QString("📌 附加交接指引：%1").arg(prefix.left(40));
    }

    return res;
}

QJsonValue extractJsonBlock(const QString& rawText) {
    const QString s = rawText.trimmed();
    if (s.isEmpty()) return QJsonValue();

    auto tryParse = [](const QString& candidate) -> QJsonValue {
        QJsonParseError err{};
        const QJsonDocument doc = QJsonDocument::fromJson(candidate.toUtf8(), &err);
        if (err.error == QJsonParseError::NoError && !doc.isNull()) {
            if (doc.isObject()) return doc.object();
            if (doc.isArray()) return doc.array();
        }
        return QJsonValue();
    };

    if (const auto direct = tryParse(s); !direct.isUndefined()) return direct;

    static const QRegularExpression fenceRx(R"(```(?:json)?\s*([\s\S]*?)```)", QRegularExpression::CaseInsensitiveOption);
    const auto fm = fenceRx.match(s);
    if (fm.hasMatch()) {
        if (const auto fenced = tryParse(fm.captured(1).trimmed()); !fenced.isUndefined()) return fenced;
    }

    // Balanced brace / bracket scan
    for (const auto& pair : {std::pair<QChar, QChar>('{', '}'), std::pair<QChar, QChar>('[', ']')}) {
        const int start = s.indexOf(pair.first);
        if (start < 0) continue;
        int depth = 0;
        bool inStr = false;
        bool esc = false;
        for (int i = start; i < s.size(); ++i) {
            const QChar ch = s.at(i);
            if (inStr) {
                if (esc) esc = false;
                else if (ch == '\\') esc = true;
                else if (ch == '"') inStr = false;
            } else {
                if (ch == '"') inStr = true;
                else if (ch == pair.first) ++depth;
                else if (ch == pair.second) {
                    --depth;
                    if (depth == 0) {
                        if (const auto sub = tryParse(s.mid(start, i - start + 1)); !sub.isUndefined()) {
                            return sub;
                        }
                        break;
                    }
                }
            }
        }
    }
    return QJsonValue();
}

bool evaluateCondition(const QJsonObject& ctx, const ConditionRule& rule) {
    const QJsonValue actual = resolveJsonPath(ctx, rule.field);
    const QString op = rule.op.trimmed();

    if (op == "truthy") {
        if (actual.isBool()) return actual.toBool();
        if (actual.isDouble()) return actual.toDouble() != 0.0;
        if (actual.isString()) return !actual.toString().trimmed().isEmpty();
        if (actual.isArray()) return !actual.toArray().isEmpty();
        if (actual.isObject()) return !actual.toObject().isEmpty();
        return false;
    }
    if (op == "falsy") {
        ConditionRule inv = rule;
        inv.op = "truthy";
        return !evaluateCondition(ctx, inv);
    }

    const QString actualStr = jsonValueToString(actual).trimmed();
    const QString expStr = rule.value.trimmed();

    if (op == "contains") return actualStr.contains(expStr, Qt::CaseInsensitive);
    if (op == "not_contains") return !actualStr.contains(expStr, Qt::CaseInsensitive);

    if (op == "==" || op == "!=") {
        bool equal = false;
        bool aNumOk = false, eNumOk = false;
        const double aNum = actual.isDouble() ? (aNumOk = true, actual.toDouble()) : actualStr.toDouble(&aNumOk);
        const double eNum = expStr.toDouble(&eNumOk);
        if (aNumOk && eNumOk) {
            equal = qAbs(aNum - eNum) < 1e-6;
        } else {
            equal = actualStr.compare(expStr, Qt::CaseInsensitive) == 0;
        }
        return op == "==" ? equal : !equal;
    }

    bool aOk = false, eOk = false;
    const double aVal = actual.isDouble() ? (aOk = true, actual.toDouble()) : actualStr.toDouble(&aOk);
    const double eVal = expStr.toDouble(&eOk);
    if (!aOk || !eOk) return false;

    if (op == ">") return aVal > eVal;
    if (op == ">=") return aVal >= eVal;
    if (op == "<") return aVal < eVal;
    if (op == "<=") return aVal <= eVal;
    return false;
}

} // namespace af
