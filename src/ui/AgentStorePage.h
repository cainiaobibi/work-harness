#pragma once

#include "core/Models.h"
#include "core/Storage.h"
#include "core/Templates.h"
#include "ui/Theme.h"

#include <QAction>
#include <QHash>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPixmap>
#include <QPushButton>
#include <QScrollArea>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

namespace af {

class StoreDetailModalOverlay;

// Scheme A Boutique AI Agent Library — 100% Real Data Only, Explicitly Separated into:
//   1. 智能体商城 (Commercial / Official Storefront): Built-in Default Agent + real store packages (data/store/*.json) + optional real remote registry JSON
//   2. 个人智能体 (Personal SQLite Library): User's real saved workflows with live mini-topology covers, real SQLite usage stats, full CRUD & safe delete
//   3. 技能与连接 (Real Local SKILL.md + SQLite MCP Connectors)
class AgentStorePage : public QWidget {
    Q_OBJECT
public:
    explicit AgentStorePage(Storage* storage, const QString& dataDir, QWidget* parent = nullptr);
    ~AgentStorePage() override = default;

    void setTheme(const ThemePalette& theme);
    void refreshStore(const QString& activeThreadWorkflowId);

signals:
    void summonAgentRequested(const QString& workflowId, const QString& prefillPrompt);
    void openAgentCanvasRequested(const QString& workflowId);
    void libraryChanged();
    void backToChatRequested();

protected:
    void resizeEvent(QResizeEvent* event) override;
    void keyPressEvent(QKeyEvent* event) override;

private:
    enum class StoreTab { CommercialStore, PersonalLibrary };
    enum class PersonalFilter { All, MultiNode, Drafts };

    struct DetailTarget {
        bool isStoreItem = false;     // true = Commercial/Official Store; false = Personal Library
        bool isBuiltIn = false;       // true = builtin_default_agent
        WorkflowRecord workflow;
        QString sourceType;           // "官方内置" | "商城包" | "远程商城" | "个人自建"
        QString roleType;             // "内置旗舰" | "多节点协作" | "单兵 / 草稿"
        QString coverAsset;           // "cover_core.png" or empty (live topology)
        QString pastelTintHex;
        QString sourceFilePath;       // local package path if applicable
        int priceCents = 0;           // 0 = 免费
        bool isAcquired = false;      // whether user owns this store item in Personal Library
        int threadCount = 0;
        int runCount = 0;
        QStringList tags;
    };

    void applyThemeStyles();
    void rebuildTopTabs();
    void rebuildMainContent();
    void buildCommercialStoreView();
    void buildPersonalLibraryView();

    QWidget* createCommercialHeroStage();
    QWidget* createStoreCard(const MarketplaceExpert& ex);
    QWidget* createPersonalCard(const WorkflowRecord& wf, bool isBuiltIn, bool isActive);

    void openDetailModal(const DetailTarget& target);
    void closeDetailModal();
    void positionDetailModal();

    bool isStoreItemAcquired(const QString& storeId) const;
    void loadAcquiredStoreIds();
    void saveAcquiredStoreIds();
    bool acquireStoreItem(const MarketplaceExpert& ex);
    void removeAcquiredStoreItem(const QString& storeId, const QString& displayName);

    void showCreatePersonalMenu(QWidget* anchor);
    void showScopeMenu(QWidget* anchor);
    void showFilterMenu(QWidget* anchor);
    void importPersonalJsonAgent();
    WorkflowRecord saveToPersonalLibrary(const WorkflowRecord& tpl, const QString& baseName);
    void deletePersonalAgent(const WorkflowRecord& wf);
    QString uniquePersonalName(const QString& baseName) const;

    void refreshRealUsageStats();
    int threadCountFor(const QString& workflowId, bool isBuiltIn) const;
    int runCountFor(const QString& workflowId, bool isBuiltIn) const;

    QPixmap loadStoreAsset(const QString& filename);

    Storage* storage_ = nullptr; // non-owning
    QString dataDir_;
    ThemePalette theme_ = darkTheme();
    QString activeThreadWorkflowId_;

    StoreTab activeTab_ = StoreTab::PersonalLibrary;
    PersonalFilter personalFilter_ = PersonalFilter::All;
    int lastGridCols_ = 2;

    // 100% Real Data Collections
    std::vector<MarketplaceExpert> storeCatalog_;     // Official commercial storefront catalog (read-only)
    std::vector<WorkflowRecord> personalAgents_;      // Real SQLite storage_->listWorkflows()
    QSet<QString> acquiredStoreIds_;                  // Store items purchased/acquired into Personal Library
    QHash<QString, int> threadCountMap_;
    QHash<QString, int> runCountMap_;
    int defaultAgentThreadCount_ = 0;
    int defaultAgentRunCount_ = 0;

    QHash<QString, QPixmap> assetCache_;

    // Pure Codex Desktop Centered Masthead (740px)
    QLabel* titleLbl_ = nullptr;
    QLineEdit* searchEd_ = nullptr;
    QAction* searchIconAct_ = nullptr;
    QPushButton* scopeDropBtn_ = nullptr;
    QPushButton* filterDropBtn_ = nullptr;
    QPushButton* createBtn_ = nullptr;

    // Main Scroll Gallery (max-width 740px)
    QScrollArea* scrollArea_ = nullptr;
    QWidget* pageHost_ = nullptr;
    QWidget* centerWrap_ = nullptr;
    QWidget* bodyHost_ = nullptr;
    QVBoxLayout* contentLay_ = nullptr;

    // Centered Detail Modal Overlay
    StoreDetailModalOverlay* detailOverlay_ = nullptr;
    DetailTarget activeDetail_;
};

} // namespace af
