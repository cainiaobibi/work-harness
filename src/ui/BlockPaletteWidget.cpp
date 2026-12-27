#include "ui/BlockPaletteWidget.h"
#include "ui/VectorIcons.h"

#include <QApplication>
#include <QDrag>
#include <QFrame>
#include <QHBoxLayout>
#include <QLabel>
#include <QMimeData>
#include <QMouseEvent>
#include <QScrollArea>

namespace af {

namespace {

// Dify / Codex whisper-clean draggable sidebar row (ZERO loud borders or emojis!)
class CleanPaletteRow : public QFrame {
public:
    CleanPaletteRow(
        const QString& mimeType,
        const QString& payload,
        NodeType nodeType,
        const QString& title,
        const QString& subtitle,
        std::function<void()> onClick,
        QWidget* parent = nullptr
    )
        : QFrame(parent), mimeType_(mimeType), payload_(payload), onClick_(std::move(onClick)) {
        setCursor(Qt::OpenHandCursor);
        setStyleSheet(
            "CleanPaletteRow { background: transparent; border: 1px solid transparent; border-radius: 9px; }"
            "CleanPaletteRow:hover { background: #FFFFFF; border: 1px solid #EAECF0; }"
        );

        auto* lay = new QHBoxLayout(this);
        lay->setContentsMargins(8, 7, 8, 7);
        lay->setSpacing(9);

        auto* iconLbl = new QLabel(this);
        iconLbl->setFixedSize(26, 26);
        iconLbl->setPixmap(renderSquircleNodeIcon(nodeType, 26).pixmap(26, 26));
        iconLbl->setStyleSheet("border:none; background:transparent;");
        lay->addWidget(iconLbl);

        auto* col = new QVBoxLayout();
        col->setContentsMargins(0, 0, 0, 0);
        col->setSpacing(1);
        auto* t = new QLabel(title, this);
        t->setStyleSheet("font-size:12.5px; font-weight:600; color:#101828; border:none; background:transparent;");
        auto* d = new QLabel(subtitle, this);
        d->setStyleSheet("font-size:10.5px; color:#667085; border:none; background:transparent;");
        d->setWordWrap(false);
        col->addWidget(t);
        col->addWidget(d);
        lay->addLayout(col, 1);
    }

protected:
    void mousePressEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton) {
            dragStart_ = event->pos();
            dragging_ = false;
        }
        QFrame::mousePressEvent(event);
    }

    void mouseMoveEvent(QMouseEvent* event) override {
        if ((event->buttons() & Qt::LeftButton) && (event->pos() - dragStart_).manhattanLength() >= QApplication::startDragDistance()) {
            dragging_ = true;
            auto* drag = new QDrag(this);
            auto* mime = new QMimeData();
            mime->setData(mimeType_, payload_.toUtf8());
            drag->setMimeData(mime);
            drag->exec(Qt::CopyAction);
            return;
        }
        QFrame::mouseMoveEvent(event);
    }

    void mouseReleaseEvent(QMouseEvent* event) override {
        if (event->button() == Qt::LeftButton && !dragging_ && onClick_) {
            onClick_();
        }
        QFrame::mouseReleaseEvent(event);
    }

private:
    QString mimeType_;
    QString payload_;
    std::function<void()> onClick_;
    QPoint dragStart_;
    bool dragging_ = false;
};

} // namespace

BlockPaletteWidget::BlockPaletteWidget(QWidget* parent) : QWidget(parent) {
    setFixedWidth(240);
    setAttribute(Qt::WA_StyledBackground, true);
    setStyleSheet("BlockPaletteWidget { background: #FAFAFB; border-right: 1px solid #EAECF0; }");

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(10, 12, 10, 10);
    root->setSpacing(10);

    // Codex Segmented Pill Switcher (replaces clunky Win32 QTabWidget!)
    auto* seg = new QFrame(this);
    seg->setStyleSheet("QFrame { background: #F2F4F7; border-radius: 9px; border: none; }");
    auto* segLay = new QHBoxLayout(seg);
    segLay->setContentsMargins(3, 3, 3, 3);
    segLay->setSpacing(3);

    tabBaseBtn_ = new QPushButton("节点积木", seg);
    tabCustomBtn_ = new QPushButton("我的积木", seg);
    tabBaseBtn_->setCursor(Qt::PointingHandCursor);
    tabCustomBtn_->setCursor(Qt::PointingHandCursor);
    connect(tabBaseBtn_, &QPushButton::clicked, this, [this]() { setTab(0); });
    connect(tabCustomBtn_, &QPushButton::clicked, this, [this]() { setTab(1); });
    segLay->addWidget(tabBaseBtn_, 1);
    segLay->addWidget(tabCustomBtn_, 1);
    root->addWidget(seg);

    stack_ = new QStackedWidget(this);
    stack_->setStyleSheet("background: transparent;");
    root->addWidget(stack_, 1);

    // Page 0: Base Nodes
    auto* baseScroll = new QScrollArea(this);
    baseScroll->setWidgetResizable(true);
    baseScroll->setFrameShape(QFrame::NoFrame);
    baseScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    baseScroll->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
    auto* baseInner = new QWidget(baseScroll);
    auto* baseLay = new QVBoxLayout(baseInner);
    baseLay->setContentsMargins(0, 2, 2, 12);
    baseLay->setSpacing(3);

    const std::vector<std::pair<QString, QString>> cats = {
        {"agents", "智能体"},
        {"control", "流程控制"},
        {"tools", "工具与校验"}
    };

    for (const auto& [catId, catLabel] : cats) {
        auto* hdr = new QLabel(catLabel, baseInner);
        hdr->setStyleSheet("font-size:11px; font-weight:600; color:#98A2B3; padding: 8px 8px 4px 8px; background:transparent;");
        baseLay->addWidget(hdr);

        for (const auto& meta : allNodeMetas()) {
            if (meta.category != catId) continue;
            auto* row = new CleanPaletteRow(
                "application/x-agentflow-block",
                nodeTypeToString(meta.type),
                meta.type,
                meta.displayName,
                meta.shortDesc,
                [this, t = meta.type]() { emit quickAddBaseBlock(t); },
                baseInner
            );
            baseLay->addWidget(row);
        }
    }
    baseLay->addStretch(1);
    baseScroll->setWidget(baseInner);
    stack_->addWidget(baseScroll);

    // Page 1: My Custom Reusable Agent Blueprints
    auto* customScroll = new QScrollArea(this);
    customScroll->setWidgetResizable(true);
    customScroll->setFrameShape(QFrame::NoFrame);
    customScroll->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    customScroll->setStyleSheet("QScrollArea, QScrollArea > QWidget > QWidget { background: transparent; }");
    customContainer_ = new QWidget(customScroll);
    customLayout_ = new QVBoxLayout(customContainer_);
    customLayout_->setContentsMargins(0, 4, 2, 12);
    customLayout_->setSpacing(4);
    customScroll->setWidget(customContainer_);
    stack_->addWidget(customScroll);

    setTab(0);
    setBlueprints({});
}

void BlockPaletteWidget::setTab(int idx) {
    stack_->setCurrentIndex(idx);
    const QString activeStyle = "QPushButton { background: #FFFFFF; color: #101828; border: none; border-radius: 7px; padding: 5px 8px; font-size: 12px; font-weight: 600; }";
    const QString idleStyle = "QPushButton { background: transparent; color: #667085; border: none; border-radius: 7px; padding: 5px 8px; font-size: 12px; font-weight: 500; } QPushButton:hover { color: #344054; }";
    tabBaseBtn_->setStyleSheet(idx == 0 ? activeStyle : idleStyle);
    tabCustomBtn_->setStyleSheet(idx == 1 ? activeStyle : idleStyle);
}

void BlockPaletteWidget::switchToCustomTab() {
    setTab(1);
}

void BlockPaletteWidget::setBlueprints(const std::vector<BlueprintSpec>& blueprints) {
    while (QLayoutItem* item = customLayout_->takeAt(0)) {
        if (QWidget* w = item->widget()) w->deleteLater();
        delete item;
    }

    tabCustomBtn_->setText(blueprints.empty() ? "我的积木" : QString("我的积木 %1").arg(blueprints.size()));

    if (blueprints.empty()) {
        auto* empty = new QLabel("选中画布中任意 Agent 后\n点击右上角书签图标即可存为复用积木", customContainer_);
        empty->setAlignment(Qt::AlignCenter);
        empty->setWordWrap(true);
        empty->setStyleSheet("color:#98A2B3; padding:32px 12px; font-size:11.5px; line-height:1.6;");
        customLayout_->addWidget(empty);
    } else {
        for (const auto& bp : blueprints) {
            auto* wrap = new QWidget(customContainer_);
            auto* h = new QHBoxLayout(wrap);
            h->setContentsMargins(0, 0, 0, 0);
            h->setSpacing(2);

            auto* row = new CleanPaletteRow(
                "application/x-agentflow-blueprint",
                bp.id,
                bp.nodeType,
                bp.name,
                bp.description.isEmpty() ? nodeMeta(bp.nodeType).displayName : bp.description,
                [this, id = bp.id]() { emit quickAddBlueprint(id); },
                wrap
            );
            h->addWidget(row, 1);

            auto* del = new QPushButton(wrap);
            del->setIcon(renderVectorIcon(IconId::Trash, QColor("#98A2B3"), 13));
            del->setFixedSize(24, 24);
            del->setCursor(Qt::PointingHandCursor);
            del->setStyleSheet("QPushButton { border:none; background:transparent; border-radius:6px; } QPushButton:hover { background:#FEF3F2; }");
            connect(del, &QPushButton::clicked, this, [this, id = bp.id]() { emit deleteBlueprintRequested(id); });
            h->addWidget(del);
            customLayout_->addWidget(wrap);
        }
    }
    customLayout_->addStretch(1);
}

} // namespace af
