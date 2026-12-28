#pragma once

#include "core/Models.h"
#include "core/PluginManager.h"
#include "core/Storage.h"
#include "ui/Theme.h"

#include <QAction>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QTimer>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

namespace af {

class PluginDetailModalOverlay;
class PluginHeroBanner;

// Pure 1:1 OpenAI Codex Desktop Plugins Page:
//   - Centered editorial headline ("让 织枢 按你的方式工作")
//   - Single-row full-width search bar + source & category dropdown pills + compact '+' install trigger
//   - Full-width velvety twilight Hero Showcase Banner (frosted prompt pill + white "在对话中试用" CTA + right vertical dots)
//   - Hairline-separated sections with STRICT 50%/50% 2-column borderless rows (38x38 glossy squircle icon,
//     1-line title, 1-line description, quiet right ✓ / + mark; never stretches past 50% even with 1 item!)
//   - Centered Detail Sheet Modal on row click (toggle, workflows, MCP tools, Skills, config, trust & uninstall).
class PluginsPage : public QWidget {
    Q_OBJECT
public:
    explicit PluginsPage(Storage* storage, const QString& dataDir, QWidget* parent = nullptr);
    ~PluginsPage() override = default;

    void setTheme(const ThemePalette& theme);
    void setWorkspaceRoot(const QString& workspaceRoot);
    void refreshPlugins();
    void openPluginDetailById(const QString& pluginId);

signals:
    void pluginsChanged();
    void openWorkflowCanvasRequested(const QString& workflowId);
    void summonWorkflowRequested(const QString& workflowId, const QString& prefillPrompt);
    void backToChatRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    struct DiscoveredLocalPlugin {
        QString dirPath;
        PluginInspectionResult inspection;
    };

    struct HeroSlide {
        QString pluginId;
        QString pluginName;
        QString category;
        QString installDir;
        QString manifestJson;
        QString promptText;
        QString workflowId;
        QString ctaLabel;
        bool isInstallAction = false;
        int paletteIndex = 0;
    };

    void applyThemeStyles();
    void scanWorkspacePlugins();
    void rebuildHeroSlides();
    void updateFilterDropdownLabels();
    void rebuildDirectorySections();

    QWidget* createInstalledRow(const PluginRecord& plugin, const PluginStats& stats);
    QWidget* createDiscoveredRow(const DiscoveredLocalPlugin& item);

    void openDetailModal(const PluginRecord& plugin);
    void closeDetailModal();
    void positionDetailModal();

    void showSourceFilterMenu(QWidget* anchor);
    void showCategoryFilterMenu(QWidget* anchor);
    void showInstallMenu(QWidget* anchor);
    void openInstallLocalPluginDialog(bool linkedMode, const QString& preselectedDir = {});
    void openPluginConfigDialog(const PluginRecord& plugin);
    void openMcpToolsDialog(const PluginRecord& plugin, const McpServerConfig& srv);
    void openSkillViewerDialog(const SkillEntry& sk);
    void syncPluginMcpsAsync(const QString& pluginId, QPushButton* triggerBtn = nullptr);

    Storage* storage_ = nullptr; // non-owning
    QString dataDir_;
    QString workspaceRoot_;
    ThemePalette theme_ = darkTheme();

    QString sourceFilter_ = "all";   // "all" | "installed" | "linked" | "enabled" | "disabled"
    QString categoryFilter_ = "all"; // "all" | "<category>"
    int lastGridCols_ = 2;

    std::vector<PluginRecord> plugins_;
    std::vector<DiscoveredLocalPlugin> discovered_;
    std::vector<HeroSlide> heroSlides_;
    int activeSlideIdx_ = 0;
    QString activeDetailPluginId_;

    QTimer* heroTimer_ = nullptr;

    // Centered Codex Desktop Editorial Column (max-width 740px)
    QScrollArea* scrollArea_ = nullptr;
    QWidget* pageHost_ = nullptr;
    QWidget* centerWrap_ = nullptr;
    QVBoxLayout* rootContentLay_ = nullptr;

    QLabel* heroTitleLbl_ = nullptr;
    QLineEdit* searchEd_ = nullptr;
    QAction* searchIconAct_ = nullptr;
    QPushButton* sourceDropBtn_ = nullptr;
    QPushButton* catDropBtn_ = nullptr;
    QPushButton* installBtn_ = nullptr;
    PluginHeroBanner* heroBanner_ = nullptr;

    QWidget* sectionsHost_ = nullptr;
    QVBoxLayout* sectionsLay_ = nullptr;

    PluginDetailModalOverlay* detailOverlay_ = nullptr;
};

} // namespace af
