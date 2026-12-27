#pragma once

#include "core/Models.h"
#include <QString>
#include <QStringList>
#include <vector>

namespace af {

struct MarketplaceExpert {
    WorkflowRecord workflow;
    QString sourceType;      // "官方内置" | "商城包" | "远程商城"
    QString category;        // e.g. "官方内置" or package category
    QString roleType;        // "内置旗舰" | "专家团" | "单兵专家"
    QString coverAsset;      // e.g. "cover_core.png" (empty => live mini topology cover)
    QString shortPitch;      // concise real description
    QString sourceFilePath;  // for local store packages if any
    int priceCents = 0;      // 0 = 免费; >0 = 价格（分）
    bool isOfficial = false;
    bool isBuiltIn = false;  // true only for builtin_default_agent
    QString pastelTintHex;   // soft backdrop tint e.g. "#E4F1FD"
    QStringList tags;
};

std::vector<WorkflowRecord> starterTemplates();
WorkflowRecord defaultAgentLoopBlueprint();
std::vector<MarketplaceExpert> marketplaceExperts();

} // namespace af
