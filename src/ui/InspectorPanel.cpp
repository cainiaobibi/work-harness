#include "ui/InspectorPanel.h"
#include "core/PromptCompiler.h"
#include "ui/CleanMenu.h"
#include "ui/VectorIcons.h"

#include <QComboBox>
#include <QDoubleSpinBox>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QLabel>
#include <QLineEdit>
#include <QPainter>
#include <QPainterPath>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QScrollBar>
#include <QSpinBox>

namespace af {

static void clearLayoutSafely(QLayout* layout) {
    if (!layout) return;
    while (QLayoutItem* item = layout->takeAt(0)) {
        if (QLayout* sub = item->layout()) {
            clearLayoutSafely(sub);
            delete sub;
            continue;
        }
        if (QWidget* w = item->widget()) {
            w->hide();
            w->setParent(nullptr);
            w->deleteLater();
        }
        delete item;
    }
}

static QPushButton* makeMonoIconBtn(IconId icon, const QString& tip, const ThemePalette& th, QWidget* parent) {
    auto* b = new QPushButton(parent);
    b->setFixedSize(28, 28);
    b->setToolTip(tip);
    b->setCursor(Qt::PointingHandCursor);
    b->setIcon(renderVectorIcon(icon, th.inkSecondary, 14));
    b->setStyleSheet(QString(
        "QPushButton { border:none; background:transparent; border-radius:7px; }"
        "QPushButton:hover { background:%1; }"
    ).arg(th.surfaceHover.name()));
    return b;
}

static QLabel* makeMutedLabel(const QString& text, const ThemePalette& th, QWidget* parent) {
    auto* l = new QLabel(text, parent);
    l->setStyleSheet(QString("font-size:11.5px; font-weight:500; color:%1; border:none; background:transparent;").arg(th.inkSecondary.name()));
    return l;
}

static QWidget* makeMonoToggleRow(const QString& title, const QString& subtitle, bool checked, const ThemePalette& th, std::function<void(bool)> onToggle, QWidget* parent) {
    auto* w = new QWidget(parent);
    w->setStyleSheet("background:transparent; border:none;");
    auto* h = new QHBoxLayout(w);
    h->setContentsMargins(0, 4, 0, 4);
    h->setSpacing(12);

    auto* col = new QVBoxLayout();
    col->setContentsMargins(0, 0, 0, 0);
    col->setSpacing(2);
    auto* t = new QLabel(title, w);
    t->setStyleSheet(QString("font-size:12.5px; font-weight:500; color:%1;").arg(th.inkPrimary.name()));
    col->addWidget(t);
    if (!subtitle.isEmpty()) {
        auto* s = new QLabel(subtitle, w);
        s->setWordWrap(true);
        s->setStyleSheet(QString("font-size:11px; color:%1;").arg(th.inkSecondary.name()));
        col->addWidget(s);
    }
    h->addLayout(col, 1);

    auto* sw = new ToggleSwitch(w);
    sw->setColors(th.toggleOff, th.toggleOn, th.toggleKnob);
    sw->setChecked(checked);
    QObject::connect(sw, &QAbstractButton::toggled, w, std::move(onToggle));
    h->addWidget(sw, 0, Qt::AlignVCenter);
    return w;
}

InspectorPanel::InspectorPanel(QWidget* parent) : QWidget(parent) {
    // 368px crisp floating card + 12px soft ambient shadow ring on left/right (ZERO canvas reflow!)
    setFixedWidth(392);
    setAttribute(Qt::WA_StyledBackground, false);
    rootLayout_ = new QVBoxLayout(this);
    rootLayout_->setContentsMargins(13, 9, 13, 13);
    rootLayout_->setSpacing(0);
    setTheme(lightTheme());
    setVisible(false);
}

void InspectorPanel::paintEvent(QPaintEvent*) {
    QPainter p(this);
    p.setRenderHint(QPainter::Antialiasing, true);

    const QRectF cardRect = QRectF(rect()).adjusted(12.5, 8.5, -12.5, -12.5);
    constexpr qreal kRadius = 14.0;

    // Soft velvety floating ambient shadow (keeps subpixel text razor-sharp!)
    struct ShadowLayer { qreal expand; qreal offsetY; int alphaLight; int alphaDark; };
    static constexpr ShadowLayer kLayers[] = {
        { 8.0, 5.0,  3, 16 },
        { 5.5, 3.5,  5, 24 },
        { 3.2, 2.0,  8, 34 },
        { 1.5, 1.0, 11, 44 },
        { 0.5, 0.5, 13, 54 }
    };
    p.setPen(Qt::NoPen);
    for (const auto& l : kLayers) {
        p.setBrush(QColor(0, 0, 0, theme_.dark ? l.alphaDark : l.alphaLight));
        QRectF sr = cardRect.adjusted(-l.expand, -l.expand + l.offsetY, l.expand, l.expand + l.offsetY);
        p.drawRoundedRect(sr, kRadius + l.expand * 0.45, kRadius + l.expand * 0.45);
    }

    QPainterPath cardPath;
    cardPath.addRoundedRect(cardRect, kRadius, kRadius);
    p.fillPath(cardPath, theme_.surface);
    p.setPen(QPen(theme_.border, 1.0));
    p.setBrush(Qt::NoBrush);
    p.drawPath(cardPath);
}

void InspectorPanel::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    setStyleSheet("InspectorPanel { background: transparent; border: none; }");
    if (mode_ != Mode::Empty) rebuildUi();
    update();
}

void InspectorPanel::setProviders(const std::vector<ProviderConfig>& providers) {
    providers_ = providers;
    if (mode_ == Mode::Node) rebuildUi();
}

void InspectorPanel::setRunSteps(const std::vector<StepRecord>& steps) {
    runSteps_ = steps;
    if (mode_ == Mode::Node && activeSubTab_ == 2) rebuildUi();
}

void InspectorPanel::clearNodeLogs() {
    nodeLogs_.clear();
    nodeLogHasStreamTail_.clear();
    if (mode_ == Mode::Node && activeSubTab_ == 2) rebuildUi();
}

void InspectorPanel::appendNodeLog(const QString& nodeId, const QString& formattedLine, bool replaceStreamLine) {
    if (nodeId.isEmpty() || formattedLine.trimmed().isEmpty()) return;
    auto& lines = nodeLogs_[nodeId];
    bool& hasTail = nodeLogHasStreamTail_[nodeId];
    if (replaceStreamLine && hasTail && !lines.isEmpty()) {
        lines.last() = formattedLine;
    } else {
        lines.append(formattedLine);
        hasTail = replaceStreamLine;
        if (lines.size() > 240) lines.removeFirst();
    }
    if (mode_ == Mode::Node && curNode_.id == nodeId && activeSubTab_ == 2) {
        if (liveLogView_) {
            QScrollBar* sb = liveLogView_->verticalScrollBar();
            const bool atBottom = !sb || (sb->value() >= sb->maximum() - 4);
            liveLogView_->setPlainText(lines.join("\n"));
            if (atBottom && sb) sb->setValue(sb->maximum());
        } else {
            rebuildUi();
        }
    }
}

void InspectorPanel::inspectNode(const NodeSpec& node) {
    const bool same = (mode_ == Mode::Node && curNode_.id == node.id);
    mode_ = Mode::Node;
    curNode_ = node;
    if (!same) activeSubTab_ = 0;
    // Build BEFORE showing so there is ZERO empty-frame flash!
    rebuildUi();
    if (!isVisible()) show();
    raise();
}

void InspectorPanel::inspectWire(const WireSpec& wire, const NodeSpec* sourceNode) {
    mode_ = Mode::Wire;
    curWire_ = wire;
    curWireSourceType_ = sourceNode ? sourceNode->type : NodeType::Agent;
    rebuildUi();
    if (!isVisible()) show();
    raise();
}

void InspectorPanel::clearSelection() {
    mode_ = Mode::Empty;
    if (isVisible()) hide();
    clearRoot();
}

void InspectorPanel::clearRoot() {
    clearLayoutSafely(rootLayout_);
}

void InspectorPanel::rebuildUi() {
    setUpdatesEnabled(false);
    clearRoot();
    if (mode_ == Mode::Node) buildNodeView();
    else if (mode_ == Mode::Wire) buildWireView();
    if (rootLayout_) rootLayout_->activate();
    setUpdatesEnabled(true);
    update();
}

// ==================== MONOCHROME WIRE FIREWALL DRAWER ====================
void InspectorPanel::buildWireView() {
    const auto& th = theme_;
    auto emitWire = [this]() { emit wireChanged(curWire_); };

    auto* hdr = new QWidget(this);
    hdr->setObjectName("inspHdr");
    hdr->setStyleSheet(QString("#inspHdr { background:transparent; border-bottom:1px solid %1; }").arg(th.border.name()));
    auto* hl = new QHBoxLayout(hdr);
    hl->setContentsMargins(20, 14, 14, 14);
    auto* title = new QLabel("连线与防火墙", hdr);
    title->setStyleSheet(QString("font-size:14.5px; font-weight:600; color:%1;").arg(th.inkPrimary.name()));
    hl->addWidget(title, 1);

    auto* del = makeMonoIconBtn(IconId::Trash, "删除连线", th, hdr);
    connect(del, &QPushButton::clicked, this, [this]() { emit deleteWireRequested(curWire_.id); });
    auto* cls = makeMonoIconBtn(IconId::Close, "关闭", th, hdr);
    connect(cls, &QPushButton::clicked, this, &InspectorPanel::closeRequested);
    hl->addWidget(del);
    hl->addWidget(cls);
    rootLayout_->addWidget(hdr);

    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setStyleSheet("QScrollArea { background: transparent; border: none; }");
    scroll->viewport()->setStyleSheet("background: transparent;");
    auto* body = new QWidget(scroll);
    body->setStyleSheet("background: transparent;");
    auto* lay = new QVBoxLayout(body);
    lay->setContentsMargins(20, 18, 20, 24);
    lay->setSpacing(14);

    lay->addWidget(makeMutedLabel("标签文字", th, body));
    auto* lEd = new QLineEdit(curWire_.firewall.label, body);
    lEd->setCursorPosition(0);
    lEd->setPlaceholderText("如：调度 / 送审 / 结果回主控 / 通过");
    connect(lEd, &QLineEdit::textEdited, this, [this, emitWire](const QString& t) { curWire_.firewall.label = t; emitWire(); });
    lay->addWidget(lEd);

    // Branch / Trigger Port selector (clean monochrome dropdown!)
    const auto& srcMeta = nodeMeta(curWireSourceType_);
    if (srcMeta.outputs.size() > 1) {
        lay->addWidget(makeMutedLabel("触发出口", th, body));
        auto* portCombo = new QComboBox(body);
        int sel = 0;
        for (size_t i = 0; i < srcMeta.outputs.size(); ++i) {
            portCombo->addItem(QString("%1 (%2)").arg(srcMeta.outputs[i].label, srcMeta.outputs[i].id), srcMeta.outputs[i].id);
            if (srcMeta.outputs[i].id == curWire_.sourcePort) sel = static_cast<int>(i);
        }
        portCombo->setCurrentIndex(sel);
        connect(portCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, portCombo, emitWire](int) {
            curWire_.sourcePort = portCombo->currentData().toString();
            emitWire();
        });
        lay->addWidget(portCombo);
    }

    auto* sep = new QFrame(body);
    sep->setFixedHeight(1);
    sep->setStyleSheet(QString("background:%1;").arg(th.border.name()));
    lay->addWidget(sep);

    auto* delimEd = new QLineEdit(curWire_.firewall.delimiter, body);
    delimEd->setPlaceholderText("===交付=== 或 ===正文===");
    delimEd->setVisible(curWire_.firewall.stripThinking);
    connect(delimEd, &QLineEdit::textEdited, this, [this, emitWire](const QString& t) { curWire_.firewall.delimiter = t; emitWire(); });

    lay->addWidget(makeMonoToggleRow(
        "剥离内部思考单",
        "只放行分隔符之后的纯净内容，拦截思考草稿",
        curWire_.firewall.stripThinking, th,
        [this, delimEd, emitWire](bool v) { curWire_.firewall.stripThinking = v; delimEd->setVisible(v); emitWire(); },
        body
    ));
    lay->addWidget(delimEd);

    lay->addWidget(makeMonoToggleRow(
        "零历史隔离",
        "截断上游多轮上下文，确保下游完全独立客观",
        curWire_.firewall.zeroHistory, th,
        [this, emitWire](bool v) { curWire_.firewall.zeroHistory = v; emitWire(); },
        body
    ));

    auto* wlRow = new QHBoxLayout();
    wlRow->addWidget(makeMutedLabel("JSON 白名单字段", th, body));
    wlRow->addStretch(1);
    auto* wlQ = new QPushButton("仅传追问与亮点", body);
    wlQ->setCursor(Qt::PointingHandCursor);
    wlQ->setStyleSheet(QString("QPushButton { border:none; background:transparent; color:%1; font-size:11px; text-decoration:underline; padding:0; }").arg(th.inkSecondary.name()));
    wlRow->addWidget(wlQ);
    lay->addLayout(wlRow);

    auto* wlEd = new QLineEdit(curWire_.firewall.whitelistFields, body);
    wlEd->setPlaceholderText("留空不限制，如 questions, keep_good_points");
    connect(wlEd, &QLineEdit::textEdited, this, [this, emitWire](const QString& t) { curWire_.firewall.whitelistFields = t; emitWire(); });
    connect(wlQ, &QPushButton::clicked, this, [this, wlEd, emitWire]() {
        wlEd->setText("questions, keep_good_points");
        curWire_.firewall.whitelistFields = "questions, keep_good_points";
        emitWire();
    });
    lay->addWidget(wlEd);

    lay->addWidget(makeMutedLabel("屏蔽字段（防代写句泄漏）", th, body));
    auto* dropEd = new QLineEdit(curWire_.firewall.dropFields, body);
    dropEd->setPlaceholderText("如 rewrite_example");
    connect(dropEd, &QLineEdit::textEdited, this, [this, emitWire](const QString& t) { curWire_.firewall.dropFields = t; emitWire(); });
    lay->addWidget(dropEd);

    lay->addWidget(makeMutedLabel("交接前缀（可选）", th, body));
    auto* preEd = new QPlainTextEdit(curWire_.firewall.framingPrefix, body);
    preEd->setFixedHeight(64);
    connect(preEd, &QPlainTextEdit::textChanged, this, [this, preEd, emitWire]() { curWire_.firewall.framingPrefix = preEd->toPlainText(); emitWire(); });
    lay->addWidget(preEd);

    lay->addStretch(1);
    scroll->setWidget(body);
    rootLayout_->addWidget(scroll, 1);
}

// ==================== MONOCHROME NOTION / CODEX NODE DRAWER ====================
void InspectorPanel::buildNodeView() {
    const auto& th = theme_;
    const bool isPrompt = isPromptNodeType(curNode_.type);
    auto emitNode = [this]() { emit nodeChanged(curNode_); };

    // Clean Editorial Header
    auto* hdr = new QWidget(this);
    hdr->setStyleSheet("background: transparent;");
    auto* hl = new QHBoxLayout(hdr);
    hl->setContentsMargins(18, 14, 12, 8);
    hl->setSpacing(6);

    auto* titleEd = new QLineEdit(curNode_.label, hdr);
    titleEd->setCursorPosition(0);
    titleEd->setStyleSheet(QString(
        "QLineEdit { border:1px solid transparent; background:transparent; font-size:15px; font-weight:600; color:%1; padding:2px 4px; border-radius:6px; }"
        "QLineEdit:hover { background:%2; }"
        "QLineEdit:focus { background:%2; border-color:%3; }"
    ).arg(th.inkPrimary.name(), th.surfaceSubtle.name(), th.borderHover.name()));
    connect(titleEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.label = t; emitNode(); });
    hl->addWidget(titleEd, 1);

    auto* aiMicro = makeMonoIconBtn(IconId::Sparkles, "让 AI 优化或对抗挑战此节点", th, hdr);
    connect(aiMicro, &QPushButton::clicked, this, [this]() { emit aiMicroRequested(curNode_.id); });
    hl->addWidget(aiMicro);

    if (isPrompt) {
        auto* bp = makeMonoIconBtn(IconId::Bookmark, "存为复用积木", th, hdr);
        connect(bp, &QPushButton::clicked, this, [this]() { emit saveBlueprintRequested(curNode_); });
        hl->addWidget(bp);
    }
    auto* dup = makeMonoIconBtn(IconId::Copy, "复制节点", th, hdr);
    connect(dup, &QPushButton::clicked, this, [this]() { emit duplicateNodeRequested(curNode_); });
    auto* del = makeMonoIconBtn(IconId::Trash, "删除节点", th, hdr);
    connect(del, &QPushButton::clicked, this, [this]() { emit deleteNodeRequested(curNode_.id); });
    auto* cls = makeMonoIconBtn(IconId::Close, "关闭", th, hdr);
    connect(cls, &QPushButton::clicked, this, &InspectorPanel::closeRequested);
    hl->addWidget(dup);
    hl->addWidget(del);
    hl->addWidget(cls);
    rootLayout_->addWidget(hdr);

    // Quiet Underline Tab Row (ZERO heavy boxes!)
    auto* tabBar = new QWidget(this);
    tabBar->setObjectName("inspTabBar");
    tabBar->setStyleSheet(QString("#inspTabBar { background:transparent; border-bottom:1px solid %1; }").arg(th.border.name()));
    auto* tbl = new QHBoxLayout(tabBar);
    tbl->setContentsMargins(20, 0, 20, 0);
    tbl->setSpacing(18);

    int traceCount = 0;
    for (const auto& s : runSteps_) if (s.nodeId == curNode_.id) ++traceCount;
    const int logCount = nodeLogs_.value(curNode_.id).size();
    const int totalRecords = traceCount + (logCount > 0 ? 1 : 0);
    if (!isPrompt && activeSubTab_ == 1) activeSubTab_ = 0;

    auto addUnderlineTab = [&](int idx, const QString& text) {
        auto* b = new QPushButton(text, tabBar);
        b->setCursor(Qt::PointingHandCursor);
        const bool active = (activeSubTab_ == idx);
        b->setStyleSheet(QString(
            "QPushButton { border:none; border-bottom:%1; border-radius:0; background:transparent; padding:8px 2px; font-size:12.5px; font-weight:%2; color:%3; }"
            "QPushButton:hover { color:%4; }"
        ).arg(active ? QString("2px solid %1").arg(th.inkPrimary.name()) : QString("2px solid transparent"),
              active ? "600" : "500",
              active ? th.inkPrimary.name() : th.inkSecondary.name(),
              th.inkPrimary.name()));
        connect(b, &QPushButton::clicked, this, [this, idx]() {
            if (activeSubTab_ != idx) { activeSubTab_ = idx; rebuildUi(); }
        });
        tbl->addWidget(b);
    };
    addUnderlineTab(0, "思考积木");
    if (isPrompt) addUnderlineTab(1, "提示词与模型");
    addUnderlineTab(2, totalRecords > 0 ? QString("记录 %1").arg(logCount > 0 ? logCount : traceCount) : QString("记录"));
    tbl->addStretch(1);
    rootLayout_->addWidget(tabBar);

    // Scroll Body
    auto* scroll = new QScrollArea(this);
    scroll->setWidgetResizable(true);
    scroll->setFrameShape(QFrame::NoFrame);
    scroll->setStyleSheet("QScrollArea { background: transparent; border: none; }");
    scroll->viewport()->setStyleSheet("background: transparent;");
    auto* body = new QWidget(scroll);
    body->setStyleSheet("background: transparent;");
    auto* lay = new QVBoxLayout(body);
    lay->setContentsMargins(20, 18, 20, 28);
    lay->setSpacing(14);

    // ==================== TAB 0: EDITORIAL MONOCHROME BLOCKS ====================
    if (activeSubTab_ == 0) {
        lay->addWidget(makeMutedLabel("简介（画布副标题）", th, body));
        auto* descEd = new QLineEdit(curNode_.description, body);
        descEd->setCursorPosition(0);
        descEd->setPlaceholderText("3～6 字职责短语");
        connect(descEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.description = t; emitNode(); });
        lay->addWidget(descEd);

        if (curNode_.type == NodeType::Start) {
            lay->addWidget(makeMutedLabel("默认测试输入", th, body));
            auto* ed = new QPlainTextEdit(curNode_.defaultInput, body);
            ed->setFixedHeight(110);
            connect(ed, &QPlainTextEdit::textChanged, this, [this, ed, emitNode]() { curNode_.defaultInput = ed->toPlainText(); emitNode(); });
            lay->addWidget(ed);
        }

        if (curNode_.type == NodeType::Orchestrator) {
            lay->addWidget(makeMutedLabel("裁决模式", th, body));
            auto* mc = new QComboBox(body);
            mc->addItem("确定性规则裁决（0 消耗）", "rule");
            mc->addItem("大模型自主裁决", "llm");
            mc->setCurrentIndex(curNode_.orchestratorMode == "llm" ? 1 : 0);
            connect(mc, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, mc, emitNode](int) { curNode_.orchestratorMode = mc->currentData().toString(); emitNode(); });
            lay->addWidget(mc);

            auto* rr = new QHBoxLayout();
            rr->addWidget(makeMutedLabel("最大重派轮次", th, body));
            rr->addStretch(1);
            auto* sp = new QSpinBox(body); sp->setRange(1, 20); sp->setValue(curNode_.maxRetries); sp->setFixedWidth(72);
            connect(sp, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, emitNode](int v) { curNode_.maxRetries = v; emitNode(); });
            rr->addWidget(sp);
            lay->addLayout(rr);
        }

        if (isPrompt) {
            if (curNode_.type == NodeType::Critic) {
                lay->addWidget(makeMonoToggleRow("零历史隔离", "独立审校，不参考上游构思草稿", curNode_.zeroHistory, th,
                    [this, emitNode](bool v) { curNode_.zeroHistory = v; emitNode(); }, body));
            }

            // Quiet monochrome stacked thinking blocks (ZERO rainbow borders!)
            for (size_t i = 0; i < curNode_.blocks.size(); ++i) {
                const auto& blk = curNode_.blocks[i];
                const auto& bm = innerBlockMeta(blk.kind);
                auto* card = new QFrame(body);
                card->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:10px; }")
                                        .arg(blk.enabled ? th.surface.name() : th.surfaceSubtle.name(), th.border.name()));
                auto* cl = new QVBoxLayout(card);
                cl->setContentsMargins(12, 10, 10, 10);
                cl->setSpacing(6);

                auto* ch = new QHBoxLayout();
                ch->setSpacing(6);
                auto* tag = new QLabel(bm.label, card);
                tag->setStyleSheet(QString("font-size:10.5px; font-weight:500; color:%1; background:%2; border-radius:4px; padding:2px 6px; border:none;")
                                       .arg(th.inkSecondary.name(), th.surfaceSubtle.name()));
                ch->addWidget(tag);

                auto* bt = new QLineEdit(blk.title, card);
                bt->setCursorPosition(0);
                bt->setStyleSheet(QString("QLineEdit { border:none; background:transparent; font-size:12.5px; font-weight:600; color:%1; padding:0 2px; }").arg(th.inkPrimary.name()));
                connect(bt, &QLineEdit::textEdited, this, [this, idx = i, emitNode](const QString& t) {
                    if (idx < curNode_.blocks.size()) { curNode_.blocks[idx].title = t; emitNode(); }
                });
                ch->addWidget(bt, 1);

                auto addOp = [&](IconId ic, const QString& tip, std::function<void()> fn) {
                    auto* b = makeMonoIconBtn(ic, tip, th, card);
                    b->setFixedSize(22, 22);
                    connect(b, &QPushButton::clicked, this, std::move(fn));
                    ch->addWidget(b);
                };
                addOp(IconId::ArrowUp, "上移", [this, idx = i, emitNode]() {
                    if (idx > 0 && idx < curNode_.blocks.size()) { std::swap(curNode_.blocks[idx], curNode_.blocks[idx - 1]); emitNode(); rebuildUi(); }
                });
                addOp(IconId::ArrowDown, "下移", [this, idx = i, emitNode]() {
                    if (idx + 1 < curNode_.blocks.size()) { std::swap(curNode_.blocks[idx], curNode_.blocks[idx + 1]); emitNode(); rebuildUi(); }
                });
                addOp(IconId::Close, "删除", [this, idx = i, emitNode]() {
                    if (idx < curNode_.blocks.size()) { curNode_.blocks.erase(curNode_.blocks.begin() + static_cast<std::ptrdiff_t>(idx)); emitNode(); rebuildUi(); }
                });
                cl->addLayout(ch);

                auto* ce = new QPlainTextEdit(blk.content, card);
                ce->setPlaceholderText(bm.placeholder);
                ce->setFixedHeight(64);
                ce->setStyleSheet(QString("QPlainTextEdit { border:none; background:transparent; font-size:12px; color:%1; padding:0; }").arg(th.inkPrimary.name()));
                connect(ce, &QPlainTextEdit::textChanged, this, [this, idx = i, ce, emitNode]() {
                    if (idx < curNode_.blocks.size()) { curNode_.blocks[idx].content = ce->toPlainText(); emitNode(); }
                });
                cl->addWidget(ce);
                lay->addWidget(card);
            }

            // Quiet single "+ 添加思考块" CleanMenu trigger
            auto* addBtn = new QPushButton("+ 添加思考块", body);
            addBtn->setCursor(Qt::PointingHandCursor);
            addBtn->setStyleSheet(QString(
                "QPushButton { background:transparent; color:%1; border:1px dashed %2; border-radius:9px; padding:8px; font-size:12px; font-weight:500; }"
                "QPushButton:hover { color:%3; border-color:%4; background:%5; }"
            ).arg(th.inkSecondary.name(), th.border.name(), th.inkPrimary.name(), th.borderHover.name(), th.surfaceSubtle.name()));
            connect(addBtn, &QPushButton::clicked, this, [this, addBtn, emitNode]() {
                CleanMenu addMenu(theme_, this);
                addMenu.setMinCardWidth(210);
                for (const auto& bm : innerBlockMetas()) {
                    QAction* a = addMenu.addAction(bm.label);
                    connect(a, &QAction::triggered, this, [this, k = bm.kind, lbl = bm.label, emitNode]() {
                        curNode_.blocks.push_back({generateId("blk"), k, lbl, "", true});
                        emitNode();
                        rebuildUi();
                    });
                }
                addMenu.execAlignedBelow(addBtn, false, 4);
            });
            lay->addWidget(addBtn);

            // Output Protocol
            lay->addWidget(makeMutedLabel("输出协议与黑板槽", th, body));
            auto* oc = new QComboBox(body);
            oc->addItem("纯净文本", "text");
            oc->addItem("分隔符切分思考单", "delimiter");
            oc->addItem("结构化 JSON", "json");
            oc->addItem("分隔符 + JSON (delimiter_json)", "delimiter_json");
            const int ocIdx = (curNode_.outputMode == "delimiter") ? 1
                            : (curNode_.outputMode == "json" ? 2
                            : (curNode_.outputMode == "delimiter_json" ? 3 : 0));
            oc->setCurrentIndex(ocIdx);
            connect(oc, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, oc, emitNode](int) {
                curNode_.outputMode = oc->currentData().toString();
                emitNode();
                rebuildUi();
            });
            lay->addWidget(oc);

            auto* ovEd = new QLineEdit(curNode_.outputVar, body);
            ovEd->setPlaceholderText("写入黑板变量名 vars.<name>（可选，防下游覆写）");
            connect(ovEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.outputVar = t.trimmed(); emitNode(); });
            lay->addWidget(ovEd);

            if (curNode_.outputMode == "delimiter" || curNode_.outputMode == "delimiter_json") {
                auto* de = new QLineEdit(curNode_.outputDelimiter, body);
                de->setPlaceholderText("===交付===");
                connect(de, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.outputDelimiter = t; emitNode(); });
                lay->addWidget(de);
            }
            if (curNode_.outputMode == "json" || curNode_.outputMode == "delimiter_json") {
                for (size_t i = 0; i < curNode_.jsonFields.size(); ++i) {
                    const auto& jf = curNode_.jsonFields[i];
                    auto* row = new QHBoxLayout();
                    row->setSpacing(5);
                    auto* fn = new QLineEdit(jf.name, body); fn->setFixedWidth(92);
                    auto* ft = new QComboBox(body); ft->addItems({"string", "boolean", "number", "array", "object"}); ft->setCurrentText(jf.type); ft->setFixedWidth(74);
                    auto* fd = new QLineEdit(jf.desc, body); fd->setCursorPosition(0);
                    auto* fx = makeMonoIconBtn(IconId::Close, "删除", th, body); fx->setFixedSize(22, 22);
                    connect(fn, &QLineEdit::textEdited, this, [this, idx = i, emitNode](const QString& t) { curNode_.jsonFields[idx].name = t; emitNode(); });
                    connect(ft, &QComboBox::currentTextChanged, this, [this, idx = i, emitNode](const QString& t) { curNode_.jsonFields[idx].type = t; emitNode(); });
                    connect(fd, &QLineEdit::textEdited, this, [this, idx = i, emitNode](const QString& t) { curNode_.jsonFields[idx].desc = t; emitNode(); });
                    connect(fx, &QPushButton::clicked, this, [this, idx = i, emitNode]() {
                        curNode_.jsonFields.erase(curNode_.jsonFields.begin() + static_cast<std::ptrdiff_t>(idx));
                        emitNode();
                        rebuildUi();
                    });
                    row->addWidget(fn); row->addWidget(ft); row->addWidget(fd, 1); row->addWidget(fx);
                    lay->addLayout(row);
                }
                auto* af = new QPushButton("+ 添加 JSON 字段", body);
                connect(af, &QPushButton::clicked, this, [this, emitNode]() { curNode_.jsonFields.push_back({"field", "string", "说明"}); emitNode(); rebuildUi(); });
                lay->addWidget(af);
            }

            // Optional Autonomous Tool Calling & Plugin Binding (ExecutionEngine v2)
            lay->addWidget(makeMutedLabel("插件与自主工具调用", th, body));
            lay->addWidget(makeMonoToggleRow("启用工具调用 (Tool-Loop)", "按白名单/插件自主调用工具", curNode_.enableTools, th,
                [this, emitNode](bool v) {
                    curNode_.enableTools = v;
                    if (v && curNode_.toolScopeMode == "none") curNode_.toolScopeMode = "plugin";
                    if (v && curNode_.maxTokens < 8192) curNode_.maxTokens = 8192;
                    emitNode();
                    rebuildUi();
                }, body));
            if (curNode_.enableTools) {
                auto* sc = new QComboBox(body);
                sc->addItem("按挂载插件范围 (plugin)", "plugin");
                sc->addItem("精细工具白名单 (whitelist)", "whitelist");
                sc->addItem("按需自查全部启用工具 (on_demand_all)", "on_demand_all");
                sc->setCurrentIndex(curNode_.toolScopeMode == "whitelist" ? 1 : (curNode_.toolScopeMode == "on_demand_all" ? 2 : 0));
                connect(sc, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, sc, emitNode](int) {
                    curNode_.toolScopeMode = sc->currentData().toString();
                    emitNode();
                });
                lay->addWidget(sc);
                auto* plgEd = new QLineEdit(curNode_.allowedPlugins.join(", "), body);
                plgEd->setPlaceholderText("允许挂载的插件 slug（逗号分隔，如 moshu-novel-studio）");
                connect(plgEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) {
                    curNode_.allowedPlugins = t.split(QRegularExpression("[,，\\s]+"), Qt::SkipEmptyParts);
                    emitNode();
                });
                lay->addWidget(plgEd);
                lay->addWidget(makeMonoToggleRow("仅限只读工具 (readOnlyToolsOnly)", "红队节点强烈建议开启", curNode_.readOnlyToolsOnly, th,
                    [this, emitNode](bool v) { curNode_.readOnlyToolsOnly = v; emitNode(); }, body));
            }
        }

        // Control & Tool Nodes
        if (curNode_.type == NodeType::Condition) {
            lay->addWidget(makeMutedLabel("条件组合", th, body));
            auto* comb = new QComboBox(body);
            comb->addItem("全部满足 (AND)", "all");
            comb->addItem("任一满足 (OR)", "any");
            comb->setCurrentIndex(curNode_.combinator == "any" ? 1 : 0);
            connect(comb, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, comb, emitNode](int) { curNode_.combinator = comb->currentData().toString(); emitNode(); });
            lay->addWidget(comb);
            for (size_t i = 0; i < curNode_.rules.size(); ++i) {
                const auto& r = curNode_.rules[i];
                auto* fe = new QLineEdit(r.field, body);
                connect(fe, &QLineEdit::textEdited, this, [this, idx = i, emitNode](const QString& t) { curNode_.rules[idx].field = t; emitNode(); });
                lay->addWidget(fe);
                auto* row = new QHBoxLayout();
                auto* op = new QComboBox(body); op->addItems({"==", "!=", ">=", ">", "<=", "<", "contains", "truthy", "falsy"}); op->setCurrentText(r.op);
                auto* ve = new QLineEdit(r.value, body);
                auto* rm = makeMonoIconBtn(IconId::Close, "删除", th, body); rm->setFixedSize(24, 24);
                connect(op, &QComboBox::currentTextChanged, this, [this, idx = i, emitNode](const QString& t) { curNode_.rules[idx].op = t; emitNode(); });
                connect(ve, &QLineEdit::textEdited, this, [this, idx = i, emitNode](const QString& t) { curNode_.rules[idx].value = t; emitNode(); });
                connect(rm, &QPushButton::clicked, this, [this, idx = i, emitNode]() { curNode_.rules.erase(curNode_.rules.begin() + static_cast<std::ptrdiff_t>(idx)); emitNode(); rebuildUi(); });
                row->addWidget(op); row->addWidget(ve, 1); row->addWidget(rm);
                lay->addLayout(row);
            }
            auto* addR = new QPushButton("+ 添加条件", body);
            connect(addR, &QPushButton::clicked, this, [this, emitNode]() { curNode_.rules.push_back({generateId("r"), "prev.json.passed", "==", "true"}); emitNode(); rebuildUi(); });
            lay->addWidget(addR);
        }

        if (curNode_.type == NodeType::Loop) {
            lay->addWidget(makeMutedLabel("循环模式", th, body));
            auto* lm = new QComboBox(body);
            lm->addItem("重复固定次数 N", "fixed");
            lm->addItem("按列表遍历", "list");
            lm->setCurrentIndex(curNode_.loopMode == "list" ? 1 : 0);
            connect(lm, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, lm, emitNode](int) { curNode_.loopMode = lm->currentData().toString(); emitNode(); rebuildUi(); });
            lay->addWidget(lm);
            if (curNode_.loopMode == "list") {
                auto* ip = new QLineEdit(curNode_.itemsPath, body);
                ip->setPlaceholderText("如 vars.scene_plan.items");
                connect(ip, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.itemsPath = t; emitNode(); });
                lay->addWidget(ip);
            } else {
                auto* sp = new QSpinBox(body); sp->setRange(1, 20); sp->setValue(curNode_.loopCount); sp->setSuffix(" 次");
                connect(sp, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, emitNode](int v) { curNode_.loopCount = v; emitNode(); });
                lay->addWidget(sp);
            }
            auto* lov = new QLineEdit(curNode_.outputVar, body);
            lov->setPlaceholderText("拼合结果写入 vars.<name>（如 chapter_draft）");
            connect(lov, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.outputVar = t.trimmed(); emitNode(); });
            lay->addWidget(lov);
        }

        if (curNode_.type == NodeType::Tool) {
            lay->addWidget(makeMutedLabel("工具类型", th, body));
            auto* tm = new QComboBox(body);
            tm->addItem("0-Token 规则校验", "python_check");
            tm->addItem("HTTP 请求", "http_request");
            tm->addItem("文本组装", "text_transform");
            tm->addItem("MCP / 插件工具 (0-Token直调)", "mcp_tool");
            tm->addItem("工具库内置/自定义工具", "library_tool");
            const int tmIdx = (curNode_.toolMode == "http_request") ? 1
                            : (curNode_.toolMode == "text_transform" ? 2
                            : (curNode_.toolMode == "mcp_tool" ? 3
                            : (curNode_.toolMode == "library_tool" ? 4 : 0)));
            tm->setCurrentIndex(tmIdx);
            connect(tm, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, tm, emitNode](int) { curNode_.toolMode = tm->currentData().toString(); emitNode(); rebuildUi(); });
            lay->addWidget(tm);

            auto* tov = new QLineEdit(curNode_.outputVar, body);
            tov->setPlaceholderText("结果写入黑板 vars.<name>（不覆写正文）");
            connect(tov, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.outputVar = t.trimmed(); emitNode(); });
            lay->addWidget(tov);

            if (curNode_.toolMode == "mcp_tool" || curNode_.toolMode == "library_tool") {
                if (curNode_.toolMode == "mcp_tool") {
                    auto* pSlugEd = new QLineEdit(curNode_.targetToolRef.pluginSlug, body);
                    pSlugEd->setPlaceholderText("插件 slug（如 moshu-novel-studio，独立MCP留空）");
                    connect(pSlugEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) {
                        curNode_.targetToolRef.kind = "mcp";
                        curNode_.targetToolRef.pluginSlug = t.trimmed();
                        emitNode();
                    });
                    lay->addWidget(pSlugEd);

                    auto* sKeyEd = new QLineEdit(curNode_.targetToolRef.serverKey, body);
                    sKeyEd->setPlaceholderText("MCP 服务键名（如 moshu-kb）");
                    connect(sKeyEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) {
                        curNode_.targetToolRef.kind = "mcp";
                        curNode_.targetToolRef.serverKey = t.trimmed();
                        emitNode();
                    });
                    lay->addWidget(sKeyEd);
                }
                auto* tnEd = new QLineEdit(!curNode_.targetToolRef.toolName.isEmpty() ? curNode_.targetToolRef.toolName : curNode_.targetToolName, body);
                tnEd->setPlaceholderText("工具名（如 pack_chapter_context / read_file）");
                connect(tnEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) {
                    curNode_.targetToolRef.kind = (curNode_.toolMode == "mcp_tool") ? "mcp" : "builtin";
                    curNode_.targetToolRef.toolName = t.trimmed();
                    curNode_.targetToolName = t.trimmed();
                    emitNode();
                });
                lay->addWidget(tnEd);

                lay->addWidget(makeMutedLabel("JSON AST 参数绑定模板（支持 {{str:...}} / {{int:...}} / {{json:...}}）", th, body));
                auto* argEd = new QPlainTextEdit(curNode_.toolArgsTemplate, body);
                argEd->setFixedHeight(86);
                argEd->setPlaceholderText("{\"book_id\": \"{{str:input.book_id}}\", \"chapter_no\": \"{{int:input.chapter_no}}\"}");
                connect(argEd, &QPlainTextEdit::textChanged, this, [this, argEd, emitNode]() {
                    curNode_.toolArgsTemplate = argEd->toPlainText();
                    emitNode();
                });
                lay->addWidget(argEd);

                auto* ob = new QComboBox(body);
                ob->addItem("写入 vars 且保留上游正文 (推荐)", "attach_var_preserve_deliverable");
                ob->addItem("用工具输出替换主交付文本", "replace_deliverable");
                ob->setCurrentIndex(curNode_.outputBinding == "replace_deliverable" ? 1 : 0);
                connect(ob, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, ob, emitNode](int) {
                    curNode_.outputBinding = ob->currentData().toString();
                    emitNode();
                });
                lay->addWidget(ob);
            } else if (curNode_.toolMode == "http_request") {
                auto* mc = new QComboBox(body); mc->addItems({"GET", "POST", "PUT", "DELETE"}); mc->setCurrentText(curNode_.httpMethod);
                connect(mc, &QComboBox::currentTextChanged, this, [this, emitNode](const QString& t) { curNode_.httpMethod = t; emitNode(); });
                lay->addWidget(mc);
                auto* ue = new QLineEdit(curNode_.httpUrl, body); ue->setPlaceholderText("https://...");
                connect(ue, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.httpUrl = t; emitNode(); });
                lay->addWidget(ue);
                auto* be = new QPlainTextEdit(curNode_.httpBody, body); be->setFixedHeight(70);
                connect(be, &QPlainTextEdit::textChanged, this, [this, be, emitNode]() { curNode_.httpBody = be->toPlainText(); emitNode(); });
                lay->addWidget(be);
            } else if (curNode_.toolMode == "text_transform") {
                auto* te = new QPlainTextEdit(curNode_.transformTemplate, body); te->setFixedHeight(90);
                connect(te, &QPlainTextEdit::textChanged, this, [this, te, emitNode]() { curNode_.transformTemplate = te->toPlainText(); emitNode(); });
                lay->addWidget(te);
            } else {
                auto* r = new QHBoxLayout();
                auto* minS = new QSpinBox(body); minS->setRange(0, 100000); minS->setValue(curNode_.minChars); minS->setPrefix("最少 ");
                auto* maxS = new QSpinBox(body); maxS->setRange(0, 100000); maxS->setValue(curNode_.maxChars); maxS->setPrefix("最多 ");
                connect(minS, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, emitNode](int v) { curNode_.minChars = v; emitNode(); });
                connect(maxS, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, emitNode](int v) { curNode_.maxChars = v; emitNode(); });
                r->addWidget(minS); r->addWidget(maxS);
                lay->addLayout(r);
                auto* fw = new QPlainTextEdit(curNode_.forbiddenWords, body); fw->setFixedHeight(54); fw->setPlaceholderText("禁用词（逗号分隔）");
                connect(fw, &QPlainTextEdit::textChanged, this, [this, fw, emitNode]() { curNode_.forbiddenWords = fw->toPlainText(); emitNode(); });
                lay->addWidget(fw);
                lay->addWidget(makeMonoToggleRow("校验合法 JSON", "", curNode_.mustBeJson, th, [this, emitNode](bool v) { curNode_.mustBeJson = v; emitNode(); }, body));
            }
        }

        if (curNode_.type == NodeType::HumanGate) {
            lay->addWidget(makeMutedLabel("审批提示与回写槽", th, body));
            auto* gp = new QPlainTextEdit(curNode_.gatePrompt, body); gp->setFixedHeight(68);
            connect(gp, &QPlainTextEdit::textChanged, this, [this, gp, emitNode]() { curNode_.gatePrompt = gp->toPlainText(); emitNode(); });
            lay->addWidget(gp);
            auto* hov = new QLineEdit(curNode_.outputVar, body);
            hov->setPlaceholderText("人工编辑同步回写 vars.<name>（可选）");
            connect(hov, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.outputVar = t.trimmed(); emitNode(); });
            lay->addWidget(hov);
            lay->addWidget(makeMonoToggleRow("编辑结果校验为 JSON", "", curNode_.outputExpectJson, th, [this, emitNode](bool v) { curNode_.outputExpectJson = v; emitNode(); }, body));
            lay->addWidget(makeMonoToggleRow("沙盒自动放行", "", curNode_.sandboxAutoApprove, th, [this, emitNode](bool v) { curNode_.sandboxAutoApprove = v; emitNode(); }, body));
        }
    }

    // ==================== TAB 1: MODEL & COMPILED PROMPT ====================
    if (activeSubTab_ == 1 && isPrompt) {
        lay->addWidget(makeMutedLabel("导出代号 (agents/<slug>.md)", th, body));
        auto* slugEd = new QLineEdit(curNode_.agentSlug, body);
        connect(slugEd, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.agentSlug = t; emitNode(); });
        lay->addWidget(slugEd);

        lay->addWidget(makeMutedLabel("模型配置", th, body));
        auto* pCombo = new QComboBox(body);
        pCombo->addItem("跟随默认模型", "");
        int curPIdx = 0;
        for (size_t i = 0; i < providers_.size(); ++i) {
            pCombo->addItem(QString("%1 (%2)").arg(providers_[i].name, providers_[i].defaultModel), providers_[i].id);
            if (providers_[i].id == curNode_.providerId) curPIdx = static_cast<int>(i) + 1;
        }
        pCombo->setCurrentIndex(curPIdx);
        connect(pCombo, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, pCombo, emitNode](int) { curNode_.providerId = pCombo->currentData().toString(); emitNode(); });
        lay->addWidget(pCombo);

        auto* r = new QHBoxLayout();
        auto* me = new QLineEdit(curNode_.modelOverride, body); me->setPlaceholderText("单节点覆写模型（可选）");
        auto* ts = new QDoubleSpinBox(body); ts->setRange(0.0, 1.5); ts->setSingleStep(0.1); ts->setValue(curNode_.temperature); ts->setPrefix("T "); ts->setFixedWidth(74);
        connect(me, &QLineEdit::textEdited, this, [this, emitNode](const QString& t) { curNode_.modelOverride = t; emitNode(); });
        connect(ts, QOverload<double>::of(&QDoubleSpinBox::valueChanged), this, [this, emitNode](double v) { curNode_.temperature = v; emitNode(); });
        r->addWidget(me, 1); r->addWidget(ts);
        lay->addLayout(r);

        if (curNode_.type == NodeType::Critic) {
            auto* sr = new QHBoxLayout();
            sr->addWidget(makeMutedLabel("沙盒模拟打回轮次", th, body));
            sr->addStretch(1);
            auto* sp = new QSpinBox(body); sp->setRange(0, 5); sp->setValue(curNode_.sandboxRejectRounds); sp->setFixedWidth(72);
            connect(sp, QOverload<int>::of(&QSpinBox::valueChanged), this, [this, emitNode](int v) { curNode_.sandboxRejectRounds = v; emitNode(); });
            sr->addWidget(sp);
            lay->addLayout(sr);
        }

        lay->addWidget(makeMutedLabel("系统提示词", th, body));
        auto* pm = new QComboBox(body);
        pm->addItem("由思考积木自动编译", "blocks");
        pm->addItem("手动编辑 Markdown", "raw");
        pm->setCurrentIndex(curNode_.promptMode == "raw" ? 1 : 0);
        connect(pm, QOverload<int>::of(&QComboBox::currentIndexChanged), this, [this, pm, emitNode](int) {
            const QString mode = pm->currentData().toString();
            if (mode == "raw" && curNode_.rawPrompt.trimmed().isEmpty()) curNode_.rawPrompt = compileBlocksToMarkdown(curNode_);
            curNode_.promptMode = mode;
            emitNode();
            rebuildUi();
        });
        lay->addWidget(pm);

        const QString compiled = compileBlocksToMarkdown(curNode_);
        auto* md = new QPlainTextEdit(curNode_.promptMode == "raw" ? curNode_.rawPrompt : compiled, body);
        md->setReadOnly(curNode_.promptMode != "raw");
        md->setMinimumHeight(290);
        md->setStyleSheet(QString("QPlainTextEdit { font-family:Consolas,monospace; font-size:11.5px; background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:9px; }")
                              .arg(curNode_.promptMode == "raw" ? th.surface.name() : th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
        if (curNode_.promptMode == "raw") {
            connect(md, &QPlainTextEdit::textChanged, this, [this, md, emitNode]() { curNode_.rawPrompt = md->toPlainText(); emitNode(); });
        }
        lay->addWidget(md);
    }

    // ==================== TAB 2: RUN TRACE ====================
    liveLogView_.clear();
    if (activeSubTab_ == 2) {
        const QStringList nodeLogLines = nodeLogs_.value(curNode_.id);
        if (!nodeLogLines.isEmpty()) {
            lay->addWidget(makeMutedLabel(QString("实时执行日志（%1 条）").arg(nodeLogLines.size()), th, body));
            auto* lv = new QPlainTextEdit(nodeLogLines.join("\n"), body);
            lv->setReadOnly(true);
            lv->setFixedHeight(200);
            lv->setStyleSheet(QString("QPlainTextEdit { font-family:Consolas,'Cascadia Mono','Microsoft YaHei UI',monospace; font-size:11px; background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:8px; }")
                                  .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
            if (auto* sb = lv->verticalScrollBar()) sb->setValue(sb->maximum());
            liveLogView_ = lv;
            lay->addWidget(lv);
        }

        if (traceCount == 0 && nodeLogLines.isEmpty()) {
            auto* empty = new QLabel("暂无运行记录", body);
            empty->setAlignment(Qt::AlignCenter);
            empty->setStyleSheet(QString("color:%1; padding:42px 0; font-size:12px;").arg(th.inkSecondary.name()));
            lay->addWidget(empty);
        } else {
            for (const auto& st : runSteps_) {
                if (st.nodeId != curNode_.id) continue;
                auto* sh = makeMutedLabel(QString("#%1 · 第 %2 轮 · %3ms").arg(st.stepIndex).arg(st.iteration).arg(st.durationMs), th, body);
                lay->addWidget(sh);
                if (!st.firewallLog.isEmpty()) {
                    auto* fw = new QLabel(st.firewallLog.join(" · "), body);
                    fw->setWordWrap(true);
                    fw->setStyleSheet(QString("background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:6px 9px; font-size:11px;")
                                          .arg(th.surfaceSubtle.name(), th.inkSecondary.name(), th.border.name()));
                    lay->addWidget(fw);
                }
                auto* ov = new QPlainTextEdit(st.rawOutput, body);
                ov->setReadOnly(true);
                ov->setFixedHeight(130);
                ov->setStyleSheet(QString("QPlainTextEdit { font-family:Consolas,monospace; font-size:11.5px; background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:7px; }")
                                      .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
                lay->addWidget(ov);
            }
        }
    }

    lay->addStretch(1);
    scroll->setWidget(body);
    rootLayout_->addWidget(scroll, 1);
}

} // namespace af
