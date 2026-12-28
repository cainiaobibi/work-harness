#include "ui/AiCopilotPane.h"
#include "ui/CleanMenu.h"
#include "ui/MarkdownView.h"
#include "ui/VectorIcons.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDialog>
#include <QDir>
#include <QDragEnterEvent>
#include <QDropEvent>
#include <QFileDialog>
#include <QFileInfo>
#include <QFrame>
#include <QImage>
#include <QKeyEvent>
#include <QMimeData>
#include <QMouseEvent>
#include <QPixmap>
#include <QScrollBar>
#include <QTimer>
#include <QUrl>
#include <QWheelEvent>

namespace af {

class ThreadClickableCard : public QFrame {
public:
    explicit ThreadClickableCard(std::function<void()> onClick, QWidget* parent = nullptr)
        : QFrame(parent), onClick_(std::move(onClick)) {
        if (onClick_) setCursor(Qt::PointingHandCursor);
    }
protected:
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick_) onClick_();
        QFrame::mouseReleaseEvent(e);
    }
private:
    std::function<void()> onClick_;
};

// Bounded vertical scroll container that auto-fits small content (0 blank padding)
// and caps tall execution logs with a sleek thin scrollbar + boundary wheel passthrough.
class AutoFitScrollArea : public QScrollArea {
public:
    AutoFitScrollArea(int maxHeightPx, const ThemePalette& th, QWidget* parent = nullptr)
        : QScrollArea(parent), maxH_(maxHeightPx) {
        setWidgetResizable(true);
        setFrameShape(QFrame::NoFrame);
        setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
        setVerticalScrollBarPolicy(Qt::ScrollBarAsNeeded);
        setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
        setMaximumHeight(maxH_);

        const QString thumb = th.dark ? "#353948" : "#CFD4DF";
        const QString thumbHover = th.dark ? "#4A5066" : "#AEB6C7";
        setStyleSheet(QString(
            "QScrollArea { background:transparent; border:none; }"
            "QScrollBar:vertical { background:transparent; width:7px; margin:2px 0; }"
            "QScrollBar::handle:vertical { background:%1; border-radius:3px; min-height:24px; }"
            "QScrollBar::handle:vertical:hover { background:%2; }"
            "QScrollBar::add-line:vertical, QScrollBar::sub-line:vertical { height:0; background:none; }"
            "QScrollBar::add-page:vertical, QScrollBar::sub-page:vertical { background:none; }"
        ).arg(thumb, thumbHover));
        viewport()->setStyleSheet("background: transparent;");
    }

    QSize sizeHint() const override {
        int h = 32;
        if (widget()) {
            const int availW = qMax(260, viewport() && viewport()->width() > 40 ? viewport()->width() : 660);
            if (widget()->hasHeightForWidth()) {
                h = widget()->heightForWidth(availW);
            } else if (widget()->layout() && widget()->layout()->hasHeightForWidth()) {
                h = widget()->layout()->heightForWidth(availW);
            } else {
                h = widget()->sizeHint().height();
            }
            h += 4;
        }
        return QSize(QScrollArea::sizeHint().width(), qBound(28, h, maxH_));
    }

    QSize minimumSizeHint() const override {
        return QSize(120, qMin(28, sizeHint().height()));
    }

protected:
    void resizeEvent(QResizeEvent* e) override {
        QScrollArea::resizeEvent(e);
        updateGeometry();
    }

    void wheelEvent(QWheelEvent* e) override {
        QScrollBar* vb = verticalScrollBar();
        if (!vb || vb->maximum() <= vb->minimum()) {
            e->ignore();
            return;
        }
        const int dy = e->angleDelta().y();
        if ((dy > 0 && vb->value() <= vb->minimum()) || (dy < 0 && vb->value() >= vb->maximum())) {
            e->ignore();
            return;
        }
        QScrollArea::wheelEvent(e);
    }

private:
    int maxH_ = 220;
};

static void openScreenshotLightbox(const QString& imgPath, const ThemePalette& th, QWidget* parent) {
    QPixmap full(imgPath);
    if (full.isNull()) return;
    QDialog dlg(parent);
    dlg.setWindowTitle(QString("实况截图预览 · %1 (%2×%3)")
                           .arg(QFileInfo(imgPath).fileName())
                           .arg(full.width()).arg(full.height()));
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));
    auto* lay = new QVBoxLayout(&dlg);
    lay->setContentsMargins(14, 14, 14, 12);
    lay->setSpacing(10);

    auto* imgLbl = new QLabel(&dlg);
    imgLbl->setAlignment(Qt::AlignCenter);
    const QPixmap fitted = (full.width() > 1160 || full.height() > 740)
                               ? full.scaled(1160, 740, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                               : full;
    imgLbl->setPixmap(fitted);
    imgLbl->setStyleSheet(QString("border:1px solid %1; border-radius:6px; background:%2;")
                              .arg(th.border.name(), th.surfaceSubtle.name()));
    lay->addWidget(imgLbl);

    auto* bar = new QHBoxLayout();
    auto* pathLbl = new QLabel(imgPath, &dlg);
    pathLbl->setStyleSheet(QString("font-size:11px; color:%1;").arg(th.inkMuted.name()));
    pathLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
    bar->addWidget(pathLbl, 1);

    auto* openDirBtn = new QPushButton("打开所在文件夹", &dlg);
    openDirBtn->setFixedHeight(26);
    openDirBtn->setCursor(Qt::PointingHandCursor);
    openDirBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:6px; padding:0 10px; font-size:11.5px; }")
                                  .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    QObject::connect(openDirBtn, &QPushButton::clicked, &dlg, [imgPath]() {
        QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(imgPath).absolutePath()));
    });
    bar->addWidget(openDirBtn);

    auto* closeBtn = new QPushButton("关闭", &dlg);
    closeBtn->setFixedHeight(26);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:none; border-radius:6px; padding:0 12px; font-size:11.5px; font-weight:600; }")
                                .arg(th.primaryBtnBg.name(), th.primaryBtnFg.name()));
    QObject::connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    bar->addWidget(closeBtn);
    lay->addLayout(bar);
    dlg.exec();
}

static QWidget* createScreenshotThumbCard(const QString& imgPath, const QString& caption, const ThemePalette& th, QWidget* parent) {
    if (imgPath.isEmpty() || !QFileInfo::exists(imgPath)) return nullptr;
    QPixmap pm(imgPath);
    if (pm.isNull()) return nullptr;
    auto* card = new ThreadClickableCard([imgPath, th, parent]() {
        openScreenshotLightbox(imgPath, th, parent);
    }, parent);
    card->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:8px; } QFrame:hover { border-color:%3; }")
                            .arg(th.surface.name(), th.border.name(), th.borderStrong.name()));
    auto* cl = new QVBoxLayout(card);
    cl->setContentsMargins(6, 6, 6, 5);
    cl->setSpacing(4);

    auto* pic = new QLabel(card);
    pic->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    pic->setPixmap(pm.scaled(320, 185, Qt::KeepAspectRatio, Qt::SmoothTransformation));
    pic->setAlignment(Qt::AlignCenter);
    pic->setStyleSheet("border:none; background:transparent;");
    cl->addWidget(pic);

    auto* cap = new QLabel(QString("%1 · 点击放大 (%2×%3)").arg(caption).arg(pm.width()).arg(pm.height()), card);
    cap->setAttribute(Qt::WA_TransparentForMouseEvents, true);
    cap->setStyleSheet(QString("font-size:10.5px; color:%1; border:none; background:transparent;").arg(th.inkMuted.name()));
    cl->addWidget(cap);
    return card;
}

static void clearThreadLayout(QLayout* layout) {
    if (!layout) return;
    while (QLayoutItem* item = layout->takeAt(0)) {
        if (QLayout* sub = item->layout()) {
            clearThreadLayout(sub);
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

AiCopilotPane::AiCopilotPane(QWidget* parent) : QWidget(parent) {
    setObjectName("codexThreadPane");
    setMinimumWidth(360);
    setAttribute(Qt::WA_StyledBackground, true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // 1. Centered Codex Reading Stream (max-width 780px, mirrors OpenAI Codex Desktop!)
    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    scrollArea_->setStyleSheet("QScrollArea { background: transparent; border: none; }");
    scrollArea_->viewport()->setStyleSheet("background: transparent;");

    auto* scrollHost = new QWidget(scrollArea_);
    scrollHost->setStyleSheet("background: transparent;");
    auto* hostHL = new QHBoxLayout(scrollHost);
    hostHL->setContentsMargins(20, 0, 20, 0);
    hostHL->setSpacing(0);
    hostHL->addStretch(1);

    threadBody_ = new QWidget(scrollHost);
    threadBody_->setMaximumWidth(780);
    threadBody_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    threadBody_->setStyleSheet("background: transparent;");
    threadLay_ = new QVBoxLayout(threadBody_);
    threadLay_->setContentsMargins(0, 18, 0, 16);
    threadLay_->setSpacing(16);
    threadLay_->addStretch(1);

    hostHL->addWidget(threadBody_, 100);
    hostHL->addStretch(1);
    scrollArea_->setWidget(scrollHost);
    root->addWidget(scrollArea_, 1);

    // 2. Live Busy Strip (centered, max-width 780px)
    busyStrip_ = new QWidget(this);
    busyStrip_->setVisible(false);
    auto* bWrap = new QHBoxLayout(busyStrip_);
    bWrap->setContentsMargins(20, 0, 20, 8);
    bWrap->addStretch(1);
    auto* bCard = new QWidget(busyStrip_);
    bCard->setObjectName("busyCard");
    bCard->setMaximumWidth(780);
    bCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* bl = new QHBoxLayout(bCard);
    bl->setContentsMargins(12, 8, 10, 8);
    bl->setSpacing(8);
    busyLbl_ = new QLabel("正在思考…", bCard);
    busyLbl_->setWordWrap(true);
    cancelBusyBtn_ = new QPushButton("停止", bCard);
    cancelBusyBtn_->setFixedHeight(24);
    cancelBusyBtn_->setCursor(Qt::PointingHandCursor);
    connect(cancelBusyBtn_, &QPushButton::clicked, this, &AiCopilotPane::stopExecutionRequested);
    bl->addWidget(busyLbl_, 1);
    bl->addWidget(cancelBusyBtn_);
    bWrap->addWidget(bCard, 100);
    bWrap->addStretch(1);
    root->addWidget(busyStrip_);

    // 3. Exact Codex Desktop Centered Rounded Composer (max-width 780px!)
    auto* compWrap = new QWidget(this);
    compWrap->setStyleSheet("background: transparent;");
    auto* cwl = new QHBoxLayout(compWrap);
    cwl->setContentsMargins(20, 4, 20, 16);
    cwl->setSpacing(0);
    cwl->addStretch(1);

    composerCard_ = new QWidget(compWrap);
    composerCard_->setObjectName("codexComposer");
    composerCard_->setMaximumWidth(780);
    composerCard_->setAcceptDrops(true);
    composerCard_->installEventFilter(this);
    composerCard_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    auto* cl = new QVBoxLayout(composerCard_);
    cl->setContentsMargins(14, 11, 10, 9);
    cl->setSpacing(7);

    attachRow_ = new QWidget(composerCard_);
    attachRow_->setStyleSheet("background: transparent;");
    attachRow_->setVisible(false);
    attachLay_ = new QHBoxLayout(attachRow_);
    attachLay_->setContentsMargins(0, 0, 0, 2);
    attachLay_->setSpacing(5);
    cl->addWidget(attachRow_);

    inputEdit_ = new QPlainTextEdit(composerCard_);
    inputEdit_->setFixedHeight(62);
    inputEdit_->setFrameShape(QFrame::NoFrame);
    inputEdit_->setPlaceholderText("发送消息，或粘贴任何任务…");
    inputEdit_->installEventFilter(this);
    cl->addWidget(inputEdit_);

    // Exact Codex Composer Footer: [+] [直连对话 / 工作流 ⌄] [模型 / 沙盒 ⌄]      [↑ / ■]
    auto* foot = new QHBoxLayout();
    foot->setContentsMargins(0, 0, 0, 0);
    foot->setSpacing(6);

    plusBtn_ = new QPushButton(composerCard_);
    plusBtn_->setFixedSize(26, 26);
    plusBtn_->setCursor(Qt::PointingHandCursor);
    plusBtn_->setToolTip("添加上下文：文件、文件夹、@提及、Skill、工具、连接与操作");
    connect(plusBtn_, &QPushButton::clicked, this, [this]() { emit plusMenuRequested(plusBtn_); });
    foot->addWidget(plusBtn_);

    loopPickerBtn_ = new QPushButton("默认智能体", composerCard_);
    loopPickerBtn_->setFixedHeight(26);
    loopPickerBtn_->setCursor(Qt::PointingHandCursor);
    loopPickerBtn_->setLayoutDirection(Qt::RightToLeft);
    loopPickerBtn_->setToolTip("选择当前对话使用的智能体（默认直连或自定义可视化智能体）");
    connect(loopPickerBtn_, &QPushButton::clicked, this, [this]() { emit loopPickerRequested(loopPickerBtn_); });
    foot->addWidget(loopPickerBtn_);

    modePickerBtn_ = new QPushButton("默认模型", composerCard_);
    modePickerBtn_->setFixedHeight(26);
    modePickerBtn_->setCursor(Qt::PointingHandCursor);
    modePickerBtn_->setLayoutDirection(Qt::RightToLeft);
    modePickerBtn_->setToolTip("选择运行模型或切换沙盒 / 实机");
    connect(modePickerBtn_, &QPushButton::clicked, this, [this]() { emit runModePickerRequested(modePickerBtn_); });
    foot->addWidget(modePickerBtn_);

    foot->addStretch(1);

    sendBtn_ = new QPushButton(composerCard_);
    sendBtn_->setFixedSize(28, 28);
    sendBtn_->setCursor(Qt::PointingHandCursor);
    connect(sendBtn_, &QPushButton::clicked, this, [this]() {
        if (loopRunning_ || architectBusy_) emit stopExecutionRequested();
        else submitInput();
    });
    foot->addWidget(sendBtn_);
    cl->addLayout(foot);

    cwl->addWidget(composerCard_, 100);
    cwl->addStretch(1);
    root->addWidget(compWrap);

    applyThemeStyles();
    refreshSendButton();
    rebuildMessages();
}

bool AiCopilotPane::eventFilter(QObject* watched, QEvent* event) {
    if (watched == inputEdit_ && event->type() == QEvent::KeyPress) {
        auto* ke = static_cast<QKeyEvent*>(event);
        if ((ke->key() == Qt::Key_Return || ke->key() == Qt::Key_Enter) &&
            !(ke->modifiers() & Qt::ShiftModifier)) {
            if (!loopRunning_ && !architectBusy_) submitInput();
            return true;
        }
        // Native Ctrl+V screenshot paste straight into multimodal composer context!
        if (ke->matches(QKeySequence::Paste)) {
            if (const QClipboard* cb = QApplication::clipboard()) {
                if (cb->mimeData() && cb->mimeData()->hasImage()) {
                    if (pasteClipboardImageToContext()) return true;
                }
            }
        }
    }
    // Drag & drop local files or folders directly onto composer!
    if ((watched == composerCard_ || watched == inputEdit_) && event->type() == QEvent::DragEnter) {
        auto* de = static_cast<QDragEnterEvent*>(event);
        if (de->mimeData() && de->mimeData()->hasUrls()) {
            de->acceptProposedAction();
            return true;
        }
    }
    if ((watched == composerCard_ || watched == inputEdit_) && event->type() == QEvent::Drop) {
        auto* de = static_cast<QDropEvent*>(event);
        if (de->mimeData() && de->mimeData()->hasUrls()) {
            for (const QUrl& u : de->mimeData()->urls()) {
                if (!u.isLocalFile()) continue;
                const QString fp = QDir::cleanPath(u.toLocalFile());
                const QFileInfo fi(fp);
                if (fi.isDir()) {
                    attachContextItem(ComposerContextItem{"folder", fi.fileName() + "/", fp, "文件夹"});
                } else if (fi.isFile()) {
                    attachContextItem(ComposerContextItem{"file", fi.fileName(), fp, "文件"});
                }
            }
            de->acceptProposedAction();
            return true;
        }
    }
    return QWidget::eventFilter(watched, event);
}

void AiCopilotPane::attachContextItem(const ComposerContextItem& item) {
    if (item.kind == "node") {
        setSelectedNode(item.value, item.label);
        return;
    }
    for (const auto& ex : attachedContext_) {
        if (ex.kind == item.kind && ex.value.compare(item.value, Qt::CaseInsensitive) == 0) return;
    }
    attachedContext_.push_back(item);
    refreshComposerAttachments();
    if (inputEdit_) inputEdit_->setFocus();
}

void AiCopilotPane::removeContextItem(const QString& kind, const QString& value) {
    attachedContext_.erase(
        std::remove_if(attachedContext_.begin(), attachedContext_.end(),
                       [&](const ComposerContextItem& c) {
                           return c.kind == kind && c.value.compare(value, Qt::CaseInsensitive) == 0;
                       }),
        attachedContext_.end());
    refreshComposerAttachments();
}

bool AiCopilotPane::hasContextItem(const QString& kind, const QString& value) const {
    for (const auto& c : attachedContext_) {
        if (c.kind == kind && c.value.compare(value, Qt::CaseInsensitive) == 0) return true;
    }
    return false;
}

bool AiCopilotPane::pasteClipboardImageToContext() {
    const QClipboard* cb = QApplication::clipboard();
    if (!cb) return false;
    const QImage img = cb->image();
    if (img.isNull()) return false;

    QString dirPath = clipboardTempDir_.trimmed();
    if (dirPath.isEmpty()) dirPath = QDir::temp().filePath("agentflow_clip");
    QDir().mkpath(dirPath);
    const QString name = QString("截图_%1.png").arg(QDateTime::currentDateTime().toString("HHmmss_zzz"));
    const QString fullPath = QDir(dirPath).filePath(name);
    if (!img.save(fullPath, "PNG")) return false;
    attachContextItem(ComposerContextItem{"file", name, QDir::cleanPath(fullPath), "剪贴板截图"});
    return true;
}

void AiCopilotPane::setComposerDraftText(const QString& text) {
    if (!inputEdit_) return;
    inputEdit_->setPlainText(text);
    inputEdit_->moveCursor(QTextCursor::End);
    inputEdit_->setFocus();
}

void AiCopilotPane::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyThemeStyles();
    refreshComposerAttachments();
    refreshSendButton();
    rebuildMessages();
}

void AiCopilotPane::setActiveModeSummary(const QString& workflowLabel, bool usingWorkflow, const QString& runMode, const QString& modelHint) {
    usingWorkflow_ = usingWorkflow;
    activeWorkflowName_ = workflowLabel;
    runMode_ = runMode;
    modelHint_ = modelHint;
    if (loopPickerBtn_) loopPickerBtn_->setText(usingWorkflow ? workflowLabel : QString("默认智能体"));
    if (modePickerBtn_) {
        if (!usingWorkflow) {
            modePickerBtn_->setText(modelHint.isEmpty() ? QString("沙盒 · 未配模型") : modelHint);
        } else if (runMode == "dry_run") {
            modePickerBtn_->setText("拓扑空跑 · 模拟");
        } else {
            const QString env = (runMode == "local" || runMode == "live") ? QString("本机") : QString("沙盒");
            modePickerBtn_->setText(modelHint.isEmpty() ? env : QString("%1 · %2").arg(env, modelHint));
        }
    }
    if (inputEdit_) {
        inputEdit_->setPlaceholderText(usingWorkflow
                                           ? QString("给「%1」下达任务，或输入 /loop · /audit 调整…").arg(workflowLabel)
                                           : QString("发送消息，或点右上「画布」打开智能体画布…"));
    }
    if (entries_.empty() && !loopRunning_) rebuildMessages();
}

void AiCopilotPane::setSelectedNode(const QString& nodeId, const QString& nodeLabel) {
    selectedNodeId_ = nodeId;
    selectedNodeLabel_ = nodeLabel;
    nodeContextAttached_ = !nodeId.isEmpty();
    refreshComposerAttachments();
}

void AiCopilotPane::loadThreadMessages(const std::vector<ThreadMessage>& messages) {
    entries_.clear();
    liveSteps_.clear();
    livePlanExplanation_.clear();
    livePlanItems_.clear();
    liveHumanGate_.reset();
    loopRunning_ = false;
    architectBusy_ = false;
    busyStrip_->setVisible(false);

    for (const auto& m : messages) {
        ChatEntry e;
        e.id = m.id;
        e.role = m.role;
        e.kind = m.kind;
        e.body = m.content;
        e.metaLine = m.meta.value("metaLine").toString();
        e.title = m.meta.value("title").toString();
        e.isToolRun = m.meta.value("isToolRun").toBool(false);
        for (const auto& v : m.meta.value("attachments").toArray()) e.attachments << v.toString();
        for (const auto& sv : m.meta.value("steps").toArray()) {
            const QJsonObject so = sv.toObject();
            StepRecord s;
            s.stepIndex = so.value("stepIndex").toInt();
            s.nodeId = so.value("nodeId").toString();
            s.nodeType = e.isToolRun ? NodeType::Tool : NodeType::Agent;
            s.nodeLabel = so.value("nodeLabel").toString();
            s.iteration = so.value("iteration").toInt(1);
            s.status = so.value("status").toString("completed");
            s.routedPort = so.value("routedPort").toString();
            s.rawOutput = so.value("rawOutput").toString();
            s.imagePath = so.value("imagePath").toString();
            for (const auto& fv : so.value("firewallLog").toArray()) s.firewallLog << fv.toString();
            e.runSteps.push_back(std::move(s));
        }
        entries_.push_back(std::move(e));
    }
    refreshSendButton();
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::appendUserMessage(const QString& text, const QStringList& attachedFiles, const QString& targetNodeLabel) {
    ChatEntry e;
    e.id = generateId("msg");
    e.role = "user";
    e.kind = "text";
    e.metaLine = targetNodeLabel.isEmpty() ? QString() : QString("@ %1").arg(targetNodeLabel);
    e.attachments = attachedFiles;
    e.body = text;
    entries_.push_back(std::move(e));
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::appendAssistantMessage(const QString& content, const QString& metaLine) {
    ChatEntry e;
    e.id = generateId("msg");
    e.role = "assistant";
    e.kind = "text";
    e.metaLine = metaLine;
    e.body = content;
    entries_.push_back(std::move(e));
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::beginLiveRun(const QString& workflowName, const QString& mode) {
    loopRunning_ = true;
    liveRunWorkflow_ = workflowName;
    liveRunMode_ = mode;
    liveActiveNode_ = (mode == "tool_agent") ? QString("正在连接模型…") : QString("启动循环…");
    liveStreamPhase_.clear();
    liveStreamPreview_.clear();
    liveSteps_.clear();
    liveStepsCollapsed_ = false;
    livePlanExplanation_.clear();
    livePlanItems_.clear();
    liveHumanGate_.reset();
    refreshSendButton();
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::updateLiveRunSteps(const std::vector<StepRecord>& steps, const QString& activeNodeLabel) {
    bool wasNearBottom = true;
    int savedOuterScroll = 0;
    if (scrollArea_ && scrollArea_->verticalScrollBar()) {
        auto* sb = scrollArea_->verticalScrollBar();
        savedOuterScroll = sb->value();
        wasNearBottom = (sb->maximum() - sb->value() < 140);
    }
    liveSteps_ = steps;
    if (!activeNodeLabel.isEmpty()) liveActiveNode_ = activeNodeLabel;
    liveStreamPhase_.clear();
    liveStreamPreview_.clear();
    rebuildMessages();
    if (wasNearBottom) {
        scrollToBottom();
    } else if (scrollArea_ && scrollArea_->verticalScrollBar()) {
        QTimer::singleShot(0, this, [this, savedOuterScroll]() {
            if (scrollArea_ && scrollArea_->verticalScrollBar()) {
                scrollArea_->verticalScrollBar()->setValue(savedOuterScroll);
            }
        });
    }
}

void AiCopilotPane::updateLiveStatusText(const QString& statusText) {
    if (statusText.isEmpty()) return;
    liveActiveNode_ = statusText;
    if (liveHdrLbl_) {
        const bool isToolAgent = (liveRunMode_ == "tool_agent");
        liveHdrLbl_->setText(isToolAgent
                                 ? QString("● %1 · %2").arg(liveRunWorkflow_, liveActiveNode_)
                                 : QString("● 正在执行循环 · %1 · %2").arg(liveRunWorkflow_, liveActiveNode_));
    }
}

void AiCopilotPane::updateLiveStream(const QString& statusText, const QString& phase, const QString& previewText) {
    if (!statusText.isEmpty()) updateLiveStatusText(statusText);
    const bool phaseChanged = (liveStreamPhase_ != phase);
    liveStreamPhase_ = phase;
    liveStreamPreview_ = previewText;

    if (!liveStreamBox_) return;
    if (previewText.trimmed().isEmpty()) {
        liveStreamBox_->setVisible(false);
        return;
    }

    if (phaseChanged || !liveStreamBox_->isVisible()) {
        const auto& th = theme_;
        const bool isContent = (phase == "content");
        liveStreamBox_->setFixedHeight(isContent ? 240 : 148);
        liveStreamBox_->setStyleSheet(QString(
            "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:8px 10px; "
            "font-family:%4; font-size:%5; }"
        ).arg(th.surface.name(),
              isContent ? th.inkPrimary.name() : th.inkSecondary.name(),
              th.border.name(),
              isContent ? "'Microsoft YaHei UI',sans-serif" : "'Consolas','Cascadia Mono',monospace",
              isContent ? "12.5px" : "11px"));
        liveStreamBox_->setVisible(true);
    }
    liveStreamBox_->setPlainText(previewText);
    if (auto* sb = liveStreamBox_->verticalScrollBar()) {
        sb->setValue(sb->maximum());
    }
    if (scrollArea_ && scrollArea_->verticalScrollBar()) {
        auto* mainSb = scrollArea_->verticalScrollBar();
        if (mainSb->maximum() - mainSb->value() < 120) {
            mainSb->setValue(mainSb->maximum());
        }
    }
}

void AiCopilotPane::updateLivePlan(const QString& explanation, const std::vector<PlanStepItem>& items) {
    livePlanExplanation_ = explanation;
    livePlanItems_ = items;
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::showInlineHumanGate(const HumanWaitPayload& payload) {
    liveHumanGate_ = payload;
    liveActiveNode_ = (liveRunMode_ == "tool_agent")
                          ? QString("等待工具授权：%1").arg(payload.nodeLabel)
                          : QString("等待人工审阅：%1").arg(payload.nodeLabel);
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::clearInlineHumanGate() {
    if (!liveHumanGate_.has_value()) return;
    liveHumanGate_.reset();
    rebuildMessages();
}

void AiCopilotPane::finishLiveRun(const QString& status, const QString& finalDeliverable, const QString& error, const std::vector<StepRecord>& steps) {
    loopRunning_ = false;
    liveHumanGate_.reset();
    liveStreamPhase_.clear();
    liveStreamPreview_.clear();
    livePlanExplanation_.clear();
    livePlanItems_.clear();

    const bool isToolAgent = (liveRunMode_ == "tool_agent");
    ChatEntry e;
    e.id = generateId("runmsg");
    e.role = "assistant";
    e.kind = (isToolAgent && steps.empty()) ? QString("text") : QString("run");
    e.isToolRun = isToolAgent;
    e.runSteps = steps;
    const QString stTxt = (status == "completed") ? "已完成" : (status == "stopped" ? "已停止" : "运行中断");
    if (isToolAgent) {
        e.metaLine = steps.empty()
                         ? QString("%1 · %2").arg(liveRunWorkflow_, stTxt)
                         : QString("%1 · %2 次工具 · %3").arg(liveRunWorkflow_).arg(steps.size()).arg(stTxt);
    } else {
        const QString modeLabel = (liveRunMode_ == "dry_run")
                                      ? QString("空跑")
                                      : ((liveRunMode_ == "local" || liveRunMode_ == "live") ? QString("本机") : QString("沙盒"));
        e.metaLine = QString("%1 · %2 · %3 步 · %4")
                         .arg(liveRunWorkflow_, modeLabel)
                         .arg(steps.size())
                         .arg(stTxt);
    }
    if (!error.isEmpty()) {
        e.title = "执行异常";
        e.body = error;
    } else {
        e.body = finalDeliverable.trimmed().isEmpty()
                     ? (isToolAgent ? QString("工具执行完成（共 %1 次调用）。").arg(steps.size())
                                    : QString("智能体执行完成（共 %1 步）。").arg(steps.size()))
                     : finalDeliverable;
    }
    entries_.push_back(std::move(e));
    liveSteps_.clear();
    refreshSendButton();
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::setArchitectBusy(bool busy, const QString& statusText) {
    architectBusy_ = busy;
    busyStrip_->setVisible(busy);
    if (!statusText.isEmpty()) busyLbl_->setText(statusText);
    refreshSendButton();
    if (busy) scrollToBottom();
}

void AiCopilotPane::appendArchitectResult(const ArchitectResult& result, bool wasAutoApplied) {
    ChatEntry e;
    e.id = generateId("msg");
    e.role = "assistant";
    e.kind = "patch";
    e.applied = result.ok && wasAutoApplied;
    e.showUndo = e.applied;
    e.scoreBefore = result.patch.scoreBefore;
    e.scoreAfter = result.patch.scoreAfter;
    e.issues = result.patch.issues;
    if (!e.applied && result.ok && result.patch.hasGraphChanges()) e.pendingPatch = result.patch;
    const QString secStr = result.durationMs > 0 ? QString(" · %1s").arg(QString::number(result.durationMs / 1000.0, 'f', 1)) : QString();
    e.metaLine = QString("循环调整 · %1%2").arg(result.engineUsed.isEmpty() ? "AI" : result.engineUsed, secStr);
    if (!result.ok) {
        e.title = "调整未完成";
        e.body = result.error;
    } else {
        e.title = result.patch.summary.isEmpty() ? QString("已更新工作流循环") : result.patch.summary;
        e.body = result.patch.reasoning;
    }
    entries_.push_back(std::move(e));
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::appendStaticAudit(const StaticAuditReport& report, const GraphPatch& autoFixPatch) {
    ChatEntry e;
    e.id = generateId("msg");
    e.role = "assistant";
    e.kind = "audit";
    e.metaLine = "0-Token 循环与提示词体检";
    e.scoreBefore = report.score;
    e.scoreAfter = autoFixPatch.hasGraphChanges() ? autoFixPatch.scoreAfter : report.score;
    e.issues = report.issues;
    if (autoFixPatch.hasGraphChanges()) e.pendingPatch = autoFixPatch;
    e.offerAutoPolish = true;
    e.title = report.issues.empty()
                  ? QString("当前循环防火墙与契约全绿（%1 分）").arg(report.score)
                  : QString("发现 %1 项结构或提示词问题（当前 %2 分）").arg(report.issues.size()).arg(report.score);
    e.body = autoFixPatch.hasGraphChanges()
                 ? "可一键 0 费用修复防火墙/契约问题，或调用 AI 多轮深度打磨所有提示词。"
                 : "结构与防火墙完好；可点击「深度磨到完美」让 AI 进一步打磨所有节点的思考提示词。";
    entries_.push_back(std::move(e));
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::appendSystemNotice(const QString& title, const QString& detail, bool showUndo) {
    ChatEntry e;
    e.id = generateId("msg");
    e.role = "system";
    e.kind = "text";
    e.metaLine = "工作区";
    e.title = title;
    e.body = detail;
    e.showUndo = showUndo;
    entries_.push_back(std::move(e));
    rebuildMessages();
    scrollToBottom();
}

void AiCopilotPane::focusComposer() {
    if (inputEdit_) inputEdit_->setFocus();
}

void AiCopilotPane::scrollToBottom() {
    QTimer::singleShot(16, this, [this]() {
        if (scrollArea_ && scrollArea_->verticalScrollBar()) {
            scrollArea_->verticalScrollBar()->setValue(scrollArea_->verticalScrollBar()->maximum());
        }
    });
}

void AiCopilotPane::refreshSendButton() {
    if (!sendBtn_) return;
    const auto& th = theme_;
    const bool active = loopRunning_ || architectBusy_;
    sendBtn_->setIcon(renderVectorIcon(active ? IconId::Stop : IconId::ArrowUp, th.primaryBtnFg, active ? 12 : 14));
    sendBtn_->setToolTip(active ? "停止当前执行" : "发送（Enter）");
}

void AiCopilotPane::applyThemeStyles() {
    const auto& th = theme_;
    const QString bg = th.dark ? "#111113" : "#FFFFFF";
    setStyleSheet(QString("#codexThreadPane { background:%1; }").arg(bg));

    const QString ghostIcon = QString(
        "QPushButton { background:transparent; border:none; border-radius:7px; padding:0; }"
        "QPushButton:hover { background:%1; }"
    ).arg(th.surfaceHover.name());

    busyStrip_->setStyleSheet(QString("#busyCard { background:%1; border:1px solid %2; border-radius:10px; }")
                                  .arg(th.surfaceSubtle.name(), th.border.name()));
    busyLbl_->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    cancelBusyBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:6px; padding:0 10px; font-size:11.5px; }"
        "QPushButton:hover { background:%4; }"
    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name()));

    const QString compBg = th.dark ? "#18181B" : "#FAFAFB";
    composerCard_->setStyleSheet(QString("#codexComposer { background:%1; border:1px solid %2; border-radius:14px; }")
                                     .arg(compBg, th.border.name()));
    inputEdit_->setStyleSheet(QString("QPlainTextEdit { background:transparent; color:%1; border:none; font-size:13px; padding:0; }")
                                  .arg(th.inkPrimary.name()));

    plusBtn_->setIcon(renderVectorIcon(IconId::Plus, th.inkSecondary, 14));
    plusBtn_->setStyleSheet(ghostIcon);

    const QString pickerQss = QString(
        "QPushButton { background:transparent; color:%1; border:none; border-radius:7px; padding:0 8px; font-size:11.5px; font-weight:500; }"
        "QPushButton:hover { background:%2; color:%3; }"
    ).arg(th.inkSecondary.name(), th.surfaceHover.name(), th.inkPrimary.name());

    loopPickerBtn_->setIcon(renderVectorIcon(IconId::ChevronDown, th.inkMuted, 12));
    loopPickerBtn_->setStyleSheet(pickerQss);
    modePickerBtn_->setIcon(renderVectorIcon(IconId::ChevronDown, th.inkMuted, 12));
    modePickerBtn_->setStyleSheet(pickerQss);

    sendBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; border:none; border-radius:14px; padding:0; }"
        "QPushButton:hover { background:%2; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnHover.name()));
}

void AiCopilotPane::refreshComposerAttachments() {
    clearThreadLayout(attachLay_);
    const auto& th = theme_;
    const bool hasNode = nodeContextAttached_ && !selectedNodeId_.isEmpty();
    const bool any = hasNode || !attachedContext_.empty();
    attachRow_->setVisible(any);
    if (!any) return;

    auto addPill = [&](IconId icon, const QString& text, const QString& tip, bool bold, std::function<void()> onClick) {
        auto* b = new QPushButton(text, attachRow_);
        b->setFixedHeight(23);
        b->setCursor(Qt::PointingHandCursor);
        b->setToolTip(tip);
        b->setIcon(renderVectorIcon(icon, bold ? th.inkPrimary : th.inkSecondary, 12));
        b->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 8px; font-size:11px; font-weight:%4; }"
            "QPushButton:hover { background:%5; border-color:%6; }"
        ).arg(th.surface.name(), bold ? th.inkPrimary.name() : th.inkSecondary.name(), th.border.name(),
              bold ? "600" : "500", th.surfaceHover.name(), th.borderHover.name()));
        connect(b, &QPushButton::clicked, this, std::move(onClick));
        attachLay_->addWidget(b);
    };

    if (hasNode) {
        addPill(IconId::AtSign, QString("%1  ×").arg(selectedNodeLabel_), "点击移除画布节点引用", true, [this]() {
            nodeContextAttached_ = false;
            refreshComposerAttachments();
        });
        addPill(IconId::Sparkles, "对抗优化节点", "让 AI 对当前选中节点发起挑刺并优化", false, [this]() {
            const QString msg = inputEdit_->toPlainText().trimmed();
            inputEdit_->clear();
            appendUserMessage(msg.isEmpty() ? "对该节点发起对抗挑刺并升级思考积木" : msg, {}, selectedNodeLabel_);
            emit microRequested(selectedNodeId_, msg, true);
        });
    }

    for (const auto& item : attachedContext_) {
        IconId ic = IconId::Paperclip;
        QString prefix;
        if (item.kind == "folder") { ic = IconId::Folder; }
        else if (item.kind == "skill") { ic = IconId::Zap; prefix = "Skill · "; }
        else if (item.kind == "browser") { ic = IconId::Globe; prefix = "浏览器 · "; }
        else if (item.kind == "url") { ic = IconId::Globe; }
        QString lbl = item.label;
        if (lbl.size() > 26) lbl = lbl.left(25) + "…";
        addPill(ic, QString("%1%2  ×").arg(prefix, lbl),
                QString("%1\n点击移除").arg(item.value),
                item.kind == "skill",
                [this, k = item.kind, v = item.value]() { removeContextItem(k, v); });
    }
    attachLay_->addStretch(1);
}

void AiCopilotPane::rebuildMessages() {
    setUpdatesEnabled(false);
    clearThreadLayout(threadLay_);
    const auto& th = theme_;

    // Pure OpenAI Codex Desktop empty state (ZERO forced workflow clutter!)
    if (entries_.empty() && !loopRunning_) {
        threadLay_->addStretch(2);
        auto* emptyBox = new QWidget(threadBody_);
        emptyBox->setStyleSheet("background: transparent;");
        auto* el = new QVBoxLayout(emptyBox);
        el->setContentsMargins(12, 0, 12, 0);
        el->setSpacing(10);
        el->setAlignment(Qt::AlignCenter);

        auto* logo = new QLabel(emptyBox);
        logo->setFixedSize(36, 36);
        logo->setAlignment(Qt::AlignCenter);
        logo->setPixmap(renderAppLogoIcon().pixmap(36, 36));
        el->addWidget(logo, 0, Qt::AlignCenter);

        auto* title = new QLabel("有什么可以帮你？", emptyBox);
        title->setAlignment(Qt::AlignCenter);
        title->setStyleSheet(QString("font-size:18px; font-weight:600; color:%1;").arg(th.inkPrimary.name()));
        el->addWidget(title);

        if (usingWorkflow_) {
            const QString envZh = (runMode_ == "dry_run")
                                      ? QString("拓扑空跑")
                                      : ((runMode_ == "local" || runMode_ == "live") ? QString("本机环境") : QString("沙盒隔离"));
            auto* sub = new QLabel(QString("当前智能体：%1（%2）").arg(activeWorkflowName_, envZh), emptyBox);
            sub->setAlignment(Qt::AlignCenter);
            sub->setStyleSheet(QString("font-size:12px; color:%1;").arg(th.inkMuted.name()));
            el->addWidget(sub);
        }

        threadLay_->addWidget(emptyBox);
        threadLay_->addStretch(3);
        setUpdatesEnabled(true);
        return;
    }

    // Render persisted & session messages
    for (size_t idx = 0; idx < entries_.size(); ++idx) {
        const auto& e = entries_[idx];

        if (e.role == "user") {
            auto* box = new QFrame(threadBody_);
            box->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:12px; }")
                                   .arg(th.surfaceSubtle.name(), th.border.name()));
            auto* bl = new QVBoxLayout(box);
            bl->setContentsMargins(14, 10, 14, 11);
            bl->setSpacing(5);

            if (!e.metaLine.isEmpty() || !e.attachments.isEmpty()) {
                QStringList tags;
                if (!e.metaLine.isEmpty()) tags << e.metaLine;
                for (const QString& a : e.attachments) tags << QFileInfo(a).fileName();
                auto* tg = new QLabel(tags.join("  ·  "), box);
                tg->setStyleSheet(QString("font-size:11px; font-weight:500; color:%1; border:none; background:transparent;").arg(th.inkMuted.name()));
                bl->addWidget(tg);
            }
            auto* txt = new QLabel(e.body, box);
            txt->setWordWrap(true);
            txt->setTextInteractionFlags(Qt::TextSelectableByMouse);
            txt->setStyleSheet(QString("font-size:13px; color:%1; border:none; background:transparent;").arg(th.inkPrimary.name()));
            bl->addWidget(txt);
            threadLay_->addWidget(box);
            continue;
        }

        // Assistant / Run / Patch Editorial Block
        auto* turn = new QWidget(threadBody_);
        turn->setStyleSheet("background: transparent;");
        auto* tl = new QVBoxLayout(turn);
        tl->setContentsMargins(2, 0, 2, 0);
        tl->setSpacing(8);

        // Meta + optional score row
        auto* mr = new QHBoxLayout();
        mr->setContentsMargins(0, 0, 0, 0);
        mr->setSpacing(8);
        auto* ml = new QLabel(e.metaLine, turn);
        ml->setStyleSheet(QString("font-size:11px; color:%1;").arg(th.inkMuted.name()));
        mr->addWidget(ml);
        mr->addStretch(1);

        if (e.scoreBefore >= 0) {
            const QString sTxt = (e.scoreAfter >= 0 && e.scoreAfter != e.scoreBefore)
                                     ? QString("%1 → %2 分").arg(e.scoreBefore).arg(e.scoreAfter)
                                     : QString("%1 分").arg(e.scoreBefore);
            auto* sc = new QLabel(sTxt, turn);
            sc->setStyleSheet(QString("font-size:11px; font-weight:600; color:%1; background:%2; border:1px solid %3; border-radius:7px; padding:1px 8px;")
                                  .arg(th.inkPrimary.name(), th.surfaceSubtle.name(), th.borderStrong.name()));
            mr->addWidget(sc);
        }
        tl->addLayout(mr);

        // Collapsible Codex-style Execution Steps summary (Loop Run OR Default Agent Tool Calls!)
        if (e.kind == "run" && !e.runSteps.empty()) {
            const QString toggleLabel = e.isToolRun
                                            ? QString("%1  查看工具调用（%2 次）").arg(e.stepsExpanded ? "▾" : "▸").arg(e.runSteps.size())
                                            : QString("%1  查看循环执行轨迹（%2 步）").arg(e.stepsExpanded ? "▾" : "▸").arg(e.runSteps.size());
            auto* toggleBtn = new QPushButton(toggleLabel, turn);
            toggleBtn->setCursor(Qt::PointingHandCursor);
            toggleBtn->setStyleSheet(QString(
                "QPushButton { text-align:left; background:transparent; border:none; color:%1; font-size:11.5px; font-weight:500; padding:2px 0; }"
                "QPushButton:hover { color:%2; }"
            ).arg(th.inkSecondary.name(), th.inkPrimary.name()));
            connect(toggleBtn, &QPushButton::clicked, this, [this, idx]() {
                if (idx < entries_.size()) {
                    entries_[idx].stepsExpanded = !entries_[idx].stepsExpanded;
                    rebuildMessages();
                }
            });
            tl->addWidget(toggleBtn);

            if (e.stepsExpanded) {
                auto* stepCard = new QFrame(turn);
                stepCard->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:9px; }")
                                            .arg(th.surfaceSubtle.name(), th.border.name()));
                auto* cardLay = new QVBoxLayout(stepCard);
                cardLay->setContentsMargins(6, 6, 4, 6);
                cardLay->setSpacing(0);

                auto* stepScroll = new AutoFitScrollArea(320, th, stepCard);
                auto* stepBody = new QWidget(stepScroll);
                stepBody->setStyleSheet("background: transparent;");
                auto* sl = new QVBoxLayout(stepBody);
                sl->setContentsMargins(4, 2, 6, 2);
                sl->setSpacing(3);
                for (int si = 0; si < static_cast<int>(e.runSteps.size()); ++si) {
                    const auto& st = e.runSteps[si];
                    const QString fwNote = st.firewallLog.isEmpty() ? QString() : QString("  [%1]").arg(st.firewallLog.join(" / "));
                    const QString rowText = e.isToolRun
                                                ? QString("%1  %2 · %3").arg(st.status == "failed" ? "×" : "✓", st.nodeLabel, st.routedPort.isEmpty() ? "完成" : st.routedPort)
                                                : QString("%1. %2（第 %3 轮）→ %4%5").arg(si + 1).arg(st.nodeLabel).arg(st.iteration).arg(st.routedPort.isEmpty() ? "完成" : st.routedPort, fwNote);
                    auto* sb = new QPushButton(rowText, stepBody);
                    sb->setCursor(Qt::PointingHandCursor);
                    const QString rowColor = (st.status == "failed")
                                                 ? (th.dark ? QString("#F87171") : QString("#DC2626"))
                                                 : th.inkSecondary.name();
                    sb->setStyleSheet(QString(
                        "QPushButton { text-align:left; background:transparent; border:none; border-radius:6px; padding:4px 6px; font-size:11.5px; color:%1; }"
                        "QPushButton:hover { background:%2; color:%3; }"
                    ).arg(rowColor, th.surfaceHover.name(), th.inkPrimary.name()));
                    if (e.isToolRun) {
                        connect(sb, &QPushButton::clicked, this, [this, idx, si]() {
                            if (idx < entries_.size()) {
                                entries_[idx].expandedToolStepIdx = (entries_[idx].expandedToolStepIdx == si) ? -1 : si;
                                rebuildMessages();
                            }
                        });
                    } else {
                        connect(sb, &QPushButton::clicked, this, [this, nid = st.nodeId]() { emit focusStepNodeRequested(nid); });
                    }
                    sl->addWidget(sb);

                    if (e.isToolRun && e.expandedToolStepIdx == si) {
                        // Extract file path from tool input/summary so user can open it right on the right pane!
                        QString stepFile = st.rawInput.value("path").toString().trimmed();
                        if (stepFile.isEmpty()) stepFile = st.imagePath.trimmed();
                        if (stepFile.isEmpty()) {
                            const int sep = st.nodeLabel.indexOf(QStringLiteral("·"));
                            if (sep > 0) {
                                const QString cand = st.nodeLabel.mid(sep + 1).trimmed().section(' ', 0, 0);
                                if (cand.contains('.') && !cand.startsWith("http")) stepFile = cand;
                            }
                        }
                        if (!stepFile.isEmpty()) {
                            auto* openRow = new QHBoxLayout();
                            openRow->setContentsMargins(14, 0, 4, 2);
                            auto* openBtn = new QPushButton(QString("在右侧打开  %1").arg(QFileInfo(stepFile).fileName()), stepBody);
                            openBtn->setFixedHeight(22);
                            openBtn->setCursor(Qt::PointingHandCursor);
                            openBtn->setStyleSheet(QString(
                                "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:6px; padding:0 8px; font-size:11px; font-weight:500; }"
                                "QPushButton:hover { background:%4; border-color:%5; }"
                            ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
                            connect(openBtn, &QPushButton::clicked, this, [this, stepFile]() { emit openFileRequested(stepFile, 0); });
                            openRow->addWidget(openBtn);
                            openRow->addStretch(1);
                            sl->addLayout(openRow);
                        }
                        if (!st.imagePath.isEmpty()) {
                            if (auto* thumb = createScreenshotThumbCard(st.imagePath, st.nodeLabel.left(34), th, stepBody)) {
                                auto* tw = new QHBoxLayout();
                                tw->setContentsMargins(14, 2, 4, 4);
                                tw->addWidget(thumb);
                                tw->addStretch(1);
                                sl->addLayout(tw);
                            }
                        }
                        if (!st.rawOutput.trimmed().isEmpty()) {
                            auto* outLbl = new QLabel(st.rawOutput.left(1200), stepBody);
                            outLbl->setWordWrap(true);
                            outLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                            outLbl->setStyleSheet(QString("font-family:'Consolas','Cascadia Mono',monospace; font-size:11px; color:%1; background:%2; border:1px solid %3; border-radius:6px; padding:7px 9px; margin:2px 4px 4px 14px;")
                                                      .arg(th.inkSecondary.name(), th.surface.name(), th.border.name()));
                            sl->addWidget(outLbl);
                        }
                    }
                }
                stepScroll->setWidget(stepBody);
                cardLay->addWidget(stepScroll);
                tl->addWidget(stepCard);
            }

            // Compact inline visual strip (up to last 2 screenshots captured by browser_inspect / computer_use!)
            if (e.isToolRun) {
                std::vector<const StepRecord*> shotSteps;
                for (const auto& st : e.runSteps) {
                    if (!st.imagePath.isEmpty() && QFileInfo::exists(st.imagePath)) shotSteps.push_back(&st);
                }
                if (!shotSteps.empty()) {
                    auto* shotRow = new QHBoxLayout();
                    shotRow->setContentsMargins(0, 2, 0, 2);
                    shotRow->setSpacing(8);
                    const size_t start = shotSteps.size() > 2 ? (shotSteps.size() - 2) : 0;
                    for (size_t k = start; k < shotSteps.size(); ++k) {
                        if (auto* thumb = createScreenshotThumbCard(shotSteps[k]->imagePath, shotSteps[k]->nodeLabel.left(30), th, turn)) {
                            shotRow->addWidget(thumb);
                        }
                    }
                    shotRow->addStretch(1);
                    tl->addLayout(shotRow);
                }
            }
        }

        if (!e.title.isEmpty()) {
            auto* tLbl = new QLabel(e.title, turn);
            tLbl->setWordWrap(true);
            tLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
            tLbl->setStyleSheet(QString("font-size:13px; font-weight:600; color:%1;").arg(th.inkPrimary.name()));
            tl->addWidget(tLbl);
        }
        if (!e.body.isEmpty()) {
            const bool isSecondary = !(e.kind == "run" || e.kind == "text");
            auto* mdView = new MarkdownView(e.body, th, isSecondary, turn);
            connect(mdView, &MarkdownView::fileLinkActivated, this, &AiCopilotPane::openFileRequested);
            tl->addWidget(mdView);
        }

        // Run deliverable quick copy button
        if (e.kind == "run" && !e.body.isEmpty()) {
            auto* rActs = new QHBoxLayout();
            rActs->setContentsMargins(0, 2, 0, 0);
            rActs->setSpacing(6);
            auto* b = new QPushButton("复制内容", turn);
            b->setFixedHeight(25);
            b->setCursor(Qt::PointingHandCursor);
            b->setStyleSheet(QString(
                "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:7px; padding:0 9px; font-size:11px; }"
                "QPushButton:hover { background:%3; color:%4; }"
            ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
            connect(b, &QPushButton::clicked, this, [body = e.body]() { QApplication::clipboard()->setText(body); });
            rActs->addWidget(b);
            rActs->addStretch(1);
            tl->addLayout(rActs);
        }

        // Clickable audit / challenge issues
        for (const auto& iss : e.issues) {
            std::function<void()> clickCb;
            if (!iss.nodeId.isEmpty()) clickCb = [this, nid = iss.nodeId]() { emit focusNodeRequested(nid); };
            auto* row = new ThreadClickableCard(std::move(clickCb), turn);
            const QString sev = (iss.severity == "error") ? "[硬伤]" : (iss.severity == "warn" ? "[建议]" : "[优化]");
            row->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:8px; } QFrame:hover { background:%3; border-color:%4; }")
                                   .arg(th.surfaceSubtle.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
            auto* rl = new QVBoxLayout(row);
            rl->setContentsMargins(10, 8, 10, 8);
            rl->setSpacing(3);
            auto* l1 = new QLabel(QString("%1 %2").arg(sev, iss.title), row);
            l1->setWordWrap(true);
            l1->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            l1->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; border:none; background:transparent;").arg(th.inkPrimary.name()));
            auto* l2 = new QLabel(iss.suggestion.isEmpty() ? iss.reason : iss.suggestion, row);
            l2->setWordWrap(true);
            l2->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            l2->setStyleSheet(QString("font-size:11.5px; color:%1; border:none; background:transparent;").arg(th.inkSecondary.name()));
            rl->addWidget(l1);
            rl->addWidget(l2);
            tl->addWidget(row);
        }

        // Patch / Undo / Auto-polish inline buttons
        if (e.pendingPatch.has_value() || e.showUndo || e.offerAutoPolish) {
            auto* actRow = new QHBoxLayout();
            actRow->setContentsMargins(0, 2, 0, 0);
            actRow->setSpacing(6);
            if (e.pendingPatch.has_value()) {
                auto* ap = new QPushButton("应用修复", turn);
                ap->setFixedHeight(26);
                ap->setCursor(Qt::PointingHandCursor);
                ap->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:none; border-radius:7px; padding:0 12px; font-size:11.5px; font-weight:600; } QPushButton:hover { background:%3; }")
                                      .arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
                connect(ap, &QPushButton::clicked, this, [this, idx]() {
                    if (idx < entries_.size() && entries_[idx].pendingPatch.has_value()) {
                        GraphPatch p = *entries_[idx].pendingPatch;
                        entries_[idx].pendingPatch.reset();
                        entries_[idx].applied = true;
                        entries_[idx].showUndo = true;
                        emit applyPendingPatchRequested(p);
                        rebuildMessages();
                    }
                });
                actRow->addWidget(ap);
            }
            if (e.offerAutoPolish) {
                auto* pol = new QPushButton("深度磨到完美", turn);
                pol->setFixedHeight(26);
                pol->setCursor(Qt::PointingHandCursor);
                pol->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 11px; font-size:11.5px; } QPushButton:hover { background:%4; }")
                                       .arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name()));
                connect(pol, &QPushButton::clicked, this, [this]() {
                    appendUserMessage("/polish 多轮深度打磨当前循环提示词");
                    emit qualityScanRequested("", true, true);
                });
                actRow->addWidget(pol);
            }
            if (e.showUndo) {
                auto* un = new QPushButton("撤销 (Ctrl+Z)", turn);
                un->setFixedHeight(26);
                un->setCursor(Qt::PointingHandCursor);
                un->setStyleSheet(QString("QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:7px; padding:0 10px; font-size:11.5px; } QPushButton:hover { background:%3; color:%4; }")
                                      .arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
                connect(un, &QPushButton::clicked, this, &AiCopilotPane::undoRequested);
                actRow->addWidget(un);
            }
            actRow->addStretch(1);
            tl->addLayout(actRow);
        }

        threadLay_->addWidget(turn);
    }

    // Live Running Loop / Default Agent Stream Card (while executing!)
    liveHdrLbl_.clear();
    liveStreamBox_.clear();
    liveStepsScroll_.clear();
    if (loopRunning_) {
        const bool isToolAgent = (liveRunMode_ == "tool_agent");
        auto* liveCard = new QFrame(threadBody_);
        liveCard->setObjectName("liveRunCard");
        liveCard->setStyleSheet(QString("QFrame#liveRunCard { background:%1; border:1px solid %2; border-radius:11px; }")
                                    .arg(th.surfaceSubtle.name(), th.borderStrong.name()));
        auto* ll = new QVBoxLayout(liveCard);
        ll->setContentsMargins(13, 10, 13, 11);
        ll->setSpacing(6);

        const QString hdrTxt = isToolAgent
                                   ? QString("● %1 · %2").arg(liveRunWorkflow_, liveActiveNode_)
                                   : QString("● 正在执行循环 · %1 · %2").arg(liveRunWorkflow_, liveActiveNode_);
        auto* hdr = new QLabel(hdrTxt, liveCard);
        liveHdrLbl_ = hdr;
        hdr->setWordWrap(true);
        hdr->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; border:none; background:transparent;").arg(th.inkPrimary.name()));
        ll->addWidget(hdr);

        // Real-time SSE streaming output box (shows live thinking / live code / live reply word-by-word!)
        if (isToolAgent) {
            auto* sb = new QPlainTextEdit(liveCard);
            sb->setReadOnly(true);
            sb->setFrameShape(QFrame::NoFrame);
            const bool hasPreview = !liveStreamPreview_.trimmed().isEmpty();
            const bool isContent = (liveStreamPhase_ == "content");
            sb->setFixedHeight(isContent ? 240 : 148);
            sb->setStyleSheet(QString(
                "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:8px 10px; "
                "font-family:%4; font-size:%5; }"
            ).arg(th.surface.name(),
                  isContent ? th.inkPrimary.name() : th.inkSecondary.name(),
                  th.border.name(),
                  isContent ? "'Microsoft YaHei UI',sans-serif" : "'Consolas','Cascadia Mono',monospace",
                  isContent ? "12.5px" : "11px"));
            sb->setVisible(hasPreview);
            if (hasPreview) {
                sb->setPlainText(liveStreamPreview_);
                if (auto* vbar = sb->verticalScrollBar()) vbar->setValue(vbar->maximum());
            }
            liveStreamBox_ = sb;
            ll->addWidget(sb);
        }

        // Live Codex Plan Checklist (populated by update_plan)
        if (!livePlanItems_.empty()) {
            auto* planBox = new QFrame(liveCard);
            planBox->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:8px; }")
                                       .arg(th.surface.name(), th.border.name()));
            auto* pl = new QVBoxLayout(planBox);
            pl->setContentsMargins(10, 7, 10, 7);
            pl->setSpacing(3);
            if (!livePlanExplanation_.isEmpty()) {
                auto* ex = new QLabel(livePlanExplanation_, planBox);
                ex->setWordWrap(true);
                ex->setStyleSheet(QString("font-size:11px; color:%1; border:none; background:transparent;").arg(th.inkMuted.name()));
                pl->addWidget(ex);
            }
            for (const auto& item : livePlanItems_) {
                const QString mark = (item.status == "completed") ? "✓" : (item.status == "in_progress" ? "●" : "○");
                auto* il = new QLabel(QString("%1  %2").arg(mark, item.step), planBox);
                il->setWordWrap(true);
                il->setStyleSheet(QString("font-size:11.5px; font-weight:%1; color:%2; border:none; background:transparent;")
                                      .arg(item.status == "in_progress" ? "600" : "400",
                                           item.status == "completed" ? th.inkMuted.name() : th.inkPrimary.name()));
                pl->addWidget(il);
            }
            ll->addWidget(planBox);
        }

        if (!liveSteps_.empty()) {
            // Compact collapsible header + bounded scrollable step log (max 220px)
            // so long 30+ tool-call runs NEVER push the live header or earlier chat messages off-screen!
            auto* logHdrRow = new QHBoxLayout();
            logHdrRow->setContentsMargins(0, 2, 0, 0);
            logHdrRow->setSpacing(6);

            auto* logTitle = new QLabel(QString("执行日志（%1 步）").arg(liveSteps_.size()), liveCard);
            logTitle->setStyleSheet(QString("font-size:11px; font-weight:600; color:%1; border:none; background:transparent;").arg(th.inkMuted.name()));
            logHdrRow->addWidget(logTitle);
            logHdrRow->addStretch(1);

            auto* toggleLogBtn = new QPushButton(liveStepsCollapsed_ ? "展开日志 ▾" : "收起日志 ▴", liveCard);
            toggleLogBtn->setCursor(Qt::PointingHandCursor);
            toggleLogBtn->setStyleSheet(QString(
                "QPushButton { background:transparent; border:none; color:%1; font-size:11px; padding:1px 4px; }"
                "QPushButton:hover { color:%2; }"
            ).arg(th.inkMuted.name(), th.inkPrimary.name()));
            connect(toggleLogBtn, &QPushButton::clicked, this, [this]() {
                liveStepsCollapsed_ = !liveStepsCollapsed_;
                rebuildMessages();
            });
            logHdrRow->addWidget(toggleLogBtn);
            ll->addLayout(logHdrRow);

            if (!liveStepsCollapsed_) {
                auto* logFrame = new QFrame(liveCard);
                logFrame->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:8px; }")
                                            .arg(th.surface.name(), th.border.name()));
                auto* lfLay = new QVBoxLayout(logFrame);
                lfLay->setContentsMargins(8, 6, 4, 6);
                lfLay->setSpacing(0);

                auto* stepScroll = new AutoFitScrollArea(220, th, logFrame);
                liveStepsScroll_ = stepScroll;
                auto* stepHost = new QWidget(stepScroll);
                stepHost->setStyleSheet("background: transparent;");
                auto* stepLay = new QVBoxLayout(stepHost);
                stepLay->setContentsMargins(2, 0, 6, 0);
                stepLay->setSpacing(4);

                for (size_t i = 0; i < liveSteps_.size(); ++i) {
                    const auto& st = liveSteps_[i];
                    const bool failed = (st.status == "failed");
                    const QString lineTxt = isToolAgent
                                                ? QString("%1 %2 · %3").arg(failed ? "×" : "✓", st.nodeLabel, st.routedPort.isEmpty() ? "完成" : st.routedPort)
                                                : QString("✓ %1（第 %2 轮）→ %3").arg(st.nodeLabel).arg(st.iteration).arg(st.routedPort.isEmpty() ? "完成" : st.routedPort);
                    auto* sl = new QLabel(lineTxt, stepHost);
                    sl->setWordWrap(true);
                    sl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                    sl->setStyleSheet(QString("font-size:11.5px; color:%1; border:none; background:transparent;")
                                          .arg(failed ? (th.dark ? QString("#F87171") : QString("#DC2626")) : th.inkSecondary.name()));
                    stepLay->addWidget(sl);
                }

                stepScroll->setWidget(stepHost);
                lfLay->addWidget(stepScroll);
                ll->addWidget(logFrame);

                // Always keep the latest live log step visible at the bottom of the inner scroll box
                QPointer<QScrollArea> safeScroll(stepScroll);
                QTimer::singleShot(0, stepScroll, [safeScroll]() {
                    if (safeScroll && safeScroll->verticalScrollBar()) {
                        safeScroll->verticalScrollBar()->setValue(safeScroll->verticalScrollBar()->maximum());
                    }
                });
            }
        }

        // Live visual preview of the latest AI browser / desktop screenshot while running!
        if (isToolAgent) {
            for (auto rit = liveSteps_.rbegin(); rit != liveSteps_.rend(); ++rit) {
                if (!rit->imagePath.isEmpty() && QFileInfo::exists(rit->imagePath)) {
                    if (auto* thumb = createScreenshotThumbCard(rit->imagePath, QString("实况画面 · %1").arg(rit->nodeLabel.left(28)), th, liveCard)) {
                        auto* tw = new QHBoxLayout();
                        tw->setContentsMargins(0, 2, 0, 0);
                        tw->addWidget(thumb);
                        tw->addStretch(1);
                        ll->addLayout(tw);
                    }
                    break;
                }
            }
        }

        // Inline Human Gate / Tool Approval / Ask-User / Supervisor Card right inside the Codex Thread!
        if (liveHumanGate_.has_value()) {
            const auto& hg = *liveHumanGate_;
            const bool isAskUser = (hg.kind == "ask_user");
            const bool isSupervisor = (hg.kind == "supervisor");
            const bool isToolApproval = (hg.kind == "tool_approval");
            const bool isAuthCard = isToolAgent || isToolApproval;

            auto* sep = new QFrame(liveCard);
            sep->setFixedHeight(1);
            sep->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
            ll->addWidget(sep);

            const QString badgePrefix = isAskUser
                                            ? QString("等待你的操作 / 回复：")
                                            : (isSupervisor ? QString("旁侧监工介入：") : QString());
            auto* hTitle = new QLabel(
                isAuthCard
                    ? (badgePrefix + (hg.prompt.isEmpty() ? QString("请求授权：%1").arg(hg.nodeLabel) : hg.prompt))
                    : QString("人工把关：%1").arg(hg.prompt.isEmpty() ? hg.nodeLabel : hg.prompt),
                liveCard);
            hTitle->setWordWrap(true);
            hTitle->setTextInteractionFlags(Qt::TextSelectableByMouse);
            hTitle->setStyleSheet(QString("font-size:12.5px; font-weight:600; color:%1; border:none; background:transparent;").arg(th.inkPrimary.name()));
            ll->addWidget(hTitle);

            QPlainTextEdit* previewEd = nullptr;
            if (!hg.preview.trimmed().isEmpty()) {
                if (isAskUser || isSupervisor) {
                    auto* reasonLbl = new QLabel(hg.preview.trimmed(), liveCard);
                    reasonLbl->setWordWrap(true);
                    reasonLbl->setTextInteractionFlags(Qt::TextSelectableByMouse);
                    reasonLbl->setStyleSheet(QString("font-size:11.5px; color:%1; background:%2; border:1px solid %3; border-radius:8px; padding:8px 10px;")
                                                 .arg(th.inkSecondary.name(), th.surface.name(), th.border.name()));
                    ll->addWidget(reasonLbl);
                } else {
                    previewEd = new QPlainTextEdit(hg.preview, liveCard);
                    previewEd->setFixedHeight(96);
                    previewEd->setStyleSheet(QString(
                        "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:7px 10px; "
                        "font-family:'Consolas','Cascadia Mono','Microsoft YaHei UI',monospace; font-size:11.5px; }"
                    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name()));
                    if (isAuthCard) previewEd->setReadOnly(true);
                    ll->addWidget(previewEd);
                }
            }

            // Clickable multi-line wrapping quick-option cards for ask_user / supervisor
            // (stacked vertically at full width with word-wrapping QLabel so long Chinese/command options NEVER clip!)
            if (!hg.options.isEmpty()) {
                auto* optCol = new QVBoxLayout();
                optCol->setContentsMargins(0, 2, 0, 2);
                optCol->setSpacing(6);
                int optIndex = 0;
                for (const QString& opt : hg.options) {
                    const QString cleanOpt = opt.trimmed();
                    if (cleanOpt.isEmpty()) continue;
                    ++optIndex;

                    auto* optCard = new ThreadClickableCard([this, cleanOpt]() {
                        HumanDecision dec{true, cleanOpt, {}};
                        liveHumanGate_.reset();
                        rebuildMessages();
                        emit humanDecisionSubmitted(dec);
                    }, liveCard);
                    optCard->setObjectName("gateOptionCard");
                    optCard->setAttribute(Qt::WA_Hover, true);
                    optCard->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                    optCard->setToolTip(cleanOpt);
                    optCard->setStyleSheet(QString(
                        "QFrame#gateOptionCard { background:%1; border:1px solid %2; border-radius:8px; }"
                        "QFrame#gateOptionCard:hover { background:%3; border-color:%4; }"
                    ).arg(th.surface.name(), th.borderStrong.name(), th.surfaceHover.name(), th.borderHover.name()));

                    auto* cardLay = new QHBoxLayout(optCard);
                    cardLay->setContentsMargins(10, 7, 10, 7);
                    cardLay->setSpacing(8);

                    auto* idxBadge = new QLabel(QString::number(optIndex), optCard);
                    idxBadge->setFixedSize(20, 20);
                    idxBadge->setAlignment(Qt::AlignCenter);
                    idxBadge->setAttribute(Qt::WA_TransparentForMouseEvents, true);
                    idxBadge->setStyleSheet(QString(
                        "background:%1; color:%2; border:1px solid %3; border-radius:10px; font-size:11px; font-weight:600;"
                    ).arg(th.surfaceSubtle.name(), th.inkSecondary.name(), th.border.name()));
                    cardLay->addWidget(idxBadge, 0, Qt::AlignTop);

                    auto* optLbl = new QLabel(cleanOpt, optCard);
                    optLbl->setWordWrap(true);
                    optLbl->setMinimumWidth(0);
                    optLbl->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
                    optLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
                    optLbl->setStyleSheet(QString(
                        "font-size:12px; font-weight:500; color:%1; border:none; background:transparent;"
                    ).arg(th.inkPrimary.name()));
                    cardLay->addWidget(optLbl, 1);

                    auto* arrowLbl = new QLabel("→", optCard);
                    arrowLbl->setAttribute(Qt::WA_TransparentForMouseEvents, true);
                    arrowLbl->setStyleSheet(QString(
                        "font-size:12px; color:%1; border:none; background:transparent;"
                    ).arg(th.inkMuted.name()));
                    cardLay->addWidget(arrowLbl, 0, Qt::AlignVCenter);

                    optCol->addWidget(optCard);
                }
                if (optIndex > 0) {
                    ll->addLayout(optCol);
                }
            }

            auto* fbEd = new QPlainTextEdit(liveCard);
            fbEd->setFixedHeight(54);
            fbEd->setStyleSheet(QString(
                "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:7px 10px; font-size:12px; }"
                "QPlainTextEdit:focus { border-color:%4; }"
            ).arg(th.surface.name(), th.inkPrimary.name(), th.borderStrong.name(), th.borderHover.name()));
            fbEd->setPlaceholderText(isAskUser
                                         ? "输入你的回复，或说明已完成设备上/外部操作（可直接点上方快捷选项）…"
                                         : (isSupervisor
                                                ? "可选：给智能体一条新的方向或纠偏指令，点「继续执行」即可按新方向推进…"
                                                : (isAuthCard ? "可选：拒绝时填写原因或替代指引…" : "可选：写下你的修改要求或批注…")));
            ll->addWidget(fbEd);

            auto* btnRow = new QHBoxLayout();
            btnRow->setSpacing(8);
            const QString okLabel = isAskUser
                                        ? QString("回复并继续")
                                        : (isSupervisor ? QString("继续执行") : (isAuthCard ? QString("允许本次执行") : QString("通过并继续循环")));
            const QString rejLabel = isAskUser
                                         ? QString("结束本轮")
                                         : (isSupervisor ? QString("停止并总结") : (isAuthCard ? QString("拒绝") : QString("打回按意见重写")));
            auto* okBtn = new QPushButton(okLabel, liveCard);
            okBtn->setFixedHeight(28);
            okBtn->setCursor(Qt::PointingHandCursor);
            okBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:none; border-radius:7px; padding:0 14px; font-size:12px; font-weight:600; }")
                                     .arg(th.primaryBtnBg.name(), th.primaryBtnFg.name()));
            auto* rejBtn = new QPushButton(rejLabel, liveCard);
            rejBtn->setFixedHeight(28);
            rejBtn->setCursor(Qt::PointingHandCursor);
            rejBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 12px; font-size:12px; }")
                                      .arg(th.surface.name(), th.inkPrimary.name(), th.border.name()));
            connect(okBtn, &QPushButton::clicked, this, [this, previewEd, fbEd, isAuthCard]() {
                // CRITICAL (P0-B4): tool_approval MUST NOT pass read-only safety preview as editedText!
                HumanDecision dec{true, fbEd->toPlainText().trimmed(), (!isAuthCard && previewEd) ? previewEd->toPlainText() : QString()};
                liveHumanGate_.reset();
                rebuildMessages();
                emit humanDecisionSubmitted(dec);
            });
            connect(rejBtn, &QPushButton::clicked, this, [this, previewEd, fbEd, isAuthCard]() {
                HumanDecision dec{false, fbEd->toPlainText().trimmed(), (!isAuthCard && previewEd) ? previewEd->toPlainText() : QString()};
                liveHumanGate_.reset();
                rebuildMessages();
                emit humanDecisionSubmitted(dec);
            });
            btnRow->addWidget(okBtn);
            btnRow->addWidget(rejBtn);
            btnRow->addStretch(1);
            ll->addLayout(btnRow);
        }

        threadLay_->addWidget(liveCard);
    }

    threadLay_->addStretch(1);
    setUpdatesEnabled(true);
    threadBody_->update();
}

void AiCopilotPane::submitInput() {
    const QString text = inputEdit_->toPlainText().trimmed();
    if (text.isEmpty()) return;
    inputEdit_->clear();

    // 1. Explicit slash commands
    if (text.compare("/tools", Qt::CaseInsensitive) == 0) {
        appendUserMessage(text);
        emit inspectToolsRequested();
        return;
    }
    if (text.compare("/context", Qt::CaseInsensitive) == 0 ||
        text.compare("/memory", Qt::CaseInsensitive) == 0) {
        appendUserMessage(text);
        emit inspectContextRequested();
        return;
    }
    if (text.compare("/compact", Qt::CaseInsensitive) == 0) {
        appendUserMessage(text);
        emit compactContextRequested();
        return;
    }
    if (text.compare("/forget", Qt::CaseInsensitive) == 0) {
        appendUserMessage(text);
        emit forgetProjectMemoryRequested();
        return;
    }
    if (text.startsWith("/loop", Qt::CaseInsensitive)) {
        const QString instr = text.mid(5).trimmed();
        appendUserMessage(text);
        if (!instr.isEmpty()) emit macroRequested(instr);
        return;
    }
    if (text.startsWith("/audit", Qt::CaseInsensitive)) {
        appendUserMessage(text);
        emit qualityStaticAuditRequested();
        return;
    }
    if (text.startsWith("/polish", Qt::CaseInsensitive) || text.startsWith("/review", Qt::CaseInsensitive)) {
        const QString instr = text.section(' ', 1).trimmed();
        appendUserMessage(text);
        emit qualityScanRequested(instr, true, true);
        return;
    }

    // 2. If user explicitly kept an @node context pill attached -> surgical Micro node edit
    if (nodeContextAttached_ && !selectedNodeId_.isEmpty()) {
        const bool isChallenge = text.contains("挑战") || text.contains("找茬") || text.contains("挑刺");
        appendUserMessage(text, {}, selectedNodeLabel_);
        emit microRequested(selectedNodeId_, text, isChallenge);
        return;
    }

    // 3. DEFAULT (Real Harness Work!): Execute the active Agent Loop on this task!
    const auto ctxItems = attachedContext_;
    attachedContext_.clear();
    refreshComposerAttachments();
    QStringList tagLabels;
    for (const auto& c : ctxItems) {
        if (c.kind == "skill") tagLabels << ("Skill:" + c.label);
        else if (c.kind == "browser") tagLabels << ("浏览器:" + c.label);
        else if (c.kind == "url") tagLabels << ("URL:" + c.label);
        else tagLabels << c.label;
    }
    appendUserMessage(text, tagLabels);
    emit runTaskRequested(text, ctxItems);
}

} // namespace af
