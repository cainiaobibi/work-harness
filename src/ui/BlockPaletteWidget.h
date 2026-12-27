#pragma once

#include "core/Models.h"
#include <QPushButton>
#include <QStackedWidget>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

namespace af {

class BlockPaletteWidget : public QWidget {
    Q_OBJECT
public:
    explicit BlockPaletteWidget(QWidget* parent = nullptr);

    void setBlueprints(const std::vector<BlueprintSpec>& blueprints);
    void switchToCustomTab();

signals:
    void quickAddBaseBlock(af::NodeType type);
    void quickAddBlueprint(const QString& blueprintId);
    void deleteBlueprintRequested(const QString& blueprintId);

private:
    void setTab(int idx);

    QPushButton* tabBaseBtn_ = nullptr;
    QPushButton* tabCustomBtn_ = nullptr;
    QStackedWidget* stack_ = nullptr;
    QWidget* customContainer_ = nullptr;
    QVBoxLayout* customLayout_ = nullptr;
};

} // namespace af
