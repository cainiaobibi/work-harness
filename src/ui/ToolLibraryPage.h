#pragma once

#include "core/CodexTools.h"
#include "core/LlmClient.h"
#include "core/Storage.h"
#include "core/ToolLibrary.h"
#include "ui/Theme.h"

#include <QAction>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

namespace af {

// Standalone Global Tool Library Page (工具库) — Pure 1:1 OpenAI Codex Desktop Style:
//   - Centered 740px column + centered 28px headline
//   - Single-row search + scope dropdown + policy dropdown + compact '+' add button
//   - Hairline-separated categorized sections with STRICT 50%/50% 2-column borderless rows
class ToolLibraryPage : public QWidget {
    Q_OBJECT
public:
    explicit ToolLibraryPage(Storage* storage,
                             LlmClient* llmClient,
                             const QString& dataDir,
                             QWidget* parent = nullptr);
    ~ToolLibraryPage() override = default;

    void setTheme(const ThemePalette& theme);
    void setWorkspaceRoot(const QString& workspaceRoot);
    void setGlobalApprovalPolicy(const QString& policy);
    void refreshLibrary();

signals:
    void libraryPolicyChanged();
    void globalApprovalPolicyChanged(const QString& policy);
    void openPluginsPageRequested(const QString& pluginId);
    void backToChatRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;

private:
    enum class LibraryTab { AllTools, CustomTools, McpServers, LocalSkills };

    void applyThemeStyles();
    void rebuildTopTabs();
    void rebuildContent();
    void buildToolsGrid(bool customOnly);
    void buildMcpView();
    void buildSkillsView();

    QWidget* createToolCard(const ManagedToolItem& item);
    void addGlobalControlsToRow(QHBoxLayout* row);

    void openToolDetailDialog(const ManagedToolItem& item);
    void openCustomToolEditor(const std::optional<CustomToolRecord>& existing);
    void openExtensionInstaller(int initialTab = 0);
    void openMcpServerToolsDialog(const McpServerConfig& srv);
    void openSkillViewerDialog(const SkillEntry& sk);
    void openWebSearchSettingsDialog();
    void deleteCustomTool(const CustomToolRecord& rec);
    void showImportExportMenu(QWidget* anchor);
    void showGlobalPolicyMenu(QWidget* anchor);
    void showScopeMenu(QWidget* anchor);
    void showAddActionMenu(QWidget* anchor);

    Storage* storage_ = nullptr;     // non-owning
    LlmClient* llmClient_ = nullptr; // non-owning
    QString dataDir_;
    QString workspaceRoot_;
    QString globalApprovalPolicy_ = "auto";
    ThemePalette theme_ = darkTheme();

    LibraryTab activeTab_ = LibraryTab::AllTools;
    QString activeCategory_ = "all";
    int lastGridCols_ = 2;

    std::vector<ManagedToolItem> allItems_;

    QScrollArea* scrollArea_ = nullptr;
    QWidget* pageHost_ = nullptr;
    QWidget* centerWrap_ = nullptr;

    QLabel* titleLbl_ = nullptr;
    QLineEdit* searchEd_ = nullptr;
    QAction* searchIconAct_ = nullptr;
    QPushButton* scopeDropBtn_ = nullptr;
    QPushButton* policyBtn_ = nullptr;
    QPushButton* addBtn_ = nullptr;

    QWidget* bodyHost_ = nullptr;
    QVBoxLayout* contentLay_ = nullptr;
};

} // namespace af
