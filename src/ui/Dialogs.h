#pragma once

#include "core/AiArchitect.h"
#include "core/CloudSync.h"
#include "core/ExtensionInstaller.h"
#include "core/LlmClient.h"
#include "core/Models.h"
#include "core/Storage.h"
#include "ui/Theme.h"

#include <QCheckBox>
#include <QComboBox>
#include <QDialog>
#include <QLabel>
#include <QLineEdit>
#include <QListWidget>
#include <QPlainTextEdit>
#include <QPushButton>
#include <QSpinBox>
#include <QTabWidget>
#include <QVBoxLayout>

namespace af {

class ProvidersDialog : public QDialog {
    Q_OBJECT
public:
    ProvidersDialog(Storage* storage, LlmClient* llmClient, QWidget* parent = nullptr);

private:
    void reloadList();
    void loadForm(const ProviderConfig& cfg);
    void resetForm();

    Storage* storage_ = nullptr;
    LlmClient* llmClient_ = nullptr;
    std::vector<ProviderConfig> providers_;

    QListWidget* listWidget_ = nullptr;
    QString editingId_;
    QLineEdit* nameEdit_ = nullptr;
    QComboBox* typeCombo_ = nullptr;
    QLineEdit* urlEdit_ = nullptr;
    QLineEdit* modelEdit_ = nullptr;
    QLineEdit* keyEdit_ = nullptr;
    QCheckBox* defaultChk_ = nullptr;
    QLabel* testResultLbl_ = nullptr;
    QPushButton* testBtn_ = nullptr;
};

class ExportDialog : public QDialog {
    Q_OBJECT
public:
    ExportDialog(const WorkflowRecord& workflow, const QString& defaultExportRoot, QWidget* parent = nullptr);

private:
    WorkflowRecord workflow_;
    QString defaultExportRoot_;
    QListWidget* fileList_ = nullptr;
    QPlainTextEdit* codePreview_ = nullptr;
    QLabel* statusLbl_ = nullptr;
    std::vector<QString> fileContents_;
};

class RunLaunchDialog : public QDialog {
    Q_OBJECT
public:
    RunLaunchDialog(const QString& mode, const QString& defaultInput, int providerCount, QWidget* parent = nullptr);

    QString inputText() const { return inputEdit_->toPlainText(); }
    int maxSteps() const { return maxStepsSpin_->value(); }

private:
    QPlainTextEdit* inputEdit_ = nullptr;
    QSpinBox* maxStepsSpin_ = nullptr;
};

class AiEngineDialog : public QDialog {
    Q_OBJECT
public:
    AiEngineDialog(Storage* storage,
                   LlmClient* llmClient,
                   const AiArchitectConfig& currentCfg,
                   bool bridgeListening,
                   const QString& bridgeScriptPath,
                   QWidget* parent = nullptr);

    AiArchitectConfig config() const;
    QString supervisorProviderId() const;
    QString supervisorModelOverride() const;

private:
    void reloadProviders(const QString& selectId, const QString& selectSupId = {});

    Storage* storage_ = nullptr;
    LlmClient* llmClient_ = nullptr;
    QComboBox* driverCombo_ = nullptr;
    QComboBox* providerCombo_ = nullptr;
    QLineEdit* modelOverrideEd_ = nullptr;
    QComboBox* supervisorProviderCombo_ = nullptr;
    QLineEdit* supervisorModelEd_ = nullptr;
    QLineEdit* cliCmdEd_ = nullptr;
    QCheckBox* bridgeEnableChk_ = nullptr;
    QSpinBox* bridgePortSpin_ = nullptr;
    QLabel* copyStatusLbl_ = nullptr;
};

// Quiet Codex-monochrome modal asking whether to open an independent context thread
// or reuse the active conversation when creating / switching agents on a non-empty thread.
class AgentContextChoiceDialog : public QDialog {
    Q_OBJECT
public:
    enum class Choice { Cancel, NewIndependentThread, ReuseCurrentThread };

    AgentContextChoiceDialog(const ThemePalette& theme,
                             const QString& title,
                             const QString& subtitle,
                             const QString& defaultAgentName,
                             bool showNameInput,
                             QWidget* parent = nullptr);

    Choice choice() const { return choice_; }
    QString agentName() const;

private:
    Choice choice_ = Choice::Cancel;
    QLineEdit* nameEdit_ = nullptr;
    QString defaultName_;
};

// Discover real SKILL.md files across workspace, plugins, app data, and user ~/.agents/skills
std::vector<SkillEntry> discoverAvailableSkills(const QString& workspaceRoot, const QString& appDataDir);
std::vector<McpServerConfig> loadMcpServers(Storage* storage);
void saveMcpServers(Storage* storage, const std::vector<McpServerConfig>& servers);

// Searchable @ Mention quick-picker (files, folders, open right-pane file, active canvas nodes)
class MentionPickerDialog : public QDialog {
    Q_OBJECT
public:
    MentionPickerDialog(const ThemePalette& theme,
                        const QString& workspaceRoot,
                        const QString& openFilePath,
                        const WorkflowGraph& graph,
                        QWidget* parent = nullptr);

    std::optional<ComposerContextItem> pickedItem() const { return picked_; }

private:
    void rebuildList(const QString& query);

    ThemePalette theme_;
    QLineEdit* searchEd_ = nullptr;
    QListWidget* listWidget_ = nullptr;
    std::vector<ComposerContextItem> allItems_;
    std::vector<ComposerContextItem> filteredItems_;
    std::optional<ComposerContextItem> picked_;
};

// MCP Connections manager persisted in SQLite app_settings (with DPAPI-protected env/headers & live tools/list sync)
class McpManagerDialog : public QDialog {
    Q_OBJECT
public:
    McpManagerDialog(const ThemePalette& theme, Storage* storage, QWidget* parent = nullptr);

private:
    void reloadList();
    void loadForm(const McpServerConfig& cfg);
    void resetForm();
    McpServerConfig buildConfigFromForm() const;

    ThemePalette theme_;
    Storage* storage_ = nullptr;
    std::vector<McpServerConfig> servers_;
    QString editingId_;
    QListWidget* listWidget_ = nullptr;
    QLineEdit* nameEd_ = nullptr;
    QComboBox* transportCombo_ = nullptr;
    QLineEdit* targetEd_ = nullptr;
    QLineEdit* argsEd_ = nullptr;
    QLineEdit* cwdEd_ = nullptr;
    QPlainTextEdit* envOrHeadersEd_ = nullptr;
    QLabel* envOrHeadersLbl_ = nullptr;
    QLabel* syncStatusLbl_ = nullptr;
    QPushButton* syncBtn_ = nullptr;
    QCheckBox* enabledChk_ = nullptr;
};

// Universal MCP / Skill / Plugin Installer (GitHub Repo URL, Standard mcpServers/server.json Paste, Local Folder or SKILL.md)
class ExtensionInstallDialog : public QDialog {
    Q_OBJECT
public:
    ExtensionInstallDialog(const ThemePalette& theme,
                           Storage* storage,
                           const QString& dataDir,
                           int initialTab = 0,
                           QWidget* parent = nullptr);

    bool installedAnything() const { return installedAnything_; }

private:
    void populatePreview(const ExtensionInspectionResult& res);
    void runInstallAndOptionalSync();

    ThemePalette theme_;
    Storage* storage_ = nullptr;
    QString dataDir_;
    ExtensionInspectionResult currentInspection_;
    bool installedAnything_ = false;

    QTabWidget* tabs_ = nullptr;
    QLineEdit* ghRepoEd_ = nullptr;
    QPushButton* ghFetchBtn_ = nullptr;
    QPlainTextEdit* jsonEd_ = nullptr;
    QPushButton* jsonParseBtn_ = nullptr;
    QLabel* statusLbl_ = nullptr;
    QListWidget* previewList_ = nullptr;
    QCheckBox* autoSyncChk_ = nullptr;
    QPushButton* installBtn_ = nullptr;
};

// Cloud Account Login / Registration & Zero-Secret Sync Dashboard
class CloudAccountDialog : public QDialog {
    Q_OBJECT
public:
    CloudAccountDialog(const ThemePalette& theme,
                       Storage* storage,
                       const QString& dataDir,
                       CloudSyncClient* cloudClient,
                       QWidget* parent = nullptr);

    bool syncedOrChanged() const { return syncedOrChanged_; }

private:
    void rebuildUi();
    QWidget* buildAuthView();
    QWidget* buildDashboardView();

    ThemePalette theme_;
    Storage* storage_ = nullptr;
    QString dataDir_;
    CloudSyncClient* cloud_ = nullptr;
    QVBoxLayout* rootLay_ = nullptr;
    QWidget* bodyHost_ = nullptr;
    QString pendingToast_;
    bool pendingToastIsError_ = false;
    bool syncedOrChanged_ = false;
};

// Native C++20 Codex-Monochrome Agent Library Manager:
// Browse built-in & custom agents, inspect node topologies, rename/edit description,
// create from blank/templates, import JSON, duplicate, export plugin, delete safely,
// and launch directly in canvas or a fresh independent thread!
class AgentLibraryDialog : public QDialog {
    Q_OBJECT
public:
    enum class Action { None, OpenInCanvas, StartNewThread };

    AgentLibraryDialog(const ThemePalette& theme,
                       Storage* storage,
                       const QString& dataDir,
                       const QString& activeThreadWorkflowId,
                       QWidget* parent = nullptr);

    Action requestedAction() const { return action_; }
    QString selectedWorkflowId() const { return actionWorkflowId_; } // empty or "builtin_default_agent" for default agent
    bool libraryMutated() const { return mutated_; }

private:
    void reloadRoster(const QString& selectId = {});
    void showSelectedDetails();
    void showCreateMenu(QWidget* anchor);
    void createFromTemplate(const WorkflowRecord& tpl, const QString& baseName);
    QString uniqueName(const QString& baseName) const;

    ThemePalette theme_;
    Storage* storage_ = nullptr;
    QString dataDir_;
    QString activeThreadWorkflowId_;

    std::vector<WorkflowRecord> allItems_; // index 0 = builtin_default_agent, rest = saved workflows
    std::vector<WorkflowRecord> filteredItems_;
    QString curSelectedId_;

    QLabel* countLbl_ = nullptr;
    QLineEdit* searchEd_ = nullptr;
    QPushButton* newAgentBtn_ = nullptr;
    QListWidget* rosterList_ = nullptr;

    // Right detail card
    QLabel* badgeLbl_ = nullptr;
    QLineEdit* nameEd_ = nullptr;
    QPlainTextEdit* descEd_ = nullptr;
    QLabel* statsLbl_ = nullptr;
    QListWidget* nodePreviewList_ = nullptr;
    QPushButton* saveMetaBtn_ = nullptr;
    QPushButton* dupBtn_ = nullptr;
    QPushButton* exportBtn_ = nullptr;
    QPushButton* deleteBtn_ = nullptr;
    QPushButton* startThreadBtn_ = nullptr;
    QPushButton* openCanvasBtn_ = nullptr;

    Action action_ = Action::None;
    QString actionWorkflowId_;
    bool mutated_ = false;
};

} // namespace af
