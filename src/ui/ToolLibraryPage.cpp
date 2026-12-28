#include "ui/ToolLibraryPage.h"
#include "core/ExtensionInstaller.h"
#include "core/McpClient.h"
#include "core/PluginManager.h"
#include "ui/CleanMenu.h"
#include "ui/Dialogs.h"
#include "ui/VectorIcons.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDateTime>
#include <QDialog>
#include <QDir>
#include <QLinearGradient>
#include <QRadialGradient>
#include <QPainterPath>
#include <QEnterEvent>
#include <QMouseEvent>
#include <functional>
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

        auto* title = new QLabel(editing ? "编辑自定义工具" : "新建自定义工具", this);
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
        addField(r1, "工具标识 *", nameEd_, 1);
        addField(r1, "展示名称 *", titleEd_, 1);
        fl->addLayout(r1);

        // Row 2: description
        auto* descLbl = new QLabel("功能描述 *", formHost);
        descLbl->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1;").arg(th.inkSecondary.name()));
        fl->addWidget(descLbl);
        descEd_ = new QPlainTextEdit(formHost);
        descEd_->setFixedHeight(58);
        descEd_->setPlaceholderText("简述工具用途与返回结果…");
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
        auto* cmdLbl = new QLabel("命令模板（支持 {{参数名}}）*", shellPage);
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
        auto* scLbl = new QLabel("参数 Schema (JSON)", formHost);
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
        safetyCombo_->addItem("只读", "readonly");
        safetyCombo_->addItem("写入", "workspace_write");
        safetyCombo_->addItem("需审批", "high_risk");

        supplyCombo_ = new QComboBox(formHost);
        supplyCombo_->addItem("按需加载", false);
        supplyCombo_->addItem("常驻启用", true);

        timeoutSpin_ = new QSpinBox(formHost);
        timeoutSpin_->setRange(1000, 120000);
        timeoutSpin_->setSingleStep(5000);
        timeoutSpin_->setSuffix(" ms");
        timeoutSpin_->setValue(30000);

        addField(r4, "安全等级", safetyCombo_, 1);
        addField(r4, "加载方式", supplyCombo_, 1);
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
        auto* tl = new QLabel("试跑测试", testCard);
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

// ==================== Pure 1:1 Codex Desktop 2-Column Helpers ====================
namespace {

class CodexToolRow : public QFrame {
public:
    CodexToolRow(const ThemePalette& theme, std::function<void()> onClick, QWidget* parent = nullptr)
        : QFrame(parent), theme_(theme), onClick_(std::move(onClick)) {
        if (onClick_) setCursor(Qt::PointingHandCursor);
        setAttribute(Qt::WA_Hover, true);
        setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
        setFixedHeight(60);
    }

protected:
    void enterEvent(QEnterEvent* e) override { hovered_ = true; update(); QFrame::enterEvent(e); }
    void leaveEvent(QEvent* e) override { hovered_ = false; update(); QFrame::leaveEvent(e); }
    void mouseReleaseEvent(QMouseEvent* e) override {
        if (e->button() == Qt::LeftButton && rect().contains(e->pos()) && onClick_) {
            QWidget* child = childAt(e->pos());
            bool hitCtrl = false;
            for (QWidget* w = child; w && w != this; w = w->parentWidget()) {
                if (qobject_cast<QAbstractButton*>(w)) { hitCtrl = true; break; }
            }
            if (!hitCtrl) onClick_();
        }
        QFrame::mouseReleaseEvent(e);
    }
    void paintEvent(QPaintEvent*) override {
        if (!hovered_) return;
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        p.setPen(Qt::NoPen);
        p.setBrush(theme_.dark ? QColor(255, 255, 255, 11) : QColor(15, 23, 42, 9));
        p.drawRoundedRect(QRectF(rect()), 11.0, 11.0);
    }

private:
    ThemePalette theme_;
    bool hovered_ = false;
    std::function<void()> onClick_;
};

class CodexToolGlossyIcon : public QWidget {
public:
    CodexToolGlossyIcon(const QString& cat, const QString& sourceKind, bool enabled, QWidget* parent = nullptr)
        : QWidget(parent), cat_(cat), sourceKind_(sourceKind), enabled_(enabled) {
        setFixedSize(38, 38);
        setAttribute(Qt::WA_TransparentForMouseEvents, true);
    }

protected:
    void paintEvent(QPaintEvent*) override {
        QPainter p(this);
        p.setRenderHint(QPainter::Antialiasing, true);
        const QRectF r(0.5, 0.5, width() - 1.0, height() - 1.0);
        QPainterPath clip;
        clip.addRoundedRect(r, 10.0, 10.0);
        p.save();
        p.setClipPath(clip);
        if (!enabled_) p.setOpacity(0.45);

        QColor c0("#52525B"), c1("#27272A"), glow("#A1A1AA");
        if (sourceKind_ == "mcp") { c0 = QColor("#6366F1"); c1 = QColor("#4338CA"); glow = QColor("#C4B5FD"); }
        else if (sourceKind_ == "skill") { c0 = QColor("#F59E0B"); c1 = QColor("#D97706"); glow = QColor("#FDE68A"); }
        else if (cat_ == "workspace") { c0 = QColor("#3B82F6"); c1 = QColor("#1D4ED8"); glow = QColor("#93C5FD"); }
        else if (cat_ == "system") { c0 = QColor("#475569"); c1 = QColor("#1E293B"); glow = QColor("#94A3B8"); }
        else if (cat_ == "web") { c0 = QColor("#06B6D4"); c1 = QColor("#0369A1"); glow = QColor("#A5F3FC"); }
        else if (cat_ == "context") { c0 = QColor("#22C55E"); c1 = QColor("#15803D"); glow = QColor("#86EFAC"); }
        else if (sourceKind_.startsWith("custom")) { c0 = QColor("#8B5CF6"); c1 = QColor("#6D28D9"); glow = QColor("#DDD6FE"); }

        QLinearGradient bg(r.topLeft(), r.bottomRight());
        bg.setColorAt(0.0, c0);
        bg.setColorAt(1.0, c1);
        p.fillRect(r, bg);

        QRadialGradient bloom(r.left() + r.width() * 0.25, r.top() + r.height() * 0.18, r.width() * 0.78);
        glow.setAlpha(110);
        bloom.setColorAt(0.0, glow);
        glow.setAlpha(0);
        bloom.setColorAt(1.0, glow);
        p.fillRect(r, bloom);

        paintVectorIcon(&p, categoryIconId(cat_, sourceKind_), QRectF(9.5, 9.5, 19.0, 19.0), QColor("#FFFFFF"), 1.75);
        p.restore();

        p.setPen(QPen(QColor(255, 255, 255, enabled_ ? 38 : 16), 1.0));
        p.setBrush(Qt::NoBrush);
        p.drawPath(clip);
    }

private:
    QString cat_;
    QString sourceKind_;
    bool enabled_ = true;
};

QWidget* makeToolGridSpacer(QWidget* parent) {
    auto* sp = new QWidget(parent);
    sp->setSizePolicy(QSizePolicy::Ignored, QSizePolicy::Fixed);
    sp->setFixedHeight(60);
    sp->setStyleSheet("background: transparent;");
    return sp;
}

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

    scrollArea_ = new QScrollArea(this);
    scrollArea_->setWidgetResizable(true);
    scrollArea_->setFrameShape(QFrame::NoFrame);
    scrollArea_->setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);

    pageHost_ = new QWidget(scrollArea_);
    pageHost_->setObjectName("toolLibScrollHost");
    auto* outerLay = new QHBoxLayout(pageHost_);
    outerLay->setContentsMargins(32, 34, 32, 52);
    outerLay->setSpacing(0);

    // Pure Codex Desktop centered 740px editorial column (identical to PluginsPage & AgentStorePage!)
    centerWrap_ = new QWidget(pageHost_);
    centerWrap_->setMaximumWidth(740);
    centerWrap_->setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Preferred);
    centerWrap_->setStyleSheet("background: transparent;");

    auto* colLay = new QVBoxLayout(centerWrap_);
    colLay->setContentsMargins(0, 0, 0, 0);
    colLay->setSpacing(0);

    // 1. Centered Codex Editorial Title
    titleLbl_ = new QLabel("工具库", centerWrap_);
    titleLbl_->setAlignment(Qt::AlignCenter);
    colLay->addWidget(titleLbl_);
    colLay->addSpacing(24);

    // 2. Single-Row Search Bar + Scope Dropdown + Policy Dropdown + Compact '+' Button
    auto* barRow = new QHBoxLayout();
    barRow->setContentsMargins(0, 0, 0, 0);
    barRow->setSpacing(8);

    searchEd_ = new QLineEdit(centerWrap_);
    searchEd_->setPlaceholderText("搜索工具、MCP 或技能");
    searchEd_->setClearButtonEnabled(true);
    searchEd_->setFixedHeight(36);
    searchIconAct_ = searchEd_->addAction(makeToolSearchIcon(theme_.inkMuted, 13), QLineEdit::LeadingPosition);
    connect(searchEd_, &QLineEdit::textChanged, this, [this]() { rebuildContent(); });
    barRow->addWidget(searchEd_, 1);

    scopeDropBtn_ = new QPushButton("全部工具 ⌄", centerWrap_);
    scopeDropBtn_->setFixedHeight(36);
    scopeDropBtn_->setCursor(Qt::PointingHandCursor);
    connect(scopeDropBtn_, &QPushButton::clicked, this, [this]() { showScopeMenu(scopeDropBtn_); });
    barRow->addWidget(scopeDropBtn_);

    policyBtn_ = new QPushButton("自动放行 ⌄", centerWrap_);
    policyBtn_->setFixedHeight(36);
    policyBtn_->setCursor(Qt::PointingHandCursor);
    policyBtn_->setToolTip("设置全局工具审批策略与联网代理");
    connect(policyBtn_, &QPushButton::clicked, this, [this]() { showGlobalPolicyMenu(policyBtn_); });
    barRow->addWidget(policyBtn_);

    addBtn_ = new QPushButton(centerWrap_);
    addBtn_->setFixedSize(36, 36);
    addBtn_->setCursor(Qt::PointingHandCursor);
    addBtn_->setToolTip("新建工具、安装 MCP/Skill 或配置联网");
    connect(addBtn_, &QPushButton::clicked, this, [this]() { showAddActionMenu(addBtn_); });
    barRow->addWidget(addBtn_);

    colLay->addLayout(barRow);
    colLay->addSpacing(26);

    // 3. Strict 50%/50% 2-Column Directory Sections
    bodyHost_ = new QWidget(centerWrap_);
    bodyHost_->setStyleSheet("background: transparent;");
    contentLay_ = new QVBoxLayout(bodyHost_);
    contentLay_->setContentsMargins(0, 0, 0, 0);
    contentLay_->setSpacing(26);
    colLay->addWidget(bodyHost_);
    colLay->addStretch(1);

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
    applyThemeStyles();
    if (isVisible()) rebuildContent();
}

void ToolLibraryPage::refreshLibrary() {
    allItems_ = ToolLibrary::listAllItems(storage_, workspaceRoot_, dataDir_);
    rebuildTopTabs();
    rebuildContent();
}

void ToolLibraryPage::resizeEvent(QResizeEvent* event) {
    QWidget::resizeEvent(event);
    const int avail = qMin(width() - 64, 740);
    const int cols = (avail < 540) ? 1 : 2;
    if (cols != lastGridCols_) {
        lastGridCols_ = cols;
        rebuildContent();
    }
}

void ToolLibraryPage::applyThemeStyles() {
    const auto& th = theme_;
    const QString bg = th.dark ? "#111113" : "#FFFFFF";
    const QString ctrlBg = th.dark ? "#1A1A1E" : "#F4F4F6";
    const QString ctrlBd = th.dark ? "#292930" : "#E4E6EC";

    setStyleSheet(QString("#toolLibraryPage { background:%1; }").arg(bg));
    scrollArea_->setStyleSheet(QString("QScrollArea { background:%1; border:none; }").arg(bg));
    scrollArea_->viewport()->setStyleSheet(QString("background:%1;").arg(bg));
    pageHost_->setStyleSheet(QString("#toolLibScrollHost { background:%1; }").arg(bg));

    if (titleLbl_) titleLbl_->setStyleSheet(QString("font-size:28px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    if (searchIconAct_) searchIconAct_->setIcon(makeToolSearchIcon(th.inkMuted, 13));
    if (searchEd_) {
        searchEd_->setStyleSheet(QString(
            "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:0 12px 0 6px; font-size:13px; }"
            "QLineEdit:hover { border-color:%4; }"
            "QLineEdit:focus { border-color:%5; }"
        ).arg(ctrlBg, th.inkPrimary.name(), ctrlBd, th.borderHover.name(), th.borderStrong.name()));
    }

    const QString dropQss = QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:10px; padding:0 13px; font-size:12.5px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; color:%6; }"
    ).arg(ctrlBg, th.inkPrimary.name(), ctrlBd, th.surfaceHover.name(), th.borderHover.name(), th.inkPrimary.name());

    if (scopeDropBtn_) scopeDropBtn_->setStyleSheet(dropQss);
    if (policyBtn_) {
        policyBtn_->setText(formatApprovalGlobalZh(globalApprovalPolicy_) + " ⌄");
        policyBtn_->setStyleSheet(dropQss);
    }
    if (addBtn_) {
        addBtn_->setIcon(renderVectorIcon(IconId::Plus, th.inkPrimary, 15));
        addBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; border:1px solid %2; border-radius:10px; padding:0; }"
            "QPushButton:hover { background:%3; border-color:%4; }"
        ).arg(ctrlBg, ctrlBd, th.surfaceHover.name(), th.borderHover.name()));
    }
}

void ToolLibraryPage::rebuildTopTabs() {
    if (!scopeDropBtn_) return;
    QString lbl = "全部工具";
    if (activeTab_ == LibraryTab::CustomTools) lbl = "自定义工具";
    else if (activeTab_ == LibraryTab::McpServers) lbl = "MCP 服务";
    else if (activeTab_ == LibraryTab::LocalSkills) lbl = "Skill 技能";
    scopeDropBtn_->setText(lbl + " ⌄");
}

void ToolLibraryPage::addGlobalControlsToRow(QHBoxLayout*) {}

void ToolLibraryPage::showScopeMenu(QWidget* anchor) {
    int execCnt = 0, customCnt = 0, mcpCnt = 0, skillCnt = 0;
    for (const auto& it : allItems_) {
        if (it.sourceKind == "builtin") ++execCnt;
        else if (it.sourceKind == "custom_shell" || it.sourceKind == "custom_http") { ++execCnt; ++customCnt; }
        else if (it.sourceKind == "mcp") ++mcpCnt;
        else if (it.sourceKind == "skill") ++skillCnt;
    }
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(176);
    menu.addSectionTitle("工具范围");
    const std::vector<std::pair<LibraryTab, QString>> opts = {
        {LibraryTab::AllTools,    QString("全部工具 (%1)").arg(execCnt)},
        {LibraryTab::CustomTools, QString("自定义工具 (%1)").arg(customCnt)},
        {LibraryTab::McpServers,  QString("MCP 服务 (%1)").arg(mcpCnt)},
        {LibraryTab::LocalSkills, QString("Skill 技能 (%1)").arg(skillCnt)}
    };
    for (const auto& [tab, lbl] : opts) {
        QAction* a = menu.addAction(lbl);
        a->setCheckable(true);
        a->setChecked(activeTab_ == tab);
        connect(a, &QAction::triggered, this, [this, tab]() {
            activeTab_ = tab;
            rebuildTopTabs();
            rebuildContent();
        });
    }
    menu.execAlignedBelow(anchor, true, 6);
}

void ToolLibraryPage::showAddActionMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(216);
    menu.addSectionTitle("添加与配置");

    QAction* customAct = menu.addAction(renderVectorIcon(IconId::Plus, theme_.inkPrimary, 14), "新建自定义工具 (CLI / HTTP)");
    connect(customAct, &QAction::triggered, this, [this]() { openCustomToolEditor(std::nullopt); });

    QAction* extAct = menu.addAction(renderVectorIcon(IconId::Plug, theme_.inkPrimary, 14), "安装 MCP / Skill 扩展");
    connect(extAct, &QAction::triggered, this, [this]() { openExtensionInstaller(0); });

    QAction* mcpManual = menu.addAction(renderVectorIcon(IconId::Sliders, theme_.inkSecondary, 14), "手动配置 MCP 连接…");
    connect(mcpManual, &QAction::triggered, this, [this]() {
        McpManagerDialog dlg(theme_, storage_, this);
        dlg.exec();
        refreshLibrary();
        emit libraryPolicyChanged();
    });

    menu.addSeparator();
    QAction* wsAct = menu.addAction(renderVectorIcon(IconId::Globe, theme_.inkSecondary, 14), "联网搜索与代理设置…");
    connect(wsAct, &QAction::triggered, this, &ToolLibraryPage::openWebSearchSettingsDialog);

    QAction* ioAct = menu.addAction(renderVectorIcon(IconId::Copy, theme_.inkSecondary, 14), "导入 / 导出自定义工具 JSON…");
    connect(ioAct, &QAction::triggered, this, [this, anchor]() { showImportExportMenu(anchor); });

    menu.execAlignedBelow(anchor, true, 6);
}

void ToolLibraryPage::rebuildContent() {
    setUpdatesEnabled(false);
    clearToolLayout(contentLay_);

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

    std::vector<ManagedToolItem> filtered;
    for (const auto& it : allItems_) {
        if (!it.schema.has_value() || it.sourceKind == "mcp_tool") continue;
        const bool isCustom = (it.sourceKind == "custom_shell" || it.sourceKind == "custom_http");
        if (customOnly && !isCustom) continue;
        if (!q.isEmpty()) {
            const QString hay = (it.name + " " + it.titleZh + " " + it.description + " " + it.tags.join(' ') + " " + it.category).toLower();
            if (!hay.contains(q)) continue;
        }
        filtered.push_back(it);
    }

    const int cols = qMax(1, lastGridCols_);
    auto addCodexSection = [&](const QString& title, const std::vector<ManagedToolItem>& items) {
        auto* secWrap = new QWidget(bodyHost_);
        secWrap->setStyleSheet("background: transparent;");
        auto* vl = new QVBoxLayout(secWrap);
        vl->setContentsMargins(0, 0, 0, 0);
        vl->setSpacing(10);

        auto* hLbl = new QLabel(title, secWrap);
        hLbl->setStyleSheet(QString("font-size:13.5px; font-weight:500; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        vl->addWidget(hLbl);

        auto* hairline = new QFrame(secWrap);
        hairline->setFixedHeight(1);
        hairline->setStyleSheet(QString("background:%1; border:none;").arg(th.dark ? QString("#222227") : QString("#EAECEF")));
        vl->addWidget(hairline);

        auto* gridHost = new QWidget(secWrap);
        gridHost->setStyleSheet("background: transparent;");
        auto* grid = new QGridLayout(gridHost);
        grid->setContentsMargins(0, 4, 0, 0);
        grid->setHorizontalSpacing(24);
        grid->setVerticalSpacing(6);
        for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

        for (size_t i = 0; i < items.size(); ++i) {
            grid->addWidget(createToolCard(items[i]), static_cast<int>(i) / cols, static_cast<int>(i) % cols);
        }
        if (cols == 2 && (items.size() % 2 == 1)) {
            grid->addWidget(makeToolGridSpacer(gridHost), static_cast<int>(items.size()) / 2, 1);
        }
        vl->addWidget(gridHost);
        contentLay_->addWidget(secWrap);
    };

    if (filtered.empty()) {
        auto* msg = new QLabel(
            customOnly ? "暂无自定义工具。点击右上角「+」即可新建 CLI 或 HTTP 工具。" : "没有匹配的工具。",
            bodyHost_);
        msg->setStyleSheet(QString("font-size:12.5px; color:%1; padding:18px 2px; background:transparent;").arg(th.inkMuted.name()));
        contentLay_->addWidget(msg);
        return;
    }

    if (!customOnly && q.isEmpty()) {
        const QStringList catOrder = {"workspace", "system", "web", "context", "custom"};
        for (const QString& catKey : catOrder) {
            std::vector<ManagedToolItem> grp;
            for (const auto& it : filtered) {
                const bool isCust = (it.sourceKind == "custom_shell" || it.sourceKind == "custom_http");
                if (catKey == "custom" ? isCust : (!isCust && it.category == catKey)) grp.push_back(it);
            }
            if (!grp.empty()) addCodexSection(ToolLibrary::categoryLabelZh(catKey), grp);
        }
    } else {
        addCodexSection(customOnly ? "自定义工具" : "匹配结果", filtered);
    }
}

QWidget* ToolLibraryPage::createToolCard(const ManagedToolItem& item) {
    const auto& th = theme_;
    const bool isCustom = item.customRecord.has_value();

    auto* rowCard = new CodexToolRow(th, [this, item, isCustom]() {
        if (isCustom) openCustomToolEditor(*item.customRecord);
        else openToolDetailDialog(item);
    }, bodyHost_);

    auto* row = new QHBoxLayout(rowCard);
    row->setContentsMargins(8, 10, 10, 10);
    row->setSpacing(12);

    row->addWidget(new CodexToolGlossyIcon(item.category, item.sourceKind, item.enabled, rowCard), 0, Qt::AlignVCenter);

    auto* mid = new QVBoxLayout();
    mid->setContentsMargins(0, 0, 0, 0);
    mid->setSpacing(2);

    auto* titleLbl = new ToolElidedLabel(item.titleZh, rowCard);
    titleLbl->setStyleSheet(QString("font-size:13.5px; font-weight:600; color:%1; background:transparent;")
                                .arg(item.enabled ? th.inkPrimary.name() : th.inkMuted.name()));
    mid->addWidget(titleLbl);

    auto* descLbl = new ToolElidedLabel(item.description.trimmed(), rowCard);
    descLbl->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;")
                               .arg(item.enabled ? th.inkSecondary.name() : th.inkMuted.name()));
    mid->addWidget(descLbl);
    row->addLayout(mid, 1);

    // Whisper-quiet Codex right checkmark (click row for schema, supply mode, approval override & toggle!)
    if (item.enabled) {
        auto* chk = new QLabel(rowCard);
        chk->setFixedSize(16, 16);
        chk->setAlignment(Qt::AlignCenter);
        chk->setPixmap(renderVectorPixmap(IconId::Check, 13, th.inkMuted, 1.8));
        chk->setToolTip("已启用（点击查看详情与权限设置）");
        chk->setStyleSheet("background: transparent;");
        chk->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row->addWidget(chk, 0, Qt::AlignVCenter);
    } else {
        auto* off = new QLabel("停用", rowCard);
        off->setStyleSheet(QString("font-size:11px; color:%1; background:transparent;").arg(th.inkMuted.name()));
        row->addWidget(off, 0, Qt::AlignVCenter);
    }
    return rowCard;
}

void ToolLibraryPage::buildMcpView() {
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();
    const auto mcps = McpClientManager::loadServers(storage_);
    std::vector<McpServerConfig> filtered;
    for (const auto& m : mcps) {
        if (!q.isEmpty() && !(m.name + " " + m.commandOrUrl + " " + m.args + " " + m.transport).toLower().contains(q)) continue;
        filtered.push_back(m);
    }

    auto* secWrap = new QWidget(bodyHost_);
    secWrap->setStyleSheet("background: transparent;");
    auto* vl = new QVBoxLayout(secWrap);
    vl->setContentsMargins(0, 0, 0, 0);
    vl->setSpacing(10);

    auto* hLbl = new QLabel("MCP 服务", secWrap);
    hLbl->setStyleSheet(QString("font-size:13.5px; font-weight:500; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    vl->addWidget(hLbl);

    auto* hairline = new QFrame(secWrap);
    hairline->setFixedHeight(1);
    hairline->setStyleSheet(QString("background:%1; border:none;").arg(th.dark ? QString("#222227") : QString("#EAECEF")));
    vl->addWidget(hairline);

    if (filtered.empty()) {
        auto* msg = new QLabel("暂无 MCP 服务，点击右上角「+」即可安装或手动配置。", secWrap);
        msg->setStyleSheet(QString("font-size:12.5px; color:%1; padding:18px 2px; background:transparent;").arg(th.inkMuted.name()));
        vl->addWidget(msg);
        contentLay_->addWidget(secWrap);
        return;
    }

    const int cols = qMax(1, lastGridCols_);
    auto* gridHost = new QWidget(secWrap);
    gridHost->setStyleSheet("background: transparent;");
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 4, 0, 0);
    grid->setHorizontalSpacing(24);
    grid->setVerticalSpacing(6);
    for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

    for (size_t i = 0; i < filtered.size(); ++i) {
        const auto& m = filtered[i];
        const auto cachedTools = McpClientManager::loadCachedTools(storage_, m.id);
        auto* rowCard = new CodexToolRow(th, [this, srv = m]() {
            if (!srv.pluginId.trimmed().isEmpty()) emit openPluginsPageRequested(srv.pluginId);
            else openMcpServerToolsDialog(srv);
        }, gridHost);

        auto* row = new QHBoxLayout(rowCard);
        row->setContentsMargins(8, 10, 10, 10);
        row->setSpacing(12);

        row->addWidget(new CodexToolGlossyIcon("mcp", "mcp", m.enabled, rowCard), 0, Qt::AlignVCenter);

        auto* mid = new QVBoxLayout();
        mid->setContentsMargins(0, 0, 0, 0);
        mid->setSpacing(2);
        auto* nm = new ToolElidedLabel(m.name, rowCard);
        nm->setStyleSheet(QString("font-size:13.5px; font-weight:600; color:%1; background:transparent;")
                              .arg(m.enabled ? th.inkPrimary.name() : th.inkMuted.name()));
        mid->addWidget(nm);

        const QString sub = QString("%1 · %2 个工具%3")
                                .arg(m.transport.toUpper())
                                .arg(cachedTools.size())
                                .arg(m.pluginId.trimmed().isEmpty() ? QString() : QString(" · 由插件托管"));
        auto* subLbl = new ToolElidedLabel(sub, rowCard);
        subLbl->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        mid->addWidget(subLbl);
        row->addLayout(mid, 1);

        if (m.enabled) {
            auto* chk = new QLabel(rowCard);
            chk->setFixedSize(16, 16);
            chk->setAlignment(Qt::AlignCenter);
            chk->setPixmap(renderVectorPixmap(IconId::Check, 13, th.inkMuted, 1.8));
            chk->setStyleSheet("background: transparent;");
            chk->setAttribute(Qt::WA_TransparentForMouseEvents, true);
            row->addWidget(chk, 0, Qt::AlignVCenter);
        }
        grid->addWidget(rowCard, static_cast<int>(i) / cols, static_cast<int>(i) % cols);
    }
    if (cols == 2 && (filtered.size() % 2 == 1)) {
        grid->addWidget(makeToolGridSpacer(gridHost), static_cast<int>(filtered.size()) / 2, 1);
    }
    vl->addWidget(gridHost);
    contentLay_->addWidget(secWrap);
}

void ToolLibraryPage::buildSkillsView() {
    const auto& th = theme_;
    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();
    const auto skills = PluginManager::discoverEffectiveSkills(storage_, workspaceRoot_, dataDir_, true);
    std::vector<SkillEntry> filtered;
    for (const auto& sk : skills) {
        if (!q.isEmpty() && !(sk.name + " " + sk.description + " " + sk.source).toLower().contains(q)) continue;
        filtered.push_back(sk);
    }

    auto* secWrap = new QWidget(bodyHost_);
    secWrap->setStyleSheet("background: transparent;");
    auto* vl = new QVBoxLayout(secWrap);
    vl->setContentsMargins(0, 0, 0, 0);
    vl->setSpacing(10);

    auto* hLbl = new QLabel("Skill 技能", secWrap);
    hLbl->setStyleSheet(QString("font-size:13.5px; font-weight:500; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    vl->addWidget(hLbl);

    auto* hairline = new QFrame(secWrap);
    hairline->setFixedHeight(1);
    hairline->setStyleSheet(QString("background:%1; border:none;").arg(th.dark ? QString("#222227") : QString("#EAECEF")));
    vl->addWidget(hairline);

    if (filtered.empty()) {
        auto* emp = new QLabel("暂无匹配的 Skill 技能。", secWrap);
        emp->setStyleSheet(QString("font-size:12.5px; color:%1; padding:18px 2px; background:transparent;").arg(th.inkMuted.name()));
        vl->addWidget(emp);
        contentLay_->addWidget(secWrap);
        return;
    }

    const int cols = qMax(1, lastGridCols_);
    auto* gridHost = new QWidget(secWrap);
    gridHost->setStyleSheet("background: transparent;");
    auto* grid = new QGridLayout(gridHost);
    grid->setContentsMargins(0, 4, 0, 0);
    grid->setHorizontalSpacing(24);
    grid->setVerticalSpacing(6);
    for (int c = 0; c < cols; ++c) grid->setColumnStretch(c, 1);

    for (size_t i = 0; i < filtered.size(); ++i) {
        const auto& sk = filtered[i];
        auto* rowCard = new CodexToolRow(th, [this, sk]() { openSkillViewerDialog(sk); }, gridHost);
        auto* row = new QHBoxLayout(rowCard);
        row->setContentsMargins(8, 10, 10, 10);
        row->setSpacing(12);

        row->addWidget(new CodexToolGlossyIcon("skill", "skill", true, rowCard), 0, Qt::AlignVCenter);

        auto* mid = new QVBoxLayout();
        mid->setContentsMargins(0, 0, 0, 0);
        mid->setSpacing(2);
        auto* nm = new ToolElidedLabel(sk.name, rowCard);
        nm->setStyleSheet(QString("font-size:13.5px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
        mid->addWidget(nm);

        auto* dl = new ToolElidedLabel(sk.description.trimmed().isEmpty() ? sk.filePath : sk.description.trimmed(), rowCard);
        dl->setStyleSheet(QString("font-size:12px; color:%1; background:transparent;").arg(th.inkSecondary.name()));
        mid->addWidget(dl);
        row->addLayout(mid, 1);

        auto* chk = new QLabel(rowCard);
        chk->setFixedSize(16, 16);
        chk->setAlignment(Qt::AlignCenter);
        chk->setPixmap(renderVectorPixmap(IconId::Check, 13, th.inkMuted, 1.8));
        chk->setStyleSheet("background: transparent;");
        chk->setAttribute(Qt::WA_TransparentForMouseEvents, true);
        row->addWidget(chk, 0, Qt::AlignVCenter);

        grid->addWidget(rowCard, static_cast<int>(i) / cols, static_cast<int>(i) % cols);
    }
    if (cols == 2 && (filtered.size() % 2 == 1)) {
        grid->addWidget(makeToolGridSpacer(gridHost), static_cast<int>(filtered.size()) / 2, 1);
    }
    vl->addWidget(gridHost);
    contentLay_->addWidget(secWrap);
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
    auto* hdrLbl = new QLabel(QString("%1 · %2 个工具").arg(srv.name).arg(allTools.size()), &dlg);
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

    auto* ctrlBar = new QHBoxLayout();
    ctrlBar->setSpacing(10);

    auto* enChk = new QCheckBox("启用此工具", &dlg);
    enChk->setChecked(item.enabled);
    auto* modeCombo = new QComboBox(&dlg);
    modeCombo->addItem("按需加载", false);
    modeCombo->addItem("常驻启用", true);
    modeCombo->setCurrentIndex(item.alwaysLoaded ? 1 : 0);

    auto* permCombo = new QComboBox(&dlg);
    permCombo->addItem("跟随全局策略", "inherit");
    permCombo->addItem("强制自动放行", "auto");
    permCombo->addItem("每次执行前审批", "ask");
    permCombo->addItem("禁止智能体调用", "deny");
    for (int pi = 0; pi < permCombo->count(); ++pi) {
        if (permCombo->itemData(pi).toString() == item.approvalOverride) { permCombo->setCurrentIndex(pi); break; }
    }

    auto persistToolPolicy = [this, item, enChk, modeCombo, permCombo]() {
        auto policies = ToolLibrary::loadBuiltInPolicies(storage_);
        auto pol = policies.value(item.name);
        pol.enabled = enChk->isChecked();
        pol.alwaysLoaded = modeCombo->currentData().toBool();
        pol.approvalOverride = permCombo->currentData().toString();
        ToolLibrary::setBuiltInPolicy(storage_, item.name, pol);
        refreshLibrary();
        emit libraryPolicyChanged();
    };
    connect(enChk, &QCheckBox::toggled, &dlg, persistToolPolicy);
    connect(modeCombo, &QComboBox::currentIndexChanged, &dlg, persistToolPolicy);
    connect(permCombo, &QComboBox::currentIndexChanged, &dlg, persistToolPolicy);

    ctrlBar->addWidget(enChk);
    ctrlBar->addWidget(modeCombo);
    ctrlBar->addWidget(permCombo);
    ctrlBar->addStretch(1);
    vl->addLayout(ctrlBar);

    auto* scTitle = new QLabel("参数定义", &dlg);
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
    dlg.setWindowTitle("联网与代理设置");
    dlg.setModal(true);
    dlg.resize(460, 390);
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

    auto addRow = [&](const QString& lbl, const QString& val, const QString& ph, bool secret) {
        auto* l = new QLabel(lbl, &dlg);
        l->setStyleSheet(QString("font-size:12px; font-weight:500; color:%1;").arg(th.inkSecondary.name()));
        auto* ed = new QLineEdit(val, &dlg);
        ed->setPlaceholderText(ph);
        if (secret) ed->setEchoMode(QLineEdit::PasswordEchoOnEdit);
        vl->addWidget(l);
        vl->addWidget(ed);
        return ed;
    };

    auto* tavilyEd = addRow("Tavily API Key",
                            storage_->getSecretSetting("web_search_tavily_key", ""), "tvly-...", true);
    auto* serperEd = addRow("Serper API Key",
                            storage_->getSecretSetting("web_search_serper_key", ""), "可选", true);
    auto* braveEd  = addRow("Brave API Key",
                            storage_->getSecretSetting("web_search_brave_key", ""), "可选", true);
    auto* searxEd  = addRow("SearXNG 地址",
                            storage_->getSetting("web_search_searxng_url", ""), "https://searx.example.com", false);
    auto* proxyEd  = addRow("网络代理",
                            storage_->getSetting("web_proxy_url", ""), "留空自动跟随系统，或填 http://127.0.0.1:7890", false);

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

    auto* saveBtn = new QPushButton("保存", &dlg);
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
    if (ToolLibrary::summarize(storage_, workspaceRoot_, dataDir_).alwaysLoadedExecutable > 0) {
        m.addSeparator();
        QAction* rst = m.addAction(renderVectorIcon(IconId::Repeat, theme_.inkSecondary, 14), "全部恢复按需加载");
        connect(rst, &QAction::triggered, this, [this]() {
            ToolLibrary::setAllOnDemand(storage_);
            refreshLibrary();
            emit libraryPolicyChanged();
        });
    }
    m.execAlignedBelow(anchor, true, 4);
}

void ToolLibraryPage::showGlobalPolicyMenu(QWidget* anchor) {
    CleanMenu m(theme_, this);
    m.setMinCardWidth(220);
    m.addSectionTitle("默认权限");
    const std::vector<std::tuple<QString, QString, QString>> opts = {
        {"auto",     "自动放行", "普通读写自动执行，高危需确认"},
        {"ask",      "严格审批", "写入与命令执行前均确认"},
        {"readonly", "仅只读",   "仅允许只读与查询类工具"}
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
