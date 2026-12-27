#pragma once

#include "core/Models.h"
#include <QJsonValue>
#include <utility>

namespace af {

struct DelimiterSplit {
    QString thinkingPart;
    QString deliverablePart;
    bool didSplit = false;
};

struct FirewallResult {
    QJsonObject filteredPayload;
    QStringList auditLog;
};

QString compileBlocksToMarkdown(const NodeSpec& node);
QJsonValue resolveJsonPath(const QJsonObject& ctx, const QString& path);
QString renderTemplate(const QString& tpl, const QJsonObject& ctx);
DelimiterSplit splitByDelimiter(const QString& text, const QString& delimiter);
FirewallResult applyWireFirewall(const QJsonObject& payload, const WireFirewall& fw);
QJsonValue extractJsonBlock(const QString& rawText);
bool evaluateCondition(const QJsonObject& ctx, const ConditionRule& rule);

} // namespace af
