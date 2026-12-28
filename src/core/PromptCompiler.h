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

// Valid-JSON AST argument binding for deterministic Tool nodes (100% immune to JSON parameter injection!).
// Supports whole-value typed macros ("{{str:...}}", "{{int:...}}", "{{num:...}}", "{{bool:...}}",
// "{{json:...}}", "{{opt:str:...}}", "{{opt:json:...}}") and safe string interpolation.
bool evaluateJsonArgsTemplate(const QString& tplJson,
                              const QJsonObject& ctx,
                              QJsonObject& outArgs,
                              QString* errorOut = nullptr);

// Strictly prunes ctx["vars"] & ctx["nodes"] when entering a zeroHistory node or wire (R2-S7).
QJsonObject filterObjectByWhitelist(const QJsonObject& obj, const QString& whitelistFields);

DelimiterSplit splitByDelimiter(const QString& text, const QString& delimiter);
FirewallResult applyWireFirewall(const QJsonObject& payload, const WireFirewall& fw);
QJsonValue extractJsonBlock(const QString& rawText);
bool evaluateCondition(const QJsonObject& ctx, const ConditionRule& rule);

} // namespace af
