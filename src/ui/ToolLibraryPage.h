#pragma once

#include "core/CodexTools.h"
#include "core/LlmClient.h"
#include "core/Storage.h"
#include "core/ToolLibrary.h"
#include "ui/Theme.h"

#include <QAction>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

namespace af {

// Standalone Global Tool Library Management Page (独立工具库):
// - Tools are NOT pre-mounted per agent; agents query & activate them on demand via `search_tools`.
// - Humans manage everything cleanly in one place:
//   1. Built-in native C++20 tools: Enable/Disable, On-Demand vs Always-On supply mode, per-tool approval override, JSON Schema inspection
//   2. Custom CLI/PowerShell & HTTP/Webhook tools: Full CRUD, live Test Run, JSON import/export
//   3. MCP Connectors & Local SKILL.md discovery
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

    QWidget* createStatusBanner();
    QWidget* createToolCard(const ManagedToolItem& item);

    void openToolDetailDialog(const ManagedToolItem& item);
    void openCustomToolEditor(const std::optional<CustomToolRecord>& existing);
    void openExtensionInstaller(int initialTab = 0);
    void openMcpServerToolsDialog(const McpServerConfig& srv);
    void openSkillViewerDialog(const SkillEntry& sk);
    void openWebSearchSettingsDialog();
    void deleteCustomTool(const CustomToolRecord& rec);
    void showImportExportMenu(QWidget* anchor);
    void showGlobalPolicyMenu(QWidget* anchor);

    Storage* storage_ = nullptr;     // non-owning
    LlmClient* llmClient_ = nullptr; // non-owning
    QString dataDir_;
    QString workspaceRoot_;
    QString globalApprovalPolicy_ = "auto";
    ThemePalette theme_ = darkTheme();

    LibraryTab activeTab_ = LibraryTab::AllTools;
    QString activeCategory_ = "all"; // "all" | "workspace" | "system" | "web" | "context" | "custom"
    int lastGridCols_ = 3;

    std::vector<ManagedToolItem> allItems_;

    // Sticky Top Bar
    QWidget* headerBar_ = nullptr;
    QPushButton* tabAllBtn_ = nullptr;
    QPushButton* tabCustomBtn_ = nullptr;
    QPushButton* tabMcpBtn_ = nullptr;
    QPushButton* tabSkillsBtn_ = nullptr;
    QLineEdit* searchEd_ = nullptr;
    QAction* searchIconAct_ = nullptr;
    QPushButton* ioBtn_ = nullptr;
    QPushButton* installExtBtn_ = nullptr;
    QPushButton* createBtn_ = nullptr;
    QPushButton* backBtn_ = nullptr;

    // Main Scroll Body
    QScrollArea* scrollArea_ = nullptr;
    QWidget* pageHost_ = nullptr;
    QWidget* centerWrap_ = nullptr;
    QVBoxLayout* contentLay_ = nullptr;
};

} // namespace af
