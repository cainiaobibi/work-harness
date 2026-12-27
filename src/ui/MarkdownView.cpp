#include "ui/MarkdownView.h"

#include <QAbstractTextDocumentLayout>
#include <QDesktopServices>
#include <QRegularExpression>
#include <QResizeEvent>
#include <QScrollBar>
#include <QTextDocument>
#include <QUrl>
#include <QWheelEvent>
#include <cmath>
#include <vector>

namespace af {

namespace {

QString escHtml(const QString& s) {
    QString out;
    out.reserve(s.size() + 16);
    for (const QChar c : s) {
        switch (c.unicode()) {
            case '&': out += "&amp;"; break;
            case '<': out += "&lt;"; break;
            case '>': out += "&gt;"; break;
            case '"': out += "&quot;"; break;
            default: out += c; break;
        }
    }
    return out;
}

bool looksLikeClickableFileToken(const QString& rawToken) {
    const QString t = rawToken.trimmed();
    if (t.size() < 3 || t.size() > 260) return false;
    if (t.contains(' ') || t.contains('\t') || t.contains('\n') || t.startsWith("http://") || t.startsWith("https://")) return false;
    if (t.startsWith('-') || t.startsWith('<') || t.startsWith('{') || t.startsWith('[')) return false;

    // Strip optional :line or #Lline suffix before extension check
    QString base = t;
    static const QRegularExpression reLineSuffix(R"RX((?::\d+(?::\d+)?|#L\d+(?:-L?\d+)?)$)RX");
    base.remove(reLineSuffix);

    const int dot = base.lastIndexOf('.');
    if (dot <= 0 || dot >= base.size() - 1) return false;
    const QString ext = base.mid(dot + 1).toLower();
    static const QSet<QString> kFileExts = {
        "js","mjs","cjs","ts","tsx","jsx","html","htm","css","scss","json","md","markdown",
        "cpp","cc","cxx","c","h","hpp","hh","py","rs","go","java","kt","swift","rb","php",
        "sql","xml","yaml","yml","toml","ini","cfg","conf","cmake","ps1","sh","bash","bat","cmd",
        "txt","log","csv","svg","png","jpg","jpeg","webp","gif","bmp"
    };
    return kFileExts.contains(ext);
}

void parsePathAndLine(const QString& raw, QString& outPath, int& outLine) {
    outPath = raw.trimmed();
    outLine = 0;
    static const QRegularExpression reHashLine(R"RX(#L(\d+)(?:-L?\d+)?$)RX");
    const auto mh = reHashLine.match(outPath);
    if (mh.hasMatch()) {
        outLine = mh.captured(1).toInt();
        outPath = outPath.left(mh.capturedStart());
        return;
    }
    static const QRegularExpression reColonLine(R"RX(:(\d+)(?::\d+)?$)RX");
    const auto mc = reColonLine.match(outPath);
    if (mc.hasMatch() && mc.capturedStart() > 2) {
        outLine = mc.captured(1).toInt();
        outPath = outPath.left(mc.capturedStart());
    }
}

// Render inline Markdown (`code`, **bold**, *italic*, ~~strike~~, [text](url), bare URLs)
QString renderInline(const QString& raw, const ThemePalette& th) {
    const QString codeBg = th.dark ? "#222227" : "#EFEFF2";
    const QString codeFg = th.inkPrimary.name();
    const QString linkFg = th.dark ? "#D4D4D8" : "#18181B";

    // 1. Protect inline `code` spans first so markdown characters inside backticks stay literal
    QStringList codeHolders;
    QString work;
    work.reserve(raw.size() + 32);
    int i = 0;
    const int n = raw.size();
    while (i < n) {
        if (raw[i] == '`') {
            int ticks = 0;
            while (i + ticks < n && raw[i + ticks] == '`') ++ticks;
            const QString delim(ticks, '`');
            const int end = raw.indexOf(delim, i + ticks);
            if (end > i + ticks) {
                const QString inner = raw.mid(i + ticks, end - (i + ticks));
                const QString token = QString("\x01CODE%1\x02").arg(codeHolders.size());
                if (looksLikeClickableFileToken(inner)) {
                    const QString encoded = QString::fromUtf8(QUrl::toPercentEncoding(inner.trimmed()));
                    codeHolders << QString("<a href=\"af-file:%1\" style=\"font-family:'Consolas','Cascadia Mono',monospace; font-size:12px; "
                                           "background-color:%2; color:%3; text-decoration:none;\">&nbsp;%4&nbsp;</a>")
                                       .arg(encoded, codeBg, codeFg, escHtml(inner));
                } else {
                    codeHolders << QString("<span style=\"font-family:'Consolas','Cascadia Mono',monospace; font-size:12px; "
                                           "background-color:%1; color:%2;\">&nbsp;%3&nbsp;</span>")
                                       .arg(codeBg, codeFg, escHtml(inner));
                }
                work += token;
                i = end + ticks;
                continue;
            }
        }
        work += raw[i++];
    }

    // 2. Escape remaining HTML safely
    work = escHtml(work);

    // 3. Markdown links [label](url or file path)
    static const QRegularExpression reMdLink(R"RX(\[([^\]]+)\]\(([^\s)]+)\))RX");
    QStringList linkHolders;
    {
        QString tmp;
        int pos = 0;
        auto it = reMdLink.globalMatch(work);
        while (it.hasNext()) {
            const auto m = it.next();
            tmp += work.mid(pos, m.capturedStart() - pos);
            const QString label = m.captured(1);
            const QString target = m.captured(2);
            QString href = target;
            if (!target.startsWith("http://") && !target.startsWith("https://") &&
                !target.startsWith("file:///") && !target.startsWith("mailto:")) {
                href = QString("af-file:%1").arg(QString::fromUtf8(QUrl::toPercentEncoding(target)));
            }
            const QString token = QString("\x01LINK%1\x02").arg(linkHolders.size());
            linkHolders << QString("<a href=\"%1\" style=\"color:%2; text-decoration:underline;\">%3</a>")
                               .arg(href, linkFg, label);
            tmp += token;
            pos = m.capturedEnd();
        }
        tmp += work.mid(pos);
        work = tmp;
    }

    // 4. Bare http:// / https:// URLs
    static const QRegularExpression reBareUrl(R"((https?://[^\s<>&"'\)\]]+))");
    {
        QString tmp;
        int pos = 0;
        auto it = reBareUrl.globalMatch(work);
        while (it.hasNext()) {
            const auto m = it.next();
            tmp += work.mid(pos, m.capturedStart() - pos);
            QString u = m.captured(1);
            QString trail;
            while (!u.isEmpty() && (u.endsWith('.') || u.endsWith(',') || u.endsWith(';') || u.endsWith(')'))) {
                trail.prepend(u.right(1));
                u.chop(1);
            }
            const QString token = QString("\x01LINK%1\x02").arg(linkHolders.size());
            linkHolders << QString("<a href=\"%1\" style=\"color:%2; text-decoration:underline;\">%1</a>").arg(u, linkFg);
            tmp += token + trail;
            pos = m.capturedEnd();
        }
        tmp += work.mid(pos);
        work = tmp;
    }

    // 5. Bold (**text** and __text__), Strikethrough (~~text~~), Italic (*text*)
    static const QRegularExpression reBold1(R"(\*\*([^\*\n]+?)\*\*)");
    static const QRegularExpression reBold2(R"(__([^_\n]+?)__)");
    static const QRegularExpression reStrike(R"(~~([^~\n]+?)~~)");
    static const QRegularExpression reItalic(R"((?<!\*)\*([^\*\n]+?)\*(?!\*))");

    work.replace(reBold1, "<b>\\1</b>");
    work.replace(reBold2, "<b>\\1</b>");
    work.replace(reStrike, "<s>\\1</s>");
    work.replace(reItalic, "<i>\\1</i>");

    // 6. Restore protected links & inline code chips
    for (int idx = 0; idx < linkHolders.size(); ++idx) {
        work.replace(QString("\x01LINK%1\x02").arg(idx), linkHolders[idx]);
    }
    for (int idx = 0; idx < codeHolders.size(); ++idx) {
        work.replace(QString("\x01CODE%1\x02").arg(idx), codeHolders[idx]);
    }
    return work;
}

bool isTableSeparatorLine(const QString& line) {
    const QString t = line.trimmed();
    if (!t.contains('|') || !t.contains('-')) return false;
    static const QRegularExpression reSep(R"(^\|?[\s:\-\|]+\|?$)");
    return reSep.match(t).hasMatch();
}

QStringList splitTableRow(const QString& line) {
    QString t = line.trimmed();
    if (t.startsWith('|')) t.remove(0, 1);
    if (t.endsWith('|')) t.chop(1);
    QStringList cells;
    QString cur;
    bool inCode = false;
    for (int i = 0; i < t.size(); ++i) {
        const QChar c = t[i];
        if (c == '`') inCode = !inCode;
        if (c == '|' && !inCode) {
            cells << cur.trimmed();
            cur.clear();
        } else {
            cur += c;
        }
    }
    cells << cur.trimmed();
    return cells;
}

} // namespace

QString MarkdownView::renderMarkdownToHtml(const QString& markdown, const ThemePalette& th, bool secondaryColor) {
    QString norm = markdown;
    norm.replace("\r\n", "\n");
    norm.replace('\r', '\n');
    const QStringList lines = norm.split('\n');

    const QString textFg = secondaryColor ? th.inkSecondary.name() : th.inkPrimary.name();
    const QString mutedFg = th.inkMuted.name();
    const QString borderCol = th.border.name();
    const QString borderStrong = th.borderStrong.name();
    const QString codeBlockBg = th.dark ? "#161619" : "#F5F5F7";
    const QString tblHeadBg = th.dark ? "#1C1C20" : "#F4F4F6";

    QString html;
    html.reserve(markdown.size() * 2 + 512);
    html += QString(
        "<html><head><style>"
        "body { font-family:'Microsoft YaHei UI','Segoe UI',sans-serif; font-size:13px; color:%1; line-height:1.62; margin:0; padding:0; }"
        "p { margin:0 0 8px 0; }"
        "h1 { font-size:16px; font-weight:600; margin:12px 0 6px 0; color:%2; }"
        "h2 { font-size:14.5px; font-weight:600; margin:11px 0 6px 0; color:%2; }"
        "h3,h4 { font-size:13.5px; font-weight:600; margin:9px 0 4px 0; color:%2; }"
        "ul,ol { margin:2px 0 8px 0; padding-left:20px; }"
        "li { margin:2px 0; }"
        "hr { border:none; border-top:1px solid %3; margin:10px 0; }"
        "blockquote { margin:6px 0 8px 0; padding:4px 0 4px 10px; border-left:3px solid %4; color:%5; }"
        "table { border-collapse:collapse; margin:6px 0 10px 0; width:100%; font-size:12.5px; }"
        "th { background-color:%6; color:%2; font-weight:600; text-align:left; padding:6px 9px; border:1px solid %3; }"
        "td { padding:5px 9px; border:1px solid %3; vertical-align:top; }"
        "pre { font-family:'Consolas','Cascadia Mono',monospace; font-size:11.5px; background:transparent; "
        "      color:%2; padding:0; margin:0; border:none; white-space:pre-wrap; }"
        "</style></head><body>"
    ).arg(textFg, th.inkPrimary.name(), borderCol, borderStrong, mutedFg, tblHeadBg);

    static const QRegularExpression reHeading(R"(^(#{1,4})\s+(.*)$)");
    static const QRegularExpression reUl(R"(^\s*[-*+•]\s+(.*)$)");
    static const QRegularExpression reOl(R"(^\s*\d+\.\s+(.*)$)");
    static const QRegularExpression reHr(R"(^\s*(?:---|___|\*\*\*)\s*$)");

    int i = 0;
    const int n = lines.size();
    while (i < n) {
        const QString& ln = lines[i];
        const QString trimmed = ln.trimmed();

        if (trimmed.isEmpty()) {
            ++i;
            continue;
        }

        // 1. Fenced code block ```
        if (trimmed.startsWith("```")) {
            QStringList codeLines;
            ++i;
            while (i < n && !lines[i].trimmed().startsWith("```")) {
                codeLines << lines[i];
                ++i;
            }
            if (i < n) ++i; // consume closing ```
            html += QString("<table width=\"100%%\" cellspacing=\"0\" cellpadding=\"10\" style=\"margin:6px 0 9px 0; border-collapse:collapse;\">"
                            "<tr><td style=\"background-color:%1; border:1px solid %2; padding:9px 11px;\">"
                            "<pre>%3</pre></td></tr></table>")
                        .arg(codeBlockBg, borderCol, escHtml(codeLines.join('\n')));
            continue;
        }

        // 2. Horizontal rule
        if (reHr.match(ln).hasMatch()) {
            html += "<hr/>";
            ++i;
            continue;
        }

        // 3. Heading
        const auto hm = reHeading.match(trimmed);
        if (hm.hasMatch()) {
            const int lvl = qBound(1, static_cast<int>(hm.captured(1).size()), 4);
            html += QString("<h%1>%2</h%1>").arg(lvl).arg(renderInline(hm.captured(2).trimmed(), th));
            ++i;
            continue;
        }

        // 4. GFM Pipe Table
        if (ln.contains('|') && i + 1 < n && isTableSeparatorLine(lines[i + 1])) {
            const QStringList headers = splitTableRow(ln);
            i += 2;
            html += "<table><thead><tr>";
            for (const QString& h : headers) {
                html += QString("<th>%1</th>").arg(renderInline(h, th));
            }
            html += "</tr></thead><tbody>";
            while (i < n && !lines[i].trimmed().isEmpty() && lines[i].contains('|')) {
                const QStringList row = splitTableRow(lines[i]);
                html += "<tr>";
                const int cols = qMax(headers.size(), row.size());
                for (int c = 0; c < cols; ++c) {
                    const QString cell = (c < row.size()) ? row[c] : QString();
                    html += QString("<td>%1</td>").arg(renderInline(cell, th));
                }
                html += "</tr>";
                ++i;
            }
            html += "</tbody></table>";
            continue;
        }

        // 5. Blockquote
        if (trimmed.startsWith('>')) {
            QStringList qLines;
            while (i < n && lines[i].trimmed().startsWith('>')) {
                QString q = lines[i].trimmed().mid(1);
                if (q.startsWith(' ')) q.remove(0, 1);
                qLines << renderInline(q, th);
                ++i;
            }
            html += QString("<blockquote>%1</blockquote>").arg(qLines.join("<br/>"));
            continue;
        }

        // 6. Unordered list
        if (reUl.match(ln).hasMatch()) {
            html += "<ul>";
            while (i < n) {
                const auto um = reUl.match(lines[i]);
                if (!um.hasMatch()) break;
                html += QString("<li>%1</li>").arg(renderInline(um.captured(1), th));
                ++i;
            }
            html += "</ul>";
            continue;
        }

        // 7. Ordered list
        if (reOl.match(ln).hasMatch()) {
            html += "<ol>";
            while (i < n) {
                const auto om = reOl.match(lines[i]);
                if (!om.hasMatch()) break;
                html += QString("<li>%1</li>").arg(renderInline(om.captured(1), th));
                ++i;
            }
            html += "</ol>";
            continue;
        }

        // 8. Paragraph (group contiguous plain lines until blank/block element)
        QStringList pLines;
        while (i < n) {
            const QString cur = lines[i];
            const QString ct = cur.trimmed();
            if (ct.isEmpty() || ct.startsWith("```") || ct.startsWith('>') ||
                reHeading.match(ct).hasMatch() || reHr.match(cur).hasMatch() ||
                reUl.match(cur).hasMatch() || reOl.match(cur).hasMatch() ||
                (cur.contains('|') && i + 1 < n && isTableSeparatorLine(lines[i + 1]))) {
                break;
            }
            pLines << renderInline(cur, th);
            ++i;
        }
        if (!pLines.isEmpty()) {
            html += QString("<p>%1</p>").arg(pLines.join("<br/>"));
        }
    }

    html += "</body></html>";
    return html;
}

MarkdownView::MarkdownView(const QString& markdown,
                           const ThemePalette& theme,
                           bool secondaryColor,
                           QWidget* parent)
    : QTextBrowser(parent) {
    setReadOnly(true);
    setFrameShape(QFrame::NoFrame);
    setOpenExternalLinks(false);
    setOpenLinks(false);
    setVerticalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setHorizontalScrollBarPolicy(Qt::ScrollBarAlwaysOff);
    setSizePolicy(QSizePolicy::Expanding, QSizePolicy::Fixed);
    setFocusPolicy(Qt::ClickFocus);
    document()->setDocumentMargin(0);
    setStyleSheet("QTextBrowser { background: transparent; border: none; padding: 0; }");
    viewport()->setStyleSheet("background: transparent;");

    connect(this, &QTextBrowser::anchorClicked, this, [this](const QUrl& url) {
        const QString scheme = url.scheme().toLower();
        if (scheme == "http" || scheme == "https" || scheme == "mailto") {
            QDesktopServices::openUrl(url);
            return;
        }
        QString rawTarget;
        if (scheme == "af-file") {
            rawTarget = QUrl::fromPercentEncoding(url.toString().mid(8).toUtf8());
        } else if (scheme == "file") {
            rawTarget = url.toLocalFile();
            if (!url.fragment().isEmpty()) rawTarget += "#" + url.fragment();
        } else {
            rawTarget = url.toString();
        }
        QString cleanPath;
        int line = 0;
        parsePathAndLine(rawTarget, cleanPath, line);
        if (!cleanPath.isEmpty()) emit fileLinkActivated(cleanPath, line);
    });

    connect(document()->documentLayout(), &QAbstractTextDocumentLayout::documentSizeChanged,
            this, [this]() { syncHeight(); });

    setMarkdownContent(markdown, theme, secondaryColor);
}

void MarkdownView::setMarkdownContent(const QString& markdown, const ThemePalette& theme, bool secondaryColor) {
    setHtml(renderMarkdownToHtml(markdown, theme, secondaryColor));
    syncHeight();
}

void MarkdownView::syncHeight() {
    const int vw = viewport()->width() > 40 ? viewport()->width() : 680;
    document()->setTextWidth(vw);
    const int h = static_cast<int>(std::ceil(document()->size().height())) + 4;
    if (h > 0 && height() != h) {
        setFixedHeight(h);
        updateGeometry();
    }
}

void MarkdownView::resizeEvent(QResizeEvent* event) {
    QTextBrowser::resizeEvent(event);
    syncHeight();
}

void MarkdownView::wheelEvent(QWheelEvent* event) {
    // Let parent QScrollArea scroll seamlessly without getting trapped inside message blocks
    event->ignore();
}

QSize MarkdownView::sizeHint() const {
    const int h = static_cast<int>(std::ceil(document()->size().height())) + 4;
    return QSize(width() > 0 ? width() : 680, qMax(22, h));
}

} // namespace af
