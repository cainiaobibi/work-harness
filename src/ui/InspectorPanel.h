#pragma once

#include "core/Models.h"
#include "ui/Theme.h"

#include <QHash>
#include <QPlainTextEdit>
#include <QPointer>
#include <QStringList>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

namespace af {

class InspectorPanel : public QWidget {
    Q_OBJECT
public:
    explicit InspectorPanel(QWidget* parent = nullptr);

    void setTheme(const ThemePalette& theme);
    void setProviders(const std::vector<ProviderConfig>& providers);
    void setRunSteps(const std::vector<StepRecord>& steps);
    void clearNodeLogs();
    void appendNodeLog(const QString& nodeId, const QString& formattedLine, bool replaceStreamLine = false);

    void inspectNode(const NodeSpec& node);
    void inspectWire(const WireSpec& wire, const NodeSpec* sourceNode = nullptr);
    void clearSelection();

signals:
    void nodeChanged(const af::NodeSpec& updated);
    void deleteNodeRequested(const QString& nodeId);
    void duplicateNodeRequested(const af::NodeSpec& node);
    void saveBlueprintRequested(const af::NodeSpec& node);
    void aiMicroRequested(const QString& nodeId);

    void wireChanged(const af::WireSpec& updated);
    void deleteWireRequested(const QString& wireId);
    void closeRequested();

protected:
    void paintEvent(QPaintEvent* event) override;

private:
    void rebuildUi();
    void buildNodeView();
    void buildWireView();
    void clearRoot();

    ThemePalette theme_ = lightTheme();
    QVBoxLayout* rootLayout_ = nullptr;
    std::vector<ProviderConfig> providers_;
    std::vector<StepRecord> runSteps_;
    QHash<QString, QStringList> nodeLogs_;
    QHash<QString, bool> nodeLogHasStreamTail_;
    QPointer<QPlainTextEdit> liveLogView_;

    enum class Mode { Empty, Node, Wire };
    Mode mode_ = Mode::Empty;
    NodeSpec curNode_;
    WireSpec curWire_;
    NodeType curWireSourceType_ = NodeType::Agent;
    int activeSubTab_ = 0;
};

} // namespace af
