#include "ui/FileViewerPane.h"
#include "ui/MarkdownView.h"
#include "ui/VectorIcons.h"

#include <QApplication>
#include <QClipboard>
#include <QDateTime>
#include <QDesktopServices>
#include <QDir>
#include <QFile>
#include <QFileDialog>
#include <QFileInfo>
#include <QHBoxLayout>
#include <QPainter>
#include <QPixmap>
#include <QPlainTextEdit>
#include <QProcess>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QSyntaxHighlighter>
#include <QTextBlock>
#include <QTextCharFormat>
#include <QTimer>
#include <QUrl>
#include <QVBoxLayout>
#include <algorithm>
#include <cmath>

namespace af {

namespace {

constexpr int kRolePath = Qt::UserRole + 1;
constexpr int kRoleIsDir = Qt::UserRole + 2;
constexpr int kRoleLoaded = Qt::UserRole + 3;
constexpr qint64 kMaxDirectTextBytes = 2 * 1024 * 1024; // 2 MB cap for smooth instant rendering

QString formatFileSize(qint64 bytes) {
    if (bytes < 1024) return QString("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QString("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QString("%1 MB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 2));
}

// ==================== Restrained Codex-Tone Syntax Highlighter ====================
class CodeSyntaxHighlighter : public QSyntaxHighlighter {
public:
    explicit CodeSyntaxHighlighter(QTextDocument* doc) : QSyntaxHighlighter(doc) {}

    void configure(const QString& extLower, const ThemePalette& th) {
        ext_ = extLower;
        dark_ = th.dark;
        rules_.clear();

        auto mkFmt = [](const QColor& fg, bool bold = false, bool italic = false) {
            QTextCharFormat f;
            f.setForeground(fg);
            if (bold) f.setFontWeight(QFont::DemiBold);
            if (italic) f.setFontItalic(true);
            return f;
        };

        // Calm, refined editorial palette (zero harsh neon!)
        const QColor kwCol  = dark_ ? QColor("#93B4F5") : QColor("#2451A6");
        const QColor tyCol  = dark_ ? QColor("#C4A5F5") : QColor("#6E3FA3");
        const QColor strCol = dark_ ? QColor("#8CCCA7") : QColor("#1E6F4E");
        const QColor numCol = dark_ ? QColor("#E2B37D") : QColor("#9E5516");
        const QColor cmtCol = dark_ ? QColor("#6E7380") : QColor("#8A909B");
        const QColor preCol = dark_ ? QColor("#D69BB8") : QColor("#8E3460");

        commentFmt_ = mkFmt(cmtCol, false, true);
        const QTextCharFormat kwFmt  = mkFmt(kwCol, true);
        const QTextCharFormat tyFmt  = mkFmt(tyCol, false);
        const QTextCharFormat strFmt = mkFmt(strCol, false);
        const QTextCharFormat numFmt = mkFmt(numCol, false);
        const QTextCharFormat preFmt = mkFmt(preCol, false);

        QStringList keywords;
        bool useHashComment = false;
        bool useSlashComment = true;
        bool useBlockComment = true;

        if (ext_ == "cpp" || ext_ == "cc" || ext_ == "cxx" || ext_ == "c" || ext_ == "h" || ext_ == "hpp" || ext_ == "hh") {
            keywords = {"alignas","alignof","auto","bool","break","case","catch","char","class","const","constexpr","continue",
                        "default","delete","do","double","else","enum","explicit","extern","false","float","for","friend",
                        "goto","if","inline","int","long","mutable","namespace","new","noexcept","nullptr","operator","override",
                        "private","protected","public","return","short","signed","sizeof","static","struct","switch","template",
                        "this","throw","true","try","typedef","typename","union","unsigned","using","virtual","void","volatile","while",
                        "signals","slots","emit","Q_OBJECT"};
            rules_.push_back({QRegularExpression(R"(^\s*#\s*[A-Za-z_]+)"), preFmt});
            rules_.push_back({QRegularExpression(R"(\b(?:Q[A-Z][A-Za-z0-9_]*|std::[a-z0-9_]+|size_t|uint\d+_t|int\d+_t|qreal|qint64)\b)"), tyFmt});
        } else if (ext_ == "js" || ext_ == "mjs" || ext_ == "cjs" || ext_ == "ts" || ext_ == "tsx" || ext_ == "jsx") {
            keywords = {"async","await","break","case","catch","class","const","continue","debugger","default","delete","do",
                        "else","export","extends","false","finally","for","from","function","if","import","in","instanceof",
                        "interface","let","new","null","of","private","protected","public","readonly","return","static","super",
                        "switch","this","throw","true","try","type","typeof","undefined","var","void","while","yield"};
            rules_.push_back({QRegularExpression(R"(\b(?:Array|Object|String|Number|Boolean|Promise|Map|Set|Math|Date|JSON|Error|RegExp|CanvasRenderingContext2D|HTMLElement|document|window|console)\b)"), tyFmt});
        } else if (ext_ == "py" || ext_ == "pyw") {
            useHashComment = true;
            useSlashComment = false;
            useBlockComment = false;
            keywords = {"and","as","assert","async","await","break","class","continue","def","del","elif","else","except",
                        "False","finally","for","from","global","if","import","in","is","lambda","None","nonlocal","not",
                        "or","pass","raise","return","True","try","while","with","yield","self"};
            rules_.push_back({QRegularExpression(R"(@[A-Za-z_][A-Za-z0-9_\.]*)"), preFmt});
        } else if (ext_ == "ps1" || ext_ == "psm1" || ext_ == "sh" || ext_ == "bash" || ext_ == "yaml" || ext_ == "yml" || ext_ == "toml" || ext_ == "cmake" || ext_ == "txt") {
            useHashComment = true;
            useSlashComment = false;
            useBlockComment = false;
            if (ext_ == "ps1" || ext_ == "psm1" || ext_ == "sh" || ext_ == "bash") {
                keywords = {"if","else","elseif","elif","fi","for","foreach","while","do","done","function","param","return","try","catch","finally","switch","in","then","true","false"};
                rules_.push_back({QRegularExpression(R"(\$[A-Za-z_][A-Za-z0-9_]*)"), tyFmt});
            } else if (ext_ == "cmake") {
                keywords = {"cmake_minimum_required","project","set","find_package","add_executable","add_library","target_link_libraries","target_include_directories","target_compile_options","if","else","endif","foreach","endforeach"};
            } else if (ext_ == "yaml" || ext_ == "yml" || ext_ == "toml") {
                rules_.push_back({QRegularExpression(R"(^\s*[A-Za-z0-9_.\-]+(?=\s*[:=]))"), kwFmt});
            }
        } else if (ext_ == "json") {
            useSlashComment = false;
            useBlockComment = false;
            keywords = {"true","false","null"};
            rules_.push_back({QRegularExpression(R"("([^"\\]|\\.)*"(?=\s*:))"), kwFmt});
        } else if (ext_ == "css" || ext_ == "scss") {
            useSlashComment = false;
            rules_.push_back({QRegularExpression(R"([.#]?[A-Za-z_-][A-Za-z0-9_-]*(?=\s*\{))"), tyFmt});
            rules_.push_back({QRegularExpression(R"(\b[a-z-]+(?=\s*:))"), kwFmt});
            rules_.push_back({QRegularExpression(R"(#[0-9a-fA-F]{3,8}\b)"), numFmt});
        } else if (ext_ == "html" || ext_ == "htm" || ext_ == "xml" || ext_ == "svg") {
            useSlashComment = false;
            useBlockComment = false;
            rules_.push_back({QRegularExpression(R"(</?[A-Za-z][A-Za-z0-9:_-]*)"), kwFmt});
            rules_.push_back({QRegularExpression(R"(\b[A-Za-z_:-]+(?=\s*=))"), tyFmt});
            rules_.push_back({QRegularExpression(R"(<!--.*?-->)"), commentFmt_});
        } else if (ext_ == "sql") {
            useSlashComment = false;
            keywords = {"SELECT","FROM","WHERE","INSERT","INTO","VALUES","UPDATE","SET","DELETE","CREATE","TABLE","INDEX",
                        "IF","NOT","EXISTS","PRIMARY","KEY","TEXT","INTEGER","REAL","NULL","DEFAULT","ORDER","BY","LIMIT",
                        "AND","OR","AS","JOIN","LEFT","ON","GROUP","DROP","ALTER","BEGIN","COMMIT","ROLLBACK",
                        "select","from","where","insert","into","values","update","set","delete","create","table"};
            rules_.push_back({QRegularExpression(R"(--[^\n]*)"), commentFmt_});
        }

        if (!keywords.isEmpty()) {
            const QString pat = QStringLiteral("\\b(?:") + keywords.join('|') + QStringLiteral(")\\b");
            rules_.push_back({QRegularExpression(pat), kwFmt});
        }

        // Numbers
        rules_.push_back({QRegularExpression(R"(\b(?:0x[0-9a-fA-F]+|\d+(?:\.\d+)?)\b)"), numFmt});

        // Strings (double, single, backtick) — placed after keywords so strings override keywords!
        if (ext_ == "json") {
            rules_.push_back({QRegularExpression(R"((?<=:)\s*"([^"\\]|\\.)*")"), strFmt});
        } else {
            rules_.push_back({QRegularExpression(R"("([^"\\]|\\.)*")"), strFmt});
            rules_.push_back({QRegularExpression(R"('([^'\\]|\\.)*')"), strFmt});
            if (ext_ == "js" || ext_ == "ts" || ext_ == "jsx" || ext_ == "tsx" || ext_ == "mjs" || ext_ == "cjs") {
                rules_.push_back({QRegularExpression(R"(`([^`\\]|\\.)*`)"), strFmt});
            }
        }

        // Single-line comments last so they override strings/keywords inside comments
        if (useSlashComment) rules_.push_back({QRegularExpression(R"(//[^\n]*)"), commentFmt_});
        if (useHashComment) rules_.push_back({QRegularExpression(R"(#[^\n]*)"), commentFmt_});

        useBlockComment_ = useBlockComment;
        rehighlight();
    }

protected:
    void highlightBlock(const QString& text) override {
        for (const auto& r : rules_) {
            auto it = r.re.globalMatch(text);
            while (it.hasNext()) {
                const auto m = it.next();
                setFormat(m.capturedStart(), m.capturedLength(), r.fmt);
            }
        }

        if (!useBlockComment_) return;
        setCurrentBlockState(0);
        int startIndex = (previousBlockState() == 1) ? 0 : text.indexOf("/*");
        while (startIndex >= 0) {
            const int endIndex = text.indexOf("*/", startIndex + (previousBlockState() == 1 && startIndex == 0 ? 0 : 2));
            int commentLen = 0;
            if (endIndex == -1) {
                setCurrentBlockState(1);
                commentLen = text.length() - startIndex;
            } else {
                commentLen = endIndex - startIndex + 2;
            }
            setFormat(startIndex, commentLen, commentFmt_);
            startIndex = text.indexOf("/*", startIndex + commentLen);
        }
    }

private:
    struct Rule {
        QRegularExpression re;
        QTextCharFormat fmt;
    };
    QString ext_;
    bool dark_ = false;
    bool useBlockComment_ = true;
    std::vector<Rule> rules_;
    QTextCharFormat commentFmt_;
};

} // namespace

// ==================== CodeEditorWidget (Monochrome Gutter + Jump-to-Line) ====================
class CodeEditorWidget : public QPlainTextEdit {
public:
    explicit CodeEditorWidget(QWidget* parent = nullptr)
        : QPlainTextEdit(parent),
          gutter_(new GutterWidget(this)),
          highlighter_(new CodeSyntaxHighlighter(document())) {
        setReadOnly(true);
        setFrameShape(QFrame::NoFrame);
        setLineWrapMode(QPlainTextEdit::NoWrap);
        setTabStopDistance(28.0);
        QFont f("Consolas", 10);
        f.setStyleHint(QFont::Monospace);
        setFont(f);

        connect(this, &QPlainTextEdit::blockCountChanged, this, [this](int) { updateGutterWidth(); });
        connect(this, &QPlainTextEdit::updateRequest, this, [this](const QRect& rect, int dy) {
            if (dy != 0) gutter_->scroll(0, dy);
            else gutter_->update(0, rect.y(), gutter_->width(), rect.height());
            if (rect.contains(viewport()->rect())) updateGutterWidth();
        });
        connect(this, &QPlainTextEdit::cursorPositionChanged, this, [this]() { highlightCurrentLine(); });
        updateGutterWidth();
    }

    void setTheme(const ThemePalette& th, const QString& extLower) {
        theme_ = th;
        ext_ = extLower;
        const QString bg = th.dark ? th.canvasBg.name() : th.surface.name();
        setStyleSheet(QString(
            "QPlainTextEdit { background:%1; color:%2; border:none; selection-background-color:%3; selection-color:%2; }"
        ).arg(bg, th.inkPrimary.name(), th.dark ? "#2E3545" : "#DCE6F7"));
        highlighter_->configure(ext_, th);
        highlightCurrentLine();
        gutter_->update();
    }

    void setLanguageExt(const QString& extLower) {
        ext_ = extLower;
        highlighter_->configure(ext_, theme_);
    }

    void jumpToLine(int oneBasedLine) {
        if (oneBasedLine <= 0) return;
        const QTextBlock blk = document()->findBlockByLineNumber(qMin(oneBasedLine - 1, qMax(0, blockCount() - 1)));
        if (!blk.isValid()) return;
        QTextCursor cur(blk);
        setTextCursor(cur);
        centerCursor();
        highlightCurrentLine();
    }

    int gutterWidth() const {
        int digits = 2;
        int maxLines = qMax(1, blockCount());
        while (maxLines >= 100) { maxLines /= 10; ++digits; }
        return 16 + fontMetrics().horizontalAdvance(QLatin1Char('9')) * (digits + 1);
    }

    void paintGutter(QPaintEvent* event) {
        QPainter painter(gutter_);
        const QColor bg = theme_.dark ? theme_.canvasBg : theme_.surface;
        painter.fillRect(event->rect(), bg);
        painter.setPen(theme_.border);
        painter.drawLine(gutter_->width() - 1, event->rect().top(), gutter_->width() - 1, event->rect().bottom());

        QTextBlock block = firstVisibleBlock();
        int blockNumber = block.blockNumber();
        int top = qRound(blockBoundingGeometry(block).translated(contentOffset()).top());
        int bottom = top + qRound(blockBoundingRect(block).height());
        const int curLine = textCursor().blockNumber();

        QFont gf = font();
        gf.setPointSizeF(9.0);
        painter.setFont(gf);

        while (block.isValid() && top <= event->rect().bottom()) {
            if (block.isVisible() && bottom >= event->rect().top()) {
                painter.setPen(blockNumber == curLine ? theme_.inkPrimary : theme_.inkMuted);
                painter.drawText(0, top, gutter_->width() - 10, fontMetrics().height(),
                                 Qt::AlignRight | Qt::AlignVCenter, QString::number(blockNumber + 1));
            }
            block = block.next();
            top = bottom;
            bottom = top + qRound(blockBoundingRect(block).height());
            ++blockNumber;
        }
    }

protected:
    void resizeEvent(QResizeEvent* event) override {
        QPlainTextEdit::resizeEvent(event);
        const QRect cr = contentsRect();
        gutter_->setGeometry(QRect(cr.left(), cr.top(), gutterWidth(), cr.height()));
    }

private:
    class GutterWidget : public QWidget {
    public:
        explicit GutterWidget(CodeEditorWidget* ed) : QWidget(ed), ed_(ed) {}
        QSize sizeHint() const override { return QSize(ed_->gutterWidth(), 0); }
    protected:
        void paintEvent(QPaintEvent* ev) override { ed_->paintGutter(ev); }
    private:
        CodeEditorWidget* ed_ = nullptr;
    };

    void updateGutterWidth() {
        setViewportMargins(gutterWidth(), 0, 0, 0);
    }

    void highlightCurrentLine() {
        QList<QTextEdit::ExtraSelection> extras;
        if (!document()->isEmpty()) {
            QTextEdit::ExtraSelection sel;
            QColor lineBg = theme_.dark ? QColor(255, 255, 255, 11) : QColor(0, 0, 0, 7);
            sel.format.setBackground(lineBg);
            sel.format.setProperty(QTextFormat::FullWidthSelection, true);
            sel.cursor = textCursor();
            sel.cursor.clearSelection();
            extras.append(sel);
        }
        setExtraSelections(extras);
        gutter_->update();
    }

    GutterWidget* gutter_ = nullptr;
    CodeSyntaxHighlighter* highlighter_ = nullptr;
    ThemePalette theme_ = lightTheme();
    QString ext_;
};

// ==================== FileViewerPane ====================
FileViewerPane::FileViewerPane(QWidget* parent) : QWidget(parent) {
    setObjectName("codexFileViewer");
    setAttribute(Qt::WA_StyledBackground, true);

    auto* root = new QVBoxLayout(this);
    root->setContentsMargins(0, 0, 0, 0);
    root->setSpacing(0);

    splitter_ = new QSplitter(Qt::Horizontal, this);
    splitter_->setHandleWidth(1);
    splitter_->setChildrenCollapsible(false);

    // ==================== Left: Compact Zero-Lock Workspace Tree ====================
    treePane_ = new QWidget(splitter_);
    treePane_->setObjectName("fvTreePane");
    treePane_->setMinimumWidth(160);
    treePane_->setMaximumWidth(340);
    auto* trl = new QVBoxLayout(treePane_);
    trl->setContentsMargins(8, 8, 8, 8);
    trl->setSpacing(6);

    auto* thdr = new QHBoxLayout();
    thdr->setContentsMargins(4, 0, 0, 0);
    thdr->setSpacing(4);
    treeTitleLbl_ = new QLabel("工作区文件", treePane_);
    thdr->addWidget(treeTitleLbl_, 1);

    treeOpenAnyBtn_ = new QPushButton(treePane_);
    treeOpenAnyBtn_->setFixedSize(24, 24);
    treeOpenAnyBtn_->setCursor(Qt::PointingHandCursor);
    treeOpenAnyBtn_->setToolTip("打开任意本地文件…");
    connect(treeOpenAnyBtn_, &QPushButton::clicked, this, &FileViewerPane::openExternalFileDialog);
    thdr->addWidget(treeOpenAnyBtn_);

    treeRefreshBtn_ = new QPushButton(treePane_);
    treeRefreshBtn_->setFixedSize(24, 24);
    treeRefreshBtn_->setCursor(Qt::PointingHandCursor);
    treeRefreshBtn_->setToolTip("刷新工作区文件树");
    connect(treeRefreshBtn_, &QPushButton::clicked, this, &FileViewerPane::refreshWorkspace);
    thdr->addWidget(treeRefreshBtn_);
    trl->addLayout(thdr);

    treeFilterEd_ = new QLineEdit(treePane_);
    treeFilterEd_->setPlaceholderText("筛选文件…");
    treeFilterEd_->setClearButtonEnabled(true);
    treeFilterEd_->setFixedHeight(27);
    connect(treeFilterEd_, &QLineEdit::textChanged, this, &FileViewerPane::rebuildTreeForFilter);
    trl->addWidget(treeFilterEd_);

    treeWidget_ = new QTreeWidget(treePane_);
    treeWidget_->setHeaderHidden(true);
    treeWidget_->setIndentation(14);
    treeWidget_->setUniformRowHeights(true);
    treeWidget_->setAnimated(false);
    treeWidget_->setFrameShape(QFrame::NoFrame);
    treeWidget_->setFocusPolicy(Qt::NoFocus);
    connect(treeWidget_, &QTreeWidget::itemExpanded, this, [this](QTreeWidgetItem* item) {
        if (!item || !item->data(0, kRoleIsDir).toBool() || item->data(0, kRoleLoaded).toBool()) return;
        item->takeChildren();
        populateDirectoryItem(item, item->data(0, kRolePath).toString());
        item->setData(0, kRoleLoaded, true);
    });
    connect(treeWidget_, &QTreeWidget::itemClicked, this, [this](QTreeWidgetItem* item) {
        if (!item) return;
        const QString p = item->data(0, kRolePath).toString();
        if (item->data(0, kRoleIsDir).toBool()) {
            item->setExpanded(!item->isExpanded());
        } else if (!p.isEmpty()) {
            openFile(p, 0);
        }
    });
    trl->addWidget(treeWidget_, 1);

    // ==================== Right: Tabbed File Content Surface ====================
    viewerPane_ = new QWidget(splitter_);
    viewerPane_->setObjectName("fvContentPane");
    auto* vrl = new QVBoxLayout(viewerPane_);
    vrl->setContentsMargins(0, 0, 0, 0);
    vrl->setSpacing(0);

    // Multi-file tab strip
    tabStrip_ = new QWidget(viewerPane_);
    tabStrip_->setObjectName("fvTabStrip");
    tabStrip_->setFixedHeight(34);
    auto* tsl = new QHBoxLayout(tabStrip_);
    tsl->setContentsMargins(6, 0, 6, 0);
    tsl->setSpacing(4);

    toggleTreeBtn_ = new QPushButton(tabStrip_);
    toggleTreeBtn_->setFixedSize(26, 26);
    toggleTreeBtn_->setCursor(Qt::PointingHandCursor);
    toggleTreeBtn_->setToolTip("展开 / 收起文件目录树");
    connect(toggleTreeBtn_, &QPushButton::clicked, this, [this]() { setTreeVisible(!treeVisible_); });
    tsl->addWidget(toggleTreeBtn_);

    tabBar_ = new QTabBar(tabStrip_);
    tabBar_->setTabsClosable(false); // Custom crisp monochrome close button (avoids Fusion's loud red square X!)
    tabBar_->setExpanding(false);
    tabBar_->setMovable(true);
    tabBar_->setDrawBase(false);
    tabBar_->setElideMode(Qt::ElideMiddle);
    tabBar_->setUsesScrollButtons(true);
    connect(tabBar_, &QTabBar::currentChanged, this, [this](int idx) {
        if (idx >= 0 && idx < static_cast<int>(openTabs_.size()) && idx != activeTabIdx_) {
            showTabAt(idx, 0);
        }
    });
    connect(tabBar_, &QTabBar::tabMoved, this, [this](int from, int to) {
        if (from < 0 || to < 0 || from >= static_cast<int>(openTabs_.size()) || to >= static_cast<int>(openTabs_.size())) return;
        auto moved = std::move(openTabs_[from]);
        openTabs_.erase(openTabs_.begin() + from);
        openTabs_.insert(openTabs_.begin() + to, std::move(moved));
        activeTabIdx_ = tabBar_->currentIndex();
    });
    tsl->addWidget(tabBar_, 1);
    vrl->addWidget(tabStrip_);

    // Active file breadcrumb & action bar
    fileHeader_ = new QWidget(viewerPane_);
    fileHeader_->setObjectName("fvFileHdr");
    fileHeader_->setFixedHeight(32);
    auto* fhl = new QHBoxLayout(fileHeader_);
    fhl->setContentsMargins(12, 0, 8, 0);
    fhl->setSpacing(6);

    breadcrumbLbl_ = new QLabel("", fileHeader_);
    breadcrumbLbl_->setTextInteractionFlags(Qt::TextSelectableByMouse);
    fhl->addWidget(breadcrumbLbl_, 1);

    metaLbl_ = new QLabel("", fileHeader_);
    fhl->addWidget(metaLbl_);

    mdModeBtn_ = new QPushButton("源码", fileHeader_);
    mdModeBtn_->setFixedHeight(22);
    mdModeBtn_->setCursor(Qt::PointingHandCursor);
    mdModeBtn_->setVisible(false);
    connect(mdModeBtn_, &QPushButton::clicked, this, [this]() {
        if (activeTabIdx_ < 0 || activeTabIdx_ >= static_cast<int>(openTabs_.size())) return;
        auto& tab = openTabs_[activeTabIdx_];
        if (tab.kind != "markdown") return;
        tab.markdownPreview = !tab.markdownPreview;
        showTabAt(activeTabIdx_, 0);
    });
    fhl->addWidget(mdModeBtn_);

    editSaveBtn_ = new QPushButton("编辑", fileHeader_);
    editSaveBtn_->setFixedHeight(22);
    editSaveBtn_->setCursor(Qt::PointingHandCursor);
    editSaveBtn_->setVisible(false);
    connect(editSaveBtn_, &QPushButton::clicked, this, [this]() {
        if (activeTabIdx_ < 0 || activeTabIdx_ >= static_cast<int>(openTabs_.size())) return;
        auto& tab = openTabs_[activeTabIdx_];
        if (tab.dirty) {
            saveCurrentFile();
            return;
        }
        tab.editable = !tab.editable;
        if (tab.kind == "markdown" && tab.editable && tab.markdownPreview) {
            tab.markdownPreview = false;
            showTabAt(activeTabIdx_, 0);
            return;
        }
        codeEditor_->setReadOnly(!tab.editable);
        if (tab.editable) codeEditor_->setFocus();
        updateFileHeader();
    });
    fhl->addWidget(editSaveBtn_);

    copyPathBtn_ = new QPushButton(fileHeader_);
    copyPathBtn_->setFixedSize(24, 24);
    copyPathBtn_->setCursor(Qt::PointingHandCursor);
    copyPathBtn_->setToolTip("复制文件绝对路径");
    connect(copyPathBtn_, &QPushButton::clicked, this, [this]() {
        const QString p = currentFilePath();
        if (p.isEmpty()) return;
        QApplication::clipboard()->setText(QDir::toNativeSeparators(p));
        if (metaLbl_) {
            metaLbl_->setText("已复制路径");
            QTimer::singleShot(1500, this, [this]() { updateFileHeader(); });
        }
        emit statusToastRequested("已复制文件路径", QDir::toNativeSeparators(p));
    });
    fhl->addWidget(copyPathBtn_);

    revealBtn_ = new QPushButton(fileHeader_);
    revealBtn_->setFixedSize(24, 24);
    revealBtn_->setCursor(Qt::PointingHandCursor);
    revealBtn_->setToolTip("在系统资源管理器中定位");
    connect(revealBtn_, &QPushButton::clicked, this, &FileViewerPane::revealCurrentInExplorer);
    fhl->addWidget(revealBtn_);

    fileHeader_->setVisible(false);
    vrl->addWidget(fileHeader_);

    // Content stack (Empty / Code / Markdown / Image / Binary)
    stack_ = new QStackedWidget(viewerPane_);

    // Page 0: Empty state
    emptyPage_ = new QWidget(stack_);
    auto* el = new QVBoxLayout(emptyPage_);
    el->setAlignment(Qt::AlignCenter);
    el->setSpacing(10);
    emptyTitleLbl_ = new QLabel("右侧文件查看器", emptyPage_);
    emptyTitleLbl_->setAlignment(Qt::AlignCenter);
    emptySubLbl_ = new QLabel("在左侧目录树点击文件，或直接点击对话中的任意文件路径 / 工具卡片即可在此预览与编辑。", emptyPage_);
    emptySubLbl_->setWordWrap(true);
    emptySubLbl_->setMaximumWidth(320);
    emptySubLbl_->setAlignment(Qt::AlignCenter);
    emptyOpenBtn_ = new QPushButton("打开本地文件…", emptyPage_);
    emptyOpenBtn_->setFixedHeight(30);
    emptyOpenBtn_->setCursor(Qt::PointingHandCursor);
    connect(emptyOpenBtn_, &QPushButton::clicked, this, &FileViewerPane::openExternalFileDialog);
    el->addWidget(emptyTitleLbl_);
    el->addWidget(emptySubLbl_);
    el->addWidget(emptyOpenBtn_, 0, Qt::AlignCenter);
    stack_->addWidget(emptyPage_);

    // Page 1: Code editor
    codeEditor_ = new CodeEditorWidget(stack_);
    connect(codeEditor_, &QPlainTextEdit::textChanged, this, [this]() {
        if (syncingEditor_ || activeTabIdx_ < 0 || activeTabIdx_ >= static_cast<int>(openTabs_.size())) return;
        auto& tab = openTabs_[activeTabIdx_];
        if (!tab.editable) return;
        tab.content = codeEditor_->toPlainText();
        if (!tab.dirty) {
            tab.dirty = true;
            tabBar_->setTabText(activeTabIdx_, "• " + tab.displayName);
            updateFileHeader();
        }
    });
    stack_->addWidget(codeEditor_);

    // Page 2: Markdown rendered preview
    mdScroll_ = new QScrollArea(stack_);
    mdScroll_->setWidgetResizable(true);
    mdScroll_->setFrameShape(QFrame::NoFrame);
    mdHost_ = new QWidget(mdScroll_);
    auto* mdl = new QVBoxLayout(mdHost_);
    mdl->setContentsMargins(24, 18, 24, 32);
    mdl->setSpacing(0);
    mdView_ = new MarkdownView("", theme_, false, mdHost_);
    connect(mdView_, &MarkdownView::fileLinkActivated, this, [this](const QString& pathOrRel, int line) {
        openFile(pathOrRel, line);
    });
    mdl->addWidget(mdView_);
    mdl->addStretch(1);
    mdScroll_->setWidget(mdHost_);
    stack_->addWidget(mdScroll_);

    // Page 3: Image preview
    imgScroll_ = new QScrollArea(stack_);
    imgScroll_->setWidgetResizable(true);
    imgScroll_->setFrameShape(QFrame::NoFrame);
    imgHost_ = new QWidget(imgScroll_);
    auto* iml = new QVBoxLayout(imgHost_);
    iml->setContentsMargins(20, 20, 20, 20);
    iml->setSpacing(10);
    iml->setAlignment(Qt::AlignCenter);
    imgLabel_ = new QLabel(imgHost_);
    imgLabel_->setAlignment(Qt::AlignCenter);
    imgMetaLbl_ = new QLabel(imgHost_);
    imgMetaLbl_->setAlignment(Qt::AlignCenter);
    iml->addWidget(imgLabel_);
    iml->addWidget(imgMetaLbl_);
    imgScroll_->setWidget(imgHost_);
    stack_->addWidget(imgScroll_);

    // Page 4: Binary / Large file notice
    noticePage_ = new QWidget(stack_);
    auto* nl = new QVBoxLayout(noticePage_);
    nl->setAlignment(Qt::AlignCenter);
    nl->setSpacing(10);
    noticeTitleLbl_ = new QLabel("", noticePage_);
    noticeTitleLbl_->setAlignment(Qt::AlignCenter);
    noticeBodyLbl_ = new QLabel("", noticePage_);
    noticeBodyLbl_->setWordWrap(true);
    noticeBodyLbl_->setMaximumWidth(340);
    noticeBodyLbl_->setAlignment(Qt::AlignCenter);
    noticeRevealBtn_ = new QPushButton("在系统资源管理器中打开", noticePage_);
    noticeRevealBtn_->setFixedHeight(30);
    noticeRevealBtn_->setCursor(Qt::PointingHandCursor);
    connect(noticeRevealBtn_, &QPushButton::clicked, this, &FileViewerPane::revealCurrentInExplorer);
    nl->addWidget(noticeTitleLbl_);
    nl->addWidget(noticeBodyLbl_);
    nl->addWidget(noticeRevealBtn_, 0, Qt::AlignCenter);
    stack_->addWidget(noticePage_);

    vrl->addWidget(stack_, 1);

    splitter_->addWidget(treePane_);
    splitter_->addWidget(viewerPane_);
    splitter_->setStretchFactor(0, 0);
    splitter_->setStretchFactor(1, 1);
    splitter_->setSizes({198, 520});
    root->addWidget(splitter_, 1);

    applyThemeStyles();
}

bool FileViewerPane::isSkippedDirName(const QString& name) {
    static const QSet<QString> kSkip = {
        ".git", ".agentflow_tmp", "node_modules", "__pycache__", ".vs", ".idea", "CMakeFiles", ".venv", "venv"
    };
    return kSkip.contains(name);
}

bool FileViewerPane::isImageExt(const QString& ext) {
    static const QSet<QString> kImg = {"png", "jpg", "jpeg", "webp", "bmp", "gif", "ico", "svg"};
    return kImg.contains(ext.toLower());
}

bool FileViewerPane::isMarkdownExt(const QString& ext) {
    const QString e = ext.toLower();
    return e == "md" || e == "markdown" || e == "mdx";
}

void FileViewerPane::setTheme(const ThemePalette& theme) {
    theme_ = theme;
    applyThemeStyles();
    if (activeTabIdx_ >= 0 && activeTabIdx_ < static_cast<int>(openTabs_.size())) {
        const auto& tab = openTabs_[activeTabIdx_];
        const QString ext = QFileInfo(tab.absPath).suffix().toLower();
        codeEditor_->setTheme(theme_, ext);
        if (tab.kind == "markdown" && tab.markdownPreview) {
            mdView_->setMarkdownContent(tab.content, theme_, false);
        }
    } else {
        codeEditor_->setTheme(theme_, {});
    }
}

void FileViewerPane::setWorkspaceRoot(const QString& rootPath) {
    const QString clean = QDir::cleanPath(rootPath.trimmed());
    if (clean == workspaceRoot_ && treeWidget_->topLevelItemCount() > 0) return;
    workspaceRoot_ = clean;
    const QString dirName = QFileInfo(workspaceRoot_).fileName();
    treeTitleLbl_->setText(dirName.isEmpty() ? QString("工作区文件") : dirName);
    treeTitleLbl_->setToolTip(QDir::toNativeSeparators(workspaceRoot_));
    refreshWorkspace();
}

void FileViewerPane::refreshWorkspace() {
    if (!treeFilterEd_->text().trimmed().isEmpty()) {
        rebuildTreeForFilter(treeFilterEd_->text());
    } else {
        treeWidget_->clear();
        if (!workspaceRoot_.isEmpty() && QFileInfo(workspaceRoot_).isDir()) {
            populateDirectoryItem(nullptr, workspaceRoot_);
        }
    }
    reloadCurrentFromDiskIfUnmodified();
}

void FileViewerPane::setTreeVisible(bool visible) {
    treeVisible_ = visible;
    if (treePane_) treePane_->setVisible(visible);
    applyThemeStyles();
}

QString FileViewerPane::currentFilePath() const {
    if (activeTabIdx_ < 0 || activeTabIdx_ >= static_cast<int>(openTabs_.size())) return {};
    return openTabs_[activeTabIdx_].absPath;
}

void FileViewerPane::populateDirectoryItem(QTreeWidgetItem* parentItem, const QString& dirPath) {
    QDir dir(dirPath);
    if (!dir.exists()) return;
    const QFileInfoList entries = dir.entryInfoList(
        QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
        QDir::DirsFirst | QDir::Name | QDir::IgnoreCase
    );
    const QIcon folderIc = renderVectorIcon(IconId::Folder, theme_.inkSecondary, 13);
    const QIcon fileIc = renderVectorIcon(IconId::FileCheck, theme_.inkMuted, 12);

    int added = 0;
    for (const QFileInfo& fi : entries) {
        if (fi.isDir() && isSkippedDirName(fi.fileName())) continue;
        auto* item = parentItem ? new QTreeWidgetItem(parentItem) : new QTreeWidgetItem(treeWidget_);
        item->setText(0, fi.fileName());
        item->setToolTip(0, QDir::toNativeSeparators(fi.absoluteFilePath()));
        item->setData(0, kRolePath, QDir::cleanPath(fi.absoluteFilePath()));
        item->setData(0, kRoleIsDir, fi.isDir());
        item->setData(0, kRoleLoaded, false);
        item->setIcon(0, fi.isDir() ? folderIc : fileIc);
        if (fi.isDir()) {
            auto* placeholder = new QTreeWidgetItem(item);
            placeholder->setText(0, "…");
        }
        if (++added >= 400) break;
    }
}

void FileViewerPane::rebuildTreeForFilter(const QString& query) {
    const QString q = query.trimmed().toLower();
    treeWidget_->clear();
    if (workspaceRoot_.isEmpty() || !QFileInfo(workspaceRoot_).isDir()) return;
    if (q.isEmpty()) {
        populateDirectoryItem(nullptr, workspaceRoot_);
        return;
    }

    // Lightweight bounded breadth-first search (zero directory locks, instant!)
    const QIcon fileIc = renderVectorIcon(IconId::FileCheck, theme_.inkSecondary, 12);
    const QDir rootDir(workspaceRoot_);
    QStringList queue{workspaceRoot_};
    int scanned = 0;
    int matches = 0;

    while (!queue.isEmpty() && scanned < 2500 && matches < 120) {
        const QString cur = queue.takeFirst();
        QDir d(cur);
        const QFileInfoList entries = d.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot, QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo& fi : entries) {
            ++scanned;
            if (fi.isDir()) {
                if (!isSkippedDirName(fi.fileName())) queue.append(fi.absoluteFilePath());
                continue;
            }
            const QString rel = QDir::cleanPath(rootDir.relativeFilePath(fi.absoluteFilePath()));
            if (rel.toLower().contains(q)) {
                auto* item = new QTreeWidgetItem(treeWidget_);
                item->setText(0, rel);
                item->setToolTip(0, QDir::toNativeSeparators(fi.absoluteFilePath()));
                item->setData(0, kRolePath, QDir::cleanPath(fi.absoluteFilePath()));
                item->setData(0, kRoleIsDir, false);
                item->setIcon(0, fileIc);
                if (++matches >= 120) break;
            }
        }
    }
}

QString FileViewerPane::resolvePath(const QString& pathOrRel) const {
    QString p = pathOrRel.trimmed();
    if (p.isEmpty()) return {};
    if (p.startsWith("file:///")) {
        p = QUrl(p).toLocalFile();
    }
    p.replace('\\', '/');
    QFileInfo direct(p);
    if (direct.isAbsolute() && direct.exists() && direct.isFile()) {
        return QDir::cleanPath(direct.absoluteFilePath());
    }
    if (!workspaceRoot_.isEmpty()) {
        QFileInfo rel(QDir(workspaceRoot_).filePath(p));
        if (rel.exists() && rel.isFile()) {
            return QDir::cleanPath(rel.absoluteFilePath());
        }
        // Fallback: if agent wrote bare filename like "hud.js", search workspace safely
        if (!p.contains('/')) {
            QStringList queue{workspaceRoot_};
            int scanned = 0;
            while (!queue.isEmpty() && scanned < 1500) {
                const QString cur = queue.takeFirst();
                QDir d(cur);
                for (const QFileInfo& fi : d.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot)) {
                    ++scanned;
                    if (fi.isDir()) {
                        if (!isSkippedDirName(fi.fileName())) queue.append(fi.absoluteFilePath());
                    } else if (fi.fileName().compare(p, Qt::CaseInsensitive) == 0) {
                        return QDir::cleanPath(fi.absoluteFilePath());
                    }
                }
            }
        }
    }
    return {};
}

bool FileViewerPane::openFile(const QString& pathOrRel, int lineNumber) {
    const QString absPath = resolvePath(pathOrRel);
    if (absPath.isEmpty()) return false;

    const QFileInfo fi(absPath);
    if (!fi.exists() || !fi.isFile()) return false;

    // Check if already open
    for (int i = 0; i < static_cast<int>(openTabs_.size()); ++i) {
        if (QString::compare(openTabs_[i].absPath, absPath, Qt::CaseInsensitive) == 0) {
            tabBar_->setCurrentIndex(i);
            showTabAt(i, lineNumber);
            selectInTree(absPath);
            return true;
        }
    }

    OpenFileTab tab;
    tab.absPath = absPath;
    tab.displayName = fi.fileName();
    tab.fileSize = fi.size();
    tab.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    tab.lastLine = lineNumber;

    const QString ext = fi.suffix().toLower();
    if (isImageExt(ext)) {
        tab.kind = "image";
    } else if (fi.size() > kMaxDirectTextBytes) {
        tab.kind = "binary";
        tab.content = QString("文件体积较大（%1），为保持界面流畅已跳过全文载入。点击下方按钮可在系统默认程序中打开。").arg(formatFileSize(fi.size()));
    } else {
        QFile f(absPath);
        if (!f.open(QIODevice::ReadOnly)) return false;
        const QByteArray raw = f.readAll();
        const int probeLen = qMin(4096, static_cast<int>(raw.size()));
        bool hasNull = false;
        for (int k = 0; k < probeLen; ++k) {
            if (raw.at(k) == '\0') { hasNull = true; break; }
        }
        if (hasNull) {
            tab.kind = "binary";
            tab.content = QString("检测到二进制文件（%1），不支持文本直接渲染。").arg(formatFileSize(fi.size()));
        } else {
            tab.kind = isMarkdownExt(ext) ? "markdown" : "code";
            tab.markdownPreview = (tab.kind == "markdown" && lineNumber <= 0);
            tab.content = QString::fromUtf8(raw);
        }
    }

    openTabs_.push_back(std::move(tab));
    const int newIdx = static_cast<int>(openTabs_.size()) - 1;
    const int addedTab = tabBar_->addTab(openTabs_[newIdx].displayName);
    tabBar_->setTabToolTip(addedTab, QDir::toNativeSeparators(absPath));
    auto* closeBtn = new QPushButton(tabBar_);
    closeBtn->setFixedSize(16, 16);
    closeBtn->setCursor(Qt::PointingHandCursor);
    closeBtn->setToolTip("关闭标签页");
    closeBtn->setIcon(renderVectorIcon(IconId::Close, theme_.inkMuted, 10));
    closeBtn->setStyleSheet(QString(
        "QPushButton { background:transparent; border:none; border-radius:4px; padding:0; }"
        "QPushButton:hover { background:%1; }"
    ).arg(theme_.surfaceHover.name()));
    connect(closeBtn, &QPushButton::clicked, this, [this, closeBtn]() {
        for (int i = 0; i < tabBar_->count(); ++i) {
            if (tabBar_->tabButton(i, QTabBar::RightSide) == closeBtn) {
                closeTabAt(i);
                return;
            }
        }
    });
    tabBar_->setTabButton(addedTab, QTabBar::RightSide, closeBtn);
    tabBar_->setCurrentIndex(addedTab);
    showTabAt(addedTab, lineNumber);
    selectInTree(absPath);
    return true;
}

void FileViewerPane::showTabAt(int idx, int jumpLine) {
    if (idx < 0 || idx >= static_cast<int>(openTabs_.size())) {
        activeTabIdx_ = -1;
        fileHeader_->setVisible(false);
        stack_->setCurrentWidget(emptyPage_);
        return;
    }

    activeTabIdx_ = idx;
    auto& tab = openTabs_[idx];
    if (jumpLine > 0) {
        tab.lastLine = jumpLine;
        if (tab.kind == "markdown") tab.markdownPreview = false;
    }

    // Auto-refresh unmodified file if agent modified it on disk
    if (!tab.dirty && (tab.kind == "code" || tab.kind == "markdown")) {
        const QFileInfo fi(tab.absPath);
        const qint64 diskMtime = fi.lastModified().toMSecsSinceEpoch();
        if (fi.exists() && diskMtime != tab.mtimeMs && fi.size() <= kMaxDirectTextBytes) {
            QFile f(tab.absPath);
            if (f.open(QIODevice::ReadOnly)) {
                tab.content = QString::fromUtf8(f.readAll());
                tab.fileSize = fi.size();
                tab.mtimeMs = diskMtime;
            }
        }
    }

    fileHeader_->setVisible(true);
    updateFileHeader();

    if (tab.kind == "image") {
        QPixmap pm(tab.absPath);
        if (!pm.isNull()) {
            const QSize avail = imgScroll_->viewport()->size().shrunkBy(QMargins(36, 56, 36, 56));
            const int maxW = qMax(360, avail.width());
            const int maxH = qMax(260, avail.height());
            QPixmap scaled = (pm.width() > maxW || pm.height() > maxH)
                                 ? pm.scaled(maxW, maxH, Qt::KeepAspectRatio, Qt::SmoothTransformation)
                                 : pm;
            imgLabel_->setPixmap(scaled);
            imgMetaLbl_->setText(QString("%1 × %2 px · %3").arg(pm.width()).arg(pm.height()).arg(formatFileSize(tab.fileSize)));
        } else {
            imgLabel_->clear();
            imgMetaLbl_->setText("无法解码图片文件");
        }
        stack_->setCurrentWidget(imgScroll_);
        return;
    }

    if (tab.kind == "binary") {
        noticeTitleLbl_->setText(tab.displayName);
        noticeBodyLbl_->setText(tab.content);
        stack_->setCurrentWidget(noticePage_);
        return;
    }

    if (tab.kind == "markdown" && tab.markdownPreview) {
        mdView_->setMarkdownContent(tab.content, theme_, false);
        stack_->setCurrentWidget(mdScroll_);
        return;
    }

    // Code / Markdown Source view
    syncingEditor_ = true;
    const QString ext = QFileInfo(tab.absPath).suffix().toLower();
    codeEditor_->setReadOnly(!tab.editable);
    codeEditor_->setTheme(theme_, ext);
    codeEditor_->setPlainText(tab.content);
    syncingEditor_ = false;
    stack_->setCurrentWidget(codeEditor_);
    if (jumpLine > 0) {
        codeEditor_->jumpToLine(jumpLine);
    }
}

void FileViewerPane::closeTabAt(int idx) {
    if (idx < 0 || idx >= static_cast<int>(openTabs_.size())) return;
    openTabs_.erase(openTabs_.begin() + idx);
    tabBar_->blockSignals(true);
    tabBar_->removeTab(idx);
    tabBar_->blockSignals(false);

    if (openTabs_.empty()) {
        showTabAt(-1, 0);
    } else {
        const int nextIdx = qMin(idx, static_cast<int>(openTabs_.size()) - 1);
        tabBar_->setCurrentIndex(nextIdx);
        showTabAt(nextIdx, 0);
    }
}

bool FileViewerPane::saveCurrentFile() {
    if (activeTabIdx_ < 0 || activeTabIdx_ >= static_cast<int>(openTabs_.size())) return false;
    auto& tab = openTabs_[activeTabIdx_];
    if (tab.kind != "code" && tab.kind != "markdown") return false;
    if (!tab.dirty) return true;

    QFile f(tab.absPath);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) return false;
    const QByteArray bytes = tab.content.toUtf8();
    f.write(bytes);
    f.close();

    const QFileInfo fi(tab.absPath);
    tab.fileSize = fi.size();
    tab.mtimeMs = fi.lastModified().toMSecsSinceEpoch();
    tab.dirty = false;
    tabBar_->setTabText(activeTabIdx_, tab.displayName);
    updateFileHeader();
    if (metaLbl_) {
        metaLbl_->setText("已保存");
        QTimer::singleShot(1500, this, [this]() { updateFileHeader(); });
    }
    emit fileSaved(tab.absPath);
    emit statusToastRequested("已保存文件", QDir::toNativeSeparators(tab.absPath));
    return true;
}

void FileViewerPane::reloadCurrentFromDiskIfUnmodified() {
    if (activeTabIdx_ >= 0 && activeTabIdx_ < static_cast<int>(openTabs_.size()) && !openTabs_[activeTabIdx_].dirty) {
        showTabAt(activeTabIdx_, 0);
    }
}

void FileViewerPane::updateFileHeader() {
    if (activeTabIdx_ < 0 || activeTabIdx_ >= static_cast<int>(openTabs_.size())) {
        fileHeader_->setVisible(false);
        return;
    }
    const auto& tab = openTabs_[activeTabIdx_];
    QString rel = tab.absPath;
    if (!workspaceRoot_.isEmpty()) {
        const QString r = QDir(workspaceRoot_).relativeFilePath(tab.absPath);
        if (!r.startsWith("..")) rel = r;
    }
    rel.replace('\\', '/');
    breadcrumbLbl_->setText(rel.replace('/', " / "));
    breadcrumbLbl_->setToolTip(QDir::toNativeSeparators(tab.absPath));

    QString meta;
    if (tab.kind == "code" || tab.kind == "markdown") {
        const int lineCount = tab.content.isEmpty() ? 0 : (tab.content.count('\n') + 1);
        meta = QString("%1 行 · %2").arg(lineCount).arg(formatFileSize(tab.fileSize));
    } else {
        meta = formatFileSize(tab.fileSize);
    }
    metaLbl_->setText(meta);

    mdModeBtn_->setVisible(tab.kind == "markdown");
    if (tab.kind == "markdown") {
        mdModeBtn_->setText(tab.markdownPreview ? "源码" : "预览");
    }

    const bool canEdit = (tab.kind == "code" || tab.kind == "markdown");
    editSaveBtn_->setVisible(canEdit);
    if (canEdit) {
        if (tab.dirty) editSaveBtn_->setText("保存");
        else editSaveBtn_->setText(tab.editable ? "只读" : "编辑");
    }
    applyThemeStyles();
}

void FileViewerPane::selectInTree(const QString& absPath) {
    if (workspaceRoot_.isEmpty() || !treeFilterEd_->text().trimmed().isEmpty()) return;
    const QString rel = QDir::cleanPath(QDir(workspaceRoot_).relativeFilePath(absPath));
    if (rel.startsWith("..")) return;
    const QStringList parts = rel.split('/', Qt::SkipEmptyParts);
    QTreeWidgetItem* cur = nullptr;
    for (int i = 0; i < parts.size(); ++i) {
        QTreeWidgetItem* found = nullptr;
        const int count = cur ? cur->childCount() : treeWidget_->topLevelItemCount();
        for (int c = 0; c < count; ++c) {
            QTreeWidgetItem* child = cur ? cur->child(c) : treeWidget_->topLevelItem(c);
            if (child && child->text(0).compare(parts[i], Qt::CaseInsensitive) == 0) {
                found = child;
                break;
            }
        }
        if (!found) return;
        if (i < parts.size() - 1) {
            if (found->data(0, kRoleIsDir).toBool() && !found->data(0, kRoleLoaded).toBool()) {
                found->takeChildren();
                populateDirectoryItem(found, found->data(0, kRolePath).toString());
                found->setData(0, kRoleLoaded, true);
            }
            found->setExpanded(true);
        } else {
            treeWidget_->setCurrentItem(found);
            treeWidget_->scrollToItem(found);
        }
        cur = found;
    }
}

void FileViewerPane::openExternalFileDialog() {
    const QString startDir = workspaceRoot_.isEmpty() ? QDir::homePath() : workspaceRoot_;
    const QString fp = QFileDialog::getOpenFileName(this, "在右侧打开文件", startDir);
    if (!fp.isEmpty()) openFile(fp, 0);
}

void FileViewerPane::revealCurrentInExplorer() {
    const QString p = currentFilePath();
    if (p.isEmpty()) return;
#ifdef Q_OS_WIN
    QProcess::startDetached("explorer.exe", {"/select,", QDir::toNativeSeparators(p)});
#else
    QDesktopServices::openUrl(QUrl::fromLocalFile(QFileInfo(p).absolutePath()));
#endif
}

void FileViewerPane::applyThemeStyles() {
    const auto& th = theme_;
    const QString bg = th.dark ? th.canvasBg.name() : th.surface.name();
    const QString sub = th.surfaceSubtle.name();

    setStyleSheet(QString("#codexFileViewer { background:%1; }").arg(bg));
    treePane_->setStyleSheet(QString("#fvTreePane { background:%1; border-right:1px solid %2; }").arg(th.dark ? QString("#141417") : th.surfaceSubtle.name(), th.border.name()));
    viewerPane_->setStyleSheet(QString("#fvContentPane { background:%1; }").arg(bg));
    tabStrip_->setStyleSheet(QString("#fvTabStrip { background:%1; border-bottom:1px solid %2; }").arg(bg, th.border.name()));
    fileHeader_->setStyleSheet(QString("#fvFileHdr { background:%1; border-bottom:1px solid %2; }").arg(bg, th.border.name()));

    treeTitleLbl_->setStyleSheet(QString("font-size:11.5px; font-weight:600; color:%1; background:transparent;").arg(th.inkSecondary.name()));
    breadcrumbLbl_->setStyleSheet(QString("font-size:11.5px; font-weight:500; color:%1; background:transparent;").arg(th.inkPrimary.name()));
    metaLbl_->setStyleSheet(QString("font-size:11px; color:%1; background:transparent;").arg(th.inkMuted.name()));

    treeFilterEd_->setStyleSheet(QString(
        "QLineEdit { background:%1; color:%2; border:1px solid %3; border-radius:7px; padding:0 8px; font-size:11.5px; }"
        "QLineEdit:focus { border-color:%4; }"
    ).arg(th.surface.name(), th.inkPrimary.name(), th.border.name(), th.borderStrong.name()));

    treeWidget_->setStyleSheet(QString(
        "QTreeWidget { background:transparent; color:%1; border:none; font-size:12px; outline:none; }"
        "QTreeWidget::item { height:25px; padding:0 4px; border-radius:6px; }"
        "QTreeWidget::item:hover { background:%2; }"
        "QTreeWidget::item:selected { background:%3; color:%4; font-weight:600; }"
    ).arg(th.inkPrimary.name(), th.surfaceHover.name(), th.surfaceSubtle.name(), th.inkPrimary.name()));

    tabBar_->setStyleSheet(QString(
        "QTabBar { background:transparent; }"
        "QTabBar::tab { background:transparent; color:%1; border:none; border-bottom:2px solid transparent; padding:6px 10px; font-size:12px; max-width:170px; }"
        "QTabBar::tab:hover { color:%2; background:%3; border-top-left-radius:6px; border-top-right-radius:6px; }"
        "QTabBar::tab:selected { color:%2; font-weight:600; border-bottom:2px solid %2; }"
    ).arg(th.inkSecondary.name(), th.inkPrimary.name(), th.surfaceHover.name()));
    for (int i = 0; i < tabBar_->count(); ++i) {
        if (auto* cb = qobject_cast<QPushButton*>(tabBar_->tabButton(i, QTabBar::RightSide))) {
            cb->setIcon(renderVectorIcon(IconId::Close, th.inkMuted, 10));
            cb->setStyleSheet(QString(
                "QPushButton { background:transparent; border:none; border-radius:4px; padding:0; }"
                "QPushButton:hover { background:%1; }"
            ).arg(th.surfaceHover.name()));
        }
    }

    const QString ghostIcon = QString(
        "QPushButton { background:transparent; border:none; border-radius:6px; padding:0; }"
        "QPushButton:hover { background:%1; }"
    ).arg(th.surfaceHover.name());

    toggleTreeBtn_->setIcon(renderVectorIcon(IconId::PanelLeft, treeVisible_ ? th.inkPrimary : th.inkSecondary, 14));
    toggleTreeBtn_->setStyleSheet(ghostIcon);
    treeRefreshBtn_->setIcon(renderVectorIcon(IconId::Repeat, th.inkSecondary, 13));
    treeRefreshBtn_->setStyleSheet(ghostIcon);
    treeOpenAnyBtn_->setIcon(renderVectorIcon(IconId::FolderPlus, th.inkSecondary, 13));
    treeOpenAnyBtn_->setStyleSheet(ghostIcon);
    copyPathBtn_->setIcon(renderVectorIcon(IconId::Copy, th.inkSecondary, 13));
    copyPathBtn_->setStyleSheet(ghostIcon);
    revealBtn_->setIcon(renderVectorIcon(IconId::Folder, th.inkSecondary, 13));
    revealBtn_->setStyleSheet(ghostIcon);

    const QString quietPill = QString(
        "QPushButton { background:transparent; color:%1; border:1px solid %2; border-radius:6px; padding:0 9px; font-size:11px; font-weight:500; }"
        "QPushButton:hover { background:%3; border-color:%4; }"
    ).arg(th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name());
    mdModeBtn_->setStyleSheet(quietPill);

    const bool isDirty = (activeTabIdx_ >= 0 && activeTabIdx_ < static_cast<int>(openTabs_.size()) && openTabs_[activeTabIdx_].dirty);
    if (isDirty) {
        editSaveBtn_->setStyleSheet(QString(
            "QPushButton { background:%1; color:%2; border:none; border-radius:6px; padding:0 10px; font-size:11px; font-weight:600; }"
        ).arg(th.inkPrimary.name(), th.surface.name()));
    } else {
        editSaveBtn_->setStyleSheet(quietPill);
    }

    mdScroll_->setStyleSheet(QString("QScrollArea { background:%1; border:none; }").arg(bg));
    mdHost_->setStyleSheet(QString("background:%1;").arg(bg));
    imgScroll_->setStyleSheet(QString("QScrollArea { background:%1; border:none; }").arg(bg));
    imgHost_->setStyleSheet(QString("background:%1;").arg(bg));
    imgMetaLbl_->setStyleSheet(QString("font-size:11.5px; color:%1;").arg(th.inkSecondary.name()));

    emptyPage_->setStyleSheet(QString("background:%1;").arg(bg));
    emptyTitleLbl_->setStyleSheet(QString("font-size:14px; font-weight:600; color:%1;").arg(th.inkPrimary.name()));
    emptySubLbl_->setStyleSheet(QString("font-size:12px; color:%1;").arg(th.inkSecondary.name()));
    emptyOpenBtn_->setStyleSheet(QString(
        "QPushButton { background:%1; color:%2; border:1px solid %3; border-radius:8px; padding:0 14px; font-size:12px; font-weight:500; }"
        "QPushButton:hover { background:%4; border-color:%5; }"
    ).arg(sub, th.inkPrimary.name(), th.border.name(), th.surfaceHover.name(), th.borderHover.name()));

    noticePage_->setStyleSheet(QString("background:%1;").arg(bg));
    noticeTitleLbl_->setStyleSheet(QString("font-size:14px; font-weight:600; color:%1;").arg(th.inkPrimary.name()));
    noticeBodyLbl_->setStyleSheet(QString("font-size:12px; color:%1;").arg(th.inkSecondary.name()));
    noticeRevealBtn_->setStyleSheet(emptyOpenBtn_->styleSheet());
}

} // namespace af
