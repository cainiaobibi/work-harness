#pragma once

#include "ui/Theme.h"

#include <QString>
#include <QTextBrowser>

namespace af {

// Pure Qt 6 / C++20 Codex-Monochrome GFM Markdown viewer:
// Renders headings, bold/italic/strike, inline code pills, fenced code blocks, GFM tables,
// blockquotes, lists, and clickable links (http/https/file) with dynamic auto-height and
// pass-through mouse-wheel scrolling for embedding cleanly inside QScrollArea threads.
class MarkdownView : public QTextBrowser {
    Q_OBJECT
public:
    explicit MarkdownView(const QString& markdown,
                          const ThemePalette& theme,
                          bool secondaryColor = false,
                          QWidget* parent = nullptr);

    void setMarkdownContent(const QString& markdown, const ThemePalette& theme, bool secondaryColor = false);
    static QString renderMarkdownToHtml(const QString& markdown, const ThemePalette& theme, bool secondaryColor = false);

signals:
    void fileLinkActivated(const QString& pathOrRel, int lineNumber);

protected:
    void resizeEvent(QResizeEvent* event) override;
    void wheelEvent(QWheelEvent* event) override;
    QSize sizeHint() const override;

private:
    void syncHeight();
};

} // namespace af
