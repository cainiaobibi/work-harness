#pragma once

#include "ui/Theme.h"

#include <QHash>
#include <QLabel>
#include <QLineEdit>
#include <QPushButton>
#include <QScrollArea>
#include <QSplitter>
#include <QStackedWidget>
#include <QTabBar>
#include <QTreeWidget>
#include <QWidget>
#include <vector>

namespace af {

class CodeEditorWidget;
class MarkdownView;

// Native C++20 / Qt 6 Codex-style Right-Side File Explorer & Viewer:
// - Lazy-loaded zero-lock workspace directory tree (toggleable & searchable)
// - Multi-tab open files strip with dirty tracking
// - Code view with line-number gutter, restrained syntax highlighting, jump-to-line & optional inline edit/save
// - Native GFM Markdown preview <-> source toggle, plus crisp image preview & binary/large-file guard
class FileViewerPane : public QWidget {
    Q_OBJECT
public:
    explicit FileViewerPane(QWidget* parent = nullptr);
    ~FileViewerPane() override = default;

    void setTheme(const ThemePalette& theme);
    void setWorkspaceRoot(const QString& rootPath);
    QString workspaceRoot() const { return workspaceRoot_; }

    // Open a file by absolute or workspace-relative path (optionally jumping to 1-indexed line)
    bool openFile(const QString& pathOrRel, int lineNumber = 0);
    bool saveCurrentFile();
    void refreshWorkspace();
    void setTreeVisible(bool visible);
    bool hasOpenFile() const { return !openTabs_.empty(); }
    QString currentFilePath() const;

signals:
    void fileSaved(const QString& absPath);
    void statusToastRequested(const QString& title, const QString& detail);
    void openLocalFileRequested();

private:
    struct OpenFileTab {
        QString absPath;
        QString displayName;
        QString kind; // "code" | "markdown" | "image" | "binary"
        QString content;
        bool markdownPreview = true;
        bool editable = false;
        bool dirty = false;
        int lastLine = 0;
        qint64 fileSize = 0;
        qint64 mtimeMs = 0;
    };

    void applyThemeStyles();
    void populateDirectoryItem(QTreeWidgetItem* parentItem, const QString& dirPath);
    void rebuildTreeForFilter(const QString& query);
    void selectInTree(const QString& absPath);
    void showTabAt(int idx, int jumpLine = 0);
    void closeTabAt(int idx);
    void updateFileHeader();
    void reloadCurrentFromDiskIfUnmodified();
    void openExternalFileDialog();
    void revealCurrentInExplorer();
    QString resolvePath(const QString& pathOrRel) const;
    static bool isSkippedDirName(const QString& name);
    static bool isImageExt(const QString& ext);
    static bool isMarkdownExt(const QString& ext);

    ThemePalette theme_ = lightTheme();
    QString workspaceRoot_;

    QSplitter* splitter_ = nullptr;

    // Left compact workspace tree
    QWidget* treePane_ = nullptr;
    QLabel* treeTitleLbl_ = nullptr;
    QPushButton* treeRefreshBtn_ = nullptr;
    QPushButton* treeOpenAnyBtn_ = nullptr;
    QLineEdit* treeFilterEd_ = nullptr;
    QTreeWidget* treeWidget_ = nullptr;

    // Right viewer surface
    QWidget* viewerPane_ = nullptr;
    QWidget* tabStrip_ = nullptr;
    QPushButton* toggleTreeBtn_ = nullptr;
    QTabBar* tabBar_ = nullptr;

    QWidget* fileHeader_ = nullptr;
    QLabel* breadcrumbLbl_ = nullptr;
    QLabel* metaLbl_ = nullptr;
    QPushButton* mdModeBtn_ = nullptr;
    QPushButton* editSaveBtn_ = nullptr;
    QPushButton* copyPathBtn_ = nullptr;
    QPushButton* revealBtn_ = nullptr;

    QStackedWidget* stack_ = nullptr;
    // Page 0: Empty state
    QWidget* emptyPage_ = nullptr;
    QLabel* emptyTitleLbl_ = nullptr;
    QLabel* emptySubLbl_ = nullptr;
    QPushButton* emptyOpenBtn_ = nullptr;
    // Page 1: Code editor with line-number gutter & syntax highlighter
    CodeEditorWidget* codeEditor_ = nullptr;
    // Page 2: Rendered Markdown preview
    QScrollArea* mdScroll_ = nullptr;
    QWidget* mdHost_ = nullptr;
    MarkdownView* mdView_ = nullptr;
    // Page 3: Image preview
    QScrollArea* imgScroll_ = nullptr;
    QWidget* imgHost_ = nullptr;
    QLabel* imgLabel_ = nullptr;
    QLabel* imgMetaLbl_ = nullptr;
    // Page 4: Binary / Notice view
    QWidget* noticePage_ = nullptr;
    QLabel* noticeTitleLbl_ = nullptr;
    QLabel* noticeBodyLbl_ = nullptr;
    QPushButton* noticeRevealBtn_ = nullptr;

    std::vector<OpenFileTab> openTabs_;
    int activeTabIdx_ = -1;
    bool syncingEditor_ = false;
    bool treeVisible_ = true;
};

} // namespace af
