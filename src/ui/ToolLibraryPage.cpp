#include "ui/ToolLibraryPage.h"
#include "core/ExtensionInstaller.h"
#include "core/McpClient.h"
#include "ui/CleanMenu.h"
#include "ui/Dialogs.h"
#include "ui/VectorIcons.h"

#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFontMetrics>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QJsonDocument>
#include <QJsonObject>
#include <QListWidget>
#include <QMessageBox>
#include <QPlainTextEdit>
#include <QPointer>
#include <QResizeEvent>
#include <QSpinBox>
#include <QStackedWidget>
#include <algorithm>

namespace af {

namespace {

void clearToolLayout(QLayout* lay) {
    if (!lay) return;
    while (QLayoutItem* it = lay->takeAt(0)) {
        if (QLayout* sub = it->layout()) {
            clearToolLayout(sub);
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

IconId categoryIconId(const QString& cat, const QString& sourceKind) {
    if (sourceKind == "custom_http") return IconId::Globe;
    if (sourceKind == "custom_shell") return IconId::Terminal;
    if (cat == "workspace") return IconId::Folder;
    if (cat == "system") return IconId::Terminal;
    if (cat == "web") return IconId::Globe;
    if (cat == "context") return IconId::Layers;
    if (cat == "mcp") return IconId::Plug;
    if (cat == "skill") return IconId::Zap;
    return IconId::Wrench;
}

QString formatApprovalGlobalZh(const QString& p) {
    if (p == "ask") return "严格审批";
    if (p == "readonly") return "只读探索";
    return "自动放行";
}

QString formatShortTime(const QString& iso) {
    if (iso.isEmpty()) return "未使用";
    const QDateTime dt = QDateTime::fromString(iso, Qt::ISODate);
    if (!dt.isValid()) return iso.left(10);
    const qint64 secs = dt.secsTo(QDateTime::currentDateTimeUtc());
    if (secs < 90) return "刚刚调用";
    if (secs < 3600) return QString("%1 分钟前").arg(secs / 60);
    if (secs < 86400) return QString("%1 小时前").arg(secs / 3600);
    return dt.toLocalTime().toString("MM-dd HH:mm");
}

QIcon makeToolSearchIcon(const QColor& color, int sizePx = 14) {
    const qreal dpr = 2.0;
    QPixmap pm(qRound(sizePx * dpr), qRound(sizePx * dpr));
    pm.setDevicePixelRatio(dpr);
    pm.fill(Qt::transparent);
    QPainter p(&pm);
    p.setRenderHint(QPainter::Antialiasing, true);
    QPen pen(color, 1.55, Qt::SolidLine, Qt::RoundCap, Qt::RoundJoin);
    p.setPen(pen);
    p.setBrush(Qt::NoBrush);
    const qreal s = sizePx / 16.0;
    p.drawEllipse(QPointF(7.0 * s, 7.0 * s), 4.6 * s, 4.6 * s);
    p.drawLine(QPointF(10.5 * s, 10.5 * s), QPointF(14.0 * s, 14.0 * s));
    return QIcon(pm);
}

// Single-line elided label
class ToolElidedLabel : public QLabel {
public:
    explicit ToolElidedLabel(const QString& text = {}, QWidget* parent = nullptr)
        : QLabel(parent), full_(text) {
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Preferred);
        setMinimumWidth(0);
    }
    void setFullText(const QString& text) {
        full_ = text;
        updateElide();
    }

protected:
    void resizeEvent(QResizeEvent* e) override {
        QLabel::resizeEvent(e);
        updateElide();
    }

private:
    void updateElide() {
        const int w = width();
        if (w <= 8) {
            QLabel::setText(full_);
            return;
        }
        QFontMetrics fm(font());
        QLabel::setText(fm.elidedText(full_, Qt::ElideRight, w));
    }
    QString full_;
};

// ==================== Custom CLI / HTTP Tool Editor Dialog (with live Test Run) ====================
class CustomToolEditorDialog : public QDialog {
public:
    CustomToolEditorDialog(const ThemePalette& theme,
                           Storage* storage,
                           LlmClient* llmClient,
                           const QString& workspaceRoot,
                           const std::optional<CustomToolRecord>& existing,
                           QWidget* parent = nullptr)
        : QDialog(parent),
          theme_(theme),
          storage_(storage),
          workspaceRoot_(workspaceRoot),
          runner_(new CodexToolRunner(llmClient, storage, this)) {
        const bool editing = existing.has_value();
        if (editing) editingId_ = existing->id;

        setWindowTitle(editing ? QString("编辑自定义工具 · %1").arg(existing->name) : QString("新建自定义工具"));
        setModal(true);
        resize(660, 720);

        const auto& th = theme_;
        setStyleSheet(QString(
            "QDialog { background:%1; color:%2; }"
            "QLabel { color:%2; background:transparent; }"
            "QLineEdit, QPlainTextEdit, QComboBox, QSpinBox {"
            "  background:%3; color:%2; border:1px solid %4; border-radius:8px; padding:6px 9px; font-size:12.5px;"
            "}"
            "QLineEdit:focus, QPlainTextEdit:focus, QComboBox:focus, QSpinBox:focus { border-color:%5; }"
        ).arg(th.dark ? QString("#14161D") : QString("#FFFFFF"),
              th.inkPrimary.name(),
              th.surfaceSubtle.name(),
              th.border.name(),
              th.borderHover.name()));

        auto* root = new QVBoxLayout(this);
        root->setContentsMargins(20, 18, 20, 16);
        root->setSpacing(12);

        auto* title = new QLabel(editing ? "编辑工具库自定义工具" : "注册新的自定义工具（无需装载，智能体可自动查询调用）", this);
        title->setStyleSheet(QString("font-size:15.5px; font-weight:700; color:%1;").arg(th.inkPrimary.name()));
        root->addWidget(title);

        auto* scroll = new QScrollArea(this);
        scroll->setWidgetResizable(true);
        scroll->setFrameShape(QFrame::NoFrame);
        scroll->setStyleSheet("QScrollArea { background:transparent; border:none; }");
        scroll->viewport()->setStyleSheet("background:transparent;");

        auto* formHost = new QWidget(scroll);
        formHost->setStyleSheet("background:transparent;");
        auto* fl = new QVBoxLayout(formHost);
        fl->setContentsMargins(0, 0, 6, 4);
        fl->setSpacing(10);

        // Row 1: name + titleZh
        auto* r1 = new QHBoxLayout();
        r1->setSpacing(10);
        auto addField = [&](QHBoxLayout* row, const QString& lbl, QWidget* w, int stretch = 1) {
            auto* col = new QVBoxLayout();
            col->setSpacing(4);
            auto* l = new QLabel(lbl, formHost);
            l->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
            col->addWidget(l);
            col->addWidget(w);
            row->addLayout(col, stretch);
        };

        nameEd_ = new QLineEdit(formHost);
        nameEd_->setPlaceholderText("例如 git_changelog（小写字母+下划线）");
        titleEd_ = new QLineEdit(formHost);
        titleEd_->setPlaceholderText("例如 Git 变更日志");
        addField(r1, "工具标识（供模型调用）*", nameEd_, 1);
        addField(r1, "中文展示名称*", titleEd_, 1);
        fl->addLayout(r1);

        // Row 2: description
        auto* descLbl = new QLabel("能力描述（智能体调用 search_tools 时据此判断是否命中）*", formHost);
        descLbl->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
        fl->addWidget(descLbl);
        descEd_ = new QPlainTextEdit(formHost);
        descEd_->setFixedHeight(58);
        descEd_->setPlaceholderText("清晰描述工具能做什么、何时使用、返回什么结果…");
        fl->addWidget(descEd_);

        // Row 3: category + tags + kind
        auto* r3 = new QHBoxLayout();
        r3->setSpacing(10);
        catCombo_ = new QComboBox(formHost);
        catCombo_->addItem("自定义工具", "custom");
        catCombo_->addItem("文件与代码", "workspace");
        catCombo_->addItem("终端与桌面", "system");
        catCombo_->addItem("联网与浏览", "web");
        catCombo_->addItem("上下文与规划", "context");

        tagsEd_ = new QLineEdit(formHost);
        tagsEd_->setPlaceholderText("逗号分隔关键词，如 git, log, 变更, release");

        kindCombo_ = new QComboBox(formHost);
        kindCombo_->addItem("本地命令 (CLI / PowerShell)", "shell");
        kindCombo_->addItem("HTTP / Webhook 接口", "http");

        addField(r3, "所属分类", catCombo_, 1);
        addField(r3, "检索关键词 (Tags)", tagsEd_, 2);
        addField(r3, "执行方式", kindCombo_, 1);
        fl->addLayout(r3);

        // Kind-specific stacked config
        kindStack_ = new QStackedWidget(formHost);

        // Page 0: Shell command
        auto* shellPage = new QWidget(kindStack_);
        auto* spl = new QVBoxLayout(shellPage);
        spl->setContentsMargins(0, 0, 0, 0);
        spl->setSpacing(4);
        auto* cmdLbl = new QLabel("PowerShell 命令模板（支持 {{参数名}} 占位符，同时注入 $env:AF_TOOL_ARGS_JSON 与 $env:AF_ARG_<名>）*", shellPage);
        cmdLbl->setWordWrap(true);
        cmdLbl->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
        cmdEd_ = new QPlainTextEdit(shellPage);
        cmdEd_->setFixedHeight(74);
        cmdEd_->setPlaceholderText("例如：git log -n {{count}} --oneline");
        spl->addWidget(cmdLbl);
        spl->addWidget(cmdEd_);
        kindStack_->addWidget(shellPage);

        // Page 1: HTTP endpoint
        auto* httpPage = new QWidget(kindStack_);
        auto* hpl = new QVBoxLayout(httpPage);
        hpl->setContentsMargins(0, 0, 0, 0);
        hpl->setSpacing(6);

        auto* hr1 = new QHBoxLayout();
        hr1->setSpacing(8);
        methodCombo_ = new QComboBox(httpPage);
        methodCombo_->addItems({"GET", "POST", "PUT", "DELETE"});
        urlEd_ = new QLineEdit(httpPage);
        urlEd_->setPlaceholderText("https://api.example.com/v1/search?q={{query}}");
        addField(hr1, "Method", methodCombo_, 0);
        addField(hr1, "请求 URL 模板（支持 {{参数名}}）*", urlEd_, 1);
        hpl->addLayout(hr1);

        auto* hdrLbl = new QLabel("Headers JSON（可选）", httpPage);
        hdrLbl->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
        headersEd_ = new QPlainTextEdit(httpPage);
        headersEd_->setFixedHeight(48);
        headersEd_->setPlaceholderText("{\"Authorization\": \"Bearer ...\"}");
        hpl->addWidget(hdrLbl);
        hpl->addWidget(headersEd_);

        auto* bodyLbl = new QLabel("请求 Body 模板（POST/PUT 可选，支持 {{参数名}}）", httpPage);
        bodyLbl->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
        bodyEd_ = new QPlainTextEdit(httpPage);
        bodyEd_->setFixedHeight(54);
        bodyEd_->setPlaceholderText("{\"query\": \"{{query}}\"}");
        hpl->addWidget(bodyLbl);
        hpl->addWidget(bodyEd_);
        kindStack_->addWidget(httpPage);

        connect(kindCombo_, &QComboBox::currentIndexChanged, this, [this](int idx) {
            kindStack_->setCurrentIndex(idx == 1 ? 1 : 0);
        });
        fl->addWidget(kindStack_);

        // Params JSON Schema + quick preset buttons
        auto* scHdr = new QHBoxLayout();
        auto* scLbl = new QLabel("输入参数 JSON Schema（标准 OpenAI Function Calling 格式）", formHost);
        scLbl->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
        scHdr->addWidget(scLbl);
        scHdr->addStretch(1);

        auto addPresetBtn = [&](const QString& text, const QString& schemaJson, const QString& sampleTestJson) {
            auto* b = new QPushButton(text, formHost);
            b->setFixedHeight(23);
            b->setCursor(Qt::PointingHandCursor);
            b->setStyleSheet(QString(
                "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 8px; font-size:11px; }"
                "QPushButton:hover { background:%3; color:%4; }"
            ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
            connect(b, &QPushButton::clicked, this, [this, schemaJson, sampleTestJson]() {
                schemaEd_->setPlainText(schemaJson);
                if (testArgsEd_->toPlainText().trimmed().isEmpty() || testArgsEd_->toPlainText().trimmed() == "{}") {
                    testArgsEd_->setPlainText(sampleTestJson);
                }
            });
            scHdr->addWidget(b);
        };
        addPresetBtn("无参数", "{\n  \"type\": \"object\",\n  \"properties\": {},\n  \"additionalProperties\": false\n}", "{}");
        addPresetBtn("单参数", "{\n  \"type\": \"object\",\n  \"properties\": {\n    \"query\": { \"type\": \"string\", \"description\": \"输入参数\" }\n  },\n  \"required\": [\"query\"],\n  \"additionalProperties\": false\n}", "{\"query\": \"test\"}");
        addPresetBtn("数量+路径", "{\n  \"type\": \"object\",\n  \"properties\": {\n    \"path\": { \"type\": \"string\", \"description\": \"相对路径\" },\n    \"count\": { \"type\": \"integer\", \"description\": \"条数上限\" }\n  },\n  \"required\": [\"count\"],\n  \"additionalProperties\": false\n}", "{\"path\": \".\", \"count\": 10}");
        fl->addLayout(scHdr);

        schemaEd_ = new QPlainTextEdit(formHost);
        schemaEd_->setFixedHeight(100);
        schemaEd_->setStyleSheet(schemaEd_->styleSheet() + " QPlainTextEdit { font-family:'Cascadia Mono','Consolas',monospace; font-size:11.5px; }");
        fl->addWidget(schemaEd_);

        // Safety + Supply mode + Timeout
        auto* r4 = new QHBoxLayout();
        r4->setSpacing(10);
        safetyCombo_ = new QComboBox(formHost);
        safetyCombo_->addItem("只读安全 (readonly)", "readonly");
        safetyCombo_->addItem("工作区写入 (workspace_write)", "workspace_write");
        safetyCombo_->addItem("高危需审批 (high_risk)", "high_risk");

        supplyCombo_ = new QComboBox(formHost);
        supplyCombo_->addItem("按需自查（推荐 · 零预装载）", false);
        supplyCombo_->addItem("常驻直连（每轮直供）", true);

        timeoutSpin_ = new QSpinBox(formHost);
        timeoutSpin_->setRange(1000, 120000);
        timeoutSpin_->setSingleStep(5000);
        timeoutSpin_->setSuffix(" ms");
        timeoutSpin_->setValue(30000);

        addField(r4, "安全等级", safetyCombo_, 1);
        addField(r4, "供给模式", supplyCombo_, 1);
        addField(r4, "超时时间", timeoutSpin_, 1);
        fl->addLayout(r4);

        // Live Test Run box
        auto* testCard = new QFrame(formHost);
        testCard->setObjectName("customToolTestBox");
        testCard->setStyleSheet(QString("#customToolTestBox { background:%1; border:1px solid %2; border-radius:10px; }")
                                    .arg(th.dark ? QString("#191C26") : QString("#F6F7FA"), th.border.name()));
        auto* tcl = new QVBoxLayout(testCard);
        tcl->setContentsMargins(12, 10, 12, 10);
        tcl->setSpacing(6);

        auto* thRow = new QHBoxLayout();
        auto* tl = new QLabel("一键试跑测试（保存前验证实际输出）", testCard);
        tl->setStyleSheet(QString("font-size:12px; font-weight:700; color:%1;").arg(th.inkPrimary.name()));
        testRunBtn_ = new QPushButton("试跑测试", testCard);
        testRunBtn_->setFixedHeight(26);
        testRunBtn_->setCursor(Qt::PointingHandCursor);
        testRunBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 12px; font-size:11.5px; font-weight:600; }"
            "QPushButton:hover { background:%4; }"
        ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name()));
        thRow->addWidget(tl);
        thRow->addStretch(1);
        thRow->addWidget(testRunBtn_);
        tcl->addLayout(thRow);

        testArgsEd_ = new QPlainTextEdit(testCard);
        testArgsEd_->setFixedHeight(42);
        testArgsEd_->setPlainText("{}");
        testArgsEd_->setPlaceholderText("测试参数 JSON，例如 {\"count\": 5}");
        testArgsEd_->setStyleSheet("QPlainTextEdit { font-family:'Cascadia Mono','Consolas',monospace; font-size:11.5px; }");
        tcl->addWidget(testArgsEd_);

        testOutEd_ = new QPlainTextEdit(testCard);
        testOutEd_->setReadOnly(true);
        testOutEd_->setFixedHeight(78);
        testOutEd_->setPlaceholderText("点击「试跑测试」后在此显示实时输出与耗时…");
        testOutEd_->setStyleSheet("QPlainTextEdit { font-family:'Cascadia Mono','Consolas',monospace; font-size:11.5px; }");
        tcl->addWidget(testOutEd_);

        fl->addWidget(testCard);
        scroll->setWidget(formHost);
        root->addWidget(scroll, 1);

        // Footer buttons
        auto* foot = new QHBoxLayout();
        errLbl_ = new QLabel(this);
        errLbl_->setStyleSheet(QString("font-size:11.5px; color:%1;").arg(th.dark ? QString("#F87171") : QString("#DC2626")));
        foot->addWidget(errLbl_, 1);

        auto* cancelBtn = new QPushButton("取消", this);
        cancelBtn->setFixedHeight(34);
        cancelBtn->setCursor(Qt::PointingHandCursor);
        cancelBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:9px; padding:0 16px; font-size:12.5px; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name()));
        connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);

        auto* saveBtn = new QPushButton(editing ? "保存修改" : "注册进工具库", this);
        saveBtn->setFixedHeight(34);
        saveBtn->setCursor(Qt::PointingHandCursor);
        saveBtn->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 18px; font-size:12.5px; font-weight:600; }"
            "QPushButton:hover { background:%3; }"
        ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
        connect(saveBtn, &QPushButton::clicked, this, [this]() { onSave(); });

        foot->addWidget(cancelBtn);
        foot->addWidget(saveBtn);
        root->addLayout(foot);

        // Populate fields
        if (editing) {
            const auto& r = *existing;
            nameEd_->setText(r.name);
            titleEd_->setText(r.titleZh);
            descEd_->setPlainText(r.description);
            const int ci = catCombo_->findData(r.category);
            if (ci >= 0) catCombo_->setCurrentIndex(ci);
            tagsEd_->setText(r.tags.join(", "));
            kindCombo_->setCurrentIndex(r.kind == "http" ? 1 : 0);
            cmdEd_->setPlainText(r.commandTemplate);
            const int mi = methodCombo_->findText(r.httpMethod.toUpper());
            if (mi >= 0) methodCombo_->setCurrentIndex(mi);
            urlEd_->setText(r.httpUrlTemplate);
            headersEd_->setPlainText(r.httpHeadersJson);
            bodyEd_->setPlainText(r.httpBodyTemplate);
            schemaEd_->setPlainText(r.paramsSchemaJson);
            const int si = safetyCombo_->findData(r.safetyLevel);
            if (si >= 0) safetyCombo_->setCurrentIndex(si);
            supplyCombo_->setCurrentIndex(r.alwaysLoaded ? 1 : 0);
            timeoutSpin_->setValue(qBound(1000, r.timeoutMs, 120000));
            origEnabled_ = r.enabled;
            origApproval_ = r.approvalOverride;
            origCreatedAt_ = r.createdAt;
        } else {
            schemaEd_->setPlainText("{\n  \"type\": \"object\",\n  \"properties\": {},\n  \"additionalProperties\": false\n}");
            headersEd_->setPlainText("{}");
        }

        connect(testRunBtn_, &QPushButton::clicked, this, [this]() { onTestRun(); });
    }

    CustomToolRecord savedRecord() const { return saved_; }

private:
    bool buildRecord(CustomToolRecord& out, QString& errOut) const {
        const QString name = nameEd_->text().trimmed();
        if (!ToolLibrary::isValidCustomToolName(name, &errOut)) return false;

        if (storage_) {
            if (const auto dup = storage_->getCustomToolByName(name)) {
                if (dup->id != editingId_) {
                    errOut = QString("工具标识 '%1' 已存在，请更换其他名称").arg(name);
                    return false;
                }
            }
        }

        const QString kind = kindCombo_->currentData().toString();
        if (kind == "shell" && cmdEd_->toPlainText().trimmed().isEmpty()) {
            errOut = "请填写 PowerShell 命令模板";
            return false;
        }
        if (kind == "http") {
            const QString u = urlEd_->text().trimmed();
            if (!u.startsWith("http://") && !u.startsWith("https://")) {
                errOut = "HTTP URL 必须以 http:// 或 https:// 开头";
                return false;
            }
            const QString h = headersEd_->toPlainText().trimmed();
            if (!h.isEmpty() && !QJsonDocument::fromJson(h.toUtf8()).isObject()) {
                errOut = "Headers 必须是合法的 JSON 对象（如 {}）";
                return false;
            }
        }
        const QString sc = schemaEd_->toPlainText().trimmed();
        if (!sc.isEmpty() && !QJsonDocument::fromJson(sc.toUtf8()).isObject()) {
            errOut = "参数 JSON Schema 不是合法的 JSON 对象";
            return false;
        }

        out.id = editingId_;
        out.name = name;
        out.titleZh = titleEd_->text().trimmed().isEmpty() ? name : titleEd_->text().trimmed();
        out.description = descEd_->toPlainText().trimmed();
        if (out.description.isEmpty()) out.description = out.titleZh;
        out.category = catCombo_->currentData().toString();
        out.tags.clear();
        for (const QString& t : tagsEd_->text().split(QRegularExpression("[,，\\s]+"), Qt::SkipEmptyParts)) {
            out.tags << t.trimmed();
        }
        out.kind = kind;
        out.commandTemplate = cmdEd_->toPlainText().trimmed();
        out.httpMethod = methodCombo_->currentText();
        out.httpUrlTemplate = urlEd_->text().trimmed();
        out.httpHeadersJson = headersEd_->toPlainText().trimmed().isEmpty() ? QString("{}") : headersEd_->toPlainText().trimmed();
        out.httpBodyTemplate = bodyEd_->toPlainText();
        out.paramsSchemaJson = sc.isEmpty() ? QString("{\"type\":\"object\",\"properties\":{}}") : sc;
        out.safetyLevel = safetyCombo_->currentData().toString();
        out.timeoutMs = timeoutSpin_->value();
        out.enabled = origEnabled_;
        out.alwaysLoaded = supplyCombo_->currentData().toBool();
        out.approvalOverride = origApproval_;
        out.createdAt = origCreatedAt_;
        return true;
    }

    void onTestRun() {
        errLbl_->clear();
        CustomToolRecord rec;
        QString err;
        if (!buildRecord(rec, err)) {
            errLbl_->setText(err);
            return;
        }
        const QString rawArgs = testArgsEd_->toPlainText().trimmed();
        QJsonObject args;
        if (!rawArgs.isEmpty()) {
            const QJsonDocument d = QJsonDocument::fromJson(rawArgs.toUtf8());
            if (!d.isObject()) {
                errLbl_->setText("测试参数必须是合法的 JSON 对象");
                return;
            }
            args = d.object();
        }
        testRunBtn_->setEnabled(false);
        testOutEd_->setPlainText("正在试跑…");
        runner_->executeCustomTool(rec, args, workspaceRoot_, [this](ToolExecResult r) {
            testRunBtn_->setEnabled(true);
            testOutEd_->setPlainText(
                QString("%1 (%2ms)\n%3")
                    .arg(r.ok ? "✓ 执行成功" : "✕ 执行失败")
                    .arg(r.durationMs)
                    .arg(r.output));
        }, "sandbox");
    }

    void onSave() {
        errLbl_->clear();
        CustomToolRecord rec;
        QString err;
        if (!buildRecord(rec, err)) {
            errLbl_->setText(err);
            return;
        }
        if (storage_) {
            saved_ = storage_->saveCustomTool(rec);
        } else {
            saved_ = rec;
        }
        accept();
    }

    ThemePalette theme_;
    Storage* storage_ = nullptr;
    QString workspaceRoot_;
    CodexToolRunner* runner_ = nullptr;
    QString editingId_;
    bool origEnabled_ = true;
    QString origApproval_ = "inherit";
    QString origCreatedAt_;
    CustomToolRecord saved_;

    QLineEdit* nameEd_ = nullptr;
    QLineEdit* titleEd_ = nullptr;
    QPlainTextEdit* descEd_ = nullptr;
    QComboBox* catCombo_ = nullptr;
    QLineEdit* tagsEd_ = nullptr;
    QComboBox* kindCombo_ = nullptr;
    QStackedWidget* kindStack_ = nullptr;
    QPlainTextEdit* cmdEd_ = nullptr;
    QComboBox* methodCombo_ = nullptr;
    QLineEdit* urlEd_ = nullptr;
    QPlainTextEdit* headersEd_ = nullptr;
    QPlainTextEdit* bodyEd_ = nullptr;
    QPlainTextEdit* schemaEd_ = nullptr;
    QComboBox* safetyCombo_ = nullptr;
    QComboBox* supplyCombo_ = nullptr;
    QSpinBox* timeoutSpin_ = nullptr;
    QPushButton* testRunBtn_ = nullptr;
    QPlainTextEdit* testArgsEd_ = nullptr;
    QPlainTextEdit* testOutEd_ = nullptr;
    QLabel* errLbl_ = nullptr;
};

} // namespace

// ==================== ToolLibraryPage ====================

ToolLibraryPage::ToolLibraryPage(Storage* storage, LlmClient* llmClient, const QString& dataDir, QWidget* parent)
    : QWidget(parent),
      storage_(storage),
      llmClient_(llmClient),
      dataDir_(dataDir) {
    setObjectName("toolLibraryPage");
    setAttribute(Qt::WA_StyledBackground, true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    // 1. Sticky Top Bar (58px — exact sibling rhythm to AgentStorePage)
    headerBar_ = new QWidget(this);
    headerBar_->setObjectName("toolLibHeaderBar");
    headerBar_->setFixedHeight(58);
    auto* hl = new QHBoxLayout(headerBar_);
    hl->setContentsMargins(24, 0, 24, 0);
    hl->setSpacing(10);

    auto* tabWrap = new QHBoxLayout();
    tabWrap->setContentsMargins(0, 0, 0, 0);
    tabWrap->setSpacing(4);

    auto makeTab = [&](const QString& label, LibraryTab tab) {
        auto* b = new QPushButton(label, headerBar_);
        b->setFixedHeight(32);
        b->setCursor(Qt::PointingHandCursor);
        connect(b, &QPushButton::clicked, this, [this, tab]() {
            if (activeTab_ == tab) return;
            activeTab_ = tab;
            rebuildTopTabs();
            rebuildContent();
        });
        tabWrap->addWidget(b);
        return b;
    };

    tabAllBtn_ = makeTab("全部工具", LibraryTab::AllTools);
    tabCustomBtn_ = makeTab("自定义工具", LibraryTab::CustomTools);
    tabMcpBtn_ = makeTab("MCP 连接", LibraryTab::McpServers);
    tabSkillsBtn_ = makeTab("Skill 技能", LibraryTab::LocalSkills);
    hl->addLayout(tabWrap);

    hl->addStretch(1);

    searchEd_ = new QLineEdit(headerBar_);
    searchEd_->setPlaceholderText("搜索工具名称、用途或关键词…");
    searchEd_->setClearButtonEnabled(true);
    searchEd_->setFixedHeight(32);
    searchEd_->setFixedWidth(252);
    searchIconAct_ = searchEd_->addAction(makeToolSearchIcon(theme_.inkMuted, 13), QLineEdit::LeadingPosition);
    connect(searchEd_, &QLineEdit::textChanged, this, [this]() { rebuildContent(); });
    hl->addWidget(searchEd_);

    ioBtn_ = new QPushButton(headerBar_);
    ioBtn_->setFixedSize(32, 32);
    ioBtn_->setCursor(Qt::PointingHandCursor);
    ioBtn_->setToolTip("导入 / 导出自定义工具 JSON");
    connect(ioBtn_, &QPushButton::clicked, this, [this]() { showImportExportMenu(ioBtn_); });
    hl->addWidget(ioBtn_);

    installExtBtn_ = new QPushButton(" 安装 MCP/Skill", headerBar_);
    installExtBtn_->setFixedHeight(32);
    installExtBtn_->setCursor(Qt::PointingHandCursor);
    installExtBtn_->setToolTip("从 GitHub 仓库（如 morluto/rea）、标准 mcp.json / server.json 或本地目录安装 MCP 服务器与 Skill");
    connect(installExtBtn_, &QPushButton::clicked, this, [this]() {
        openExtensionInstaller(activeTab_ == LibraryTab::LocalSkills ? 0 : 0);
    });
    hl->addWidget(installExtBtn_);

    createBtn_ = new QPushButton(" 新建工具", headerBar_);
    createBtn_->setFixedHeight(32);
    createBtn_->setCursor(Qt::PointingHandCursor);
    connect(createBtn_, &QPushButton::clicked, this, [this]() { openCustomToolEditor(std::nullopt); });
    hl->addWidget(createBtn_);

    backBtn_ = new QPushButton(" 返回对话", headerBar_);
    backBtn_->setFixedHeight(32);
    backBtn_->setCursor(Qt::PointingHandCursor);
    connect(backBtn_, &QPushButton::clicked, this, &ToolLibraryPage::backToChatRequested);
    hl->addWidget(backBtn_);

    root->addWidget(headerBar_);

    // 2. Main Scroll Body
    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    pageHost_ = new QWidget(scrollArea_);
    pageHost_->setObjectName("toolLibScrollHost");
    auto* outerLay = new QHBoxLayout(pageHost_);
    outerLay->setContentsMargins(24, 18, 24, 34);
    outerLay->setSpacing(0);

    centerWrap_ = new QWidget(pageHost_);
    centerWrap_->setMaximumWidth(1220);
    centerWrap_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    centerWrap_->setStyleSheet("background: transparent;");

    contentLay_ = new QVBoxLayout(centerWrap_);
    contentLay_->setContentsMargins(0, 0, 0, 0);
    contentLay_->setSpacing(16);

    outerLay->addStretch(1);
    outerLay->addWidget(centerWrap_, 100);
    outerLay->addStretch(1);

    scrollArea_->setWidget(pageHost_);
    root->addWidget(scrollArea_, 1);

    applyThemeStyles();
    refreshLibrary();
}

void ToolLibraryPage::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyThemeStyles();
    rebuildTopTabs();
    rebuildContent();
}

void ToolLibraryPage::setWorkspaceRoot(const QString& workspaceRoot) {
    workspaceRoot_ = workspaceRoot;
}

void ToolLibraryPage::setGlobalApprovalPolicy(const QString& policy) {
    globalApprovalPolicy_ = policy;
    if (isVisible()) rebuildContent();
}

void ToolLibraryPage::refreshLibrary() {
    allItems_ = ToolLibrary::listAllItems(storage_, workspaceRoot_, dataDir_);
    rebuildTopTabs();
    rebuildContent();
}

void ToolLibraryPage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const int avail = qMin(width() - 48, 1220);
    int cols = 3;
    if (avail < 680) cols = 1;
    else if (avail < 980) cols = 2;
    if (cols != lastGridCols_) {
        lastGridCols_ = cols;
        rebuildContent();
    }
}

void ToolLibraryPage::applyThemeStyles() {
    const auto& th = theme_;
    const QString pageBg = th.dark ? "#0F1014" : "#F8F9FB";
    const QString headerBg = th.dark ? "#13141A" : "#FFFFFF";
    const QString borderCol = th.dark ? "#222530" : "#EAECEF";

    setStyleSheet(QString("#toolLibraryPage { background:%1; }").arg(pageBg));
    headerBar_->setStyleSheet(QString("#toolLibHeaderBar { background:%1; border-bottom:1px solid %2; }").arg(headerBg, borderCol));
    scrollArea_->setStyleSheet(QString("QScrollArea { background:%1; border:none; }").arg(pageBg));
    scrollArea_->viewport()->setStyleSheet(QString("background:%1;").arg(pageBg));
    pageHost_->setStyleSheet(QString("#toolLibScrollHost { background:%1; }").arg(pageBg));

    if (searchIconAct_) searchIconAct_->setIcon(makeToolSearchIcon(th.inkMuted, 13));
    searchEd_->setStyleSheet(QString(
        "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:16px; padding:0 12px 0 6px; font-size:12px; }"
        "QLineEdit:focus { border-color:%4; }"
    ).arg(th.dark ? QString("#1B1D26") : QString("#F3F4F6"),
          th.inkPrimary.name(),
          th.dark ? QString("#272B38") : QString("#E6E8EE"),
          th.borderHover.name()));

    ioBtn_->setIcon(renderVectorIcon(IconId::Sliders, th.inkSecondary, 14));
    ioBtn_->setStyleSheet(QString(
        "QPushButton { background:transparent; border:1px solid %1; border-radius:9px; }"
        "QPushButton:hover { background:%2; border-color:%3; }"
    ).arg(borderCol, th.surfaceHover.name(), th.borderHover.name()));

    installExtBtn_->setIcon(renderVectorIcon(IconId::Package, th.inkPrimary, 13));
    installExtBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:0 12px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.dark ? QString("#1B1F2B") : QString("#FFFFFF"),
          th.inkPrimary.name(),
          th.borderStrong.name(),
          th.surfaceHover.name(),
          th.borderHover.name()));

    createBtn_->setIcon(renderVectorIcon(IconId::Plus, th.primaryBtnFg, 13));
    createBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 13px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));

    backBtn_->setIcon(renderVectorIcon(IconId::ChevronLeft, th.inkSecondary, 13));
    backBtn_->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:9px; padding:0 11px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%3; color:%4; border-color:%5; }"
    ).arg(th.inkSecondary.name(), borderCol, th.surfaceHover.name(), th.inkPrimary.name(), th.borderHover.name()));
}

void ToolLibraryPage::rebuildTopTabs() {
    const auto& th = theme_;
    int execCnt = 0, customCnt = 0, mcpCnt = 0, skillCnt = 0;
    for (const auto& it : allItems_) {
        if (it.sourceKind == "builtin") ++execCnt;
        else if (it.sourceKind == "custom_shell" || it.sourceKind == "custom_http") { ++execCnt; ++customCnt; }
        else if (it.sourceKind == "mcp") ++mcpCnt;
        else if (it.sourceKind == "skill") ++skillCnt;
    }

    tabAllBtn_->setText(QString("全部工具 (%1)").arg(execCnt));
    tabCustomBtn_->setText(QString("自定义工具 (%1)").arg(customCnt));
    tabMcpBtn_->setText(QString("MCP 连接 (%1)").arg(mcpCnt));
    tabSkillsBtn_->setText(QString("Skill 技能 (%1)").arg(skillCnt));

    auto styleTab = [&](QPushButton* b, bool active) {
        b->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 13px; font-size:12.5px; font-weight:%3; }"
            "QPushButton:hover { background:%4; color:%5; }"
        ).arg(active ? (th.dark ? QString("#222634") : QString("#EFF1F5")) : QString("transparent"),
              active ? th.inkPrimary.name() : th.inkSecondary.name(),
              active ? "700" : "500",
              active ? (th.dark ? QString("#262B3A") : QString("#E8EBF1")) : th.surfaceHover.name(),
              th.inkPrimary.name()));
    };
    styleTab(tabAllBtn_, activeTab_ == LibraryTab::AllTools);
    styleTab(tabCustomBtn_, activeTab_ == LibraryTab::CustomTools);
    styleTab(tabMcpBtn_, activeTab_ == LibraryTab::McpServers);
    styleTab(tabSkillsBtn_, activeTab_ == LibraryTab::LocalSkills);
}

QWidget* ToolLibraryPage::createStatusBanner() {
    const auto& th = theme_;
    const auto sum = ToolLibrary::summarize(storage_, workspaceRoot_, dataDir_);

    auto* bar = new QFrame(centerWrap_);
    bar->setObjectName("toolLibStatusBar");
    bar->setStyleSheet(QString(
        "#toolLibStatusBar { background:%1; border:1px solid %2; border-radius:14px; }"
    ).arg(th.dark ? QString("#151821") : QString("#FFFFFF"),
          th.dark ? QString("#232736") : QString("#E8EBF1")));

    auto* hl = new QHBoxLayout(bar);
    hl->setContentsMargins(18, 14, 18, 14);
    hl->setSpacing(14);

    auto* iconBox = new QLabel(bar);
    iconBox->setFixedSize(36, 36);
    iconBox->setAlignment(Qt::AlignCenter);
    iconBox->setPixmap(renderVectorPixmap(IconId::Wrench, 17, th.inkPrimary, 1.7));
    iconBox->setStyleSheet(QString("background:%1; border-radius:10px;").arg(th.surfaceSubtle.name()));
    hl->addWidget(iconBox);

    auto* textCol = new QVBoxLayout();
    textCol->setSpacing(3);

    auto* titleRow = new QHBoxLayout();
    titleRow->setSpacing(8);
    auto* tLbl = new QLabel("独立工具库 · 智能体按需自查供给", bar);
    tLbl->setStyleSheet(QString("font-size:14px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    auto* statPill = new QLabel(
        QString("已启用 %1 项（含 MCP 工具 %2） ·  按需自查 %3  ·  常驻直连 %4")
            .arg(sum.enabledExecutable)
            .arg(sum.totalMcpTools)
            .arg(sum.onDemandExecutable)
            .arg(sum.alwaysLoadedExecutable),
        bar);
    statPill->setStyleSheet(QString("font-size:11px; font-weight:600; color:%1; background:%2; border-radius:6px; padding:2px 8px;")
                                .arg(th.inkSecondary.name(), th.surfaceSubtle.name()));
    titleRow->addWidget(tLbl);
    titleRow->addWidget(statPill);
    titleRow->addStretch(1);

    auto* subLbl = new QLabel(
        "工具无需手动装载到单个智能体。所有已启用工具由智能体在运行时调用 search_tools 自主查询并动态激活，停用即全局拦截。",
        bar);
    subLbl->setWordWrap(true);
    subLbl->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));

    textCol->addLayout(titleRow);
    textCol->addWidget(subLbl);
    hl->addLayout(textCol, 1);

    auto* wsCfgBtn = new QPushButton("联网与代理设置…", bar);
    wsCfgBtn->setFixedHeight(30);
    wsCfgBtn->setCursor(Qt::PointingHandCursor);
    wsCfgBtn->setToolTip("配置 Tavily / Serper / Brave / SearXNG 联网搜索后端及外部网络代理（API Key 使用 Windows DPAPI 加密存储）");
    wsCfgBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 11px; font-size:11.5px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
    connect(wsCfgBtn, &QPushButton::clicked, this, &ToolLibraryPage::openWebSearchSettingsDialog);
    hl->addWidget(wsCfgBtn);

    auto* policyBtn = new QPushButton(QString("全局权限：%1 ▾").arg(formatApprovalGlobalZh(globalApprovalPolicy_)), bar);
    policyBtn->setFixedHeight(30);
    policyBtn->setCursor(Qt::PointingHandCursor);
    policyBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 11px; font-size:11.5px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
    connect(policyBtn, &QPushButton::clicked, this, [this, policyBtn]() { showGlobalPolicyMenu(policyBtn); });
    hl->addWidget(policyBtn);

    if (sum.alwaysLoadedExecutable > 0) {
        auto* resetBtn = new QPushButton("全部恢复按需自查", bar);
        resetBtn->setFixedHeight(30);
        resetBtn->setCursor(Qt::PointingHandCursor);
        resetBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:8px; padding:0 11px; font-size:11.5px; }"
            "QPushButton:hover { background:%3; color:%4; }"
        ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
        connect(resetBtn, &QPushButton::clicked, this, [this]() {
            ToolLibrary::setAllOnDemand(storage_);
            refreshLibrary();
            emit libraryPolicyChanged();
        });
        hl->addWidget(resetBtn);
    }

    return bar;
}

void ToolLibraryPage::rebuildContent() {
    setUpdatesEnabled(false);
    clearToolLayout(contentLay_);

    contentLay_->addWidget(createStatusBanner());

    switch (activeTab_) {
        case LibraryTab::AllTools:
            buildToolsGrid(false);
            break;
        case LibraryTab::CustomTools:
            buildToolsGrid(true);
            break;
        case LibraryTab::McpServers:
            buildMcpView();
            break;
        case LibraryTab::LocalSkills:
            buildSkillsView();
            break;
    }

    contentLay_->addStretch(1);
    setUpdatesEnabled(true);
}

void ToolLibraryPage::buildToolsGrid(bool customOnly) {
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();

    if (!customOnly) {
        auto* filterRow = new QHBoxLayout();
        filterRow->setSpacing(6);
        const std::vector<std::pair<QString, QString>> cats = {
            {"all", "全部"},
            {"workspace", "文件与代码"},
            {"system", "终端与桌面"},
            {"web", "联网与浏览"},
            {"context", "上下文与规划"},
            {"custom", "自定义工具"}
        };
        for (const auto& [key, label] : cats) {
            const bool active = (activeCategory_ == key);
            auto* pb = new QPushButton(label, centerWrap_);
            pb->setFixedHeight(28);
            pb->setCursor(Qt::PointingHandCursor);
            pb->setStyleSheet(QString(
                "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:14px; padding:0 13px; font-size:12px; font-weight:%4; }"
                "QPushButton:hover { border-color:%5; color:%6; }"
            ).arg(active ? th.inkPrimary.name() : (th.dark ? QString("#161820") : QString("#FFFFFF")),
                  active ? (th.dark ? QString("#111318") : QString("#FFFFFF")) : th.inkSecondary.name(),
                  active ? th.inkPrimary.name() : (th.dark ? QString("#252936") : QString("#E5E7EB")),
                  active ? "600" : "500",
                  th.borderHover.name(),
                  active ? (th.dark ? QString("#111318") : QString("#FFFFFF")) : th.inkPrimary.name()));
            connect(pb, &QPushButton::clicked, this, [this, key]() {
                activeCategory_ = key;
                rebuildContent();
            });
            filterRow->addWidget(pb);
        }
        filterRow->addStretch(1);
        contentLay_->addLayout(filterRow);
    }

    std::vector<ManagedToolItem> filtered;
    for (const auto& it : allItems_) {
        if (!it.schema.has_value() || it.sourceKind == "mcp_tool") continue;
        const bool isCustom = (it.sourceKind == "custom_shell" || it.sourceKind == "custom_http");
        if (customOnly && !isCustom) continue;
        if (!customOnly && activeCategory_ != "all") {
            if (activeCategory_ == "custom") {
                if (!isCustom) continue;
            } else if (it.category != activeCategory_) {
                continue;
            }
        }
        if (!q.isEmpty()) {
            const QString hay = (it.name + " " + it.titleZh + " " + it.description + " " + it.tags.join(' ') + " " + it.category).toLower();
            if (!hay.contains(q)) continue;
        }
        filtered.push_back(it);
    }

    if (filtered.empty()) {
        auto* emptyBox = new QFrame(centerWrap_);
        emptyBox->setObjectName("toolLibEmptyCard");
        emptyBox->setStyleSheet(QString("#toolLibEmptyCard { background:%1; border:1px dashed %2; border-radius:14px; }")
                                    .arg(th.dark ? QString("#151821") : QString("#FFFFFF"),
                                         th.dark ? QString("#2B3040") : QString("#D6DBE5")));
        auto* el = new QVBoxLayout(emptyBox);
        el->setContentsMargins(24, 28, 24, 28);
        el->setSpacing(10);
        el->setAlignment(Qt::AlignCenter);

        auto* msg = new QLabel(
            customOnly
                ? "还没有注册任何自定义工具。点击右上角「+ 新建工具」即可添加本地 PowerShell 命令或 HTTP/Webhook 接口，注册后智能体即可按需自查使用。"
                : "当前筛选条件下没有匹配的工具。",
            emptyBox);
        msg->setWordWrap(true);
        msg->setAlignment(Qt::AlignCenter);
        msg->setStyleSheet(QString("font-size:12.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        el->addWidget(msg);

        if (customOnly) {
            auto* addBtn = new QPushButton("+ 新建自定义工具", emptyBox);
            addBtn->setFixedHeight(32);
            addBtn->setCursor(Qt::PointingHandCursor);
            addBtn->setStyleSheet(QString(
                "QPushButton { background:%1; color:%2; border:none; border-radius:9px; padding:0 16px; font-size:12px; font-weight:600; }"
                "QPushButton:hover { background:%3; }"
            ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
            connect(addBtn, &QPushButton::clicked, this, [this]() { openCustomToolEditor(std::nullopt); });
            el->addWidget(addBtn, 0, Qt::AlignCenter);
        }
        contentLay_->addWidget(emptyBox);
        return;
    }

    auto* gridHost = new QWidget(centerWrap_);
    gridHost->setStyleSheet("background: transparent;");
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(14);
    const int cols = qMax(1, lastGridCols_);
    for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

    for (size_t i = 0; i < filtered.size(); ++i) {
        grid->addWidget(createToolCard(filtered[i]), static_cast<int>(i) / cols, static_cast<int>(i) % cols);
    }
    contentLay_->addWidget(gridHost);
}

QWidget* ToolLibraryPage::createToolCard(const ManagedToolItem& item) {
    const auto& th = theme_;
    const bool isCustom = item.customRecord.has_value();

    auto* card = new QFrame(centerWrap_);
    card->setObjectName("toolLibCard");
    card->setMinimumHeight(168);
    card->setStyleSheet(QString(
        "#toolLibCard { background:%1; border:1px solid %2; border-radius:14px; }"
        "#toolLibCard:hover { border-color:%3; }"
    ).arg(th.dark ? QString("#161820") : QString("#FFFFFF"),
          item.enabled ? (th.dark ? QString("#252936") : QString("#E8EBF1"))
                       : (th.dark ? QString("#1E2029") : QString("#EEF0F4")),
          th.borderHover.name()));

    auto* vl = new QVBoxLayout(card);
    vl->setContentsMargins(15, 13, 15, 12);
    vl->setSpacing(8);

    // Row 1: Icon + Title + monospace name + ToggleSwitch
    auto* r1 = new QHBoxLayout();
    r1->setSpacing(9);

    auto* ico = new QLabel(card);
    ico->setFixedSize(32, 32);
    ico->setAlignment(Qt::AlignCenter);
    ico->setPixmap(renderVectorPixmap(
        categoryIconId(item.category, item.sourceKind),
        15,
        item.enabled ? th.inkPrimary : th.inkMuted,
        1.65));
    ico->setStyleSheet(QString("background:%1; border-radius:9px;").arg(th.surfaceSubtle.name()));
    r1->addWidget(ico);

    auto* titleCol = new QVBoxLayout();
    titleCol->setContentsMargins(0, 0, 0, 0);
    titleCol->setSpacing(1);

    auto* titleLbl = new ToolElidedLabel(item.titleZh, card);
    titleLbl->setStyleSheet(QString("font-size:13.5px; font-weight:700; color:%1; background:transparent;")
                                .arg(item.enabled ? th.inkPrimary.name() : th.inkMuted.name()));
    auto* nameLbl = new ToolElidedLabel(item.name, card);
    nameLbl->setStyleSheet(QString("font-family:'Cascadia Mono','Consolas',monospace; font-size:10.5px; color:%1; background:transparent;")
                               .arg(th.inkMuted.name()));
    titleCol->addWidget(titleLbl);
    titleCol->addWidget(nameLbl);
    r1->addLayout(titleCol, 1);

    auto* sw = new ToggleSwitch(card);
    sw->setChecked(item.enabled);
    sw->setToolTip(item.enabled ? "已启用（点击停用，停用后智能体无法查询或调用）" : "已停用（点击重新启用）");
    sw->setColors(th.dark ? QColor("#2D3242") : QColor("#D5D9E2"),
                  th.dark ? QColor("#F4F4F5") : QColor("#18181B"),
                  th.dark ? QColor("#111318") : QColor("#FFFFFF"));
    connect(sw, &QAbstractButton::toggled, this, [this, item](bool checked) {
        if (item.customRecord.has_value()) {
            CustomToolRecord rec = *item.customRecord;
            rec.enabled = checked;
            storage_->saveCustomTool(rec);
        } else {
            auto policies = ToolLibrary::loadBuiltInPolicies(storage_);
            auto pol = policies.value(item.name);
            pol.enabled = checked;
            ToolLibrary::setBuiltInPolicy(storage_, item.name, pol);
        }
        refreshLibrary();
        emit libraryPolicyChanged();
    });
    r1->addWidget(sw, 0, Qt::AlignTop);
    vl->addLayout(r1);

    // Row 2: Description
    QString desc = item.description.trimmed();
    if (desc.size() > 74) desc = desc.left(73) + "…";
    auto* descLbl = new QLabel(desc, card);
    descLbl->setWordWrap(true);
    descLbl->setStyleSheet(QString("font-size:11.5px; line-height:1.45; color:%1; background:transparent;")
                               .arg(item.enabled ? th.inkSecondary.name() : th.inkMuted.name()));
    vl->addWidget(descLbl);

    // Row 3: Calm metadata pills
    auto* pills = new QHBoxLayout();
    pills->setSpacing(5);

    auto addPill = [&](const QString& text, const QString& fg, const QString& bg) {
        auto* p = new QLabel(text, card);
        p->setStyleSheet(QString("font-size:10.5px; font-weight:500; color:%1; background:%2; border-radius:5px; padding:2px 7px;")
                             .arg(fg, bg));
        pills->addWidget(p);
    };

    addPill(ToolLibrary::categoryLabelZh(item.category), th.inkSecondary.name(), th.surfaceSubtle.name());

    if (item.safetyLevel == "high_risk") {
        addPill("高危审批",
                th.dark ? QColor("#FCA5A5").name() : QColor("#B91C1C").name(),
                th.dark ? QString("#2E1A1E") : QString("#FEF2F2"));
    } else if (item.safetyLevel == "workspace_write") {
        addPill("工作区写入",
                th.dark ? QColor("#FCD34D").name() : QColor("#92400E").name(),
                th.dark ? QString("#2C2415") : QString("#FFFBEB"));
    } else {
        addPill("只读", th.inkSecondary.name(), th.surfaceSubtle.name());
    }

    if (isCustom) {
        addPill(item.sourceKind == "custom_http" ? "HTTP" : "CLI",
                th.dark ? QColor("#93C5FD").name() : QColor("#1D4ED8").name(),
                th.dark ? QString("#182438") : QString("#EFF6FF"));
    } else if (item.callCount > 0) {
        addPill(QString("已调用 %1 次").arg(item.callCount), th.inkMuted.name(), th.surfaceSubtle.name());
    }
    pills->addStretch(1);
    vl->addLayout(pills);

    vl->addStretch(1);

    // Row 4: Supply mode + Approval override + Detail/Edit actions
    auto* foot = new QHBoxLayout();
    foot->setSpacing(6);

    auto* modeBtn = new QPushButton(item.alwaysLoaded ? "常驻直连" : "按需自查", card);
    modeBtn->setFixedHeight(24);
    modeBtn->setCursor(Qt::PointingHandCursor);
    modeBtn->setToolTip(item.alwaysLoaded
                            ? "当前每轮直供模型，点击切换为「按需自查」（零预装载省上下文）"
                            : "当前为「按需自查」（智能体调用 search_tools 自行激活），点击可置顶为「常驻直连」");
    modeBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:6px; padding:0 8px; font-size:11px; font-weight:%4; }"
        "QPushButton:hover { border-color:%5; }"
    ).arg(item.alwaysLoaded ? (th.dark ? QString("#1D2A3F") : QString("#EFF6FF")) : QString("transparent"),
          item.alwaysLoaded ? (th.dark ? QString("#93C5FD") : QString("#1D4ED8")) : th.inkSecondary.name(),
          item.alwaysLoaded ? (th.dark ? QString("#2B4166") : QString("#BFDBFE")) : th.border.name(),
          item.alwaysLoaded ? "600" : "500",
          th.borderHover.name()));
    connect(modeBtn, &QPushButton::clicked, this, [this, item]() {
        const bool nextAlways = !item.alwaysLoaded;
        if (item.customRecord.has_value()) {
            CustomToolRecord rec = *item.customRecord;
            rec.alwaysLoaded = nextAlways;
            storage_->saveCustomTool(rec);
        } else {
            auto policies = ToolLibrary::loadBuiltInPolicies(storage_);
            auto pol = policies.value(item.name);
            pol.alwaysLoaded = nextAlways;
            ToolLibrary::setBuiltInPolicy(storage_, item.name, pol);
        }
        refreshLibrary();
        emit libraryPolicyChanged();
    });
    foot->addWidget(modeBtn);

    auto* permBtn = new QPushButton(ToolLibrary::approvalLabelZh(item.approvalOverride) + " ▾", card);
    permBtn->setFixedHeight(24);
    permBtn->setCursor(Qt::PointingHandCursor);
    permBtn->setToolTip("为此工具设置独立审批策略");
    permBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 8px; font-size:11px; }"
        "QPushButton:hover { background:%3; color:%4; }"
    ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
    connect(permBtn, &QPushButton::clicked, this, [this, item, permBtn]() {
        CleanMenu m(theme_, this);
        m.setMinCardWidth(164);
        m.addSectionTitle("单工具权限覆写");
        const std::vector<std::pair<QString, QString>> opts = {
            {"inherit", "跟随全局策略"},
            {"auto",    "强制自动放行"},
            {"ask",     "每次执行前审批"},
            {"deny",    "禁止智能体调用"}
        };
        for (const auto& [code, lbl] : opts) {
            QAction* a = m.addAction(lbl);
            a->setCheckable(true);
            a->setChecked(item.approvalOverride == code);
            connect(a, &QAction::triggered, this, [this, item, code]() {
                if (item.customRecord.has_value()) {
                    CustomToolRecord rec = *item.customRecord;
                    rec.approvalOverride = code;
                    storage_->saveCustomTool(rec);
                } else {
                    auto policies = ToolLibrary::loadBuiltInPolicies(storage_);
                    auto pol = policies.value(item.name);
                    pol.approvalOverride = code;
                    ToolLibrary::setBuiltInPolicy(storage_, item.name, pol);
                }
                refreshLibrary();
                emit libraryPolicyChanged();
            });
        }
        m.execAlignedBelow(permBtn, false, 4);
    });
    foot->addWidget(permBtn);

    foot->addStretch(1);

    if (isCustom) {
        auto* editBtn = new QPushButton("编辑", card);
        editBtn->setFixedHeight(24);
        editBtn->setCursor(Qt::PointingHandCursor);
        editBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 9px; font-size:11px; }"
            "QPushButton:hover { background:%3; color:%4; }"
        ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
        connect(editBtn, &QPushButton::clicked, this, [this, rec = *item.customRecord]() {
            openCustomToolEditor(rec);
        });
        foot->addWidget(editBtn);

        auto* delBtn = new QPushButton(card);
        delBtn->setFixedSize(24, 24);
        delBtn->setCursor(Qt::PointingHandCursor);
        delBtn->setToolTip("删除此自定义工具");
        delBtn->setIcon(renderVectorIcon(IconId::Trash, th.inkMuted, 12));
        delBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; border:1px solid %1; border-radius:6px; }"
            "QPushButton:hover { background:%2; }"
        ).arg(th.border.name(), th.surfaceHover.name()));
        connect(delBtn, &QPushButton::clicked, this, [this, rec = *item.customRecord]() {
            deleteCustomTool(rec);
        });
        foot->addWidget(delBtn);
    } else {
        auto* infoBtn = new QPushButton("Schema", card);
        infoBtn->setFixedHeight(24);
        infoBtn->setCursor(Qt::PointingHandCursor);
        infoBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 9px; font-size:11px; }"
            "QPushButton:hover { background:%3; color:%4; }"
        ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
        connect(infoBtn, &QPushButton::clicked, this, [this, item]() { openToolDetailDialog(item); });
        foot->addWidget(infoBtn);
    }

    vl->addLayout(foot);
    return card;
}

void ToolLibraryPage::buildMcpView() {
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();

    auto* hdr = new QHBoxLayout();
    hdr->setSpacing(8);
    auto* t = new QLabel("MCP 外部工具服务（零预载按需激活）", centerWrap_);
    t->setStyleSheet(QString("font-size:15px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));

    auto* installBtn = new QPushButton("+ 从 GitHub / JSON 安装", centerWrap_);
    installBtn->setFixedHeight(30);
    installBtn->setCursor(Qt::PointingHandCursor);
    installBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 13px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(installBtn, &QPushButton::clicked, this, [this]() { openExtensionInstaller(0); });

    auto* cfgBtn = new QPushButton("手动管理 MCP…", centerWrap_);
    cfgBtn->setFixedHeight(30);
    cfgBtn->setCursor(Qt::PointingHandCursor);
    cfgBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 12px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.dark ? QString("#161820") : QString("#FFFFFF"),
          th.inkPrimary.name(),
          th.dark ? QString("#252936") : QString("#E5E7EB"),
          th.surfaceHover.name(),
          th.borderHover.name()));
    connect(cfgBtn, &QPushButton::clicked, this, [this]() {
        McpManagerDialog dlg(theme_, storage_, this);
        dlg.exec();
        refreshLibrary();
        emit libraryPolicyChanged();
    });
    hdr->addWidget(t);
    hdr->addStretch(1);
    hdr->addWidget(installBtn);
    hdr->addWidget(cfgBtn);
    contentLay_->addLayout(hdr);

    const auto mcps = McpClientManager::loadServers(storage_);
    std::vector<McpServerConfig> filtered;
    for (const auto& m : mcps) {
        if (!q.isEmpty() && !(m.name + " " + m.commandOrUrl + " " + m.args + " " + m.transport + " " + m.sourceUrl).toLower().contains(q)) continue;
        filtered.push_back(m);
    }

    if (filtered.empty()) {
        auto* card = new QFrame(centerWrap_);
        card->setObjectName("toolMcpEmpty");
        card->setStyleSheet(QString("#toolMcpEmpty { background:%1; border:1px dashed %2; border-radius:14px; }")
                                .arg(th.dark ? QString("#161820") : QString("#FFFFFF"),
                                     th.dark ? QString("#2B3040") : QString("#D8DCE6")));
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(20, 24, 20, 24);
        cl->setSpacing(10);
        auto* msg = new QLabel("尚未安装 MCP 服务器。点击「+ 从 GitHub / JSON 安装」粘贴 GitHub 仓库（如 https://github.com/morluto/rea）或标准 mcpServers JSON，同步后所有工具会以零预载方式接入智能体。", card);
        msg->setWordWrap(true);
        msg->setStyleSheet(QString("font-size:12.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        cl->addWidget(msg);
        contentLay_->addWidget(card);
        return;
    }

    auto* gridHost = new QWidget(centerWrap_);
    gridHost->setStyleSheet("background: transparent;");
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(14);
    const int cols = qMax(1, qMin(2, lastGridCols_));
    for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

    for (size_t i = 0; i < filtered.size(); ++i) {
        const auto& m = filtered[i];
        const auto cachedTools = McpClientManager::loadCachedTools(storage_, m.id);
        const auto rt = McpClientManager::instance().runtimeState(m.id);

        auto* card = new QFrame(gridHost);
        card->setObjectName("toolMcpCard");
        card->setStyleSheet(QString(
            "#toolMcpCard { background:%1; border:1px solid %2; border-radius:14px; }"
            "#toolMcpCard:hover { border-color:%3; }"
        ).arg(th.dark ? QString("#161820") : QString("#FFFFFF"),
              th.dark ? QString("#252936") : QString("#E8EBF1"),
              th.borderHover.name()));
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(15, 13, 15, 12);
        cl->setSpacing(8);

        // Row 1: Icon + Name + ToggleSwitch
        auto* r1 = new QHBoxLayout();
        r1->setSpacing(9);
        auto* ic = new QLabel(card);
        ic->setFixedSize(30, 30);
        ic->setAlignment(Qt::AlignCenter);
        ic->setPixmap(renderVectorPixmap(IconId::Plug, 14, m.enabled ? th.inkPrimary : th.inkMuted, 1.65));
        ic->setStyleSheet(QString("background:%1; border-radius:8px;").arg(th.surfaceSubtle.name()));
        auto* nm = new ToolElidedLabel(m.name, card);
        nm->setStyleSheet(QString("font-size:14px; font-weight:700; color:%1; background:transparent;")
                              .arg(m.enabled ? th.inkPrimary.name() : th.inkMuted.name()));
        auto* sw = new ToggleSwitch(card);
        sw->setChecked(m.enabled);
        sw->setColors(th.dark ? QColor("#2D3242") : QColor("#D5D9E2"),
                      th.dark ? QColor("#F4F4F5") : QColor("#18181B"),
                      th.dark ? QColor("#111318") : QColor("#FFFFFF"));
        connect(sw, &QAbstractButton::toggled, this, [this, sid = m.id](bool checked) {
            auto all = McpClientManager::loadServers(storage_);
            for (auto& s : all) {
                if (s.id == sid) { s.enabled = checked; break; }
            }
            if (!checked) McpClientManager::instance().disconnectServer(sid);
            McpClientManager::saveServers(storage_, all);
            refreshLibrary();
            emit libraryPolicyChanged();
        });
        r1->addWidget(ic);
        r1->addWidget(nm, 1);
        r1->addWidget(sw);
        cl->addLayout(r1);

        // Row 2: Command / URL + optional GitHub provenance
        const QString cmdLine = m.args.isEmpty()
                                    ? QString("%1 · %2").arg(m.transport.toUpper(), m.commandOrUrl)
                                    : QString("%1 · %2 %3").arg(m.transport.toUpper(), m.commandOrUrl, m.args);
        auto* tgt = new ToolElidedLabel(cmdLine, card);
        tgt->setToolTip(cmdLine);
        tgt->setStyleSheet(QString("font-family:'Cascadia Mono','Consolas',monospace; font-size:11px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        cl->addWidget(tgt);

        // Row 3: Status & metadata pills
        auto* pills = new QHBoxLayout();
        pills->setSpacing(6);
        QString statusTxt, stFg, stBg;
        if (rt.status == "error") {
            statusTxt = "连接失败";
            stFg = th.dark ? QString("#FCA5A5") : QString("#B91C1C");
            stBg = th.dark ? QString("#2E1A1E") : QString("#FEF2F2");
        } else if (rt.status == "connected") {
            statusTxt = QString("已连接 · %1 工具").arg(cachedTools.size());
            stFg = th.dark ? QString("#6EE7B7") : QString("#059669");
            stBg = th.dark ? QString("#132A23") : QString("#ECFDF5");
        } else if (!cachedTools.empty()) {
            statusTxt = QString("已缓存 · %1 工具（按需）").arg(cachedTools.size());
            stFg = th.dark ? QString("#93C5FD") : QString("#1D4ED8");
            stBg = th.dark ? QString("#182438") : QString("#EFF6FF");
        } else {
            statusTxt = "未同步工具";
            stFg = th.inkMuted.name();
            stBg = th.surfaceSubtle.name();
        }
        auto* stPill = new QLabel(statusTxt, card);
        if (!rt.lastError.isEmpty()) stPill->setToolTip(rt.lastError);
        stPill->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:%2; border-radius:5px; padding:2px 7px;").arg(stFg, stBg));
        pills->addWidget(stPill);

        if (!m.sourceUrl.isEmpty()) {
            const QString srcTag = m.sourceUrl.contains("github.com", Qt::CaseInsensitive) ? "GitHub"
                                 : (m.sourceUrl == "json" ? "JSON" : "本地");
            auto* sp = new QLabel(srcTag, card);
            sp->setToolTip(m.sourceUrl);
            sp->setStyleSheet(QString("font-size:10.5px; color:%1; background:%2; border-radius:5px; padding:2px 7px;")
                                  .arg(th.inkSecondary.name(), th.surfaceSubtle.name()));
            pills->addWidget(sp);
        }
        pills->addStretch(1);
        cl->addLayout(pills);

        // Row 4: Action bar (Sync Tools | View Tools | Approval Policy | Delete)
        auto* foot = new QHBoxLayout();
        foot->setSpacing(6);
        const QString ghostBtnQss = QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 9px; font-size:11px; }"
            "QPushButton:hover { background:%3; color:%4; border-color:%5; }"
        ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name(), th.borderHover.name());

        auto* syncBtn = new QPushButton("同步工具", card);
        syncBtn->setFixedHeight(25);
        syncBtn->setCursor(Qt::PointingHandCursor);
        syncBtn->setStyleSheet(ghostBtnQss);
        connect(syncBtn, &QPushButton::clicked, this, [this, srv = m, syncBtn]() {
            syncBtn->setEnabled(false);
            syncBtn->setText("同步中…");
            QPointer<ToolLibraryPage> guard(this);
            McpClientManager::instance().syncServerTools(storage_, srv, [guard, srv](McpSyncResult r) {
                if (!guard) return;
                guard->refreshLibrary();
                emit guard->libraryPolicyChanged();
                if (!r.ok) {
                    QMessageBox::warning(guard, QString("MCP 同步失败 · %1").arg(srv.name), r.error);
                }
            });
        });
        foot->addWidget(syncBtn);

        auto* viewToolsBtn = new QPushButton(QString("查看工具 (%1)").arg(cachedTools.size()), card);
        viewToolsBtn->setFixedHeight(25);
        viewToolsBtn->setCursor(Qt::PointingHandCursor);
        viewToolsBtn->setStyleSheet(ghostBtnQss);
        connect(viewToolsBtn, &QPushButton::clicked, this, [this, srv = m]() { openMcpServerToolsDialog(srv); });
        foot->addWidget(viewToolsBtn);

        auto* permBtn = new QPushButton(ToolLibrary::approvalLabelZh(m.approvalOverride) + " ▾", card);
        permBtn->setFixedHeight(25);
        permBtn->setCursor(Qt::PointingHandCursor);
        permBtn->setStyleSheet(ghostBtnQss);
        connect(permBtn, &QPushButton::clicked, this, [this, sid = m.id, curOv = m.approvalOverride, permBtn]() {
            CleanMenu menu(theme_, this);
            menu.setMinCardWidth(156);
            menu.addSectionTitle("MCP 工具默认权限");
            const std::vector<std::pair<QString, QString>> opts = {
                {"inherit", "跟随全局策略"},
                {"auto",    "自动放行非高危"},
                {"ask",     "每次调用审批"},
                {"deny",    "禁止智能体调用"}
            };
            for (const auto& [code, lbl] : opts) {
                QAction* a = menu.addAction(lbl);
                a->setCheckable(true);
                a->setChecked(curOv == code);
                connect(a, &QAction::triggered, this, [this, sid, code]() {
                    auto all = McpClientManager::loadServers(storage_);
                    for (auto& s : all) {
                        if (s.id == sid) { s.approvalOverride = code; break; }
                    }
                    McpClientManager::saveServers(storage_, all);
                    refreshLibrary();
                    emit libraryPolicyChanged();
                });
            }
            menu.execAlignedBelow(permBtn, false, 4);
        });
        foot->addWidget(permBtn);
        foot->addStretch(1);

        auto* delBtn = new QPushButton(card);
        delBtn->setFixedSize(25, 25);
        delBtn->setCursor(Qt::PointingHandCursor);
        delBtn->setToolTip("卸载并删除此 MCP 连接器");
        delBtn->setIcon(renderVectorIcon(IconId::Trash, th.inkMuted, 12));
        delBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; border:1px solid %1; border-radius:6px; }"
            "QPushButton:hover { background:%2; }"
        ).arg(th.border.name(), th.surfaceHover.name()));
        connect(delBtn, &QPushButton::clicked, this, [this, srv = m]() {
            if (QMessageBox::question(this, "删除 MCP 连接",
                                      QString("确认移除 MCP 服务器「%1」及其缓存的工具索引？").arg(srv.name),
                                      QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) return;
            McpClientManager::instance().disconnectServer(srv.id);
            McpClientManager::removeCachedToolsForServer(storage_, srv.id);
            auto all = McpClientManager::loadServers(storage_);
            all.erase(std::remove_if(all.begin(), all.end(), [&](const McpServerConfig& s) { return s.id == srv.id; }), all.end());
            McpClientManager::saveServers(storage_, all);
            refreshLibrary();
            emit libraryPolicyChanged();
        });
        foot->addWidget(delBtn);

        cl->addLayout(foot);
        grid->addWidget(card, static_cast<int>(i) / cols, static_cast<int>(i) % cols);
    }
    contentLay_->addWidget(gridHost);
}

void ToolLibraryPage::buildSkillsView() {
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();

    const auto skills = discoverAvailableSkills(workspaceRoot_, dataDir_);
    std::vector<SkillEntry> filtered;
    for (const auto& sk : skills) {
        if (!q.isEmpty() && !(sk.name + " " + sk.description + " " + sk.source + " " + sk.sourceUrl).toLower().contains(q)) continue;
        filtered.push_back(sk);
    }

    auto* hdr = new QHBoxLayout();
    hdr->setSpacing(8);
    auto* t = new QLabel("已安装 & 本地发现的 Skill 技能（智能体按需读取 SKILL.md）", centerWrap_);
    t->setStyleSheet(QString("font-size:15px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    auto* cnt = new QLabel(QString("%1 个就绪").arg(filtered.size()), centerWrap_);
    cnt->setStyleSheet(QString("font-size:11px; color:%1; background:%2; border:1px solid %3; border-radius:9px; padding:2px 9px;")
                           .arg(th.inkSecondary.name(), th.surface.name(), th.border.name()));
    auto* addSkillBtn = new QPushButton("+ 安装 Skill / GitHub 仓库", centerWrap_);
    addSkillBtn->setFixedHeight(30);
    addSkillBtn->setCursor(Qt::PointingHandCursor);
    addSkillBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 13px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(addSkillBtn, &QPushButton::clicked, this, [this]() { openExtensionInstaller(0); });

    hdr->addWidget(t);
    hdr->addWidget(cnt);
    hdr->addStretch(1);
    hdr->addWidget(addSkillBtn);
    contentLay_->addLayout(hdr);

    if (filtered.empty()) {
        auto* emp = new QLabel("暂未发现匹配的 Skill。点击右上角「+ 安装 Skill / GitHub 仓库」可从 GitHub 或本地目录一键安装。", centerWrap_);
        emp->setWordWrap(true);
        emp->setStyleSheet(QString("font-size:12.5px; color:%1; padding:18px 0; background:transparent;").arg(th.inkMuted.name()));
        contentLay_->addWidget(emp);
        return;
    }

    auto* gridHost = new QWidget(centerWrap_);
    gridHost->setStyleSheet("background: transparent;");
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 0, 0, 0);
    grid->setHorizontalSpacing(14);
    grid->setVerticalSpacing(14);
    const int cols = qMax(1, lastGridCols_);
    for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

    const QString installedRoot = QDir::cleanPath(QFileInfo(QDir(dataDir_).filePath("skills")).absoluteFilePath()).toLower() + "/";

    for (size_t i = 0; i < filtered.size(); ++i) {
        const auto& sk = filtered[i];
        const bool canUninstall = !dataDir_.trimmed().isEmpty() &&
                                  QDir::cleanPath(QFileInfo(sk.filePath).absoluteFilePath()).toLower().startsWith(installedRoot);

        auto* card = new QFrame(gridHost);
        card->setObjectName("toolSkillCard");
        card->setStyleSheet(QString(
            "#toolSkillCard { background:%1; border:1px solid %2; border-radius:14px; }"
            "#toolSkillCard:hover { border-color:%3; }"
        ).arg(th.dark ? QString("#161820") : QString("#FFFFFF"),
              th.dark ? QString("#252936") : QString("#E8EBF1"),
              th.borderHover.name()));
        auto* cl = new QVBoxLayout(card);
        cl->setContentsMargins(15, 13, 15, 12);
        cl->setSpacing(6);

        auto* r1 = new QHBoxLayout();
        auto* ic = new QLabel(card);
        ic->setFixedSize(28, 28);
        ic->setAlignment(Qt::AlignCenter);
        ic->setPixmap(renderVectorPixmap(IconId::Zap, 14, th.inkPrimary, 1.6));
        ic->setStyleSheet(QString("background:%1; border-radius:8px;").arg(th.surfaceSubtle.name()));
        auto* nm = new ToolElidedLabel(sk.name, card);
        nm->setStyleSheet(QString("font-size:13.5px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        auto* src = new QLabel(sk.source, card);
        src->setStyleSheet(QString("font-size:10.5px; font-weight:600; color:%1; background:%2; border-radius:5px; padding:2px 7px;")
                               .arg(canUninstall ? (th.dark ? QString("#6EE7B7") : QString("#059669")) : th.inkSecondary.name(),
                                    canUninstall ? (th.dark ? QString("#132A23") : QString("#ECFDF5")) : th.surfaceSubtle.name()));
        r1->addWidget(ic);
        r1->addWidget(nm, 1);
        r1->addWidget(src);
        cl->addLayout(r1);

        QString desc = sk.description.trimmed().isEmpty() ? sk.filePath : sk.description.trimmed();
        if (desc.size() > 84) desc = desc.left(83) + "…";
        auto* dl = new QLabel(desc, card);
        dl->setWordWrap(true);
        dl->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        cl->addWidget(dl);
        cl->addStretch(1);

        auto* pathL = new ToolElidedLabel(sk.sourceUrl.isEmpty() ? sk.filePath : sk.sourceUrl, card);
        pathL->setToolTip(sk.filePath);
        pathL->setStyleSheet(QString("font-family:'Cascadia Mono','Consolas',monospace; font-size:10.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        cl->addWidget(pathL);

        auto* foot = new QHBoxLayout();
        foot->setSpacing(6);
        auto* viewBtn = new QPushButton("查看指令", card);
        viewBtn->setFixedHeight(24);
        viewBtn->setCursor(Qt::PointingHandCursor);
        viewBtn->setStyleSheet(QString(
            "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 9px; font-size:11px; }"
            "QPushButton:hover { background:%3; color:%4; }"
        ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name(), th.inkPrimary.name()));
        connect(viewBtn, &QPushButton::clicked, this, [this, sk]() { openSkillViewerDialog(sk); });
        foot->addWidget(viewBtn);
        foot->addStretch(1);

        if (canUninstall) {
            auto* unBtn = new QPushButton("卸载", card);
            unBtn->setFixedHeight(24);
            unBtn->setCursor(Qt::PointingHandCursor);
            unBtn->setStyleSheet(QString(
                "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 9px; font-size:11px; }"
                "QPushButton:hover { background:%3; }"
            ).arg(th.dark ? QString("#FCA5A5") : QString("#DC2626"), th.border.name(), th.surfaceHover.name()));
            connect(unBtn, &QPushButton::clicked, this, [this, sk]() {
                if (QMessageBox::question(this, "卸载 Skill",
                                          QString("确认卸载已安装的 Skill「%1」？\n将删除目录：%2")
                                              .arg(sk.name, QFileInfo(sk.filePath).absolutePath()),
                                          QMessageBox::Yes | QMessageBox::No) != QMessageBox::Yes) return;
                QString err;
                if (!ExtensionInstaller::uninstallSkill(dataDir_, sk.filePath, &err)) {
                    QMessageBox::warning(this, "卸载失败", err);
                    return;
                }
                refreshLibrary();
                emit libraryPolicyChanged();
            });
            foot->addWidget(unBtn);
        }
        cl->addLayout(foot);

        grid->addWidget(card, static_cast<int>(i) / cols, static_cast<int>(i) % cols);
    }
    contentLay_->addWidget(gridHost);
}

void ToolLibraryPage::openExtensionInstaller(int initialTab) {
    ExtensionInstallDialog dlg(theme_, storage_, dataDir_, initialTab, this);
    if (dlg.exec() == QDialog::Accepted || dlg.installedAnything()) {
        refreshLibrary();
        emit libraryPolicyChanged();
    }
}

void ToolLibraryPage::openMcpServerToolsDialog(const McpServerConfig& srv) {
    const auto& th = theme_;
    QDialog dlg(this);
    dlg.setWindowTitle(QString("MCP 工具清单 · %1").arg(srv.name));
    dlg.resize(820, 560);
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.dark ? QString("#14161D") : QString("#FFFFFF"), th.inkPrimary.name()));

    auto* vl = new QVBoxLayout(&dlg);
    vl->setContentsMargins(18, 16, 18, 16);
    vl->setSpacing(10);

    const auto allTools = McpClientManager::loadCachedTools(storage_, srv.id);

    auto* topRow = new QHBoxLayout();
    auto* hdrLbl = new QLabel(QString("%1 · 共 %2 个按需工具（调用名格式：mcp__%3__<tool>）")
                                  .arg(srv.name)
                                  .arg(allTools.size())
                                  .arg(McpClientManager::sanitizeIdentifier(srv.name)),
                              &dlg);
    hdrLbl->setStyleSheet(QString("font-size:13.5px; font-weight:700; color:%1;").arg(th.inkPrimary.name()));
    auto* filterEd = new QLineEdit(&dlg);
    filterEd->setPlaceholderText("按工具名或描述筛选…");
    filterEd->setFixedWidth(220);
    filterEd->setStyleSheet(QString("QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:5px 9px; font-size:12px; }")
                                .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    topRow->addWidget(hdrLbl, 1);
    topRow->addWidget(filterEd);
    vl->addLayout(topRow);

    auto* split = new QHBoxLayout();
    split->setSpacing(12);

    auto* listW = new QListWidget(&dlg);
    listW->setMinimumWidth(260);
    listW->setStyleSheet(QString(
        "QListWidget { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:4px; font-size:12px; outline:none; }"
        "QListWidget::item { padding:6px 8px; border-radius:6px; }"
        "QListWidget::item:selected { background:%4; font-weight:600; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name()));

    auto* rightCol = new QVBoxLayout();
    auto* schemaView = new QPlainTextEdit(&dlg);
    schemaView->setReadOnly(true);
    schemaView->setStyleSheet(QString(
        "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:9px; "
        "font-family:'Cascadia Mono','Consolas',monospace; font-size:11.5px; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    rightCol->addWidget(schemaView, 3);

    auto* testRow = new QHBoxLayout();
    auto* argsEd = new QLineEdit("{}", &dlg);
    argsEd->setPlaceholderText("试调参数 JSON，例如 {}");
    argsEd->setStyleSheet(QString("QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:5px 8px; font-family:Consolas,monospace; font-size:11.5px; }")
                              .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    auto* runTestBtn = new QPushButton("实时试调", &dlg);
    runTestBtn->setFixedHeight(28);
    runTestBtn->setCursor(Qt::PointingHandCursor);
    runTestBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:none; border-radius:7px; padding:0 12px; font-size:11.5px; font-weight:600; }")
                                  .arg(th.primaryBtnBg.name(), th.primaryBtnFg.name()));
    testRow->addWidget(argsEd, 1);
    testRow->addWidget(runTestBtn);
    rightCol->addLayout(testRow);

    auto* testOut = new QPlainTextEdit(&dlg);
    testOut->setReadOnly(true);
    testOut->setFixedHeight(110);
    testOut->setPlaceholderText("点击「实时试调」查看 MCP 服务器实时返回结果…");
    testOut->setStyleSheet(schemaView->styleSheet());
    rightCol->addWidget(testOut, 1);

    split->addWidget(listW, 2);
    split->addLayout(rightCol, 3);
    vl->addLayout(split, 1);

    std::vector<McpCachedTool> shown;
    auto rebuildList = [&](const QString& kw) {
        shown.clear();
        listW->clear();
        const QString low = kw.trimmed().toLower();
        for (const auto& t : allTools) {
            if (!low.isEmpty() && !(t.toolName + " " + t.description).toLower().contains(low)) continue;
            shown.push_back(t);
            listW->addItem(t.toolName);
        }
        if (listW->count() > 0) listW->setCurrentRow(0);
        else schemaView->setPlainText(allTools.empty() ? "尚未同步工具列表，请先点击 MCP 卡片上的「同步工具」。" : "无匹配工具。");
    };

    connect(filterEd, &QLineEdit::textChanged, &dlg, rebuildList);
    connect(listW, &QListWidget::currentRowChanged, &dlg, [&](int row) {
        if (row < 0 || row >= static_cast<int>(shown.size())) return;
        const auto& t = shown[static_cast<size_t>(row)];
        QJsonObject obj{
            {"qualifiedName", t.qualifiedName},
            {"originalToolName", t.toolName},
            {"safetyLevel", t.safetyLevel},
            {"description", t.description},
            {"inputSchema", t.inputSchema}
        };
        schemaView->setPlainText(QString::fromUtf8(QJsonDocument(obj).toJson(QJsonDocument::Indented)));
    });
    connect(runTestBtn, &QPushButton::clicked, &dlg, [&]() {
        const int row = listW->currentRow();
        if (row < 0 || row >= static_cast<int>(shown.size())) return;
        const auto& t = shown[static_cast<size_t>(row)];
        const QJsonDocument d = QJsonDocument::fromJson(argsEd->text().toUtf8());
        if (!d.isObject()) {
            testOut->setPlainText("错误：参数必须是合法 JSON 对象，例如 {}");
            return;
        }
        runTestBtn->setEnabled(false);
        testOut->setPlainText(QString("正在调用 %1 / %2 …").arg(srv.name, t.toolName));
        QPointer<QPlainTextEdit> outGuard(testOut);
        QPointer<QPushButton> btnGuard(runTestBtn);
        McpClientManager::instance().callTool(
            storage_, srv.id, t.toolName, d.object(), workspaceRoot_, dataDir_,
            [outGuard, btnGuard](ToolExecResult r) {
                if (btnGuard) btnGuard->setEnabled(true);
                if (outGuard) {
                    outGuard->setPlainText(QString("[%1 | %2ms]\n%3")
                                               .arg(r.ok ? "OK" : "ERROR")
                                               .arg(r.durationMs)
                                               .arg(r.output));
                }
            });
    });

    rebuildList({});
    dlg.exec();
}

void ToolLibraryPage::openSkillViewerDialog(const SkillEntry& sk) {
    const auto& th = theme_;
    QDialog dlg(this);
    dlg.setWindowTitle(QString("Skill 指令 · %1").arg(sk.name));
    dlg.resize(700, 540);
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.dark ? QString("#14161D") : QString("#FFFFFF"), th.inkPrimary.name()));

    auto* vl = new QVBoxLayout(&dlg);
    vl->setContentsMargins(18, 16, 18, 16);
    vl->setSpacing(10);

    auto* h = new QLabel(QString("%1  [%2]").arg(sk.name, sk.source), &dlg);
    h->setStyleSheet(QString("font-size:15px; font-weight:700; color:%1;").arg(th.inkPrimary.name()));
    auto* p = new QLabel(sk.filePath + (sk.sourceUrl.isEmpty() ? QString() : QString("\n来源：%1").arg(sk.sourceUrl)), &dlg);
    p->setWordWrap(true);
    p->setTextInteractionFlags(Qt::TextSelectableByMouse);
    p->setStyleSheet(QString("font-family:'Cascadia Mono','Consolas',monospace; font-size:11px; color:%1;").arg(th.inkMuted.name()));
    vl->addWidget(h);
    vl->addWidget(p);

    auto* ed = new QPlainTextEdit(&dlg);
    ed->setReadOnly(true);
    ed->setStyleSheet(QString(
        "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:10px; "
        "font-family:'Cascadia Mono','Consolas','Microsoft YaHei UI',monospace; font-size:12px; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    QFile f(sk.filePath);
    if (f.open(QIODevice::ReadOnly)) {
        ed->setPlainText(QString::fromUtf8(f.readAll()));
    } else {
        ed->setPlainText("无法读取文件：" + sk.filePath);
    }
    vl->addWidget(ed, 1);

    auto* closeBtn = new QPushButton("关闭", &dlg);
    closeBtn->setFixedHeight(30);
    closeBtn->setCursor(Qt::PointingHandCursor);
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    vl->addWidget(closeBtn, 0, Qt::AlignRight);
    dlg.exec();
}

void ToolLibraryPage::openToolDetailDialog(const ManagedToolItem& item) {
    const auto& th = theme_;
    QDialog dlg(this);
    dlg.setWindowTitle(QString("工具详情 · %1").arg(item.name));
    dlg.resize(560, 500);
    dlg.setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.dark ? QString("#14161D") : QString("#FFFFFF"), th.inkPrimary.name()));

    auto* vl = new QVBoxLayout(&dlg);
    vl->setContentsMargins(20, 18, 20, 16);
    vl->setSpacing(10);

    auto* h = new QLabel(QString("%1  (%2)").arg(item.titleZh, item.name), &dlg);
    h->setStyleSheet(QString("font-size:16px; font-weight:700; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    vl->addWidget(h);

    auto* meta = new QLabel(
        QString("分类：%1  ·  安全等级：%2  ·  供给模式：%3  ·  调用次数：%4（%5）")
            .arg(ToolLibrary::categoryLabelZh(item.category),
                 ToolLibrary::safetyLabelZh(item.safetyLevel),
                 item.alwaysLoaded ? "常驻直连" : "按需自查",
                 QString::number(item.callCount),
                 formatShortTime(item.lastUsedAt)),
        &dlg);
    meta->setWordWrap(true);
    meta->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    vl->addWidget(meta);

    if (!item.tags.isEmpty()) {
        auto* tagsL = new QLabel(QString("检索关键词：%1").arg(item.tags.join(" · ")), &dlg);
        tagsL->setWordWrap(true);
        tagsL->setStyleSheet(QString("font-size:11.5px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        vl->addWidget(tagsL);
    }

    auto* scTitle = new QLabel("暴露给智能体的 JSON Schema 定义：", &dlg);
    scTitle->setStyleSheet(QString("font-size:12px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    vl->addWidget(scTitle);

    auto* ed = new QPlainTextEdit(&dlg);
    ed->setReadOnly(true);
    ed->setStyleSheet(QString(
        "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:10px; "
        "font-family:'Cascadia Mono','Consolas',monospace; font-size:11.5px; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name()));
    if (item.schema.has_value()) {
        QJsonObject full{
            {"name", item.schema->name},
            {"description", item.schema->description},
            {"parameters", item.schema->parametersSchema}
        };
        ed->setPlainText(QString::fromUtf8(QJsonDocument(full).toJson(QJsonDocument::Indented)));
    }
    vl->addWidget(ed, 1);

    auto* closeBtn = new QPushButton("关闭", &dlg);
    closeBtn->setFixedHeight(32);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 18px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(closeBtn, &QPushButton::clicked, &dlg, &QDialog::accept);
    vl->addWidget(closeBtn, 0, Qt::AlignRight);

    dlg.exec();
}

void ToolLibraryPage::openCustomToolEditor(const std::optional<CustomToolRecord>& existing) {
    CustomToolEditorDialog dlg(theme_, storage_, llmClient_, workspaceRoot_, existing, this);
    if (dlg.exec() == QDialog::Accepted) {
        refreshLibrary();
        emit libraryPolicyChanged();
    }
}

void ToolLibraryPage::openWebSearchSettingsDialog() {
    if (!storage_) return;
    const auto& th = theme_;
    QDialog dlg(this);
    dlg.setWindowTitle("联网搜索后端与代理配置");
    dlg.setModal(true);
    dlg.resize(520, 420);
    dlg.setStyleSheet(QString(
        "QDialog { background:%1; color:%2; }"
        "QLabel { color:%2; background:transparent; }"
        "QLineEdit { background:%3; color:%2; border:1px solid %4; border-radius:8px; padding:6px 9px; font-size:12.5px; }"
        "QLineEdit:focus { border-color:%5; }"
    ).arg(th.dark ? QString("#14161D") : QString("#FFFFFF"),
          th.inkPrimary.name(), th.surfaceSubtle.name(), th.border.name(), th.borderHover.name()));

    auto* vl = new QVBoxLayout(&dlg);
    vl->setContentsMargins(20, 18, 20, 16);
    vl->setSpacing(10);

    auto* h = new QLabel("配置高可靠联网搜索后端与外部网络代理", &dlg);
    h->setStyleSheet(QString("font-size:15px; font-weight:700; color:%1;").arg(th.inkPrimary.name()));
    auto* sub = new QLabel("填入任一搜索源 API Key 后，`web_search` 将优先使用正式 API 彻底避开反爬验证码；所有密钥使用 Windows DPAPI 加密落库，本地 127.0.0.1 与局域网流量自动直连不走代理。", &dlg);
    sub->setWordWrap(true);
    sub->setStyleSheet(QString("font-size:11.5px; color:%1;").arg(th.inkSecondary.name()));
    vl->addWidget(h);
    vl->addWidget(sub);

    auto addRow = [&](const QString& lbl, const QString& val, const QString& ph, bool secret) {
        auto* l = new QLabel(lbl, &dlg);
        l->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
        auto* ed = new QLineEdit(val, &dlg);
        ed->setPlaceholderText(ph);
        if (secret) ed->setEchoMode(QLineEdit::PasswordEchoOnEdit);
        vl->addWidget(l);
        vl->addWidget(ed);
        return ed;
    };

    auto* tavilyEd = addRow("Tavily API Key（推荐 · AI 优化摘要与直出答案）",
                            storage_->getSecretSetting("web_search_tavily_key", ""), "tvly-...", true);
    auto* serperEd = addRow("Serper API Key（Google 搜索结果）",
                            storage_->getSecretSetting("web_search_serper_key", ""), "serper key...", true);
    auto* braveEd  = addRow("Brave Search API Key",
                            storage_->getSecretSetting("web_search_brave_key", ""), "BSA...", true);
    auto* searxEd  = addRow("自建 SearXNG URL（可选）",
                            storage_->getSetting("web_search_searxng_url", ""), "https://searx.example.com", false);
    auto* proxyEd  = addRow("外部网页访问代理（留空或填 system 自动跟随 Windows 系统代理；填 direct 禁用代理）",
                            storage_->getSetting("web_proxy_url", ""), "system | direct | http://127.0.0.1:7890 | socks5://127.0.0.1:10808", false);

    vl->addStretch(1);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* cancelBtn = new QPushButton("取消", &dlg);
    cancelBtn->setFixedHeight(32);
    cancelBtn->setCursor(Qt::PointingHandCursor);
    cancelBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:8px; padding:0 15px; font-size:12px; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.inkSecondary.name(), th.border.name(), th.surfaceHover.name()));
    connect(cancelBtn, &QPushButton::clicked, &dlg, &QDialog::reject);

    auto* saveBtn = new QPushButton("加密保存", &dlg);
    saveBtn->setFixedHeight(32);
    saveBtn->setCursor(Qt::PointingHandCursor);
    saveBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 16px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(saveBtn, &QPushButton::clicked, &dlg, [&]() {
        storage_->setSecretSetting("web_search_tavily_key", tavilyEd->text().trimmed());
        storage_->setSecretSetting("web_search_serper_key", serperEd->text().trimmed());
        storage_->setSecretSetting("web_search_brave_key", braveEd->text().trimmed());
        storage_->setSetting("web_search_searxng_url", searxEd->text().trimmed());
        storage_->setSetting("web_proxy_url", proxyEd->text().trimmed());
        dlg.accept();
    });
    btns->addWidget(cancelBtn);
    btns->addWidget(saveBtn);
    vl->addLayout(btns);

    dlg.exec();
}

void ToolLibraryPage::deleteCustomTool(const CustomToolRecord& rec) {
    const auto ret = QMessageBox::question(
        this,
        "删除自定义工具",
        QString("确认从工具库永久删除自定义工具「%1 (%2)」？\n删除后所有智能体将无法再查询或调用它。").arg(rec.titleZh, rec.name),
        QMessageBox::Yes | QMessageBox::No,
        QMessageBox::No);
    if (ret != QMessageBox::Yes) return;
    if (storage_) storage_->deleteCustomTool(rec.id);
    refreshLibrary();
    emit libraryPolicyChanged();
}

void ToolLibraryPage::showImportExportMenu(QWidget* anchor) {
    CleanMenu m(theme_, this);
    m.setMinCardWidth(210);
    QAction* imp = m.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "导入自定义工具 JSON…");
    connect(imp, &QAction::triggered, this, [this]() {
        const QString fp = QFileDialog::getOpenFileName(this, "导入自定义工具 JSON", dataDir_, "JSON (*.json)");
        if (fp.isEmpty()) return;
        QFile f(fp);
        if (!f.open(QIODevice::ReadOnly)) return;
        QString err;
        const int n = ToolLibrary::importCustomToolsJson(storage_, f.readAll(), &err);
        if (n <= 0) {
            QMessageBox::warning(this, "导入失败", err.isEmpty() ? QString("未导入任何有效工具") : err);
            return;
        }
        refreshLibrary();
        emit libraryPolicyChanged();
        QMessageBox::information(this, "导入成功", QString("已导入 %1 个自定义工具到工具库。").arg(n));
    });

    QAction* exp = m.addAction(renderVectorIcon(IconId::Save, theme_.inkSecondary, 14), "导出自定义工具 JSON…");
    connect(exp, &QAction::triggered, this, [this]() {
        const QString fp = QFileDialog::getSaveFileName(
            this, "导出自定义工具 JSON", QDir(dataDir_).filePath("custom_tools.json"), "JSON (*.json)");
        if (fp.isEmpty()) return;
        QFile f(fp);
        if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return;
        f.write(ToolLibrary::exportCustomToolsJson(storage_));
        f.close();
        QMessageBox::information(this, "导出成功", QString("已导出至：\n%1").arg(fp));
    });
    m.execAlignedBelow(anchor, true, 4);
}

void ToolLibraryPage::showGlobalPolicyMenu(QWidget* anchor) {
    CleanMenu m(theme_, this);
    m.setMinCardWidth(232);
    m.addSectionTitle("工具库全局默认审批策略");
    const std::vector<std::tuple<QString, QString, QString>> opts = {
        {"auto",     "自动放行", "区内读写自动执行，高危需确认"},
        {"ask",      "严格审批", "所有写入与命令均执行前确认"},
        {"readonly", "只读探索", "仅允许只读与查询类工具"}
    };
    for (const auto& [code, lbl, hint] : opts) {
        QAction* a = m.addAction(renderVectorIcon(IconId::Shield, theme_.inkSecondary, 14), lbl);
        a->setCheckable(true);
        a->setChecked(globalApprovalPolicy_ == code);
        CleanMenu::setShortcutHint(a, hint);
        connect(a, &QAction::triggered, this, [this, code]() {
            globalApprovalPolicy_ = code;
            rebuildContent();
            emit globalApprovalPolicyChanged(code);
        });
    }
    m.execAlignedBelow(anchor, true, 4);
}

} // namespace af
