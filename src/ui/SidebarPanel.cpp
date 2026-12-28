#include "ui/SidebarPanel.h"
#include "ui/CleanMenu.h"
#include "ui/VectorIcons.h"

#include <QDateTime>
#include <QFontMetrics>
#include <QFrame>
#include <QHBoxLayout>
#include <QPainter>
#include <QScrollArea>

namespace af {

// Responsive single-line label that dynamically elides to its real laid-out width
// instead of clipping to a hardcoded pixel constant.
class SidebarElidedLabel : public QWidget {
public:
    explicit SidebarElidedLabel(const QString& text, const QColor& color, qreal fontPx, bool bold, QWidget* parent = nullptr)
        : QWidget(parent), text_(text), color_(color) {
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        QFont f = font();
        f.setPixelSize(qRound(fontPx));
        f.setWeight(bold ? QFont::DemiBold : QFont::Normal);
        setFont(f);
        setFixedHeight(qMax(18, QFontMetrics(f).height() + 2));
    }

    QSize minimumSizeHint() const override { return QSize(24, height()); }
    QSize sizeHint() const override { return QSize(QFontMetrics(font()).horizontalAdvance(text_), height()); }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::TextAntialiasing, true);
        p.setFont(font());
        p.setPen(color_);
        const QString elided = p.fontMetrics().elidedText(text_, Qt::ElideRight, qMax(0, width()));
        p.drawText(rect(), Qt::AlignLeft | Qt::AlignVCenter, elided);
    }

private:
    QString text_;
    QColor color_;
};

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

    pluginsBtn_ = new QPushButton("  插件", navBox);
    pluginsBtn_->setFixedHeight(32);
    pluginsBtn_->setCursor(Qt::PointingHandCursor);
    pluginsBtn_->setToolTip("插件目录：安装、配置、信任与启停完整领域插件（含本地数据库/MCP、技能与预设智能体画布）");
    connect(pluginsBtn_, &QPushButton::clicked, this, &SidebarPanel::openPluginsRequested);
    nl->addWidget(pluginsBtn_);

    engineBtn_ = new QPushButton("  模型与引擎", navBox);
    engineBtn_->setFixedHeight(32);
    engineBtn_->setCursor(Qt::PointingHandCursor);
    connect(engineBtn_, &QPushButton::clicked, this, &SidebarPanel::openEngineDialogRequested);
    nl->addWidget(engineBtn_);

    root->addWidget(navBox);

    // 3. Subtle Divider + Projects Section Header (Level 0)
    auto* divWrap = new QWidget(this);
    divWrap->setStyleSheet("background: transparent;");
    auto* dl = new QHBoxLayout(divWrap);
    dl->setContentsMargins(12, 2, 12, 2);
    projectsDivider_ = new QFrame(divWrap);
    projectsDivider_->setFixedHeight(1);
    dl->addWidget(projectsDivider_);
    root->addWidget(divWrap);

    auto* projHdr = new QWidget(this);
    projHdr->setStyleSheet("background: transparent;");
    auto* phl = new QHBoxLayout(projHdr);
    // Exact pixel alignment: text starts at x=14px; right action button aligns with W-12px below!
    phl->setContentsMargins(14, 8, 12, 4);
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

    // 4. Scrollable 3-Level Projects & Nested Threads Tree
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
    treeLay_->setSpacing(2);
    treeLay_->addStretch(1);
    scroll->setWidget(treeBody_);
    root->addWidget(scroll, 1);

    // 5. Sticky Bottom Cloud Account & Sync Footer Card
    auto* accWrap = new QWidget(this);
    accWrap->setStyleSheet("background: transparent;");
    auto* awl = new QVBoxLayout(accWrap);
    awl->setContentsMargins(8, 2, 8, 10);
    awl->setSpacing(6);

    accountDivider_ = new QFrame(accWrap);
    accountDivider_->setFixedHeight(1);
    awl->addWidget(accountDivider_);

    accountBtn_ = new QPushButton(accWrap);
    accountBtn_->setFixedHeight(44);
    accountBtn_->setCursor(Qt::PointingHandCursor);
    accountBtn_->setToolTip("登录账号或管理云端同步（零密钥上云）");
    connect(accountBtn_, &QPushButton::clicked, this, &SidebarPanel::openCloudAccountRequested);

    auto* abl = new QHBoxLayout(accountBtn_);
    abl->setContentsMargins(8, 5, 8, 5);
    abl->setSpacing(8);

    accountAvatarLbl_ = new QLabel(accountBtn_);
    accountAvatarLbl_->setFixedSize(28, 28);
    accountAvatarLbl_->setAlignment(Qt::AlignCenter);
    accountAvatarLbl_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    abl->addWidget(accountAvatarLbl_);

    auto* txtCol = new QVBoxLayout();
    txtCol->setContentsMargins(0, 0, 0, 0);
    txtCol->setSpacing(1);
    accountNameLbl_ = new QLabel("登录账号", accountBtn_);
    accountNameLbl_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    accountSubLbl_ = new QLabel("未登录", accountBtn_);
    accountSubLbl_->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    txtCol->addWidget(accountNameLbl_);
    txtCol->addWidget(accountSubLbl_);
    abl->addLayout(txtCol, 1);

    awl->addWidget(accountBtn_);
    root->addWidget(accWrap);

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
    const bool threadChanged = (activeThreadId_ != activeThreadId);
    projects_ = projects;
    threads_ = allThreads;
    activeThreadId_ = activeThreadId;
    // Automatically expand the project owning a newly selected thread so it is never hidden
    if (threadChanged && !activeThreadId_.isEmpty()) {
        for (const auto& t : threads_) {
            if (t.id == activeThreadId_) {
                collapsedProjectIds_.remove(t.projectId);
                break;
            }
        }
    }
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

void SidebarPanel::setCloudAccountSummary(bool loggedIn, const QString& displayName, const QString& subtitle) {
    cloudLoggedIn_ = loggedIn;
    cloudName_ = displayName;
    cloudSub_ = subtitle;
    if (accountNameLbl_) {
        accountNameLbl_->setText(loggedIn ? (displayName.isEmpty() ? QString("已登录") : displayName) : QString("登录账号"));
    }
    if (accountSubLbl_) {
        accountSubLbl_->setText(subtitle.isEmpty() ? (loggedIn ? QString("已登录") : QString("未登录")) : subtitle);
    }
    if (accountAvatarLbl_) {
        if (cloudLoggedIn_) {
            const QString ch = displayName.trimmed().isEmpty() ? QString("U") : displayName.trimmed().left(1).toUpper();
            accountAvatarLbl_->setPixmap(QPixmap());
            accountAvatarLbl_->setText(ch);
        } else {
            accountAvatarLbl_->setText("");
            accountAvatarLbl_->setPixmap(renderVectorPixmap(IconId::UserCheck, 14, theme_.inkSecondary, 1.65));
        }
    }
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

    addProjectBtn_->setIcon(renderVectorIcon(IconId::FolderPlus, th.inkMuted, 14));
    addProjectBtn_->setStyleSheet(iconBtnQss);
    if (projectsDivider_) {
        projectsDivider_->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
    }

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

    pluginsBtn_->setIcon(renderVectorIcon(IconId::Blocks, activeNavPage_ == "plugins" ? th.inkPrimary : th.inkSecondary, 14));
    pluginsBtn_->setStyleSheet(activeNavPage_ == "plugins" ? navActiveQss : navQss);

    engineBtn_->setIcon(renderVectorIcon(IconId::Sliders, th.inkSecondary, 14));
    engineBtn_->setStyleSheet(navQss);

    projectsHdrLbl_->setStyleSheet(QString("font-size:11px; font-weight:600; color:%1;").arg(th.inkMuted.name()));

    if (accountDivider_) {
        accountDivider_->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
    }
    if (accountBtn_) {
        accountBtn_->setStyleSheet(QString(
            "QPushButton { background:transparent; border:none; border-radius:8px; padding:0; }"
            "QPushButton:hover { background:%1; }"
        ).arg(th.surfaceHover.name()));
    }
    if (accountAvatarLbl_) {
        accountAvatarLbl_->setStyleSheet(QString(
            "background:%1; color:%2; border:1px solid %3; border-radius:14px; font-size:12px; font-weight:700;"
        ).arg(cloudLoggedIn_ ? th.primaryBtnBg.name() : th.surfaceSubtle.name(),
              cloudLoggedIn_ ? th.primaryBtnFg.name() : th.inkSecondary.name(),
              cloudLoggedIn_ ? th.primaryBtnBg.name() : th.border.name()));
        if (!cloudLoggedIn_) {
            accountAvatarLbl_->setText("");
            accountAvatarLbl_->setPixmap(renderVectorPixmap(IconId::UserCheck, 14, th.inkSecondary, 1.65));
        }
    }
    if (accountNameLbl_) {
        accountNameLbl_->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    }
    if (accountSubLbl_) {
        accountSubLbl_->setStyleSheet(QString("font-size:10.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
    }
}

void SidebarPanel::rebuildProjectTree() {
    setUpdatesEnabled(false);
    clearSidebarLayout(treeLay_);
    const auto& th = theme_;

    // Identify which project owns the currently active thread for subtle visual emphasis
    QString activeProjectId;
    for (const auto& t : threads_) {
        if (t.id == activeThreadId_) {
            activeProjectId = t.projectId;
            break;
        }
    }

    for (size_t pi = 0; pi < projects_.size(); ++pi) {
        const auto& proj = projects_[pi];
        const bool isActiveProj = (!activeProjectId.isEmpty() && proj.id == activeProjectId);
        const bool collapsed = collapsedProjectIds_.contains(proj.id);

        std::vector<const ThreadRecord*> projThreads;
        for (const auto& thr : threads_) {
            if (thr.projectId == proj.id) projThreads.push_back(&thr);
        }

        if (pi > 0) {
            treeLay_->addSpacing(6);
        }

        // Level 1: Collapsible Project Header Row (chevron @ x=14px, right '+' aligned @ W-12px)
        auto* projRow = new QFrame(treeBody_);
        projRow->setObjectName("sidebarProjectRow");
        projRow->setAttribute(Qt::WA_Hover, true);
        projRow->setFixedHeight(30);
        projRow->setContextMenuPolicy(Qt::CustomContextMenu);
        projRow->setStyleSheet(QString(
            "QFrame#sidebarProjectRow { background:transparent; border:none; border-radius:7px; }"
            "QFrame#sidebarProjectRow:hover { background:%1; }"
        ).arg(th.surfaceHover.name()));

        auto openProjMenu = [this, projRow, pid = proj.id](const QPoint& globalPt) {
            CleanMenu m(theme_, this);
            m.setMinCardWidth(172);
            QAction* nt = m.addAction(renderVectorIcon(IconId::Plus, theme_.inkSecondary, 14), "在此项目新建对话");
            connect(nt, &QAction::triggered, this, [this, pid]() {
                collapsedProjectIds_.remove(pid);
                emit newThreadRequested(pid);
            });
            QAction* ws = m.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "设置工作目录…");
            connect(ws, &QAction::triggered, this, [this, pid]() { emit projectWorkspaceChangeRequested(pid); });
            QAction* rn = m.addAction(renderVectorIcon(IconId::Sliders, theme_.inkSecondary, 14), "重命名项目…");
            connect(rn, &QAction::triggered, this, [this, pid]() { emit projectRenameRequested(pid); });
            if (projects_.size() > 1) {
                m.addSeparator();
                QAction* dl = m.addAction(renderVectorIcon(IconId::Trash, theme_.inkSecondary, 14), "删除项目");
                connect(dl, &QAction::triggered, this, [this, pid]() { emit projectDeleteRequested(pid); });
            }
            m.execAtPoint(globalPt);
        };
        connect(projRow, &QWidget::customContextMenuRequested, this, [projRow, openProjMenu](const QPoint& pt) {
            openProjMenu(projRow->mapToGlobal(pt));
        });

        auto* pl = new QHBoxLayout(projRow);
        pl->setContentsMargins(6, 0, 4, 0);
        pl->setSpacing(4);

        // Full left clickable header button (toggles collapse/expand cleanly!)
        auto* toggleBtn = new QPushButton(projRow);
        toggleBtn->setCursor(Qt::PointingHandCursor);
        toggleBtn->setContextMenuPolicy(Qt::CustomContextMenu);
        toggleBtn->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Expanding);
        toggleBtn->setStyleSheet("QPushButton { background:transparent; border:none; padding:0; }");
        toggleBtn->setToolTip(proj.workspacePath.isEmpty()
                                  ? QString("%1（点击展开/收起，右键管理项目）").arg(proj.name)
                                  : QString("%1\n工作目录：%2\n（点击展开/收起，右键管理项目）").arg(proj.name, proj.workspacePath));
        connect(toggleBtn, &QPushButton::clicked, this, [this, pid = proj.id]() {
            if (collapsedProjectIds_.contains(pid)) collapsedProjectIds_.remove(pid);
            else collapsedProjectIds_.insert(pid);
            rebuildProjectTree();
        });
        connect(toggleBtn, &QWidget::customContextMenuRequested, this, [toggleBtn, openProjMenu](const QPoint& pt) {
            openProjMenu(toggleBtn->mapToGlobal(pt));
        });

        auto* tl = new QHBoxLayout(toggleBtn);
        tl->setContentsMargins(0, 0, 2, 0);
        tl->setSpacing(5);

        auto* chevLbl = new QLabel(toggleBtn);
        chevLbl->setFixedSize(12, 12);
        chevLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        chevLbl->setPixmap(renderVectorPixmap(collapsed ? IconId::ChevronRight : IconId::ChevronDown, 12, th.inkMuted, 1.7));
        tl->addWidget(chevLbl);

        auto* ico = new QLabel(toggleBtn);
        ico->setFixedSize(14, 14);
        ico->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        ico->setPixmap(renderVectorPixmap(IconId::Folder, 14, isActiveProj ? th.inkPrimary : th.inkSecondary, 1.65));
        tl->addWidget(ico);

        auto* nameLbl = new SidebarElidedLabel(proj.name, isActiveProj ? th.inkPrimary : th.inkSecondary, 12.5, true, toggleBtn);
        tl->addWidget(nameLbl, 1);

        if (!projThreads.empty()) {
            auto* cntLbl = new QLabel(QString::number(projThreads.size()), toggleBtn);
            cntLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            cntLbl->setStyleSheet(QString(
                "font-size:10px; font-weight:600; color:%1; background:transparent; padding:0 3px;"
            ).arg(th.inkMuted.name()));
            tl->addWidget(cntLbl);
        }

        pl->addWidget(toggleBtn, 1);

        auto* addT = new QPushButton(projRow);
        addT->setFixedSize(22, 22);
        addT->setCursor(Qt::PointingHandCursor);
        addT->setToolTip(QString("在「%1」中新建对话").arg(proj.name));
        addT->setIcon(renderVectorIcon(IconId::Plus, th.inkMuted, 12));
        addT->setStyleSheet(QString(
            "QPushButton { background:transparent; border:none; border-radius:6px; padding:0; }"
            "QPushButton:hover { background:%1; }"
        ).arg(th.border.name()));
        connect(addT, &QPushButton::clicked, this, [this, pid = proj.id]() {
            collapsedProjectIds_.remove(pid);
            emit newThreadRequested(pid);
        });
        pl->addWidget(addT);

        treeLay_->addWidget(projRow);

        if (collapsed) continue;

        // Level 2: Strictly Indented Child Branch Container with Vertical Tree Guide Rail
        auto* branchWrap = new QWidget(treeBody_);
        branchWrap->setStyleSheet("background: transparent;");
        auto* bwl = new QHBoxLayout(branchWrap);
        // 19px left offset aligns the 1px guide line right under the project chevron/folder junction (x=27px)
        bwl->setContentsMargins(19, 1, 0, 3);
        bwl->setSpacing(0);

        auto* guideRail = new QFrame(branchWrap);
        guideRail->setFixedWidth(1);
        guideRail->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
        bwl->addWidget(guideRail);

        auto* childCol = new QVBoxLayout();
        // Child thread pills start strictly to the right of the guide rail (x=35px — 21px deeper than parent!)
        childCol->setContentsMargins(8, 1, 0, 1);
        childCol->setSpacing(2);

        if (projThreads.empty()) {
            auto* emptyBtn = new QPushButton("暂无对话 · 点击新建", branchWrap);
            emptyBtn->setFixedHeight(26);
            emptyBtn->setCursor(Qt::PointingHandCursor);
            emptyBtn->setStyleSheet(QString(
                "QPushButton { text-align:left; padding:0 8px; background:transparent; color:%1; border:none; border-radius:6px; font-size:11.5px; }"
                "QPushButton:hover { background:%2; color:%3; }"
            ).arg(th.inkMuted.name(), th.surfaceHover.name(), th.inkSecondary.name()));
            connect(emptyBtn, &QPushButton::clicked, this, [this, pid = proj.id]() { emit newThreadRequested(pid); });
            childCol->addWidget(emptyBtn);
        } else {
            for (const ThreadRecord* thrPtr : projThreads) {
                const auto& thr = *thrPtr;
                const bool active = (thr.id == activeThreadId_);

                auto* rowBtn = new QPushButton(branchWrap);
                rowBtn->setFixedHeight(30);
                rowBtn->setCursor(Qt::PointingHandCursor);
                rowBtn->setContextMenuPolicy(Qt::CustomContextMenu);
                rowBtn->setStyleSheet(QString(
                    "QPushButton { background:%1; border:none; border-radius:7px; padding:0; }"
                    "QPushButton:hover { background:%2; }"
                ).arg(active ? th.surfaceHover.name() : QString("transparent"), th.surfaceHover.name()));

                auto* rl = new QHBoxLayout(rowBtn);
                rl->setContentsMargins(8, 0, 8, 0);
                rl->setSpacing(6);

                if (active) {
                    auto* dot = new QFrame(rowBtn);
                    dot->setFixedSize(5, 5);
                    dot->setAttribute(Qt::WA_TransparentForMouseEvents, true);
                    dot->setStyleSheet(QString("background:%1; border:none; border-radius:2px;").arg(th.inkPrimary.name()));
                    rl->addWidget(dot, 0, Qt::AlignVCenter);
                }

                auto* tLbl = new SidebarElidedLabel(thr.title,
                                                    active ? th.inkPrimary : th.inkSecondary,
                                                    12.0,
                                                    active,
                                                    rowBtn);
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
                childCol->addWidget(rowBtn);
            }
        }

        bwl->addLayout(childCol, 1);
        treeLay_->addWidget(branchWrap);
    }

    treeLay_->addStretch(1);
    setUpdatesEnabled(true);
    treeBody_->update();
}

} // namespace af
