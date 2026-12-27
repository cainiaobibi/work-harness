#include "ui/Dialogs.h"
#include "core/PluginExporter.h"
#include "core/Templates.h"
#include "ui/CleanMenu.h"
#include "ui/VectorIcons.h"

#include <QApplication>
#include <QClipboard>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QFormLayout>
#include <QFrame>
#include <QGridLayout>
#include <QHBoxLayout>
#include <QJsonArray>
#include <QJsonDocument>
#include <QMessageBox>
#include <QPointer>
#include <QRegularExpression>
#include <QSet>
#include <QUrl>
#include <QVBoxLayout>
#include <cstring>

#ifdef Q_OS_WIN
#include <windows.h>
#endif

namespace af {

// ==================== ProvidersDialog ====================
ProvidersDialog::ProvidersDialog(Storage* storage, LlmClient* llmClient, QWidget* parent)
    : QDialog(parent), storage_(storage), llmClient_(llmClient) {
    setWindowTitle("通用大模型 API 配置中心");
    resize(880, 560);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(12);

    auto* subtitle = new QLabel("支持任意 OpenAI 兼容接口（DeepSeek / 通义千问 / 硅基流动 / Ollama）、Google Gemini 与 Anthropic Claude；未配置时可零费用使用沙盒推演。", this);
    subtitle->setWordWrap(true);
    subtitle->setStyleSheet("color:#64748B; font-size:12px;");
    root->addWidget(subtitle);

    auto* split = new QHBoxLayout();
    split->setSpacing(14);

    // Left: saved list
    auto* leftCol = new QVBoxLayout();
    auto* lHdr = new QLabel("已保存的模型配置", this);
    lHdr->setStyleSheet("font-weight:800; font-size:12.5px;");
    leftCol->addWidget(lHdr);

    listWidget_ = new QListWidget(this);
    listWidget_->setMinimumWidth(285);
    connect(listWidget_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < static_cast<int>(providers_.size())) {
            loadForm(providers_[row]);
        }
    });
    leftCol->addWidget(listWidget_, 1);

    auto* lBtns = new QHBoxLayout();
    auto* newBtn = new QPushButton("+ 新建配置", this);
    auto* delBtn = new QPushButton("删除选中", this);
    delBtn->setStyleSheet("QPushButton { color:#DC2626; }");
    connect(newBtn, &QPushButton::clicked, this, [this]() { resetForm(); });
    connect(delBtn, &QPushButton::clicked, this, [this]() {
        const int r = listWidget_->currentRow();
        if (r >= 0 && r < static_cast<int>(providers_.size())) {
            storage_->deleteProvider(providers_[r].id);
            resetForm();
            reloadList();
        }
    });
    lBtns->addWidget(newBtn);
    lBtns->addWidget(delBtn);
    leftCol->addLayout(lBtns);
    split->addLayout(leftCol, 1);

    // Right: presets + form
    auto* rightCol = new QVBoxLayout();
    rightCol->setSpacing(8);
    auto* pHdr = new QLabel("一键快捷预设", this);
    pHdr->setStyleSheet("font-weight:800; font-size:12.5px;");
    rightCol->addWidget(pHdr);

    auto* pGrid = new QGridLayout();
    pGrid->setSpacing(6);
    int pc = 0, pr = 0;
    for (const auto& preset : providerPresets()) {
        auto* b = new QPushButton(preset.name, this);
        connect(b, &QPushButton::clicked, this, [this, preset]() {
            editingId_.clear();
            nameEdit_->setText(preset.name);
            typeCombo_->setCurrentIndex(preset.providerType == "gemini" ? 1 : (preset.providerType == "anthropic" ? 2 : 0));
            urlEdit_->setText(preset.baseUrl);
            modelEdit_->setText(preset.defaultModel);
            keyEdit_->clear();
            defaultChk_->setChecked(providers_.empty());
            testResultLbl_->clear();
        });
        pGrid->addWidget(b, pr, pc);
        if (++pc >= 3) { pc = 0; ++pr; }
    }
    rightCol->addLayout(pGrid);
    rightCol->addSpacing(6);

    auto* form = new QGridLayout();
    form->setSpacing(8);
    nameEdit_ = new QLineEdit(this);
    nameEdit_->setPlaceholderText("如 DeepSeek V3 / 我的 Gemini");
    typeCombo_ = new QComboBox(this);
    typeCombo_->addItem("OpenAI 兼容 (/chat/completions)", "openai_compat");
    typeCombo_->addItem("Google Gemini 原生 REST", "gemini");
    typeCombo_->addItem("Anthropic Claude 原生", "anthropic");
    urlEdit_ = new QLineEdit(this);
    urlEdit_->setPlaceholderText("https://api.deepseek.com/v1");
    modelEdit_ = new QLineEdit(this);
    modelEdit_->setPlaceholderText("deepseek-chat / gemini-2.5-flash");
    keyEdit_ = new QLineEdit(this);
    keyEdit_->setEchoMode(QLineEdit::Password);
    keyEdit_->setPlaceholderText("sk-...（编辑时留空保留原 Key；Ollama 可留空）");
    defaultChk_ = new QCheckBox("设为全画布默认模型", this);

    form->addWidget(new QLabel("配置名称：", this), 0, 0);
    form->addWidget(nameEdit_, 0, 1);
    form->addWidget(new QLabel("协议类型：", this), 1, 0);
    form->addWidget(typeCombo_, 1, 1);
    form->addWidget(new QLabel("Base URL：", this), 2, 0);
    form->addWidget(urlEdit_, 2, 1);
    form->addWidget(new QLabel("默认模型：", this), 3, 0);
    form->addWidget(modelEdit_, 3, 1);
    form->addWidget(new QLabel("API Key：", this), 4, 0);
    form->addWidget(keyEdit_, 4, 1);
    form->addWidget(defaultChk_, 5, 1);
    rightCol->addLayout(form);

    testResultLbl_ = new QLabel(this);
    testResultLbl_->setWordWrap(true);
    testResultLbl_->setStyleSheet("font-size:12px; font-weight:700;");
    rightCol->addWidget(testResultLbl_);
    rightCol->addStretch(1);

    auto* actRow = new QHBoxLayout();
    testBtn_ = new QPushButton("保存并测试连通", this);
    auto* saveBtn = new QPushButton("保存配置", this);
    saveBtn->setStyleSheet("QPushButton { background:#101828; color:#FFFFFF; border:none; border-radius:8px; padding:7px 16px; font-weight:600; } QPushButton:hover { background:#1F2937; }");
    auto* closeBtn = new QPushButton("关闭", this);

    auto saveCurrent = [this]() -> std::optional<ProviderConfig> {
        if (nameEdit_->text().trimmed().isEmpty() || urlEdit_->text().trimmed().isEmpty() || modelEdit_->text().trimmed().isEmpty()) {
            QMessageBox::warning(this, "提示", "请填写配置名称、Base URL 和默认模型名。");
            return std::nullopt;
        }
        ProviderConfig cfg;
        cfg.id = editingId_;
        cfg.name = nameEdit_->text().trimmed();
        cfg.providerType = typeCombo_->currentData().toString();
        cfg.baseUrl = urlEdit_->text().trimmed();
        cfg.defaultModel = modelEdit_->text().trimmed();
        cfg.apiKey = keyEdit_->text().trimmed();
        cfg.isDefault = defaultChk_->isChecked();
        ProviderConfig saved = storage_->saveProvider(cfg);
        editingId_ = saved.id;
        reloadList();
        return saved;
    };

    connect(saveBtn, &QPushButton::clicked, this, [this, saveCurrent]() {
        if (saveCurrent()) {
            testResultLbl_->setStyleSheet("color:#059669; font-weight:700;");
            testResultLbl_->setText("✅ 已保存到本地 SQLite 数据库。");
        }
    });

    connect(testBtn_, &QPushButton::clicked, this, [this, saveCurrent]() {
        const auto savedOpt = saveCurrent();
        if (!savedOpt) return;
        testBtn_->setEnabled(false);
        testResultLbl_->setStyleSheet("color:#2563EB; font-weight:700;");
        testResultLbl_->setText("正在通过 Windows 原生 TLS 发送连通测试…");
        QPointer<ProvidersDialog> self(this);
        llmClient_->testProvider(*savedOpt, [self](LlmResponse r) {
            if (!self) return;
            self->testBtn_->setEnabled(true);
            if (r.ok) {
                self->testResultLbl_->setStyleSheet("color:#059669; font-weight:700;");
                self->testResultLbl_->setText(QString("✅ 连通成功！模型回复：%1（耗时 %2ms）").arg(r.text.trimmed().left(80)).arg(r.durationMs));
            } else {
                self->testResultLbl_->setStyleSheet("color:#DC2626; font-weight:700;");
                self->testResultLbl_->setText("❌ 连通失败：" + r.error);
            }
        });
    });

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    actRow->addWidget(testBtn_);
    actRow->addStretch(1);
    actRow->addWidget(saveBtn);
    actRow->addWidget(closeBtn);
    rightCol->addLayout(actRow);

    split->addLayout(rightCol, 2);
    root->addLayout(split, 1);

    reloadList();
}

void ProvidersDialog::reloadList() {
    providers_ = storage_->listProviders();
    listWidget_->clear();
    for (const auto& p : providers_) {
        const QString txt = QString("%1%2\n%3 · %4 · Key:%5")
                                .arg(p.name)
                                .arg(p.isDefault ? " [默认]" : "")
                                .arg(p.providerType, p.defaultModel, p.apiKey.isEmpty() ? "空" : maskSecret(p.apiKey));
        listWidget_->addItem(txt);
    }
}

void ProvidersDialog::loadForm(const ProviderConfig& cfg) {
    editingId_ = cfg.id;
    nameEdit_->setText(cfg.name);
    typeCombo_->setCurrentIndex(cfg.providerType == "gemini" ? 1 : (cfg.providerType == "anthropic" ? 2 : 0));
    urlEdit_->setText(cfg.baseUrl);
    modelEdit_->setText(cfg.defaultModel);
    keyEdit_->clear();
    defaultChk_->setChecked(cfg.isDefault);
    testResultLbl_->clear();
}

void ProvidersDialog::resetForm() {
    editingId_.clear();
    listWidget_->clearSelection();
    nameEdit_->clear();
    typeCombo_->setCurrentIndex(0);
    urlEdit_->setText("https://api.openai.com/v1");
    modelEdit_->setText("gpt-4o-mini");
    keyEdit_->clear();
    defaultChk_->setChecked(providers_.empty());
    testResultLbl_->clear();
}

// ==================== ExportDialog ====================
ExportDialog::ExportDialog(const WorkflowRecord& workflow, const QString& defaultExportRoot, QWidget* parent)
    : QDialog(parent), workflow_(workflow), defaultExportRoot_(defaultExportRoot) {
    setWindowTitle("编译导出为 Antigravity 标准插件目录");
    resize(920, 600);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    auto* info = new QLabel("画布上的所有总控 / Agent / 红队积木与连线防火墙，已实时编译为标准插件包（含 agents/*.md、rules/AGENTS.md、SKILL.md 与 workflow.json）。", this);
    info->setWordWrap(true);
    info->setStyleSheet("color:#64748B; font-size:12px;");
    root->addWidget(info);

    const auto compiled = compileWorkflowToPlugin(workflow_);

    auto* split = new QHBoxLayout();
    fileList_ = new QListWidget(this);
    fileList_->setFixedWidth(255);
    for (const auto& f : compiled) {
        fileList_->addItem(QString("%1  (%2行)").arg(f.relativePath).arg(f.content.count('\n') + 1));
        fileContents_.push_back(f.content);
    }

    codePreview_ = new QPlainTextEdit(this);
    codePreview_->setReadOnly(true);
    codePreview_->setStyleSheet("QPlainTextEdit { font-family:Consolas,monospace; font-size:12px; padding:10px; }");

    connect(fileList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < static_cast<int>(fileContents_.size())) {
            codePreview_->setPlainText(fileContents_[row]);
        }
    });
    if (!fileContents_.empty()) fileList_->setCurrentRow(0);

    split->addWidget(fileList_);
    split->addWidget(codePreview_, 1);
    root->addLayout(split, 1);

    statusLbl_ = new QLabel(this);
    statusLbl_->setStyleSheet("font-size:12px; font-weight:700; color:#059669;");
    root->addWidget(statusLbl_);

    auto* foot = new QHBoxLayout();
    auto* copyBtn = new QPushButton("复制当前文件", this);
    auto* exportBtn = new QPushButton("选择目录并导出插件…", this);
    exportBtn->setStyleSheet("QPushButton { background:#101828; color:#FFFFFF; border:none; border-radius:8px; padding:7px 16px; font-weight:600; } QPushButton:hover { background:#1F2937; }");
    auto* closeBtn = new QPushButton("关闭", this);

    connect(copyBtn, &QPushButton::clicked, this, [this]() {
        QApplication::clipboard()->setText(codePreview_->toPlainText());
        statusLbl_->setText("✓ 已复制当前编译文件全文到剪贴板");
    });

    connect(exportBtn, &QPushButton::clicked, this, [this]() {
        QDir().mkpath(defaultExportRoot_);
        const QString dir = QFileDialog::getExistingDirectory(this, "选择插件导出目标文件夹", defaultExportRoot_);
        if (dir.isEmpty()) return;
        QString err;
        const QStringList written = exportPluginToDirectory(workflow_, dir, &err);
        if (!err.isEmpty()) {
            QMessageBox::critical(this, "导出失败", err);
            return;
        }
        statusLbl_->setText(QString("✅ 已导出 %1 个文件到：%2").arg(written.size()).arg(dir));
        QDesktopServices::openUrl(QUrl::fromLocalFile(dir));
    });

    connect(closeBtn, &QPushButton::clicked, this, &QDialog::accept);
    foot->addWidget(copyBtn);
    foot->addStretch(1);
    foot->addWidget(exportBtn);
    foot->addWidget(closeBtn);
    root->addLayout(foot);
}

// ==================== RunLaunchDialog ====================
RunLaunchDialog::RunLaunchDialog(const QString& mode, const QString& defaultInput, int providerCount, QWidget* parent)
    : QDialog(parent) {
    setWindowTitle(mode == "sandbox" ? "启动沙盒推演" : "启动实机模型运行");
    resize(500, 300);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(10);

    QString tipTxt = (mode == "sandbox")
                         ? "沙盒模式无需 API Key，完整演示节点流转、防火墙剥离与红队打回闭环。"
                         : (providerCount > 0
                                ? QString("实机模式将通过原生 TLS 调用已配置的真实模型（共 %1 个配置）。").arg(providerCount)
                                : "尚未配置模型 API，请先点右上角「模型」添加配置，或切换为沙盒模式。");
    auto* tip = new QLabel(tipTxt, this);
    tip->setWordWrap(true);
    tip->setStyleSheet("color:#667085; font-size:12px;");
    root->addWidget(tip);

    root->addWidget(new QLabel("任务输入（注入到开始节点）", this));
    inputEdit_ = new QPlainTextEdit(defaultInput, this);
    root->addWidget(inputEdit_, 1);

    auto* row = new QHBoxLayout();
    row->addWidget(new QLabel("防死循环最大步数", this));
    maxStepsSpin_ = new QSpinBox(this);
    maxStepsSpin_->setRange(5, 200);
    maxStepsSpin_->setValue(40);
    maxStepsSpin_->setFixedWidth(74);
    row->addWidget(maxStepsSpin_);
    row->addStretch(1);
    root->addLayout(row);

    auto* btns = new QHBoxLayout();
    btns->addStretch(1);
    auto* cancelBtn = new QPushButton("取消", this);
    auto* goBtn = new QPushButton("开始运行", this);
    goBtn->setStyleSheet("QPushButton { background:#101828; color:#FFFFFF; border:none; border-radius:8px; padding:7px 18px; font-weight:600; } QPushButton:hover { background:#1F2937; }");
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(goBtn, &QPushButton::clicked, this, &QDialog::accept);
    btns->addWidget(cancelBtn);
    btns->addWidget(goBtn);
    root->addLayout(btns);
}

// ==================== AiEngineDialog ====================
AiEngineDialog::AiEngineDialog(Storage* storage,
                               LlmClient* llmClient,
                               const AiArchitectConfig& currentCfg,
                               bool bridgeListening,
                               const QString& bridgeScriptPath,
                               QWidget* parent)
    : QDialog(parent), storage_(storage), llmClient_(llmClient) {
    setWindowTitle("AI 编排引擎与本地桥接");
    resize(590, 500);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 18, 20, 18);
    root->setSpacing(12);

    auto* intro = new QLabel(
        "配置 AI 编排与提示词优化引擎，支持软件内直连大模型 API 或调用本地外部 CLI，同时开放本地桥接供 Antigravity / Codex / Claude Code 实时操控画布。",
        this);
    intro->setWordWrap(true);
    intro->setStyleSheet("color:#71717A; font-size:12px;");
    root->addWidget(intro);

    auto* form = new QFormLayout();
    form->setSpacing(10);

    driverCombo_ = new QComboBox(this);
    driverCombo_->addItem("内置直连模型 API（推荐 · 复用模型配置）", "api");
    driverCombo_->addItem("外部 CLI 助手（Codex / Claude Code / 自定义命令）", "cli");
    driverCombo_->setCurrentIndex(currentCfg.driver == "cli" ? 1 : 0);
    form->addRow("主驱动引擎", driverCombo_);

    auto* provRowW = new QWidget(this);
    auto* provRow = new QHBoxLayout(provRowW);
    provRow->setContentsMargins(0, 0, 0, 0);
    provRow->setSpacing(6);
    providerCombo_ = new QComboBox(provRowW);
    auto* manageProvBtn = new QPushButton("管理 API…", provRowW);
    manageProvBtn->setCursor(Qt::PointingHandCursor);
    connect(manageProvBtn, &QPushButton::clicked, this, [this]() {
        const QString curId = providerCombo_->currentData().toString();
        const QString curSupId = supervisorProviderCombo_ ? supervisorProviderCombo_->currentData().toString() : QString();
        ProvidersDialog dlg(storage_, llmClient_, this);
        dlg.exec();
        reloadProviders(curId, curSupId);
    });
    provRow->addWidget(providerCombo_, 1);
    provRow->addWidget(manageProvBtn);
    form->addRow("API 提供商", provRowW);

    modelOverrideEd_ = new QLineEdit(currentCfg.modelOverride, this);
    modelOverrideEd_->setPlaceholderText("留空使用默认模型（建议用强推理模型，如 deepseek-reasoner / claude / gemini）");
    form->addRow("编排模型覆盖", modelOverrideEd_);

    supervisorProviderCombo_ = new QComboBox(this);
    form->addRow("旁侧监工提供商", supervisorProviderCombo_);

    const QString initSupProv = storage_ ? storage_->getSetting("default_agent_supervisor_provider", "").trimmed() : QString();
    const QString initSupModel = storage_ ? storage_->getSetting("default_agent_supervisor_model", "").trimmed() : QString();
    supervisorModelEd_ = new QLineEdit(initSupModel, this);
    supervisorModelEd_->setPlaceholderText("可选：为旁侧监工指定更强推理模型（留空则用上方所选提供商的默认模型）");
    form->addRow("旁侧监工模型覆盖", supervisorModelEd_);

    reloadProviders(currentCfg.providerId, initSupProv);

    cliCmdEd_ = new QLineEdit(currentCfg.cliCommand, this);
    cliCmdEd_->setPlaceholderText("如：codex exec --skip-git-repo-check - 或 claude -p");
    form->addRow("外部 CLI 命令", cliCmdEd_);

    auto* presetW = new QWidget(this);
    auto* presetRow = new QHBoxLayout(presetW);
    presetRow->setContentsMargins(0, 0, 0, 0);
    presetRow->setSpacing(6);
    auto addPreset = [&](const QString& label, const QString& cmd) {
        auto* b = new QPushButton(label, presetW);
        b->setCursor(Qt::PointingHandCursor);
        b->setFixedHeight(25);
        connect(b, &QPushButton::clicked, this, [this, cmd]() {
            driverCombo_->setCurrentIndex(1);
            cliCmdEd_->setText(cmd);
        });
        presetRow->addWidget(b);
    };
    addPreset("Codex CLI", "codex exec --skip-git-repo-check -");
    addPreset("Claude Code", "claude -p");
    addPreset("Gemini CLI", "gemini -p -");
    presetRow->addStretch(1);
    form->addRow("CLI 快捷预设", presetW);

    root->addLayout(form);

    auto* sep = new QFrame(this);
    sep->setFixedHeight(1);
    sep->setStyleSheet("background:#E4E4E7;");
    root->addWidget(sep);

    auto* bridgeTitle = new QLabel("本地实时桥接（供 Antigravity / Codex / Claude Code 直接读写实时画布）", this);
    bridgeTitle->setStyleSheet("font-size:12.5px; font-weight:600;");
    root->addWidget(bridgeTitle);

    auto* bRow = new QHBoxLayout();
    bridgeEnableChk_ = new QCheckBox("开启本地桥接服务 (仅限 127.0.0.1)", this);
    bridgeEnableChk_->setChecked(currentCfg.bridgeEnabled);
    bridgePortSpin_ = new QSpinBox(this);
    bridgePortSpin_->setRange(1024, 65535);
    bridgePortSpin_->setValue(currentCfg.bridgePort);
    bridgePortSpin_->setFixedWidth(84);
    auto* statusBadge = new QLabel(bridgeListening ? QString("● 运行中 :%1").arg(currentCfg.bridgePort) : QString("○ 未启动"), this);
    statusBadge->setStyleSheet("font-size:11.5px; color:#71717A;");
    bRow->addWidget(bridgeEnableChk_);
    bRow->addSpacing(8);
    bRow->addWidget(new QLabel("端口", this));
    bRow->addWidget(bridgePortSpin_);
    bRow->addStretch(1);
    bRow->addWidget(statusBadge);
    root->addLayout(bRow);

    auto* cmdPreview = new QPlainTextEdit(this);
    cmdPreview->setReadOnly(true);
    cmdPreview->setFixedHeight(76);
    const QString mcpSnippet = QString(
        "# 全功能 31 工具 HTTP/MCP 控制面: http://127.0.0.1:%1/api/{health,ui,settings,projects,threads,workflows,tools,providers}\n"
        "# MCP (stdio) 接入命令:\n"
        "python \"%2\" --mcp --port %1"
    ).arg(currentCfg.bridgePort).arg(bridgeScriptPath);
    cmdPreview->setPlainText(mcpSnippet);
    cmdPreview->setStyleSheet("QPlainTextEdit { font-family:Consolas,monospace; font-size:11px; }");
    root->addWidget(cmdPreview);

    copyStatusLbl_ = new QLabel(this);
    copyStatusLbl_->setStyleSheet("font-size:11.5px; color:#71717A;");
    root->addWidget(copyStatusLbl_);

    auto* foot = new QHBoxLayout();
    auto* copyBtn = new QPushButton("复制 MCP 接入命令", this);
    copyBtn->setCursor(Qt::PointingHandCursor);
    connect(copyBtn, &QPushButton::clicked, this, [this, bridgeScriptPath]() {
        const QString txt = QString("python \"%1\" --mcp --port %2").arg(bridgeScriptPath).arg(bridgePortSpin_->value());
        QApplication::clipboard()->setText(txt);
        copyStatusLbl_->setText("✓ 已复制 MCP 接入命令到剪贴板");
    });

    auto* cancelBtn = new QPushButton("取消", this);
    auto* saveBtn = new QPushButton("保存配置", this);
    saveBtn->setCursor(Qt::PointingHandCursor);
    saveBtn->setStyleSheet("QPushButton { background:#141414; color:#FFFFFF; border:none; border-radius:8px; padding:7px 18px; font-weight:600; } QPushButton:hover { background:#27272A; }");
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);
    connect(saveBtn, &QPushButton::clicked, this, &QDialog::accept);

    foot->addWidget(copyBtn);
    foot->addStretch(1);
    foot->addWidget(cancelBtn);
    foot->addWidget(saveBtn);
    root->addLayout(foot);
}

void AiEngineDialog::reloadProviders(const QString& selectId, const QString& selectSupId) {
    providerCombo_->clear();
    providerCombo_->addItem("自动使用默认模型 API", "");
    int selIdx = 0;

    if (supervisorProviderCombo_) {
        supervisorProviderCombo_->clear();
        supervisorProviderCombo_->addItem("跟随主模型（默认）", "");
    }
    int selSupIdx = 0;

    if (storage_) {
        const auto list = storage_->listProviders();
        for (const auto& p : list) {
            const QString lbl = QString("%1 (%2)").arg(p.name, p.defaultModel);
            providerCombo_->addItem(lbl, p.id);
            if (!selectId.isEmpty() && p.id == selectId) selIdx = providerCombo_->count() - 1;
            if (supervisorProviderCombo_) {
                supervisorProviderCombo_->addItem(lbl, p.id);
                if (!selectSupId.isEmpty() && p.id == selectSupId) selSupIdx = supervisorProviderCombo_->count() - 1;
            }
        }
    }
    providerCombo_->setCurrentIndex(selIdx);
    if (supervisorProviderCombo_) supervisorProviderCombo_->setCurrentIndex(selSupIdx);
}

QString AiEngineDialog::supervisorProviderId() const {
    return supervisorProviderCombo_ ? supervisorProviderCombo_->currentData().toString().trimmed() : QString();
}

QString AiEngineDialog::supervisorModelOverride() const {
    return supervisorModelEd_ ? supervisorModelEd_->text().trimmed() : QString();
}

AiArchitectConfig AiEngineDialog::config() const {
    AiArchitectConfig c;
    c.driver = driverCombo_->currentData().toString();
    c.providerId = providerCombo_->currentData().toString();
    c.modelOverride = modelOverrideEd_->text().trimmed();
    c.cliCommand = cliCmdEd_->text().trimmed();
    c.bridgeEnabled = bridgeEnableChk_->isChecked();
    c.bridgePort = bridgePortSpin_->value();
    return c;
}

// ==================== AgentContextChoiceDialog ====================
AgentContextChoiceDialog::AgentContextChoiceDialog(const ThemePalette& th,
                                                   const QString& title,
                                                   const QString& subtitle,
                                                   const QString& defaultAgentName,
                                                   bool showNameInput,
                                                   QWidget* parent)
    : QDialog(parent), defaultName_(defaultAgentName) {
    setWindowTitle(title);
    setModal(true);
    setFixedWidth(452);

#ifdef Q_OS_WIN
    if (const HWND hwnd = reinterpret_cast<HWND>(winId())) {
        if (HMODULE dwm = GetModuleHandleW(L"dwmapi.dll")) {
            using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
            const FARPROC rawFn = GetProcAddress(dwm, "DwmSetWindowAttribute");
            DwmSetAttrFn setAttr = nullptr;
            std::memcpy(&setAttr, &rawFn, sizeof(setAttr));
            if (setAttr) {
                const BOOL darkMode = th.dark ? TRUE : FALSE;
                setAttr(hwnd, 20, &darkMode, sizeof(darkMode));
            }
        }
    }
#endif

    setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(22, 20, 22, 18);
    root->setSpacing(12);

    auto* titleLbl = new QLabel(title, this);
    titleLbl->setStyleSheet(QString("font-size:15.5px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    root->addWidget(titleLbl);

    auto* subLbl = new QLabel(subtitle, this);
    subLbl->setWordWrap(true);
    subLbl->setStyleSheet(QString("font-size:12.5px; line-height:1.45; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    root->addWidget(subLbl);

    if (showNameInput) {
        auto* nameLbl = new QLabel("智能体名称", this);
        nameLbl->setStyleSheet(QString("font-size:11.5px; font-weight:500; color:%1; background:transparent; margin-top:2px;").arg(th.inkSecondary.name()));
        root->addWidget(nameLbl);

        nameEdit_ = new QLineEdit(defaultAgentName, this);
        nameEdit_->setFixedHeight(34);
        nameEdit_->setPlaceholderText("输入新智能体名称，如：网文审校闭环");
        nameEdit_->selectAll();
        nameEdit_->setStyleSheet(QString(
            "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 10px; font-size:13px; }"
            "QLineEdit:focus { border-color:%4; }"
        ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.borderStrong.name()));
        root->addWidget(nameEdit_);
    }

    // Two calm explanatory hint rows so user immediately understands both choices
    auto* hintCard = new QFrame(this);
    hintCard->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:10px; }")
                                .arg(th.surfaceSubtle.name(), th.border.name()));
    auto* hl = new QVBoxLayout(hintCard);
    hl->setContentsMargins(12, 10, 12, 10);
    hl->setSpacing(6);

    auto* h1 = new QLabel("• 开启独立上下文：新建一个干净对话并绑定该智能体，原对话记录与配置完全不动。", hintCard);
    h1->setWordWrap(true);
    h1->setStyleSheet(QString("font-size:11.5px; color:%1; border:none; background:transparent;").arg(th.inkPrimary.name()));
    auto* h2 = new QLabel("• 沿用当前上下文：保留当前对话全部历史记录，直接在当前会话中切换智能体。", hintCard);
    h2->setWordWrap(true);
    h2->setStyleSheet(QString("font-size:11.5px; color:%1; border:none; background:transparent;").arg(th.inkSecondary.name()));
    hl->addWidget(h1);
    hl->addWidget(h2);
    root->addWidget(hintCard);

    root->addSpacing(4);

    auto* foot = new QHBoxLayout();
    foot->setContentsMargins(0, 0, 0, 0);
    foot->setSpacing(8);

    auto* cancelBtn = new QPushButton("取消", this);
    cancelBtn->setFixedHeight(32);
    cancelBtn->setCursor(Qt::PointingHandCursor);
    cancelBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:none; border-radius:8px; padding:0 12px; font-size:12.5px; }"
        "QPushButton:hover { background:%2; color:%3; }"
    ).arg(th.inkSecondary.name(), th.surfaceHover.name(), th.inkPrimary.name()));
    connect(cancelBtn, &QPushButton::clicked, this, [this]() {
        choice_ = Choice::Cancel;
        reject();
    });

    auto* reuseBtn = new QPushButton("沿用当前上下文", this);
    reuseBtn->setFixedHeight(32);
    reuseBtn->setCursor(Qt::PointingHandCursor);
    reuseBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:8px; padding:0 13px; font-size:12.5px; font-weight:500; }"
        "QPushButton:hover { background:%3; border-color:%4; }"
    ).arg(th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));
    connect(reuseBtn, &QPushButton::clicked, this, [this]() {
        choice_ = Choice::ReuseCurrentThread;
        accept();
    });

    auto* newCtxBtn = new QPushButton("开启独立上下文", this);
    newCtxBtn->setFixedHeight(32);
    newCtxBtn->setDefault(true);
    newCtxBtn->setCursor(Qt::PointingHandCursor);
    newCtxBtn->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 14px; font-size:12.5px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(newCtxBtn, &QPushButton::clicked, this, [this]() {
        choice_ = Choice::NewIndependentThread;
        accept();
    });

    foot->addWidget(cancelBtn);
    foot->addStretch(1);
    foot->addWidget(reuseBtn);
    foot->addWidget(newCtxBtn);
    root->addLayout(foot);

    adjustSize();
}

QString AgentContextChoiceDialog::agentName() const {
    if (!nameEdit_) return defaultName_;
    const QString t = nameEdit_->text().trimmed();
    return t.isEmpty() ? defaultName_ : t;
}

// ==================== Skill Discovery & MCP Persistence ====================
static void applyWinDarkTitleBarIfDark(QWidget* w, bool dark) {
#ifdef Q_OS_WIN
    if (!w) return;
    if (const HWND hwnd = reinterpret_cast<HWND>(w->winId())) {
        if (HMODULE dwm = GetModuleHandleW(L"dwmapi.dll")) {
            using DwmSetAttrFn = HRESULT(WINAPI*)(HWND, DWORD, LPCVOID, DWORD);
            const FARPROC rawFn = GetProcAddress(dwm, "DwmSetWindowAttribute");
            DwmSetAttrFn setAttr = nullptr;
            std::memcpy(&setAttr, &rawFn, sizeof(setAttr));
            if (setAttr) {
                const BOOL dm = dark ? TRUE : FALSE;
                setAttr(hwnd, 20, &dm, sizeof(dm));
            }
        }
    }
#else
    Q_UNUSED(w);
    Q_UNUSED(dark);
#endif
}

static SkillEntry parseSkillFile(const QString& skillMdPath, const QString& sourceLabel) {
    SkillEntry s;
    s.filePath = QDir::cleanPath(skillMdPath);
    s.source = sourceLabel;
    const QFileInfo fi(s.filePath);
    s.name = fi.dir().dirName();

    QFile f(s.filePath);
    if (f.open(QIODevice::ReadOnly)) {
        const QString head = QString::fromUtf8(f.read(2048));
        static const QRegularExpression reName(R"RX((?:^|\n)name:\s*["']?([^\r\n"']+)["']?)RX");
        static const QRegularExpression reDesc(R"RX((?:^|\n)description:\s*["']?([^\r\n"']+)["']?)RX");
        const auto mn = reName.match(head);
        if (mn.hasMatch() && !mn.captured(1).trimmed().isEmpty()) s.name = mn.captured(1).trimmed();
        const auto md = reDesc.match(head);
        if (md.hasMatch()) s.description = md.captured(1).trimmed();
    }
    if (s.description.isEmpty()) s.description = QDir::toNativeSeparators(s.filePath);
    return s;
}

std::vector<SkillEntry> discoverAvailableSkills(const QString& workspaceRoot, const QString& appDataDir) {
    std::vector<SkillEntry> out;
    QSet<QString> seen;

    auto scanSkillsDir = [&](const QString& skillsRoot, const QString& sourceLabel) {
        QDir root(skillsRoot);
        if (!root.exists()) return;
        for (const QFileInfo& sub : root.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot, QDir::Name | QDir::IgnoreCase)) {
            const QString smd = QDir(sub.absoluteFilePath()).filePath("SKILL.md");
            if (QFileInfo::exists(smd)) {
                const QString key = QDir::cleanPath(QFileInfo(smd).absoluteFilePath()).toLower();
                if (!seen.contains(key)) {
                    seen.insert(key);
                    out.push_back(parseSkillFile(smd, sourceLabel));
                }
            }
        }
    };

    if (!workspaceRoot.trimmed().isEmpty()) {
        scanSkillsDir(QDir(workspaceRoot).filePath(".agents/skills"), "工作区");
        scanSkillsDir(QDir(workspaceRoot).filePath("skills"), "工作区");
        // Plugin skills inside workspace/.agents/plugins/*/skills/*
        QDir plugDir(QDir(workspaceRoot).filePath(".agents/plugins"));
        if (plugDir.exists()) {
            for (const QFileInfo& pSub : plugDir.entryInfoList(QDir::Dirs | QDir::NoDotAndDotDot)) {
                scanSkillsDir(QDir(pSub.absoluteFilePath()).filePath("skills"), "插件");
            }
        }
    }
    if (!appDataDir.trimmed().isEmpty()) {
        scanSkillsDir(QDir(appDataDir).filePath("skills"), "内置");
    }
    const QString home = QDir::homePath();
    scanSkillsDir(QDir(home).filePath(".agents/skills"), "全局");
    scanSkillsDir(QDir(home).filePath(".gemini/config/skills"), "全局");
    return out;
}

std::vector<McpServerConfig> loadMcpServers(Storage* storage) {
    std::vector<McpServerConfig> out;
    if (!storage) return out;
    const QString raw = storage->getSetting("mcp_servers_json", "[]");
    const QJsonArray arr = QJsonDocument::fromJson(raw.toUtf8()).array();
    for (const QJsonValue& v : arr) {
        const QJsonObject o = v.toObject();
        McpServerConfig c;
        c.id = o.value("id").toString();
        if (c.id.isEmpty()) c.id = generateId("mcp");
        c.name = o.value("name").toString();
        c.transport = o.value("transport").toString("stdio");
        c.commandOrUrl = o.value("commandOrUrl").toString();
        c.args = o.value("args").toString();
        c.enabled = o.value("enabled").toBool(true);
        if (!c.name.trimmed().isEmpty()) out.push_back(std::move(c));
    }
    return out;
}

void saveMcpServers(Storage* storage, const std::vector<McpServerConfig>& servers) {
    if (!storage) return;
    QJsonArray arr;
    for (const auto& c : servers) {
        arr.append(QJsonObject{
            {"id", c.id},
            {"name", c.name},
            {"transport", c.transport},
            {"commandOrUrl", c.commandOrUrl},
            {"args", c.args},
            {"enabled", c.enabled}
        });
    }
    storage->setSetting("mcp_servers_json", QString::fromUtf8(QJsonDocument(arr).toJson(QJsonDocument::Compact)));
}

// ==================== MentionPickerDialog (@ Quick Context Picker) ====================
MentionPickerDialog::MentionPickerDialog(const ThemePalette& th,
                                         const QString& workspaceRoot,
                                         const QString& openFilePath,
                                         const WorkflowGraph& graph,
                                         QWidget* parent)
    : QDialog(parent), theme_(th) {
    setWindowTitle("@ 提及上下文（文件 / 文件夹 / 节点）");
    setModal(true);
    resize(480, 420);
    applyWinDarkTitleBarIfDark(this, th.dark);
    setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));

    // 1. Open right-pane file first
    QSet<QString> seenPaths;
    if (!openFilePath.trimmed().isEmpty() && QFileInfo::exists(openFilePath)) {
        const QString clean = QDir::cleanPath(openFilePath);
        seenPaths.insert(clean.toLower());
        allItems_.push_back(ComposerContextItem{"file", QFileInfo(clean).fileName(), clean, "右侧当前打开"});
    }

    // 2. Active canvas nodes
    for (const auto& n : graph.nodes) {
        allItems_.push_back(ComposerContextItem{"node", n.label, n.id, QString("画布节点 · %1").arg(n.description)});
    }

    // 3. Bounded workspace folders & files scan
    if (!workspaceRoot.trimmed().isEmpty() && QFileInfo(workspaceRoot).isDir()) {
        static const QSet<QString> kSkip = {".git", ".agentflow_tmp", "node_modules", "__pycache__", ".vs", ".idea", "CMakeFiles", ".venv", "venv"};
        const QDir rootDir(workspaceRoot);
        QStringList queue{workspaceRoot};
        int scanned = 0;
        while (!queue.isEmpty() && scanned < 900 && allItems_.size() < 360) {
            const QString cur = queue.takeFirst();
            QDir d(cur);
            for (const QFileInfo& fi : d.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::DirsFirst | QDir::Name | QDir::IgnoreCase)) {
                ++scanned;
                if (fi.isDir()) {
                    if (kSkip.contains(fi.fileName())) continue;
                    const QString clean = QDir::cleanPath(fi.absoluteFilePath());
                    const QString rel = QDir::cleanPath(rootDir.relativeFilePath(clean));
                    allItems_.push_back(ComposerContextItem{"folder", rel + "/", clean, "文件夹"});
                    queue.append(clean);
                } else {
                    const QString clean = QDir::cleanPath(fi.absoluteFilePath());
                    if (seenPaths.contains(clean.toLower())) continue;
                    seenPaths.insert(clean.toLower());
                    const QString rel = QDir::cleanPath(rootDir.relativeFilePath(clean));
                    allItems_.push_back(ComposerContextItem{"file", rel, clean, "工作区文件"});
                }
                if (allItems_.size() >= 360) break;
            }
        }
    }

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(16, 14, 16, 14);
    root->setSpacing(10);

    searchEd_ = new QLineEdit(this);
    searchEd_->setFixedHeight(34);
    searchEd_->setPlaceholderText("输入关键词筛选文件、文件夹或画布节点…");
    searchEd_->setStyleSheet(QString(
        "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 10px; font-size:12.5px; }"
        "QLineEdit:focus { border-color:%4; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.borderStrong.name()));
    connect(searchEd_, &QLineEdit::textChanged, this, &MentionPickerDialog::rebuildList);
    root->addWidget(searchEd_);

    listWidget_ = new QListWidget(this);
    listWidget_->setStyleSheet(QString(
        "QListWidget { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:4px; font-size:12.5px; outline:none; }"
        "QListWidget::item { padding:7px 9px; border-radius:6px; }"
        "QListWidget::item:hover { background:%4; }"
        "QListWidget::item:selected { background:%5; color:%2; font-weight:600; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.surfaceHover.name()));
    connect(listWidget_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        const int r = listWidget_->currentRow();
        if (r >= 0 && r < static_cast<int>(filteredItems_.size())) {
            picked_ = filteredItems_[r];
            accept();
        }
    });
    root->addWidget(listWidget_, 1);

    auto* foot = new QHBoxLayout();
    auto* hint = new QLabel("双击或回车添加至当前消息上下文", this);
    hint->setStyleSheet(QString("font-size:11.5px; color:%1;").arg(th.inkMuted.name()));
    auto* cancelBtn = new QPushButton("取消", this);
    cancelBtn->setFixedHeight(30);
    cancelBtn->setCursor(Qt::PointingHandCursor);
    cancelBtn->setStyleSheet(QString("QPushButton { background:transparent; color:%1; border:none; border-radius:7px; padding:0 12px; } QPushButton:hover { background:%2; }")
                                 .arg(th.inkSecondary.name(), th.surfaceHover.name()));
    connect(cancelBtn, &QPushButton::clicked, this, &QDialog::reject);

    auto* addBtn = new QPushButton("添加到上下文", this);
    addBtn->setFixedHeight(30);
    addBtn->setDefault(true);
    addBtn->setCursor(Qt::PointingHandCursor);
    addBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:none; border-radius:7px; padding:0 14px; font-weight:600; } QPushButton:hover { background:%3; }")
                              .arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(addBtn, &QPushButton::clicked, this, [this]() {
        const int r = listWidget_->currentRow();
        if (r >= 0 && r < static_cast<int>(filteredItems_.size())) {
            picked_ = filteredItems_[r];
            accept();
        }
    });
    foot->addWidget(hint, 1);
    foot->addWidget(cancelBtn);
    foot->addWidget(addBtn);
    root->addLayout(foot);

    rebuildList({});
    searchEd_->setFocus();
}

void MentionPickerDialog::rebuildList(const QString& query) {
    const QString q = query.trimmed().toLower();
    listWidget_->clear();
    filteredItems_.clear();
    const QIcon fileIc = renderVectorIcon(IconId::Paperclip, theme_.inkSecondary, 13);
    const QIcon dirIc = renderVectorIcon(IconId::Folder, theme_.inkSecondary, 13);
    const QIcon nodeIc = renderVectorIcon(IconId::AtSign, theme_.inkPrimary, 13);

    for (const auto& item : allItems_) {
        if (!q.isEmpty() &&
            !item.label.toLower().contains(q) &&
            !item.extra.toLower().contains(q)) {
            continue;
        }
        filteredItems_.push_back(item);
        auto* li = new QListWidgetItem(QString("%1   —   %2").arg(item.label, item.extra));
        li->setIcon(item.kind == "folder" ? dirIc : (item.kind == "node" ? nodeIc : fileIc));
        listWidget_->addItem(li);
    }
    if (listWidget_->count() > 0) listWidget_->setCurrentRow(0);
}

// ==================== McpManagerDialog ====================
McpManagerDialog::McpManagerDialog(const ThemePalette& th, Storage* storage, QWidget* parent)
    : QDialog(parent), theme_(th), storage_(storage) {
    setWindowTitle("连接与 MCP 服务器管理");
    setModal(true);
    resize(740, 440);
    applyWinDarkTitleBarIfDark(this, th.dark);
    setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(18, 16, 18, 16);
    root->setSpacing(12);

    auto* sub = new QLabel("配置外部 MCP 服务器（stdio 本地命令或 HTTP/SSE 端点）；已启用的连接会注入当前智能体的工具上下文，并在「+ → 浏览器与连接」中随时开关。", this);
    sub->setWordWrap(true);
    sub->setStyleSheet(QString("font-size:12px; color:%1;").arg(th.inkSecondary.name()));
    root->addWidget(sub);

    auto* body = new QHBoxLayout();
    body->setSpacing(14);

    auto* leftCol = new QVBoxLayout();
    listWidget_ = new QListWidget(this);
    listWidget_->setMinimumWidth(240);
    listWidget_->setStyleSheet(QString(
        "QListWidget { background:%1; color:%2; border:1px solid %3; border-radius:9px; padding:4px; font-size:12px; outline:none; }"
        "QListWidget::item { padding:7px 8px; border-radius:6px; }"
        "QListWidget::item:selected { background:%4; color:%2; font-weight:600; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name()));
    connect(listWidget_, &QListWidget::currentRowChanged, this, [this](int r) {
        if (r >= 0 && r < static_cast<int>(servers_.size())) loadForm(servers_[r]);
    });
    leftCol->addWidget(listWidget_, 1);

    auto* newBtn = new QPushButton("+ 新增 MCP 连接", this);
    newBtn->setFixedHeight(30);
    newBtn->setCursor(Qt::PointingHandCursor);
    newBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; font-size:12px; } QPushButton:hover { background:%4; }")
                              .arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name()));
    connect(newBtn, &QPushButton::clicked, this, &McpManagerDialog::resetForm);
    leftCol->addWidget(newBtn);
    body->addLayout(leftCol, 2);

    auto* formBox = new QFrame(this);
    formBox->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:10px; }").arg(th.surfaceSubtle.name(), th.border.name()));
    auto* fl = new QFormLayout(formBox);
    fl->setContentsMargins(16, 16, 16, 16);
    fl->setSpacing(10);

    nameEd_ = new QLineEdit(formBox);
    nameEd_->setPlaceholderText("如：filesystem / github / moshu-kb");
    transportCombo_ = new QComboBox(formBox);
    transportCombo_->addItem("stdio（本地命令启动）", "stdio");
    transportCombo_->addItem("http（远程 HTTP / SSE URL）", "http");
    targetEd_ = new QLineEdit(formBox);
    targetEd_->setPlaceholderText("如：npx / python / http://127.0.0.1:8000/mcp");
    argsEd_ = new QLineEdit(formBox);
    argsEd_->setPlaceholderText("可选参数，如：-y @modelcontextprotocol/server-filesystem D:\\工作区");
    enabledChk_ = new QCheckBox("启用此 MCP 连接", formBox);
    enabledChk_->setChecked(true);

    fl->addRow("连接名称：", nameEd_);
    fl->addRow("传输协议：", transportCombo_);
    fl->addRow("命令或 URL：", targetEd_);
    fl->addRow("启动参数：", argsEd_);
    fl->addRow("", enabledChk_);

    auto* fActs = new QHBoxLayout();
    auto* delBtn = new QPushButton("删除", formBox);
    delBtn->setFixedHeight(30);
    delBtn->setCursor(Qt::PointingHandCursor);
    connect(delBtn, &QPushButton::clicked, this, [this]() {
        if (editingId_.isEmpty()) return;
        servers_.erase(std::remove_if(servers_.begin(), servers_.end(),
                                      [this](const McpServerConfig& c) { return c.id == editingId_; }),
                       servers_.end());
        saveMcpServers(storage_, servers_);
        reloadList();
        resetForm();
    });

    auto* saveBtn = new QPushButton("保存连接", formBox);
    saveBtn->setFixedHeight(30);
    saveBtn->setCursor(Qt::PointingHandCursor);
    saveBtn->setStyleSheet(QString("QPushButton { background:%1; color:%2; border:none; border-radius:7px; padding:0 14px; font-weight:600; }")
                               .arg(th.primaryBtnBg.name(), th.primaryBtnFg.name()));
    connect(saveBtn, &QPushButton::clicked, this, [this]() {
        const QString nm = nameEd_->text().trimmed();
        const QString tgt = targetEd_->text().trimmed();
        if (nm.isEmpty() || tgt.isEmpty()) {
            QMessageBox::warning(this, "提示", "请填写连接名称以及命令或 URL。");
            return;
        }
        McpServerConfig cfg;
        cfg.id = editingId_.isEmpty() ? generateId("mcp") : editingId_;
        cfg.name = nm;
        cfg.transport = transportCombo_->currentData().toString();
        cfg.commandOrUrl = tgt;
        cfg.args = argsEd_->text().trimmed();
        cfg.enabled = enabledChk_->isChecked();

        bool updated = false;
        for (auto& existing : servers_) {
            if (existing.id == cfg.id) { existing = cfg; updated = true; break; }
        }
        if (!updated) servers_.push_back(cfg);
        editingId_ = cfg.id;
        saveMcpServers(storage_, servers_);
        reloadList();
    });

    fActs->addWidget(delBtn);
    fActs->addStretch(1);
    fActs->addWidget(saveBtn);
    fl->addRow("", fActs);
    body->addWidget(formBox, 3);
    root->addLayout(body, 1);

    auto* foot = new QHBoxLayout();
    foot->addStretch(1);
    auto* doneBtn = new QPushButton("完成", this);
    doneBtn->setFixedHeight(30);
    doneBtn->setCursor(Qt::PointingHandCursor);
    connect(doneBtn, &QPushButton::clicked, this, &QDialog::accept);
    foot->addWidget(doneBtn);
    root->addLayout(foot);

    reloadList();
    if (!servers_.empty()) {
        listWidget_->setCurrentRow(0);
    } else {
        resetForm();
    }
}

void McpManagerDialog::reloadList() {
    servers_ = loadMcpServers(storage_);
    listWidget_->clear();
    for (const auto& s : servers_) {
        listWidget_->addItem(QString("%1 %2 (%3)").arg(s.enabled ? "●" : "○", s.name, s.transport));
    }
}

void McpManagerDialog::loadForm(const McpServerConfig& cfg) {
    editingId_ = cfg.id;
    nameEd_->setText(cfg.name);
    transportCombo_->setCurrentIndex(cfg.transport == "http" ? 1 : 0);
    targetEd_->setText(cfg.commandOrUrl);
    argsEd_->setText(cfg.args);
    enabledChk_->setChecked(cfg.enabled);
}

void McpManagerDialog::resetForm() {
    editingId_.clear();
    nameEd_->clear();
    transportCombo_->setCurrentIndex(0);
    targetEd_->clear();
    argsEd_->clear();
    enabledChk_->setChecked(true);
    nameEd_->setFocus();
}

// ==================== AgentLibraryDialog ====================
AgentLibraryDialog::AgentLibraryDialog(const ThemePalette& th,
                                       Storage* storage,
                                       const QString& dataDir,
                                       const QString& activeThreadWorkflowId,
                                       QWidget* parent)
    : QDialog(parent),
      theme_(th),
      storage_(storage),
      dataDir_(dataDir),
      activeThreadWorkflowId_(activeThreadWorkflowId) {
    setWindowTitle("智能体库");
    setModal(true);
    resize(860, 560);
    applyWinDarkTitleBarIfDark(this, th.dark);
    setStyleSheet(QString("QDialog { background:%1; color:%2; }").arg(th.surface.name(), th.inkPrimary.name()));

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(20, 16, 20, 16);
    root->setSpacing(12);

    // 1. Clean Editorial Header: [智能体库] [数量]  [搜索框]  [+ 新建智能体]
    auto* hdr = new QHBoxLayout();
    hdr->setSpacing(10);

    auto* titleLbl = new QLabel("智能体库", this);
    titleLbl->setStyleSheet(QString("font-size:16px; font-weight:600; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    hdr->addWidget(titleLbl);

    countLbl_ = new QLabel("", this);
    countLbl_->setStyleSheet(QString("font-size:11.5px; color:%1; background:%2; border:1px solid %3; border-radius:9px; padding:2px 9px;")
                                 .arg(th.inkSecondary.name(), th.surfaceSubtle.name(), th.border.name()));
    hdr->addWidget(countLbl_);

    hdr->addStretch(1);

    searchEd_ = new QLineEdit(this);
    searchEd_->setFixedSize(230, 30);
    searchEd_->setPlaceholderText("筛选智能体名称或简介…");
    searchEd_->setClearButtonEnabled(true);
    searchEd_->setStyleSheet(QString(
        "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 10px; font-size:12px; }"
        "QLineEdit:focus { border-color:%4; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.borderStrong.name()));
    connect(searchEd_, &QLineEdit::textChanged, this, [this]() { reloadRoster(curSelectedId_); });
    hdr->addWidget(searchEd_);

    newAgentBtn_ = new QPushButton("  新建智能体", this);
    newAgentBtn_->setFixedHeight(30);
    newAgentBtn_->setCursor(Qt::PointingHandCursor);
    newAgentBtn_->setIcon(renderVectorIcon(IconId::Plus, th.primaryBtnFg, 13));
    newAgentBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 13px; font-size:12px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(newAgentBtn_, &QPushButton::clicked, this, [this]() { showCreateMenu(newAgentBtn_); });
    hdr->addWidget(newAgentBtn_);

    root->addLayout(hdr);

    // 2. Two-Column Codex Split: Left Roster | Right Detail & Actions
    auto* body = new QHBoxLayout();
    body->setSpacing(14);

    rosterList_ = new QListWidget(this);
    rosterList_->setFixedWidth(282);
    rosterList_->setSpacing(2);
    rosterList_->setStyleSheet(QString(
        "QListWidget { background:%1; color:%2; border:1px solid %3; border-radius:11px; padding:6px; font-size:12.5px; outline:none; }"
        "QListWidget::item { padding:9px 10px; border-radius:8px; }"
        "QListWidget::item:hover { background:%4; }"
        "QListWidget::item:selected { background:%5; color:%2; font-weight:600; }"
    ).arg(th.surfaceSubtle.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.surfaceHover.name()));
    connect(rosterList_, &QListWidget::currentRowChanged, this, [this](int row) {
        if (row >= 0 && row < static_cast<int>(filteredItems_.size())) {
            curSelectedId_ = filteredItems_[row].id;
            showSelectedDetails();
        }
    });
    connect(rosterList_, &QListWidget::itemDoubleClicked, this, [this](QListWidgetItem*) {
        if (!curSelectedId_.isEmpty()) {
            action_ = Action::OpenInCanvas;
            actionWorkflowId_ = curSelectedId_;
            accept();
        }
    });
    body->addWidget(rosterList_);

    // Right Detail Card
    auto* detailCard = new QFrame(this);
    detailCard->setStyleSheet(QString("QFrame { background:%1; border:1px solid %2; border-radius:11px; }")
                                  .arg(th.surfaceSubtle.name(), th.border.name()));
    auto* dl = new QVBoxLayout(detailCard);
    dl->setContentsMargins(18, 16, 18, 16);
    dl->setSpacing(10);

    auto* topRow = new QHBoxLayout();
    badgeLbl_ = new QLabel("", detailCard);
    badgeLbl_->setStyleSheet(QString("font-size:11px; font-weight:600; color:%1; background:%2; border:1px solid %3; border-radius:6px; padding:2px 8px;")
                                 .arg(th.inkPrimary.name(), th.surface.name(), th.border.name()));
    statsLbl_ = new QLabel("", detailCard);
    statsLbl_->setStyleSheet(QString("font-size:11.5px; color:%1; border:none; background:transparent;").arg(th.inkMuted.name()));
    topRow->addWidget(badgeLbl_);
    topRow->addSpacing(6);
    topRow->addWidget(statsLbl_, 1);
    dl->addLayout(topRow);

    auto* nmLbl = new QLabel("名称", detailCard);
    nmLbl->setStyleSheet(QString("font-size:11.5px; font-weight:500; color:%1; border:none; background:transparent;").arg(th.inkSecondary.name()));
    dl->addWidget(nmLbl);

    nameEd_ = new QLineEdit(detailCard);
    nameEd_->setFixedHeight(34);
    nameEd_->setStyleSheet(QString(
        "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 10px; font-size:13px; font-weight:600; }"
        "QLineEdit:focus { border-color:%4; }"
    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.borderStrong.name()));
    dl->addWidget(nameEd_);

    auto* descLbl = new QLabel("职责简介", detailCard);
    descLbl->setStyleSheet(QString("font-size:11.5px; font-weight:500; color:%1; border:none; background:transparent;").arg(th.inkSecondary.name()));
    dl->addWidget(descLbl);

    descEd_ = new QPlainTextEdit(detailCard);
    descEd_->setFixedHeight(68);
    descEd_->setPlaceholderText("写一句这个智能体的定位与擅长任务…");
    descEd_->setStyleSheet(QString(
        "QPlainTextEdit { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:7px 9px; font-size:12px; }"
        "QPlainTextEdit:focus { border-color:%4; }"
    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.borderStrong.name()));
    dl->addWidget(descEd_);

    auto* nodesLbl = new QLabel("节点拓扑一览", detailCard);
    nodesLbl->setStyleSheet(QString("font-size:11.5px; font-weight:500; color:%1; border:none; background:transparent;").arg(th.inkSecondary.name()));
    dl->addWidget(nodesLbl);

    nodePreviewList_ = new QListWidget(detailCard);
    nodePreviewList_->setSelectionMode(QAbstractItemView::NoSelection);
    nodePreviewList_->setFocusPolicy(Qt::NoFocus);
    nodePreviewList_->setStyleSheet(QString(
        "QListWidget { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:4px; font-size:12px; }"
        "QListWidget::item { padding:5px 7px; border-radius:5px; }"
    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name()));
    dl->addWidget(nodePreviewList_, 1);

    // Secondary Management Row: [删除] [复制副本] [导出插件] ··· [保存信息]
    const QString outlineBtn = QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 11px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name());

    auto* mgmtRow = new QHBoxLayout();
    mgmtRow->setSpacing(8);

    deleteBtn_ = new QPushButton("  删除", detailCard);
    deleteBtn_->setFixedHeight(30);
    deleteBtn_->setCursor(Qt::PointingHandCursor);
    deleteBtn_->setIcon(renderVectorIcon(IconId::Trash, th.dark ? QColor("#F87171") : QColor("#B91C1C"), 13));
    deleteBtn_->setStyleSheet(QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:7px; padding:0 11px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%3; border-color:%1; }"
    ).arg(th.dark ? QString("#F87171") : QString("#B91C1C"),
          th.border.name(),
          th.dark ? QString("#3A1F22") : QString("#FEF2F2")));
    connect(deleteBtn_, &QPushButton::clicked, this, [this]() {
        if (curSelectedId_.isEmpty() || curSelectedId_ == "builtin_default_agent" || !storage_) return;
        const QString nm = nameEd_->text().trimmed().isEmpty() ? curSelectedId_ : nameEd_->text().trimmed();
        if (QMessageBox::question(this, "删除智能体",
                                  QString("确定永久删除智能体「%1」？\n（已使用它的历史对话会自动回退为默认智能体，聊天记录 100% 保留）").arg(nm),
                                  QMessageBox::Yes | QMessageBox::No, QMessageBox::No) != QMessageBox::Yes) {
            return;
        }
        storage_->deleteWorkflow(curSelectedId_);
        mutated_ = true;
        curSelectedId_.clear();
        reloadRoster({});
    });

    dupBtn_ = new QPushButton("  复制副本", detailCard);
    dupBtn_->setFixedHeight(30);
    dupBtn_->setCursor(Qt::PointingHandCursor);
    dupBtn_->setIcon(renderVectorIcon(IconId::Copy, th.inkSecondary, 13));
    dupBtn_->setStyleSheet(outlineBtn);
    connect(dupBtn_, &QPushButton::clicked, this, [this]() {
        for (const auto& item : allItems_) {
            if (item.id == curSelectedId_) {
                createFromTemplate(item, item.id == "builtin_default_agent" ? QString("自定义默认智能体") : (item.name + " 副本"));
                break;
            }
        }
    });

    exportBtn_ = new QPushButton("  导出插件…", detailCard);
    exportBtn_->setFixedHeight(30);
    exportBtn_->setCursor(Qt::PointingHandCursor);
    exportBtn_->setIcon(renderVectorIcon(IconId::Package, th.inkSecondary, 13));
    exportBtn_->setStyleSheet(outlineBtn);
    connect(exportBtn_, &QPushButton::clicked, this, [this]() {
        for (const auto& item : allItems_) {
            if (item.id == curSelectedId_) {
                ExportDialog dlg(item, QDir(dataDir_).filePath("exports"), this);
                dlg.exec();
                break;
            }
        }
    });

    saveMetaBtn_ = new QPushButton("保存修改", detailCard);
    saveMetaBtn_->setFixedHeight(30);
    saveMetaBtn_->setCursor(Qt::PointingHandCursor);
    saveMetaBtn_->setStyleSheet(outlineBtn);
    connect(saveMetaBtn_, &QPushButton::clicked, this, [this]() {
        if (curSelectedId_.isEmpty() || curSelectedId_ == "builtin_default_agent" || !storage_) return;
        auto opt = storage_->getWorkflow(curSelectedId_);
        if (!opt) return;
        const QString newName = nameEd_->text().trimmed();
        if (newName.isEmpty()) return;
        opt->name = newName;
        opt->description = descEd_->toPlainText().trimmed();
        storage_->saveWorkflow(*opt);
        mutated_ = true;
        reloadRoster(curSelectedId_);
    });

    mgmtRow->addWidget(deleteBtn_);
    mgmtRow->addWidget(dupBtn_);
    mgmtRow->addWidget(exportBtn_);
    mgmtRow->addStretch(1);
    mgmtRow->addWidget(saveMetaBtn_);
    dl->addLayout(mgmtRow);

    auto* sep = new QFrame(detailCard);
    sep->setFixedHeight(1);
    sep->setStyleSheet(QString("background:%1; border:none;").arg(th.border.name()));
    dl->addWidget(sep);

    // Primary Launch Row: [新开独立对话使用]  [在画布中打开]
    auto* launchRow = new QHBoxLayout();
    launchRow->setSpacing(8);
    launchRow->addStretch(1);

    startThreadBtn_ = new QPushButton("新开独立对话使用", detailCard);
    startThreadBtn_->setFixedHeight(32);
    startThreadBtn_->setCursor(Qt::PointingHandCursor);
    startThreadBtn_->setStyleSheet(outlineBtn);
    connect(startThreadBtn_, &QPushButton::clicked, this, [this]() {
        action_ = Action::StartNewThread;
        actionWorkflowId_ = curSelectedId_;
        accept();
    });

    openCanvasBtn_ = new QPushButton("在画布中打开", detailCard);
    openCanvasBtn_->setFixedHeight(32);
    openCanvasBtn_->setDefault(true);
    openCanvasBtn_->setCursor(Qt::PointingHandCursor);
    openCanvasBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:none; border-radius:8px; padding:0 16px; font-size:12.5px; font-weight:600; }"
        "QPushButton:hover { background:%3; }"
    ).arg(th.primaryBtnBg.name(), th.primaryBtnFg.name(), th.primaryBtnHover.name()));
    connect(openCanvasBtn_, &QPushButton::clicked, this, [this]() {
        action_ = Action::OpenInCanvas;
        actionWorkflowId_ = curSelectedId_;
        accept();
    });

    launchRow->addWidget(startThreadBtn_);
    launchRow->addWidget(openCanvasBtn_);
    dl->addLayout(launchRow);

    body->addWidget(detailCard, 1);
    root->addLayout(body, 1);

    reloadRoster(activeThreadWorkflowId_.isEmpty() ? QString("builtin_default_agent") : activeThreadWorkflowId_);
}

QString AgentLibraryDialog::uniqueName(const QString& baseName) const {
    const QString trimmed = baseName.trimmed().isEmpty() ? QString("未命名智能体") : baseName.trimmed();
    QSet<QString> existing;
    if (storage_) {
        for (const auto& wf : storage_->listWorkflows()) existing.insert(wf.name.trimmed());
    }
    if (!existing.contains(trimmed)) return trimmed;
    for (int i = 2; i < 9999; ++i) {
        const QString cand = QString("%1 %2").arg(trimmed).arg(i);
        if (!existing.contains(cand)) return cand;
    }
    return trimmed + " 副本";
}

void AgentLibraryDialog::createFromTemplate(const WorkflowRecord& tpl, const QString& baseName) {
    if (!storage_) return;
    WorkflowRecord copy = tpl;
    copy.id = generateId("wf");
    copy.name = uniqueName(baseName);
    const auto saved = storage_->saveWorkflow(copy);
    mutated_ = true;
    reloadRoster(saved.id);
}

void AgentLibraryDialog::showCreateMenu(QWidget* anchor) {
    CleanMenu menu(theme_, this);
    menu.setMinCardWidth(220);

    const auto templates = starterTemplates();
    for (const auto& t : templates) {
        if (t.id == "tpl_blank") {
            QAction* act = menu.addAction(renderVectorIcon(IconId::Plus, theme_.inkPrimary, 14), "空白智能体");
            CleanMenu::setShortcutHint(act, "空白");
            connect(act, &QAction::triggered, this, [this, t]() { createFromTemplate(t, "未命名智能体"); });
        }
    }
    menu.addSeparator();
    menu.addSectionTitle("从预设模板创建");
    for (const auto& t : templates) {
        if (t.id == "tpl_blank") continue;
        QAction* act = menu.addAction(renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14), t.name);
        CleanMenu::setShortcutHint(act, QString("%1 节点").arg(t.graph.nodes.size()));
        connect(act, &QAction::triggered, this, [this, t]() { createFromTemplate(t, t.name); });
    }
    menu.addSeparator();
    QAction* impAct = menu.addAction(renderVectorIcon(IconId::Folder, theme_.inkSecondary, 14), "导入智能体 JSON…");
    connect(impAct, &QAction::triggered, this, [this]() {
        const QString fp = QFileDialog::getOpenFileName(this, "导入智能体 JSON", dataDir_, "JSON (*.json)");
        if (fp.isEmpty() || !storage_) return;
        QFile f(fp);
        if (!f.open(QIODevice::ReadOnly)) return;
        const QJsonObject obj = QJsonDocument::fromJson(f.readAll()).object();
        const QJsonObject gObj = obj.contains("graph") ? obj.value("graph").toObject() : obj;
        WorkflowRecord rec;
        rec.id = generateId("wf");
        rec.name = uniqueName(obj.value("name").toString(QFileInfo(fp).baseName()));
        rec.description = obj.value("description").toString();
        rec.graph = WorkflowGraph::fromJson(gObj);
        const auto saved = storage_->saveWorkflow(rec);
        mutated_ = true;
        reloadRoster(saved.id);
    });

    menu.execAlignedBelow(anchor, true, 4);
}

void AgentLibraryDialog::reloadRoster(const QString& selectId) {
    allItems_.clear();
    allItems_.push_back(defaultAgentLoopBlueprint());
    int customCount = 0;
    if (storage_) {
        for (auto& wf : storage_->listWorkflows()) {
            allItems_.push_back(std::move(wf));
            ++customCount;
        }
    }
    countLbl_->setText(QString("1 内置 · %1 自定义").arg(customCount));

    const QString q = searchEd_ ? searchEd_->text().trimmed().toLower() : QString();
    filteredItems_.clear();
    rosterList_->blockSignals(true);
    rosterList_->clear();

    const QIcon defIc = renderVectorIcon(IconId::MessageSquare, theme_.inkPrimary, 14);
    const QIcon wfIc = renderVectorIcon(IconId::Layers, theme_.inkSecondary, 14);

    int targetRow = 0;
    for (const auto& wf : allItems_) {
        if (!q.isEmpty() && !wf.name.toLower().contains(q) && !wf.description.toLower().contains(q)) continue;
        const bool isBuiltIn = (wf.id == "builtin_default_agent");
        const bool isActive = (isBuiltIn && activeThreadWorkflowId_.isEmpty()) ||
                              (!isBuiltIn && wf.id == activeThreadWorkflowId_);
        const QString tag = isBuiltIn ? QString("内置 · %1 节点").arg(wf.graph.nodes.size())
                                      : QString("%1 节点 · %2 连线").arg(wf.graph.nodes.size()).arg(wf.graph.wires.size());
        const QString label = isActive ? QString("%1  [当前]\n%2").arg(wf.name, tag)
                                       : QString("%1\n%2").arg(wf.name, tag);
        auto* li = new QListWidgetItem(label);
        li->setIcon(isBuiltIn ? defIc : wfIc);
        rosterList_->addItem(li);
        if (wf.id == selectId) targetRow = static_cast<int>(filteredItems_.size());
        filteredItems_.push_back(wf);
    }
    rosterList_->blockSignals(false);

    if (!filteredItems_.empty()) {
        rosterList_->setCurrentRow(qBound(0, targetRow, static_cast<int>(filteredItems_.size()) - 1));
        curSelectedId_ = filteredItems_[rosterList_->currentRow()].id;
    } else {
        curSelectedId_.clear();
    }
    showSelectedDetails();
}

void AgentLibraryDialog::showSelectedDetails() {
    const WorkflowRecord* found = nullptr;
    for (const auto& item : filteredItems_) {
        if (item.id == curSelectedId_) { found = &item; break; }
    }
    if (!found) {
        badgeLbl_->setText("未选中");
        statsLbl_->clear();
        nameEd_->clear();
        descEd_->clear();
        nodePreviewList_->clear();
        return;
    }

    const bool isBuiltIn = (found->id == "builtin_default_agent");
    badgeLbl_->setText(isBuiltIn ? "内置核心引擎" : "自定义智能体");
    statsLbl_->setText(QString("%1 个节点 · %2 条连线").arg(found->graph.nodes.size()).arg(found->graph.wires.size()));

    nameEd_->setReadOnly(isBuiltIn);
    descEd_->setReadOnly(isBuiltIn);
    nameEd_->setText(found->name);
    descEd_->setPlainText(found->description);

    deleteBtn_->setVisible(!isBuiltIn);
    saveMetaBtn_->setVisible(!isBuiltIn);
    dupBtn_->setText(isBuiltIn ? "  派生自定义副本" : "  复制副本");

    nodePreviewList_->clear();
    for (const auto& n : found->graph.nodes) {
        const QString desc = n.description.trimmed().isEmpty() ? nodeMeta(n.type).displayName : n.description.trimmed();
        auto* ni = new QListWidgetItem(QString("%1  —  %2").arg(n.label, desc));
        ni->setIcon(renderVectorIcon(nodeTypeIconId(n.type), theme_.inkSecondary, 13));
        nodePreviewList_->addItem(ni);
    }
}

} // namespace af
