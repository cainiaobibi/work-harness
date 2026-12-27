#pragma once

#include "core/Models.h"
#include <QStringList>
#include <utility>
#include <vector>

namespace af {

struct CompiledFile {
    QString relativePath;
    QString content;
};

std::vector<CompiledFile> compileWorkflowToPlugin(const WorkflowRecord& workflow);
QStringList exportPluginToDirectory(const WorkflowRecord& workflow, const QString& targetDir, QString* errorOut = nullptr);

} // namespace af
