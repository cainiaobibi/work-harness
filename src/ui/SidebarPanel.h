#pragma once

#include "core/Models.h"
#include "ui/Theme.h"

#include <QFrame>
#include <QLabel>
#include <QPushButton>
#include <QSet>
#include <QVBoxLayout>
#include <QWidget>
#include <vector>

namespace af {

// Column 1: True Codex Desktop Left Sidebar (full-height from y=0).
// Top integrated bar (collapse + theme + settings), quick nav (+ New Thread, Workflows, Models),
// and Projects grouped with nested Threads & relative timestamps.
class SidebarPanel : public QWidget {
    Q_OBJECT
public:
    explicit SidebarPanel(QWidget* parent = nullptr);

    void setTheme(const ThemePalette& theme);
    void setData(const std::vector<ProjectRecord>& projects,
                 const std::vector<ThreadRecord>& allThreads,
                 const QString& activeThreadId);
    void setBridgeStatus(bool listening, int port);
    void setActiveNavPage(const QString& page); // "chat" | "agents" | "tools" | "plugins"
    void setCloudAccountSummary(bool loggedIn, const QString& displayName, const QString& subtitle);

    // Expose top bar rect for Win32 HTCAPTION dragging
    QWidget* topChromeWidget() const { return topBar_; }

signals:
    void collapseRequested();
    void toggleThemeRequested();
    void settingsMenuRequested(QWidget* anchorBtn);
    void newThreadRequested(const QString& projectId);
    void newProjectRequested();
    void workflowsMenuRequested(QWidget* anchorBtn);
    void openToolLibraryRequested();
    void openPluginsRequested();
    void openEngineDialogRequested();
    void openCloudAccountRequested();
    void threadSelected(const QString& threadId);
    void threadRenameRequested(const QString& threadId);
    void threadDeleteRequested(const QString& threadId);
    void projectWorkspaceChangeRequested(const QString& projectId);
    void projectRenameRequested(const QString& projectId);
    void projectDeleteRequested(const QString& projectId);

private:
    void applyThemeStyles();
    void rebuildProjectTree();
    static QString relativeTimeLabel(const QString& isoUtc);

    ThemePalette theme_ = lightTheme();
    std::vector<ProjectRecord> projects_;
    std::vector<ThreadRecord> threads_;
    QString activeThreadId_;
    QSet<QString> collapsedProjectIds_;
    bool bridgeListening_ = false;
    int bridgePort_ = 47890;

    QWidget* topBar_ = nullptr;
    QPushButton* collapseBtn_ = nullptr;
    QPushButton* themeBtn_ = nullptr;
    QPushButton* settingsBtn_ = nullptr;

    QPushButton* newThreadBtn_ = nullptr;
    QPushButton* workflowsBtn_ = nullptr;
    QPushButton* toolLibraryBtn_ = nullptr;
    QPushButton* pluginsBtn_ = nullptr;
    QPushButton* engineBtn_ = nullptr;
    QString activeNavPage_ = "chat";

    QFrame* projectsDivider_ = nullptr;
    QLabel* projectsHdrLbl_ = nullptr;
    QPushButton* addProjectBtn_ = nullptr;
    QWidget* treeBody_ = nullptr;
    QVBoxLayout* treeLay_ = nullptr;

    QFrame* accountDivider_ = nullptr;
    QPushButton* accountBtn_ = nullptr;
    QLabel* accountAvatarLbl_ = nullptr;
    QLabel* accountNameLbl_ = nullptr;
    QLabel* accountSubLbl_ = nullptr;
    bool cloudLoggedIn_ = false;
    QString cloudName_;
    QString cloudSub_;
};

} // namespace af
