#include "ui/SidebarPanel.h"
#include "ui/CleanMenu.h"
#include "ui/VectorIcons.h"

#include <QDateTime>
#include <QFontMetrics>
#include <QHBoxLayout>
#include <QScrollArea>

namespace af {

static void clearSidebarLayout(QLayout* lay) {
    if (!lay) return;
    while (QLayoutItem* it = lay->takeAt(0)) {
        if (QLayout* sub = it->layout()) {
            clearSidebarLayout(sub);
            delete sub;
            continue;
        }
        if (QWidget* w = it->widget()) {
            w->hide();
            w->setParent(nullptr);
            w->deleteLater();
        }
        delete it;
    }
}

QString SidebarPanel::relativeTimeLabel(const QString& isoUtc) {
    const QDateTime dt = QDateTime::fromString(isoUtc, Qt::ISODate);
    if (!dt.isValid()) return "";
    const qint64 secs = dt.secsTo(QDateTime::currentDateTimeUtc());
    if (secs < 90) return "刚刚";
    if (secs < 3600) return QString("%1m").arg(secs / 60);
    if (secs < 86400) return QString("%1h").arg(secs / 3600);
    return QString("%1d").arg(secs / 86400);
}

SidebarPanel::SidebarPanel(QWidget* parent) : QWidget(parent) {
    setObjectName("codexSidebar");
    setMinimumWidth(210);
    setMaximumWidth(310);
    setAttribute(Qt::WA_StyledBackground, true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // 1. Integrated Top Chrome Row (42px — aligns cleanly with Col 2 & Col 3 headers at y=0!)
    topBar_ = new QWidget(this);
    topBar_->setFixedHeight(42);
    auto* tl = new QHBoxLayout(topBar_);
    tl->setContentsMargins(10, 0, 10, 0);
    tl->setSpacing(4);

    collapseBtn_ = new QPushButton(topBar_);
    collapseBtn_->setFixedSize(28, 28);
    collapseBtn_->setCursor(Qt::PointingHandCursor);
    collapseBtn_->setToolTip("折叠左侧栏");
    connect(collapseBtn_, &QPushButton::clicked, this, &SidebarPanel::collapseRequested);
    tl->addWidget(collapseBtn_);

    tl->addStretch(1);

    themeBtn_ = new QPushButton(topBar_);
    themeBtn_->setFixedSize(28, 28);
    themeBtn_->setCursor(Qt::PointingHandCursor);
    connect(themeBtn_, &QPushButton::clicked, this, &SidebarPanel::toggleThemeRequested);
    tl->addWidget(themeBtn_);

    settingsBtn_ = new QPushButton(topBar_);
    settingsBtn_->setFixedSize(28, 28);
    settingsBtn_->setCursor(Qt::PointingHandCursor);
    settingsBtn_->setToolTip("设置");
    connect(settingsBtn_, &QPushButton::clicked, this, [this]() { emit settingsMenuRequested(settingsBtn_); });
    tl->addWidget(settingsBtn_);

    root->addWidget(topBar_);

    // 2. Codex-Signature Top Quick Navigation Items
    auto* navBox = new QWidget(this);
    navBox->setStyleSheet("background: transparent;");
    auto* nl = new QVBoxLayout(navBox);
    nl->setContentsMargins(8, 4, 8, 8);
    nl->setSpacing(2);

    newThreadBtn_ = new QPushButton("  新建对话", navBox);
    newThreadBtn_->setFixedHeight(32);
    newThreadBtn_->setCursor(Qt::PointingHandCursor);
    connect(newThreadBtn_, &QPushButton::clicked, this, [this]() { emit newThreadRequested({}); });
    nl->addWidget(newThreadBtn_);

    workflowsBtn_ = new QPushButton("  智能体库", navBox);
    workflowsBtn_->setFixedHeight(32);
    workflowsBtn_->setCursor(Qt::PointingHandCursor);
    workflowsBtn_->setToolTip("管理智能体商城与个人智能体库");
    connect(workflowsBtn_, &QPushButton::clicked, this, [this]() { emit workflowsMenuRequested(workflowsBtn_); });
    nl->addWidget(workflowsBtn_);

    toolLibraryBtn_ = new QPushButton("  工具库", navBox);
    toolLibraryBtn_->setFixedHeight(32);
    toolLibraryBtn_->setCursor(Qt::PointingHandCursor);
    toolLibraryBtn_->setToolTip("独立工具库：管理内置工具、自定义 CLI/HTTP 工具、MCP 与 Skill（智能体按需自查使用，无需装载）");
    connect(toolLibraryBtn_, &QPushButton::clicked, this, &SidebarPanel::openToolLibraryRequested);
    nl->addWidget(toolLibraryBtn_);

    engineBtn_ = new QPushButton("  模型与引擎", navBox);
    engineBtn_->setFixedHeight(32);
    engineBtn_->setCursor(Qt::PointingHandCursor);
    connect(engineBtn_, &QPushButton::clicked, this, &SidebarPanel::openEngineDialogRequested);
    nl->addWidget(engineBtn_);

    root->addWidget(navBox);

    // 3. Projects Section Header
    auto* projHdr = new QWidget(this);
    projHdr->setStyleSheet("background: transparent;");
    auto* phl = new QHBoxLayout(projHdr);
    phl->setContentsMargins(16, 8, 10, 4);
    phl->setSpacing(4);

    projectsHdrLbl_ = new QLabel("项目", projHdr);
    addProjectBtn_ = new QPushButton(projHdr);
    addProjectBtn_->setFixedSize(22, 22);
    addProjectBtn_->setCursor(Qt::PointingHandCursor);
    addProjectBtn_->setToolTip("新建项目…");
    connect(addProjectBtn_, &QPushButton::clicked, this, &SidebarPanel::newProjectRequested);
    phl->addWidget(projectsHdrLbl_, 1);
    phl->addWidget(addProjectBtn_);
    root->addWidget(projHdr);

    // 4. Scrollable Projects & Nested Threads Tree (1:1 Codex Desktop!)
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scroll->setStyleSheet("QScrollArea { background: transparent; border: none; }");
    scroll->viewport()->setStyleSheet("background: transparent;");

    treeBody_ = new QWidget(scroll);
    treeBody_->setStyleSheet("background: transparent;");
    treeLay_ = new QVBoxLayout(treeBody_);
    treeLay_->setContentsMargins(8, 2, 8, 14);
    treeLay_->setSpacing(4);
    treeLay_->addStretch(1);
    scroll->setWidget(treeBody_);
    root->addWidget(scroll, 1);

    applyThemeStyles();
}

void SidebarPanel::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyThemeStyles();
    rebuildProjectTree();
}

void SidebarPanel::setData(const std::vector<ProjectRecord>& projects,
                           const std::vector<ThreadRecord>& allThreads,
                           const QString& activeThreadId) {
    projects_ = projects;
    threads_ = allThreads;
    activeThreadId_ = activeThreadId;
    rebuildProjectTree();
}

void SidebarPanel::setBridgeStatus(bool listening, int port) {
    bridgeListening_ = listening;
    bridgePort_ = port;
    if (engineBtn_) {
        engineBtn_->setText(listening ? QString("  模型与引擎  · :%1").arg(port) : QString("  模型与引擎"));
        engineBtn_->setToolTip(listening ? QString("本地桥接运行中：http://127.0.0.1:%1").arg(port)
                                         : QString("配置大模型 API / 外部 CLI 与本地桥接"));
    }
}

void SidebarPanel::setActiveNavPage(const QString& page) {
    activeNavPage_ = page;
    applyThemeStyles();
}

void SidebarPanel::applyThemeStyles() {
    const auto& th = theme_;
    // True Codex Desktop matte sidebar tone
    const QString railBg = th.dark ? "#0D0D0F" : "#F5F5F6";
    setStyleSheet(QString("#codexSidebar { background:%1; }").arg(railBg));

    const QString iconBtnQss = QString(
        "QPushButton { background:transparent; border:none; border-radius:7px; padding:0; }"
        "QPushButton:hover { background:%1; }"
    ).arg(th.surfaceHover.name());

    collapseBtn_->setIcon(renderVectorIcon(IconId::PanelLeft, th.inkSecondary, 15));
    collapseBtn_->setStyleSheet(iconBtnQss);

    themeBtn_->setIcon(renderVectorIcon(th.dark ? IconId::Sun : IconId::Moon, th.inkSecondary, 15));
    themeBtn_->setToolTip(th.dark ? "切换为浅色主题" : "切换为深色主题");
    themeBtn_->setStyleSheet(iconBtnQss);

    settingsBtn_->setIcon(renderVectorIcon(IconId::Settings, th.inkSecondary, 15));
    settingsBtn_->setStyleSheet(iconBtnQss);

    addProjectBtn_->setIcon(renderVectorIcon(IconId::Plus, th.inkMuted, 13));
    addProjectBtn_->setStyleSheet(iconBtnQss);

    const QString navQss = QString(
        "QPushButton { text-align:left; padding:0 10px; background:transparent; color:%1; border:none; border-radius:8px; font-size:12.5px; font-weight:500; }"
        "QPushButton:hover { background:%2; color:%3; }"
    ).arg(th.inkPrimary.name(), th.surfaceHover.name(), th.inkPrimary.name());

    const QString navActiveQss = QString(
        "QPushButton { text-align:left; padding:0 10px; background:%1; color:%2; border:none; border-radius:8px; font-size:12.5px; font-weight:600; }"
        "QPushButton:hover { background:%1; color:%2; }"
    ).arg(th.surfaceHover.name(), th.inkPrimary.name());

    newThreadBtn_->setIcon(renderVectorIcon(IconId::Plus, th.inkSecondary, 14));
    newThreadBtn_->setStyleSheet(navQss);

    workflowsBtn_->setIcon(renderVectorIcon(IconId::Layers, activeNavPage_ == "agents" ? th.inkPrimary : th.inkSecondary, 14));
    workflowsBtn_->setStyleSheet(activeNavPage_ == "agents" ? navActiveQss : navQss);

    toolLibraryBtn_->setIcon(renderVectorIcon(IconId::Wrench, activeNavPage_ == "tools" ? th.inkPrimary : th.inkSecondary, 14));
    toolLibraryBtn_->setStyleSheet(activeNavPage_ == "tools" ? navActiveQss : navQss);

    engineBtn_->setIcon(renderVectorIcon(IconId::Sliders, th.inkSecondary, 14));
    engineBtn_->setStyleSheet(navQss);

    projectsHdrLbl_->setStyleSheet(QString("font-size:11px; font-weight:600; color:%1;").arg(th.inkMuted.name()));
}

void SidebarPanel::rebuildProjectTree() {
    setUpdatesEnabled(false);
    clearSidebarLayout(treeLay_);
    const auto& th = theme_;

    for (const auto& proj : projects_) {
        // Project Group Row
        auto* projRow = new QWidget(treeBody_);
        projRow->setStyleSheet("background: transparent;");
        auto* pl = new QHBoxLayout(projRow);
        pl->setContentsMargins(6, 4, 4, 2);
        pl->setSpacing(6);

        auto* ico = new QLabel(projRow);
        ico->setFixedSize(14, 14);
        ico->setPixmap(renderVectorPixmap(IconId::Folder, 14, th.inkMuted, 1.6));
        pl->addWidget(ico);

        auto* pName = new QPushButton(proj.name, projRow);
        pName->setCursor(Qt::PointingHandCursor);
        pName->setContextMenuPolicy(Qt::CustomContextMenu);
        pName->setToolTip(proj.workspacePath.isEmpty() ? proj.name : QString("%1\n%2").arg(proj.name, proj.workspacePath));
        pName->setStyleSheet(QString(
            "QPushButton { text-align:left; background:transparent; border:none; color:%1; font-size:12px; font-weight:600; padding:2px 0; }"
            "QPushButton:hover { color:%2; }"
        ).arg(th.inkSecondary.name(), th.inkPrimary.name()));
        connect(pName, &QWidget::customContextMenuRequested, this, [this, pName, pid = proj.id](const QPoint& pt) {
            CleanMenu m(theme_, this);
            m.setMinCardWidth(168);
            QAction* nt = m.addAction(renderVectorIcon(IconId::Plus, theme_.inkSecondary, 14), "在此项目新建对话");
            connect(nt, &QAction::triggered, this, [this, pid]() { emit newThreadRequested(pid); });
            QAction* ws = m.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "设置工作目录…");
            connect(ws, &QAction::triggered, this, [this, pid]() { emit projectWorkspaceChangeRequested(pid); });
            QAction* rn = m.addAction(renderVectorIcon(IconId::Sliders, theme_.inkSecondary, 14), "重命名项目…");
            connect(rn, &QAction::triggered, this, [this, pid]() { emit projectRenameRequested(pid); });
            if (projects_.size() > 1) {
                m.addSeparator();
                QAction* dl = m.addAction(renderVectorIcon(IconId::Trash, theme_.inkSecondary, 14), "删除项目");
                connect(dl, &QAction::triggered, this, [this, pid]() { emit projectDeleteRequested(pid); });
            }
            m.execAtPoint(pName->mapToGlobal(pt));
        });
        pl->addWidget(pName, 1);

        auto* addT = new QPushButton(projRow);
        addT->setFixedSize(22, 22);
        addT->setCursor(Qt::PointingHandCursor);
        addT->setToolTip("在该项目中新建对话");
        addT->setIcon(renderVectorIcon(IconId::Plus, th.inkMuted, 12));
        addT->setStyleSheet(QString("QPushButton { background:transparent; border:none; border-radius:5px; } QPushButton:hover { background:%1; }").arg(th.surfaceHover.name()));
        connect(addT, &QPushButton::clicked, this, [this, pid = proj.id]() { emit newThreadRequested(pid); });
        pl->addWidget(addT);

        treeLay_->addWidget(projRow);

        // Nested Threads under this Project
        for (const auto& thr : threads_) {
            if (thr.projectId != proj.id) continue;
            const bool active = (thr.id == activeThreadId_);

            auto* rowBtn = new QPushButton(treeBody_);
            rowBtn->setFixedHeight(31);
            rowBtn->setCursor(Qt::PointingHandCursor);
            rowBtn->setContextMenuPolicy(Qt::CustomContextMenu);
            rowBtn->setStyleSheet(QString(
                "QPushButton { background:%1; border:none; border-radius:8px; padding:0; }"
                "QPushButton:hover { background:%2; }"
            ).arg(active ? th.surfaceHover.name() : QString("transparent"), th.surfaceHover.name()));

            auto* rl = new QHBoxLayout(rowBtn);
            rl->setContentsMargins(20, 0, 8, 0);
            rl->setSpacing(6);

            auto* tLbl = new QLabel(rowBtn);
            tLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            const QFontMetrics fm(tLbl->font());
            tLbl->setText(fm.elidedText(thr.title, Qt::ElideRight, 134));
            tLbl->setStyleSheet(QString("font-size:12.5px; font-weight:%1; color:%2; background:transparent;")
                                    .arg(active ? "600" : "400", active ? th.inkPrimary.name() : th.inkSecondary.name()));
            rl->addWidget(tLbl, 1);

            auto* timeLbl = new QLabel(relativeTimeLabel(thr.updatedAt), rowBtn);
            timeLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            timeLbl->setStyleSheet(QString("font-size:10.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
            rl->addWidget(timeLbl);

            rowBtn->setToolTip(thr.title);
            connect(rowBtn, &QPushButton::clicked, this, [this, id = thr.id]() { emit threadSelected(id); });
            connect(rowBtn, &QWidget::customContextMenuRequested, this, [this, rowBtn, id = thr.id](const QPoint& pt) {
                CleanMenu m(theme_, this);
                m.setMinCardWidth(142);
                QAction* rn = m.addAction("重命名对话…");
                connect(rn, &QAction::triggered, this, [this, id]() { emit threadRenameRequested(id); });
                if (threads_.size() > 1) {
                    QAction* dl = m.addAction("删除对话");
                    connect(dl, &QAction::triggered, this, [this, id]() { emit threadDeleteRequested(id); });
                }
                m.execAtPoint(rowBtn->mapToGlobal(pt));
            });
            treeLay_->addWidget(rowBtn);
        }
    }

    treeLay_->addStretch(1);
    setUpdatesEnabled(true);
    treeBody_->update();
}

} // namespace af
