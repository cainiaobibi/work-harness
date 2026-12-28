#include "core/CodexTools.h"
#include "core/CodexPatch.h"
#include "core/ComputerUse.h"
#include "core/SecurityUtils.h"
#include "core/Storage.h"

#include <QBuffer>
#include <QDir>
#include <QDirIterator>
#include <QElapsedTimer>
#include <QFile>
#include <QFileInfo>
#include <QImage>
#include <QJsonArray>
#include <QJsonDocument>
#include <QNetworkProxyFactory>
#include <QNetworkRequest>
#include <QRegularExpression>
#include <QUrl>
#include <QUrlQuery>
#include <algorithm>
#include <memory>

#ifdef Q_OS_WIN
#include <windows.h>
#include <tlhelp32.h>
#endif

namespace af {

namespace {

bool isNoiseDirectory(const QString& name) {
    static const QSet<QString> kSkip = {
        ".git", ".hg", ".svn", "node_modules", "build", "dist", "target",
        "__pycache__", ".venv", "venv", ".pytest_cache", ".mypy_cache",
        ".idea", ".vs", "CMakeFiles", ".cache"
    };
    return kSkip.contains(name);
}

bool looksBinary(const QByteArray& sample) {
    const int checkLen = qMin(sample.size(), 4096);
    if (checkLen == 0) return false;
    int weird = 0;
    for (int i = 0; i < checkLen; ++i) {
        const unsigned char c = static_cast<unsigned char>(sample[i]);
        if (c == 0) return true;
        if (c < 0x09 || (c > 0x0D && c < 0x20)) ++weird;
    }
    return (weird * 10 > checkLen);
}

QString formatByteSize(qint64 bytes) {
    if (bytes < 1024) return QString("%1 B").arg(bytes);
    if (bytes < 1024 * 1024) return QString("%1 KB").arg(QString::number(bytes / 1024.0, 'f', 1));
    return QString("%1 MB").arg(QString::number(bytes / (1024.0 * 1024.0), 'f', 1));
}

QString decodeHtmlEntities(QString s) {
    s.replace("&nbsp;", " ");
    s.replace("&amp;", "&");
    s.replace("&lt;", "<");
    s.replace("&gt;", ">");
    s.replace("&quot;", "\"");
    s.replace("&#39;", "'");
    s.replace("&#x27;", "'");
    s.replace("&apos;", "'");
    static const QRegularExpression reDec("&#(\\d+);");
    QRegularExpressionMatchIterator it = reDec.globalMatch(s);
    QString out;
    int last = 0;
    while (it.hasNext()) {
        const auto m = it.next();
        out += s.mid(last, m.capturedStart() - last);
        bool ok = false;
        const char32_t cp = static_cast<char32_t>(m.captured(1).toUInt(&ok));
        if (ok && cp > 0 && cp <= 0x10FFFF) out += QString::fromUcs4(&cp, 1);
        else out += m.captured(0);
        last = m.capturedEnd();
    }
    out += s.mid(last);
    static const QRegularExpression reHex("&#x([0-9a-fA-F]+);");
    QString out2;
    last = 0;
    QRegularExpressionMatchIterator hit = reHex.globalMatch(out);
    while (hit.hasNext()) {
        const auto m = hit.next();
        out2 += out.mid(last, m.capturedStart() - last);
        bool ok = false;
        const char32_t cp = static_cast<char32_t>(m.captured(1).toUInt(&ok, 16));
        if (ok && cp > 0 && cp <= 0x10FFFF) out2 += QString::fromUcs4(&cp, 1);
        else out2 += m.captured(0);
        last = m.capturedEnd();
    }
    out2 += out.mid(last);
    return out2;
}

QString stripInlineTags(QString html) {
    static const QRegularExpression reTag("<[^>]+>");
    static const QRegularExpression reWs("\\s+");
    html.remove(reTag);
    html = decodeHtmlEntities(html);
    html.replace(reWs, " ");
    return html.trimmed();
}

bool isPrivateOrLocalHost(const QString& hostRaw) {
    const QString h = hostRaw.trimmed().toLower();
    if (h.isEmpty() || h == "localhost" || h == "127.0.0.1" || h == "::1" || h.endsWith(".local")) return true;
    if (h.startsWith("192.168.") || h.startsWith("10.")) return true;
    if (h.startsWith("172.")) {
        const QStringList parts = h.split('.');
        if (parts.size() >= 2) {
            const int b = parts[1].toInt();
            if (b >= 16 && b <= 31) return true;
        }
    }
    return false;
}

// Cross-process-tree killer backed by Win32 Job Objects + taskkill /T /F fallback.
// Guarantees zero zombie child processes (e.g. orphaned fastboot.exe / adb.exe / node.exe)
// whenever a shell_command or custom CLI tool times out or is cancelled, WITHOUT killing
// intentionally backgrounded servers when a command exits normally!
struct ProcessTreeGuard {
    qint64 rootPid = 0;
#ifdef Q_OS_WIN
    HANDLE job = nullptr;
#endif

    void attachToProcess(QProcess* proc) {
        if (!proc) return;
        rootPid = proc->processId();
#ifdef Q_OS_WIN
        if (rootPid <= 0 || job != nullptr) return;
        HANDLE j = CreateJobObjectW(nullptr, nullptr);
        if (!j) return;
        JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
        jeli.BasicLimitInformation.LimitFlags = JOB_OBJECT_LIMIT_KILL_ON_JOB_CLOSE;
        SetInformationJobObject(j, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
        HANDLE hProc = OpenProcess(PROCESS_SET_QUOTA | PROCESS_TERMINATE, FALSE, static_cast<DWORD>(rootPid));
        if (!hProc) {
            CloseHandle(j);
            return;
        }
        if (AssignProcessToJobObject(j, hProc)) {
            job = j;
        } else {
            CloseHandle(j);
        }
        CloseHandle(hProc);
#endif
    }

    static void killDescendantsViaSnapshot(DWORD rootPid) {
#ifdef Q_OS_WIN
        if (rootPid == 0) return;
        HANDLE snap = CreateToolhelp32Snapshot(TH32CS_SNAPPROCESS, 0);
        if (snap == INVALID_HANDLE_VALUE) return;

        std::vector<std::pair<DWORD, DWORD>> edges; // (pid, parentPid)
        PROCESSENTRY32W pe{};
        pe.dwSize = sizeof(pe);
        if (Process32FirstW(snap, &pe)) {
            do {
                edges.emplace_back(pe.th32ProcessID, pe.th32ParentProcessID);
            } while (Process32NextW(snap, &pe));
        }
        CloseHandle(snap);

        // BFS from rootPid to collect full descendant tree while rootPid is still alive
        std::vector<DWORD> toKill;
        std::vector<DWORD> queue{rootPid};
        QSet<DWORD> visited{rootPid};
        while (!queue.empty()) {
            const DWORD cur = queue.back();
            queue.pop_back();
            for (const auto& [pid, ppid] : edges) {
                if (ppid == cur && !visited.contains(pid)) {
                    visited.insert(pid);
                    queue.push_back(pid);
                    toKill.push_back(pid);
                }
            }
        }
        // Kill deepest descendants first (bottom-up), then rootPid
        for (int i = static_cast<int>(toKill.size()) - 1; i >= 0; --i) {
            if (HANDLE h = OpenProcess(PROCESS_TERMINATE, FALSE, toKill[static_cast<size_t>(i)])) {
                TerminateProcess(h, 1);
                CloseHandle(h);
            }
        }
        if (HANDLE hRoot = OpenProcess(PROCESS_TERMINATE, FALSE, rootPid)) {
            TerminateProcess(hRoot, 1);
            CloseHandle(hRoot);
        }
#else
        Q_UNUSED(rootPid);
#endif
    }

    void terminateTree(QProcess* proc) {
        const qint64 pid = (proc && proc->processId() > 0) ? proc->processId() : rootPid;
#ifdef Q_OS_WIN
        // 1. Walk live OS process tree bottom-up BEFORE parent exits (catches ShellExecuteEx / Start-Process children too!)
        if (pid > 0) {
            killDescendantsViaSnapshot(static_cast<DWORD>(pid));
        }
        // 2. Also terminate the Win32 Job Object (catches any re-parented grandchildren whose intermediate parent already exited!)
        if (job != nullptr) {
            TerminateJobObject(job, 1);
            CloseHandle(job);
            job = nullptr;
        }
#endif
        if (proc && proc->state() != QProcess::NotRunning) {
            proc->kill();
            proc->waitForFinished(400);
        }
    }

    void releaseNormal() {
#ifdef Q_OS_WIN
        if (job != nullptr) {
            // Clear KILL_ON_JOB_CLOSE before closing on clean exit so intentionally detached
            // background dev servers started by a normal command survive, while crashes/timeouts
            // still kill the full process tree automatically.
            JOBOBJECT_EXTENDED_LIMIT_INFORMATION jeli{};
            jeli.BasicLimitInformation.LimitFlags = 0;
            SetInformationJobObject(job, JobObjectExtendedLimitInformation, &jeli, sizeof(jeli));
            CloseHandle(job);
            job = nullptr;
        }
#endif
    }

    ~ProcessTreeGuard() {
        releaseNormal();
    }
};

bool hasPowerShellSoftError(const QString& outStr) {
    if (outStr.trimmed().isEmpty()) return false;
    static const QRegularExpression kSoftErrRe(
        R"((FullyQualifiedErrorId\s*:|CategoryInfo\s*:|Access is denied|拒绝访问|UnauthorizedAccess|PermissionDenied|Generic failure|常规故障|ReturnValue\s*:\s*[1-9]\d*|unknown option|unrecognized option|FAILED\s*\(|is not recognized as the name of a cmdlet|无法将.+项识别为|CommandNotFoundException))",
        QRegularExpression::CaseInsensitiveOption);
    return kSoftErrRe.match(outStr).hasMatch();
}

// Optional user-configured proxy (or Windows system proxy) for public internet hosts ONLY;
// NEVER routes LAN or localhost (127.0.0.1 / 192.168.*) traffic through an external proxy.
class ExternalOnlyProxyFactory : public QNetworkProxyFactory {
public:
    explicit ExternalOnlyProxyFactory(Storage* storage = nullptr) : storage_(storage) {}

    QList<QNetworkProxy> queryProxy(const QNetworkProxyQuery& query) override {
        if (isPrivateOrLocalHost(query.peerHostName())) {
            return {QNetworkProxy(QNetworkProxy::NoProxy)};
        }
        if (storage_) {
            const QString custom = storage_->getSetting("web_proxy_url", "").trimmed();
            const QString low = custom.toLower();
            if (low == "direct" || low == "none" || low == "off") {
                return {QNetworkProxy(QNetworkProxy::NoProxy)};
            }
            if (!custom.isEmpty() && low != "system" && low != "auto") {
                const QUrl u = custom.contains("://") ? QUrl(custom) : QUrl("http://" + custom);
                if (u.isValid() && !u.host().isEmpty()) {
                    const auto type = u.scheme().startsWith("socks", Qt::CaseInsensitive)
                                          ? QNetworkProxy::Socks5Proxy
                                          : QNetworkProxy::HttpProxy;
                    QNetworkProxy px(type, u.host(), static_cast<quint16>(u.port(type == QNetworkProxy::Socks5Proxy ? 1080 : 7890)));
                    if (!u.userName().isEmpty()) px.setUser(u.userName());
                    if (!u.password().isEmpty()) px.setPassword(u.password());
                    return {px};
                }
            }
        }
        const auto sys = QNetworkProxyFactory::systemProxyForQuery(query);
        if (!sys.isEmpty()) return sys;
        return {QNetworkProxy(QNetworkProxy::NoProxy)};
    }

private:
    Storage* storage_ = nullptr; // non-owning
};

struct WebSearchHit {
    QString title;
    QString url;
    QString snippet;
};

bool looksLikeAntiBotPage(const QString& html) {
    const QString low = html.toLower();
    return low.contains("anomaly-modal") ||
           low.contains("verify you are human") ||
           low.contains("please complete the captcha") ||
           low.contains("g-recaptcha") ||
           low.contains("cf-turnstile") ||
           low.contains("challenge-form");
}

bool containsCjk(const QString& s) {
    for (const QChar ch : s) {
        const ushort u = ch.unicode();
        if ((u >= 0x4E00 && u <= 0x9FFF) || (u >= 0x3400 && u <= 0x4DBF)) return true;
    }
    return false;
}

std::vector<WebSearchHit> parseDuckDuckGoHtml(const QString& html, int maxResults) {
    std::vector<WebSearchHit> hits;
    static const QRegularExpression reAnchor(
        R"RE(<a\b[^>]*class="[^"]*\bresult__a\b[^"]*"[^>]*href="([^"]+)"[^>]*>([\s\S]*?)</a>)RE",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reSnippet(
        R"RE(<(?:a|div|span)\b[^>]*class="[^"]*\bresult__snippet\b[^"]*"[^>]*>([\s\S]*?)</(?:a|div|span)>)RE",
        QRegularExpression::CaseInsensitiveOption);

    QList<QRegularExpressionMatch> anchors;
    auto it = reAnchor.globalMatch(html);
    while (it.hasNext()) anchors.append(it.next());

    for (int i = 0; i < anchors.size() && static_cast<int>(hits.size()) < maxResults; ++i) {
        const auto& m = anchors[i];
        const QString rawHref = decodeHtmlEntities(m.captured(1).trimmed());
        const QString url = CodexToolRunner::unwrapSearchUrl(rawHref);
        const QString title = stripInlineTags(m.captured(2));
        if (url.isEmpty() || title.isEmpty()) continue;
        if (!url.startsWith("http://") && !url.startsWith("https://")) continue;

        const int sliceStart = m.capturedEnd();
        const int sliceEnd = (i + 1 < anchors.size()) ? anchors[i + 1].capturedStart() : qMin(html.size(), sliceStart + 2500);
        QString snippet;
        if (sliceEnd > sliceStart) {
            const auto sm = reSnippet.match(html.mid(sliceStart, sliceEnd - sliceStart));
            if (sm.hasMatch()) snippet = stripInlineTags(sm.captured(1));
        }
        hits.push_back(WebSearchHit{title, url, snippet});
    }
    return hits;
}

std::vector<WebSearchHit> parseDuckDuckGoLite(const QString& html, int maxResults) {
    std::vector<WebSearchHit> hits;
    static const QRegularExpression reLink(
        R"RE(<a\b[^>]*class=['"][^'"]*\bresult-link\b[^'"]*['"][^>]*href=['"]([^'"]+)['"][^>]*>([\s\S]*?)</a>)RE",
        QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reSnip(
        R"RE(<td\b[^>]*class=['"][^'"]*\bresult-snippet\b[^'"]*['"][^>]*>([\s\S]*?)</td>)RE",
        QRegularExpression::CaseInsensitiveOption);

    QList<QRegularExpressionMatch> links;
    auto it = reLink.globalMatch(html);
    while (it.hasNext()) links.append(it.next());

    for (int i = 0; i < links.size() && static_cast<int>(hits.size()) < maxResults; ++i) {
        const auto& m = links[i];
        const QString url = CodexToolRunner::unwrapSearchUrl(decodeHtmlEntities(m.captured(1).trimmed()));
        const QString title = stripInlineTags(m.captured(2));
        if (url.isEmpty() || title.isEmpty()) continue;
        if (!url.startsWith("http://") && !url.startsWith("https://")) continue;

        const int sliceStart = m.capturedEnd();
        const int sliceEnd = (i + 1 < links.size()) ? links[i + 1].capturedStart() : qMin(html.size(), sliceStart + 2000);
        QString snippet;
        if (sliceEnd > sliceStart) {
            const auto sm = reSnip.match(html.mid(sliceStart, sliceEnd - sliceStart));
            if (sm.hasMatch()) snippet = stripInlineTags(sm.captured(1));
        }
        hits.push_back(WebSearchHit{title, url, snippet});
    }
    return hits;
}

QString formatSearchResults(const QString& query,
                            const QString& engineName,
                            const std::vector<WebSearchHit>& hits,
                            int durationMs,
                            const QString& instantAnswer = {}) {
    QString out = QString("Web search results for \"%1\" (engine: %2, %3 result(s), %4ms):\n")
                      .arg(query, engineName)
                      .arg(hits.size())
                      .arg(durationMs);
    if (!instantAnswer.trimmed().isEmpty()) {
        out += QString("\nDirect Answer:\n%1\n").arg(instantAnswer.trimmed());
    }
    for (size_t i = 0; i < hits.size(); ++i) {
        const auto& h = hits[i];
        out += QString("\n%1. %2\n   URL: %3\n").arg(i + 1).arg(h.title, h.url);
        if (!h.snippet.isEmpty()) {
            out += QString("   Snippet: %1\n").arg(h.snippet);
        }
    }
    out += "\nTip: Call `web_fetch(url=...)` on any promising URL above to read the full page text.";
    return out;
}

QString stripHtmlToText(QString html) {
    static const QRegularExpression reScript("<script\\b[^>]*>[\\s\\S]*?</script>", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reStyle("<style\\b[^>]*>[\\s\\S]*?</style>", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reBlock("</?(p|div|br|li|tr|h[1-6]|section|article|header|footer|pre|blockquote)\\b[^>]*>", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression reTag("<[^>]+>");
    static const QRegularExpression reSpaces("[ \\t]{2,}");
    static const QRegularExpression reBlankLines("\\n{3,}");

    html.remove(reScript);
    html.remove(reStyle);
    html.replace(reBlock, "\n");
    html.remove(reTag);
    html.replace("&nbsp;", " ");
    html.replace("&amp;", "&");
    html.replace("&lt;", "<");
    html.replace("&gt;", ">");
    html.replace("&quot;", "\"");
    html.replace("&#39;", "'");
    html.replace("\r\n", "\n");
    html.replace(reSpaces, " ");
    html.replace(reBlankLines, "\n\n");
    return html.trimmed();
}

// Quote-aware PowerShell/Shell compound-statement splitter + leading call-operator/path normalizer.
// Ensures `& "C:\...\fastboot.exe" oem ...`, `cmd1; cmd2`, `cmd1 && cmd2`, and `$(...)` subexpressions
// can NEVER evade L2 risk classification!
QStringList splitShellStatements(const QString& cmd) {
    QStringList segments;
    QString cur;
    bool inSingle = false;
    bool inDouble = false;

    auto flush = [&]() {
        const QString t = cur.trimmed();
        if (!t.isEmpty()) segments << t;
        cur.clear();
    };

    for (int i = 0; i < cmd.size(); ++i) {
        const QChar c = cmd.at(i);
        if (inDouble && c == '`' && i + 1 < cmd.size()) {
            cur.append(c);
            cur.append(cmd.at(++i));
            continue;
        }
        if (c == '\'' && !inDouble) {
            inSingle = !inSingle;
            cur.append(c);
            continue;
        }
        if (c == '"' && !inSingle) {
            inDouble = !inDouble;
            cur.append(c);
            continue;
        }
        if (!inSingle && !inDouble) {
            if (c == ';' || c == '\n' || c == '\r') {
                flush();
                continue;
            }
            if ((c == '&' && i + 1 < cmd.size() && cmd.at(i + 1) == '&') ||
                (c == '|' && i + 1 < cmd.size() && cmd.at(i + 1) == '|')) {
                flush();
                ++i;
                continue;
            }
            if (c == '|') {
                flush();
                continue;
            }
        }
        cur.append(c);
    }
    flush();

    // Also inspect PowerShell/POSIX $(...) subexpressions so nested L2 invocations cannot hide inside arguments
    static const QRegularExpression kSubExprRe(R"(\$\(([^()]{3,320})\))");
    auto it = kSubExprRe.globalMatch(cmd);
    while (it.hasNext()) {
        const QString inner = it.next().captured(1).trimmed();
        if (!inner.isEmpty()) segments << inner;
    }
    return segments;
}

QHash<QString, QString> extractShellVarMap(const QString& cmd) {
    QHash<QString, QString> vars;
    static const QRegularExpression kVarAssignRe(
        R"re(\$(?:\{([A-Za-z_][A-Za-z0-9_]*)\}|([A-Za-z_][A-Za-z0-9_]*))\s*=\s*(?:'([^'\r\n]+)'|"([^"\r\n]+)"|([^\s;|\r\n]+)))re");
    auto it = kVarAssignRe.globalMatch(cmd);
    while (it.hasNext()) {
        const auto m = it.next();
        const QString name = (m.captured(1).isEmpty() ? m.captured(2) : m.captured(1)).toLower();
        QString val = !m.captured(3).isEmpty() ? m.captured(3)
                    : (!m.captured(4).isEmpty() ? m.captured(4) : m.captured(5));
        val = val.trimmed();
        if (!name.isEmpty() && !val.isEmpty()) {
            vars.insert(name, val);
        }
    }
    return vars;
}

QString normalizeShellSegment(const QString& rawSeg, const QHash<QString, QString>& varMap = {}) {
    QString s = rawSeg.trimmed();
    // Strip leading PowerShell call/dot-source operators (`& `, `. `) and opening parens
    while (s.startsWith('&') || s.startsWith('(') || s.startsWith('@')) {
        s = s.mid(1).trimmed();
    }
    if (s.startsWith(". ")) s = s.mid(2).trimmed();
    if (s.isEmpty()) return s;

    // Extract leading executable token (quoted or unquoted) and strip any directory path prefix
    QString head;
    QString rest;
    if (s.startsWith('"') || s.startsWith('\'')) {
        const QChar q = s.at(0);
        const int endQ = s.indexOf(q, 1);
        if (endQ > 1) {
            head = s.mid(1, endQ - 1).trimmed();
            rest = s.mid(endQ + 1).trimmed();
        }
    }
    if (head.isEmpty()) {
        int sp = 0;
        while (sp < s.size() && !s.at(sp).isSpace()) ++sp;
        head = s.left(sp);
        rest = s.mid(sp).trimmed();
    }

    // Resolve PowerShell variable-indirect executable calls like `$fb = 'E:\...\fastboot.exe'; & $fb oem unlock`
    // (Skip when this segment is the assignment `$fb = '...'` itself so `$fb = '...fastboot.exe'; & $fb devices` doesn't false-positive!)
    const bool isAssignment = rest.startsWith('=') || rest.startsWith("+=") || rest.startsWith("-=");
    if (!isAssignment && head.startsWith('$') && !varMap.isEmpty()) {
        QString varName = head.mid(1);
        if (varName.startsWith('{') && varName.endsWith('}')) {
            varName = varName.mid(1, varName.size() - 2);
        }
        const QString resolved = varMap.value(varName.toLower()).trimmed();
        if (!resolved.isEmpty()) {
            head = resolved;
        }
    }

    // If head looks like a path (contains \ or /), reduce to its executable basename (e.g. C:\...\fastboot.exe -> fastboot.exe)
    const int lastSlash = qMax(head.lastIndexOf('\\'), head.lastIndexOf('/'));
    if (lastSlash >= 0 && lastSlash + 1 < head.size()) {
        head = head.mid(lastSlash + 1);
    }
    return rest.isEmpty() ? head : (head + " " + rest);
}

struct ShellL2Match {
    QString reason;
    QString matchedClause;
    bool hit() const { return !reason.isEmpty(); }
};

// L2 Command-Level High-Risk Policy Classifier (Split -> Var-Resolve -> Normalize -> Cross-Segment -> Max-Risk).
// Catches UAC elevation, registry writes, kernel driver replacement, persistence/services,
// obfuscated execution, hardware/Bootloader mode switches & flashing (including variable-indirect `& $fb ...`), and destructive ops.
ShellL2Match classifyHighRiskShell(const QString& cmd) {
    // 0. Whole-command cross-pipe chains (e.g. download-and-execute: `irm ... | iex`)
    static const QRegularExpression kDownloadExecRe(
        R"((irm|iwr|Invoke-WebRequest|Invoke-RestMethod|curl(\.exe)?|wget(\.exe)?)\b[^\r\n]*\|\s*(iex|Invoke-Expression|powershell(\.exe)?|pwsh(\.exe)?|cmd(\.exe)?)\b)",
        QRegularExpression::CaseInsensitiveOption);
    if (const auto dm = kDownloadExecRe.match(cmd); dm.hasMatch()) {
        return {"L2 远程下载并直接执行脚本链（download-and-execute）", dm.captured(0).simplified().left(140)};
    }

    // 0b. Cross-segment whole-command correlation for indirect/dynamic variable calls (e.g. `$fb = ...; & $fb oem unlock`)
    static const QRegularExpression kMentionsFastbootRe(R"(\bfastboot(\.exe)?\b)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kFastbootDangerArgsRe(
        R"((^|[;&|\s])(oem\s+\S+|flashing\s+\S+|flash\s+\S+|erase\s+\S+|format\s+\S+|reboot(\s|$|;)|boot\s+\S+|set_active\s+\S+|update\s+\S+))",
        QRegularExpression::CaseInsensitiveOption);
    if (kMentionsFastbootRe.match(cmd).hasMatch()) {
        if (const auto fm = kFastbootDangerArgsRe.match(cmd); fm.hasMatch()) {
            return {"L2 硬件/Bootloader 刷写、解锁或重启指令（fastboot 跨段/变量调用）", fm.captured(0).simplified().left(140)};
        }
    }
    static const QRegularExpression kMentionsAdbRe(R"(\badb(\.exe)?\b)", QRegularExpression::CaseInsensitiveOption);
    static const QRegularExpression kAdbDangerArgsRe(
        R"((^|[;&|\s])(reboot(\s+(bootloader|fastboot|recovery|edl|download|sideload)\b|\s*$|;)|disable-verity\b|enable-verity\b|\bremount\b|\bsideload\b))",
        QRegularExpression::CaseInsensitiveOption);
    if (kMentionsAdbRe.match(cmd).hasMatch()) {
        if (const auto am = kAdbDangerArgsRe.match(cmd); am.hasMatch()) {
            return {"L2 硬件设备模式切换或特权调试（adb 跨段/变量调用）", am.captured(0).simplified().left(140)};
        }
    }

    struct Rule {
        QRegularExpression re;
        const char* reason;
    };
    static const std::vector<Rule> kSubRules = {
        {QRegularExpression(R"(^(Start-Process\b[^\r\n]*-Verb\s+RunAs\b|runas(\.exe)?\b))", QRegularExpression::CaseInsensitiveOption),
         "L2 系统提权操作（UAC -Verb RunAs / runas）"},
        {QRegularExpression(R"((^|\s)(Start-Process\b[^\r\n]*-Verb\s+RunAs\b))", QRegularExpression::CaseInsensitiveOption),
         "L2 系统提权操作（UAC -Verb RunAs）"},
        {QRegularExpression(R"(^((powershell|pwsh)(\.exe)?\b[^\r\n]*\s-(enc|encodedcommand|ec)\b|(iex|Invoke-Expression)\b))", QRegularExpression::CaseInsensitiveOption),
         "L2 混淆或动态代码执行（-EncodedCommand / Invoke-Expression）"},
        {QRegularExpression(R"(^(reg(\.exe)?\s+(add|delete|import|restore|copy)\b|(Set|New|Remove|Clear)-ItemProperty\b[^\r\n]*(HKLM|HKCR|HKEY_LOCAL_MACHINE|HKEY_CLASSES_ROOT)|(Set|New|Remove)-Item\b[^\r\n]*(HKLM:|HKCR:|Registry::HKEY_LOCAL_MACHINE)))", QRegularExpression::CaseInsensitiveOption),
         "L2 系统注册表写入/修改（HKLM / reg）"},
        {QRegularExpression(R"((HKLM:\\|HKEY_LOCAL_MACHINE\\)[^\r\n]*(Set-ItemProperty|New-ItemProperty|Remove-ItemProperty|Set-Item|New-Item|Remove-Item))", QRegularExpression::CaseInsensitiveOption),
         "L2 系统注册表写入/修改（HKLM）"},
        {QRegularExpression(R"(^(pnputil(\.exe)?\b[^\r\n]*(\/add-driver|\/install|\/delete-driver|-a\b|-i\b|-d\b)|zadig(\.exe)?\b|devcon(\.exe)?\s+(install|update|remove|dp_add|dp_delete)\b|infdefaultinstall\b|rundll32(\.exe)?\b[^\r\n]*setupapi))", QRegularExpression::CaseInsensitiveOption),
         "L2 操作系统内核驱动安装/强制替换（pnputil / Zadig / devcon）"},
        {QRegularExpression(R"(^((Disable|Enable|Remove)-PnpDevice\b|(Disable|Enable|Remove)-NetAdapter\b|(Stop|Restart)-Service\b))", QRegularExpression::CaseInsensitiveOption),
         "L2 系统硬件设备或网络适配器状态变更（Disable-PnpDevice / NetAdapter / Service）"},
        {QRegularExpression(R"((Win32_PnPEntity[^\r\n]*\.(Disable|Enable|Reset|Delete)\s*\(|\$[A-Za-z_][A-Za-z0-9_]*\.(Disable|Enable)\s*\(\s*\)|Invoke-(Cim|Wmi)Method\b[^\r\n]*(Disable|Enable|Delete|Reset)))", QRegularExpression::CaseInsensitiveOption),
         "L2 WMI/CIM 系统硬件设备控制操作（.Disable() / Invoke-CimMethod）"},
        {QRegularExpression(R"(--force-drivers\b)", QRegularExpression::CaseInsensitiveOption),
         "L2 强制替换 USB/内核驱动（--force-drivers）"},
        {QRegularExpression(R"(^(schtasks(\.exe)?\b[^\r\n]*\/(create|change|delete)|New-ScheduledTask\b|Register-ScheduledTask\b|sc(\.exe)?\s+(create|config|delete|stop)\b|New-Service\b|Set-Service\b))", QRegularExpression::CaseInsensitiveOption),
         "L2 系统计划任务或 Windows 服务修改"},
        {QRegularExpression(R"(^adb(\.exe)?\s+(reboot|root|remount|disable-verity|enable-verity|sideload)\b)", QRegularExpression::CaseInsensitiveOption),
         "L2 硬件设备模式切换或特权调试（adb reboot / root / remount）"},
        {QRegularExpression(R"(^fastboot(\.exe)?\s+(?!devices\b|getvar\b|--version\b|-h\b|--help\b)\S+)", QRegularExpression::CaseInsensitiveOption),
         "L2 硬件/Bootloader 刷写、解锁或重启指令（fastboot）"},
        {QRegularExpression(R"(^\$\{?[A-Za-z_][A-Za-z0-9_]*\}?\s+(oem\b|flashing\b|flash\b|erase\b|format\b|reboot\b|set_active\b|/add-driver|/install|/delete-driver|--force-drivers))", QRegularExpression::CaseInsensitiveOption),
         "L2 变量间接调用高危硬件/驱动指令（& $var ...）"},
        {QRegularExpression(R"(^(remove-item\b[^\r\n]*-recurse|rm\s+-[a-z]*r[a-z]*f|rm\s+-[a-z]*f[a-z]*r|del\s+/[sqf]|rmdir\s+/s|rd\s+/s|format-volume|format\s+[a-z]:|diskpart|bcdedit|shutdown\b|stop-computer|restart-computer|git\s+reset\s+--hard|git\s+clean\s+-[a-z]*f|git\s+push\s+[^\r\n]*--force|git\s+push\s+-f\b|git\s+checkout\s+--\s|clear-disk|wipe|cipher\s+/w|icacls\s+[^\r\n]*/grant|takeown\b))", QRegularExpression::CaseInsensitiveOption),
         "L2 高风险破坏性文件系统或系统控制命令"}
    };

    const QHash<QString, QString> varMap = extractShellVarMap(cmd);
    for (const QString& rawSeg : splitShellStatements(cmd)) {
        const QString norm = normalizeShellSegment(rawSeg, varMap);
        if (norm.isEmpty()) continue;
        for (const auto& rule : kSubRules) {
            if (rule.re.match(norm).hasMatch()) {
                return {QString::fromUtf8(rule.reason), rawSeg.simplified().left(140)};
            }
        }
    }
    return {};
}

bool isHighRiskShellCommand(const QString& cmd) {
    return classifyHighRiskShell(cmd).hit();
}

bool isSafeReadOnlyShellCommand(const QString& cmd) {
    const QString t = cmd.trimmed();
    if (t.isEmpty()) return true;
    // Any redirection or compound chaining with ; / && / || is not trivially L0 read-only
    if (t.contains('>') || t.contains(';') || t.contains("&&") || t.contains("||")) return false;
    if (isHighRiskShellCommand(t)) return false;
    const QString norm = normalizeShellSegment(t);
    static const QRegularExpression kSafePrefix(
        R"(^(git\s+(status|diff|log|show|branch|rev-parse|ls-files|remote\s+-v)|dir\b|ls\b|pwd\b|Get-Location\b|Get-ChildItem\b|Get-Content\b|Get-Date\b|Get-Process\b|Get-PnpDevice\b|Get-AuthenticodeSignature\b|Select-String\b|rg\b|where(\.exe)?\b|whoami(\s+/groups|\s+/priv|\s+/user)?\b|hostname\b|systeminfo\b|echo\b|Write-Output\b|type\b|adb(\.exe)?\s+(devices|get-state|version|shell\s+getprop)\b|fastboot(\.exe)?\s+(devices|getvar|--version)\b|pnputil(\.exe)?\s+/(enum-drivers|enum-devices)\b|cmake\s+--version|python(\s+--version|\s+-V)|node\s+-v|rustc\s+--version|cargo\s+--version|g\+\+\s+--version))",
        QRegularExpression::CaseInsensitiveOption
    );
    return kSafePrefix.match(norm).hasMatch();
}

QJsonObject propStr(const QString& desc) {
    return QJsonObject{{"type", "string"}, {"description", desc}};
}

QJsonObject propInt(const QString& desc) {
    return QJsonObject{{"type", "integer"}, {"description", desc}};
}

QJsonObject propBool(const QString& desc) {
    return QJsonObject{{"type", "boolean"}, {"description", desc}};
}

QJsonObject makeSchema(const QJsonObject& props, const QStringList& required) {
    QJsonObject s{
        {"type", "object"},
        {"properties", props},
        {"additionalProperties", false}
    };
    if (!required.isEmpty()) {
        s["required"] = QJsonArray::fromStringList(required);
    }
    return s;
}

} // namespace

CodexToolRunner::CodexToolRunner(LlmClient* llmClient, Storage* storage, QObject* parent)
    : QObject(parent), llmClient_(llmClient), storage_(storage) {}

CodexToolRunner::~CodexToolRunner() {
    cleanupActiveProcess();
    if (aiBrowser_) {
        aiBrowser_->shutdown();
        aiBrowser_->deleteLater();
        aiBrowser_.clear();
    }
}

const std::vector<ToolDescriptor>& CodexToolRunner::catalog() {
    static const std::vector<ToolDescriptor> kList = {
        {"shell_command",       "终端命令",   "执行命令行、构建与脚本任务", true},
        {"read_file",           "读取文件",   "读取本地代码与文本文件", false},
        {"list_dir",            "浏览目录",   "查看目录结构与文件列表", false},
        {"grep_files",          "全文检索",   "按关键词或正则搜索项目文件", false},
        {"apply_patch",         "精准补丁",   "局部精准修改文件内容", true},
        {"write_file",          "写入文件",   "新建或覆写本地文件", true},
        {"update_plan",         "任务计划",   "拆解并跟踪多步骤任务进度", false},
        {"web_search",          "联网搜索",   "搜索互联网网页与资料", false},
        {"web_fetch",           "网页抓取",   "读取指定网页或文档内容", false},
        {"view_image",          "视觉识图",   "查看并识别本地图片内容", false},
        {"unfold_turn",         "历史展开",   "展开已折叠的历史对话记录", false},
        {"spawn_subagent",      "子任务探索", "派发独立子任务查找与分析内容", false},
        {"save_project_memory", "项目记忆",   "保存项目常用配置与经验供后续复用", false},
        {"browser_inspect",     "内置浏览器", "打开网页、交互点击并截图检查页面", false},
        {"computer_use",        "桌面操控",   "截取屏幕并操作桌面窗口与键鼠", true},
    };
    return kList;
}

std::vector<ToolSpecDef> CodexToolRunner::buildToolSpecs(const QSet<QString>& disabledTools) {
    std::vector<ToolSpecDef> specs;
    auto add = [&](const QString& name, const QString& desc, const QJsonObject& schema) {
        if (disabledTools.contains(name)) return;
        specs.push_back(ToolSpecDef{name, desc, schema});
    };

    // 1. shell_command (adapted directly from openai/codex shell_spec.rs + windows_shell_guidance)
    add("shell_command",
        "Runs a Windows PowerShell command inside the workspace and returns stdout/stderr, exit_code, and wall_time_seconds.\n\n"
        "Windows safety rules:\n"
        "- Prefer read_file / list_dir / grep_files / apply_patch for ordinary file inspection and editing.\n"
        "- Do not compose destructive filesystem commands across shells; use native PowerShell cmdlets with -LiteralPath.\n"
        "- Before any recursive delete or move on Windows, verify the resolved absolute target path stays within the workspace.",
        makeSchema(QJsonObject{
            {"command", propStr("PowerShell command string to execute.")},
            {"workdir", propStr("Optional working directory. Defaults to the project workspace root.")},
            {"timeout_ms", propInt("Optional timeout in milliseconds (default 30000, max 120000).")},
            {"justification", propStr("Optional short explanation shown to the user if approval is required.")}
        }, {"command"}));

    // 2. read_file (Codex read_file tool)
    add("read_file",
        "Reads a UTF-8 text file with 1-indexed line numbers (L1: ...). Use offset and limit to inspect large files cleanly.",
        makeSchema(QJsonObject{
            {"path", propStr("Relative (to workspace) or absolute file path.")},
            {"offset", propInt("1-indexed starting line number (default 1).")},
            {"limit", propInt("Maximum lines to read (default 250, max 1000).")}
        }, {"path"}));

    // 3. list_dir (Codex list_dir tool)
    add("list_dir",
        "Lists entries in a directory tree with sizes and trailing '/' for subdirectories. Skips .git/node_modules/build by default.",
        makeSchema(QJsonObject{
            {"path", propStr("Optional directory path relative to workspace (defaults to workspace root).")},
            {"depth", propInt("Traversal depth (default 2, max 5).")},
            {"limit", propInt("Maximum entries to return (default 120, max 400).")},
            {"include_hidden", propBool("Include dotfiles/hidden folders (default false).")}
        }, {}));

    // 4. grep_files (Codex grep_files tool)
    add("grep_files",
        "Searches file contents recursively using a regex or literal string, returning path:line: content matches.",
        makeSchema(QJsonObject{
            {"pattern", propStr("Regular expression or literal substring to search for.")},
            {"path", propStr("Optional file or subdirectory to narrow the search.")},
            {"include", propStr("Optional filename glob filter, e.g. '*.cpp' or '*.h;*.cpp'.")},
            {"case_sensitive", propBool("Case-sensitive matching (default false).")},
            {"limit", propInt("Maximum matching lines to return (default 80, max 250).")}
        }, {"pattern"}));

    // 5. apply_patch (Codex native patch grammar)
    add("apply_patch",
        "Applies an atomic multi-file patch using Codex's exact '*** Begin Patch ... *** End Patch' format "
        "(supports Add File, Update File, Move to, Delete File, @@ context anchors, and 4-pass fuzzy line matching).",
        makeSchema(QJsonObject{
            {"patch", propStr("Full Codex patch text starting with '*** Begin Patch' and ending with '*** End Patch'.")}
        }, {"patch"}));

    // 6. write_file
    add("write_file",
        "Creates a new file or completely overwrites an existing UTF-8 file. Prefer apply_patch for targeted edits to existing files.",
        makeSchema(QJsonObject{
            {"path", propStr("Relative (to workspace) or absolute destination path.")},
            {"content", propStr("Complete UTF-8 file content to write.")},
            {"create_dirs", propBool("Create missing parent directories automatically (default true).")}
        }, {"path", "content"}));

    // 7. update_plan (verbatim openai/codex plan_spec.rs)
    QJsonObject planItemSchema{
        {"type", "object"},
        {"properties", QJsonObject{
            {"step", propStr("Task step text.")},
            {"status", QJsonObject{
                {"type", "string"},
                {"enum", QJsonArray{"pending", "in_progress", "completed"}},
                {"description", "Step status."}
            }}
        }},
        {"required", QJsonArray{"step", "status"}},
        {"additionalProperties", false}
    };
    add("update_plan",
        "Updates the task plan shown to the user. Provide an optional explanation and a list of plan items "
        "(each with step and status). At most one step can be in_progress at a time.",
        makeSchema(QJsonObject{
            {"explanation", propStr("Optional explanation for this plan update.")},
            {"plan", QJsonObject{{"type", "array"}, {"items", planItemSchema}, {"description", "The list of steps."}}}
        }, {"plan"}));

    // 8. web_search (native multi-engine real-time web search)
    add("web_search",
        "Searches the public web for up-to-date documentation, APIs, error messages, libraries, or facts and returns a ranked list of titles, URLs, and snippets. "
        "Automatically uses configured Tavily / Serper / Brave / SearXNG backends (set in Tool Library or environment variables) with keyless DuckDuckGo + Wikipedia fallback. "
        "Follow up with `web_fetch(url=...)` to read full page contents.",
        makeSchema(QJsonObject{
            {"query", propStr("Search query keywords (Chinese or English). Keep focused and concise.")},
            {"max_results", propInt("Maximum number of results to return (default 6, max 12).")},
            {"domain", propStr("Optional domain to prioritize/filter results (e.g. 'doc.qt.io', 'github.com').")},
            {"engine", QJsonObject{
                {"type", "string"},
                {"enum", QJsonArray{"auto", "tavily", "serper", "brave", "searxng", "duckduckgo", "wikipedia"}},
                {"description", "Optional search backend override (default 'auto')."}
            }}
        }, {"query"}));

    // 9. web_fetch
    add("web_fetch",
        "Fetches the content of an http:// or https:// URL via GET and returns clean readable text (HTML tags stripped automatically).",
        makeSchema(QJsonObject{
            {"url", propStr("HTTP or HTTPS URL to fetch.")},
            {"max_chars", propInt("Maximum characters to return (default 12000, max 30000).")}
        }, {"url"}));

    // 9. view_image (adapted from openai/codex view_image_spec.rs)
    add("view_image",
        "Loads a local image file from disk (png/jpg/webp/bmp) so you can visually inspect it in the next turn.",
        makeSchema(QJsonObject{
            {"path", propStr("Local filesystem path to the image file.")}
        }, {"path"}));

    // 10. unfold_turn (Self-Context + REMORY lossless SQLite restoration)
    add("unfold_turn",
        "Losslessly retrieves the full original assistant text, tool calls, and tool outputs of an earlier folded or compacted turn from SQLite archive without re-executing tools.",
        makeSchema(QJsonObject{
            {"turn", propInt("1-indexed turn number to restore/inspect (e.g. 2).")},
            {"restore_to_context", propBool("If true, also unfolds this turn directly back into active context (default false, read-only inspection).")},
            {"max_chars", propInt("Optional maximum characters to return (default 14000, max 32000).")}
        }, {"turn"}));

    // 11. spawn_subagent (infinite-context isolated read-only sub-agent delegation)
    add("spawn_subagent",
        "Delegates a focused read-only investigation subtask (e.g., auditing multiple files, tracing a bug across modules, reading large docs) to a fresh, isolated zero-history sub-agent that only returns a concise answer, keeping your main context clean.",
        makeSchema(QJsonObject{
            {"task", propStr("Clear, self-contained investigation question or task for the isolated sub-agent.")},
            {"focus_paths", propStr("Optional comma-separated relative file or directory paths the sub-agent should inspect first.")},
            {"max_rounds", propInt("Optional tool-round cap for the sub-agent (default 8, max 14).")}
        }, {"task"}));

    // 12. save_project_memory (cross-session project experience residual)
    add("save_project_memory",
        "Persists a concise, verified project-level fact (build/test command, architecture invariant, or subtle pitfall) to SQLite so future conversations and any model automatically inherit it.",
        makeSchema(QJsonObject{
            {"category", QJsonObject{
                {"type", "string"},
                {"enum", QJsonArray{"pitfall", "convention", "command", "architecture"}},
                {"description", "Memory category."}
            }},
            {"content", propStr("Concise 1-line fact including exact file paths/commands/symbols when relevant (<= 300 chars).")},
            {"pinned", propBool("Pin high-priority memory so it always appears first (default false).")}
        }, {"content"}));

    // 13. browser_inspect (persistent hot-pool AI-dedicated Chrome/Edge CDP browser!)
    QJsonObject browserActionSchema{
        {"type", "object"},
        {"properties", QJsonObject{
            {"type", QJsonObject{{"type", "string"}, {"enum", QJsonArray{"click", "type", "keypress", "wait", "eval"}}}},
            {"ref", propInt("1-indexed interactive element ref number from the previous [Interactive Ref Map] (most reliable way to click/type!).")},
            {"selector", propStr("Optional CSS selector for click/type (e.g. '#btn-start').")},
            {"x", propInt("Viewport X coordinate for coordinate click (e.g. clicking a specific canvas tile).")},
            {"y", propInt("Viewport Y coordinate for coordinate click.")},
            {"text", propStr("Text to type for type action.")},
            {"key", propStr("Key name for keypress action (e.g. 'Space', 'Enter', 'Escape', '1', 'u').")},
            {"ms", propInt("Milliseconds for wait action.")},
            {"js", propStr("JavaScript expression to evaluate for eval action.")}
        }},
        {"required", QJsonArray{"type"}}
    };
    add("browser_inspect",
        "Fast persistent AI-dedicated headless Chrome/Edge browser over native CDP (stays warm across turns — 5-10x faster!).\n"
        "- Pass `url` to navigate; OMIT `url` on follow-up turns to interact with the ALREADY-OPEN live page without reloading!\n"
        "- Returns ALL uncaught JS exceptions, console.error/warn, HTTP errors, Canvas 2D lit pixel %, an [Interactive Ref Map] (`[1]`, `[2]`...) so you can click/type accurately via `ref`, and an optional PNG screenshot.\n"
        "- Set `screenshot: false` for ultra-fast DOM/Ref/Console checks (~30-80ms, 0 vision tokens); pass `close: true` when completely finished.",
        makeSchema(QJsonObject{
            {"url", propStr("Optional http://, https://, file:// URL, or local HTML path. Omit to keep operating on the current warm page.")},
            {"width", propInt("Viewport width in pixels (default 1280).")},
            {"height", propInt("Viewport height in pixels (default 800).")},
            {"wait_ms", propInt("Settle wait in ms after navigation/before actions (default 650 on nav, 120 on hot follow-up).")},
            {"timeout_ms", propInt("Overall timeout in ms (default 30000).")},
            {"screenshot", propBool("Capture and attach PNG screenshot (default true; set false for ultra-fast text/ref-only checks).")},
            {"close", propBool("Close the persistent warm browser session and reclaim RAM (default false).")},
            {"actions", QJsonObject{{"type", "array"}, {"items", browserActionSchema}, {"description", "Optional ordered interactive browser actions (click by ref/selector/x,y, type, keypress, wait, eval)."}}}
        }, {}));

    // 14. computer_use (native Windows GUI eyes + hands!)
    add("computer_use",
        "Native Windows Computer Use tool for inspecting and interacting with desktop GUI applications. "
        "Read-only actions (`list_windows`, `screenshot`, `wait`) run automatically; input actions (`click`, `double_click`, "
        "`right_click`, `move`, `drag`, `scroll`, `type`, `keypress`) are blocked in Sandbox mode and run smoothly under Local Host + Auto policy (or ask for approval under Ask policy).",
        makeSchema(QJsonObject{
            {"action", QJsonObject{
                {"type", "string"},
                {"enum", QJsonArray{"list_windows", "screenshot", "click", "double_click", "right_click", "move", "drag", "scroll", "type", "keypress", "wait"}},
                {"description", "Computer Use action to perform."}
            }},
            {"window_title", propStr("Optional substring of target window title (screenshots that window or interprets x/y relative to it).")},
            {"x", propInt("X coordinate in pixels.")},
            {"y", propInt("Y coordinate in pixels.")},
            {"to_x", propInt("Destination X for drag.")},
            {"to_y", propInt("Destination Y for drag.")},
            {"delta_y", propInt("Wheel scroll delta (negative scrolls down, e.g. -360).")},
            {"text", propStr("Unicode text to type (supports English and Chinese).")},
            {"keys", propStr("Key combination such as 'Ctrl+S', 'Enter', 'Alt+F4', 'Escape', 'F5'.")},
            {"ms", propInt("Wait duration in ms (default 500).")},
            {"screenshot_after", propBool("Capture and attach a fresh PNG screenshot after executing the action (default true for mutating actions).")}
        }, {"action"}));

    return specs;
}

QString CodexToolRunner::resolveWorkspacePath(const QString& rawPath, const QString& workspaceRoot) {
    const QString clean = rawPath.trimmed();
    const QString base = workspaceRoot.trimmed().isEmpty() ? QDir::currentPath() : QDir::cleanPath(workspaceRoot.trimmed());
    if (clean.isEmpty() || clean == ".") return base;
    QFileInfo fi(clean);
    if (fi.isAbsolute()) return QDir::cleanPath(fi.absoluteFilePath());
    return QDir::cleanPath(QDir(base).absoluteFilePath(clean));
}

bool CodexToolRunner::isPathInsideWorkspace(const QString& absPath, const QString& workspaceRoot) {
    if (workspaceRoot.trimmed().isEmpty()) return true;
    QString root = QDir::cleanPath(QFileInfo(workspaceRoot).absoluteFilePath());
    QString target = QDir::cleanPath(QFileInfo(absPath).absoluteFilePath());
#ifdef Q_OS_WIN
    root = root.toLower();
    target = target.toLower();
#endif
    if (target == root) return true;
    if (!root.endsWith('/')) root.append('/');
    return target.startsWith(root);
}

QString CodexToolRunner::truncateMiddle(const QString& text, int maxChars) {
    if (maxChars <= 200 || text.size() <= maxChars) return text;
    const int head = (maxChars * 6) / 10;
    const int tail = maxChars - head - 64;
    const int omitted = text.size() - head - qMax(0, tail);
    return text.left(head) +
           QString("\n\n... [%1 chars omitted] ...\n\n").arg(omitted) +
           text.right(qMax(0, tail));
}

QString CodexToolRunner::unwrapSearchUrl(const QString& rawUrl) {
    QString u = rawUrl.trimmed();
    if (u.startsWith("//")) u = "https:" + u;
    const QUrl parsed(u);
    if (parsed.isValid() && parsed.host().contains("duckduckgo.com", Qt::CaseInsensitive) && parsed.path().startsWith("/l/")) {
        const QUrlQuery q(parsed);
        const QString uddg = q.queryItemValue("uddg", QUrl::FullyDecoded).trimmed();
        if (uddg.startsWith("http://") || uddg.startsWith("https://")) return uddg;
    }
    return u;
}

QNetworkAccessManager* CodexToolRunner::ensureWebNam() {
    if (!webNam_) {
        webNam_ = new QNetworkAccessManager(this);
        webNam_->setProxyFactory(new ExternalOnlyProxyFactory(storage_));
    }
    return webNam_;
}

ToolSafetyAssessment CodexToolRunner::assessSafety(const ToolCallRequest& call,
                                                   const QString& workspaceRoot,
                                                   const QString& approvalPolicy,
                                                   const QString& executionEnv,
                                                   const QStringList& extraReadOnlyRoots,
                                                   const QStringList& writeProtectedRoots) {
    ToolSafetyAssessment out;
    const QString policy = approvalPolicy.trimmed().toLower(); // "auto" | "ask" | "readonly"
    const QString env = executionEnv.trimmed().toLower();      // "sandbox" | "local" (or legacy "live")
    const bool isSandbox = (env != "local" && env != "live");
    const QString n = call.name;

    auto hitsWriteProtected = [&](const QString& absPath) -> QString {
        for (const QString& prot : writeProtectedRoots) {
            if (!prot.trimmed().isEmpty() && isPathInsideWorkspace(absPath, prot)) {
                return prot;
            }
        }
        return QString();
    };

    // 1. Classify intrinsic risk + hard Sandbox boundary checks
    if (n == "read_file" || n == "list_dir" || n == "grep_files" || n == "view_image") {
        out.level = ToolSafetyLevel::ReadOnly;
        const QString rawP = call.args.value("path").toString().trimmed();
        if (isSandbox && !rawP.isEmpty()) {
            const QString abs = resolveWorkspacePath(rawP, workspaceRoot);
            bool insideAllowed = isPathInsideWorkspace(abs, workspaceRoot);
            if (!insideAllowed) {
                for (const QString& extraRoot : extraReadOnlyRoots) {
                    if (!extraRoot.trimmed().isEmpty() && isPathInsideWorkspace(abs, extraRoot)) {
                        insideAllowed = true;
                        break;
                    }
                }
            }
            if (!insideAllowed) {
                out.level = ToolSafetyLevel::HighRisk;
                out.decision = ApprovalDecision::Deny;
                out.preview = QString("读取路径：%1").arg(abs);
                out.reason = "当前处于「沙盒环境（工作区隔离）」，禁止访问项目目录之外的路径；如需读取本机其他文件，请切换为「本机环境」。";
                return out;
            }
        }
    } else if (n == "search_tools" || n == "ask_user" || n == "update_plan" || n == "web_search" || n == "web_fetch" ||
               n == "unfold_turn" || n == "spawn_subagent" || n == "save_project_memory" ||
               n == "browser_inspect") {
        out.level = ToolSafetyLevel::ReadOnly;
    } else if (n == "computer_use") {
        const QString act = call.args.value("action").toString().trimmed().toLower();
        if (DesktopComputerUse::isReadOnlyAction(act)) {
            out.level = ToolSafetyLevel::ReadOnly;
        } else {
            out.preview = QString("动作：%1\n窗口：%2\n参数：%3")
                              .arg(act,
                                   call.args.value("window_title").toString("全屏"),
                                   call.rawArguments.left(320));
            if (isSandbox) {
                out.level = ToolSafetyLevel::HighRisk;
                out.decision = ApprovalDecision::Deny;
                out.reason = QString("当前处于「沙盒环境（工作区隔离）」，禁止直接操控本机桌面键鼠（%1）；如需本机 GUI 操控请切换为「本机环境」。").arg(act);
                return out;
            }
            // In Local Host mode, GUI input is interactive WorkspaceWrite (runs smoothly under `auto` without
            // nagging on every single click/type/scroll, while respecting `ask` / `readonly` / per-tool overrides!).
            out.level = ToolSafetyLevel::WorkspaceWrite;
            out.reason = QString("本机桌面 GUI 键鼠操控（%1）").arg(act);
        }
    } else if (n == "write_file") {
        const QString abs = resolveWorkspacePath(call.args.value("path").toString(), workspaceRoot);
        out.preview = QString("写入文件：%1").arg(abs);
        const QString protHit = hitsWriteProtected(abs);
        if (!protHit.isEmpty()) {
            out.level = ToolSafetyLevel::HighRisk;
            if (isSandbox) {
                out.decision = ApprovalDecision::Deny;
                out.reason = QString("已触发沙盒插件代码写保护：禁止在沙盒内修改活跃插件目录（%1），防止沙盒逃逸提权。").arg(protHit);
                return out;
            }
            out.reason = QString("写入目标位于活跃插件代码目录（%1），强制人工审批。").arg(protHit);
        } else if (!isPathInsideWorkspace(abs, workspaceRoot)) {
            out.level = ToolSafetyLevel::HighRisk;
            if (isSandbox) {
                out.decision = ApprovalDecision::Deny;
                out.reason = "当前处于「沙盒环境（工作区隔离）」，已硬拦截工作目录之外的文件写入；如需写入本机其他路径请切换为「本机环境」。";
                return out;
            }
            out.reason = "写入路径超出当前项目工作目录";
        } else {
            out.level = ToolSafetyLevel::WorkspaceWrite;
            out.reason = "修改工作区文件";
        }
    } else if (n == "apply_patch") {
        QString perr;
        const QStringList paths = CodexPatch::previewAffectedPaths(call.args.value("patch").toString(), workspaceRoot, &perr);
        out.preview = paths.isEmpty() ? call.args.value("patch").toString().left(400)
                                      : QString("应用补丁至以下文件：\n%1").arg(paths.join('\n'));
        bool outside = false;
        QString protHit;
        for (const QString& p : paths) {
            if (protHit.isEmpty()) protHit = hitsWriteProtected(p);
            if (!isPathInsideWorkspace(p, workspaceRoot)) { outside = true; }
        }
        if (!protHit.isEmpty()) {
            out.level = ToolSafetyLevel::HighRisk;
            if (isSandbox) {
                out.decision = ApprovalDecision::Deny;
                out.reason = QString("已触发沙盒插件代码写保护：禁止通过补丁修改活跃插件目录（%1）。").arg(protHit);
                return out;
            }
            out.reason = QString("补丁命中活跃插件代码目录（%1），强制人工审批。").arg(protHit);
        } else if (outside) {
            out.level = ToolSafetyLevel::HighRisk;
            if (isSandbox) {
                out.decision = ApprovalDecision::Deny;
                out.reason = "当前处于「沙盒环境（工作区隔离）」，已硬拦截工作目录之外的补丁修改；如需跨目录修改请切换为「本机环境」。";
                return out;
            }
            out.reason = "补丁包含项目工作目录之外的路径";
        } else {
            out.level = ToolSafetyLevel::WorkspaceWrite;
            out.reason = "应用代码补丁";
        }
    } else if (n == "shell_command") {
        const QString cmd = call.args.value("command").toString().trimmed();
        const QString wd = resolveWorkspacePath(call.args.value("workdir").toString(), workspaceRoot);
        const ShellL2Match l2 = classifyHighRiskShell(cmd);
        const bool outsideWs = !isPathInsideWorkspace(wd, workspaceRoot);
        const QString tierTag = l2.hit() ? "L2 系统级高危（不可绕过审批）"
                                         : (isSafeReadOnlyShellCommand(cmd) ? "L0 只读安全" : "L1 工作区命令");
        out.preview = QString("风险分级：%1\n%2执行环境：%3\n工作目录：%4\n完整命令：%5")
                          .arg(tierTag)
                          .arg(l2.hit() ? QString("命中高危子句：[%1] %2\n").arg(l2.reason, l2.matchedClause) : QString())
                          .arg(isSandbox ? "沙盒隔离" : "本机直跑")
                          .arg(wd)
                          .arg(cmd);
        if (l2.hit() || outsideWs) {
            out.level = ToolSafetyLevel::HighRisk;
            if (isSandbox) {
                out.decision = ApprovalDecision::Deny;
                out.reason = l2.hit()
                                 ? QString("当前处于「沙盒环境（工作区隔离）」，已硬拦截 %1（命中：%2）；如需本机执行请切换为「本机环境」并逐次授权。").arg(l2.reason, l2.matchedClause)
                                 : "当前处于「沙盒环境（工作区隔离）」，终端工作目录不得越出当前项目目录；如需跨目录请切换为「本机环境」。";
                return out;
            }
            out.reason = l2.hit() ? QString("%1（命中：%2）").arg(l2.reason, l2.matchedClause) : "L2 终端工作目录超出当前项目目录";
        } else if (isSafeReadOnlyShellCommand(cmd)) {
            out.level = ToolSafetyLevel::ReadOnly;
        } else {
            out.level = ToolSafetyLevel::WorkspaceWrite;
            out.reason = call.args.value("justification").toString().trimmed().isEmpty()
                             ? QString("L1 执行工作区终端命令")
                             : call.args.value("justification").toString().trimmed();
        }
    } else {
        out.level = ToolSafetyLevel::HighRisk;
        out.reason = "未知工具调用";
    }

    // 2. Apply approval policy
    if (policy == "readonly") {
        if (out.level == ToolSafetyLevel::ReadOnly) {
            out.decision = ApprovalDecision::Allow;
        } else {
            out.decision = ApprovalDecision::Deny;
            out.reason = "当前为「只读探索」权限，已拦截写入或命令执行操作（可在底部菜单切换权限）。";
        }
    } else if (policy == "ask") {
        out.decision = (out.level == ToolSafetyLevel::ReadOnly) ? ApprovalDecision::Allow : ApprovalDecision::RequireApproval;
    } else {
        // Default "auto": auto-run read & in-workspace writes, ask on high-risk/host-wide ops!
        out.decision = (out.level == ToolSafetyLevel::HighRisk) ? ApprovalDecision::RequireApproval : ApprovalDecision::Allow;
    }
    return out;
}

QString CodexToolRunner::formatCallSummary(const ToolCallRequest& call, const QString& workspaceRoot) {
    const QString n = call.name;
    auto rel = [&](const QString& raw) {
        if (raw.trimmed().isEmpty()) return QString(".");
        const QString abs = resolveWorkspacePath(raw, workspaceRoot);
        if (!workspaceRoot.trimmed().isEmpty()) {
            const QString r = QDir(workspaceRoot).relativeFilePath(abs);
            if (!r.startsWith("..")) return r.isEmpty() ? QString(".") : r;
        }
        return raw;
    };

    if (n == "search_tools") {
        const bool listAll = call.args.value("list_all").toBool(false);
        const QString q = call.args.value("query").toString().simplified();
        const QString cat = call.args.value("category").toString().trimmed();
        if (listAll && q.isEmpty()) return "search_tools · 浏览工具库目录";
        if (!q.isEmpty()) {
            const QString qs = (q.size() > 36) ? (q.left(36) + "…") : q;
            return QString("search_tools · \"%1\"").arg(qs);
        }
        return QString("search_tools · %1").arg(cat.isEmpty() ? QString("全部") : cat);
    }
    if (n == "ask_user") {
        QString q = call.args.value("question").toString().simplified();
        if (q.size() > 44) q = q.left(44) + "…";
        return QString("ask_user · %1").arg(q.isEmpty() ? QString("等待用户交互") : q);
    }
    if (n == "shell_command") {
        QString cmd = call.args.value("command").toString().simplified();
        if (cmd.size() > 64) cmd = cmd.left(64) + "…";
        return QString("shell_command · %1").arg(cmd);
    }
    if (n == "read_file") {
        const int off = call.args.value("offset").toInt(1);
        const int lim = call.args.value("limit").toInt(250);
        return QString("read_file · %1 (L%2-%3)").arg(rel(call.args.value("path").toString())).arg(off).arg(off + lim - 1);
    }
    if (n == "list_dir") {
        return QString("list_dir · %1").arg(rel(call.args.value("path").toString()));
    }
    if (n == "grep_files") {
        QString pat = call.args.value("pattern").toString();
        if (pat.size() > 32) pat = pat.left(32) + "…";
        return QString("grep_files · \"%1\"").arg(pat);
    }
    if (n == "apply_patch") {
        const QStringList paths = CodexPatch::previewAffectedPaths(call.args.value("patch").toString(), workspaceRoot);
        if (paths.size() == 1) return QString("apply_patch · %1").arg(rel(paths.first()));
        if (paths.size() > 1) return QString("apply_patch · %1 等 %2 个文件").arg(rel(paths.first())).arg(paths.size());
        return "apply_patch";
    }
    if (n == "write_file") {
        return QString("write_file · %1").arg(rel(call.args.value("path").toString()));
    }
    if (n == "update_plan") {
        return QString("update_plan · %1 步").arg(call.args.value("plan").toArray().size());
    }
    if (n == "web_search") {
        QString q = call.args.value("query").toString().simplified();
        if (q.size() > 44) q = q.left(44) + "…";
        const QString dom = call.args.value("domain").toString().trimmed();
        return dom.isEmpty() ? QString("web_search · \"%1\"").arg(q)
                             : QString("web_search · \"%1\" [%2]").arg(q, dom);
    }
    if (n == "web_fetch") {
        QString u = call.args.value("url").toString();
        if (u.size() > 54) u = u.left(54) + "…";
        return QString("web_fetch · %1").arg(u);
    }
    if (n == "view_image") {
        return QString("view_image · %1").arg(rel(call.args.value("path").toString()));
    }
    if (n == "unfold_turn") {
        return QString("unfold_turn · 第 %1 轮").arg(call.args.value("turn").toInt());
    }
    if (n == "spawn_subagent") {
        QString task = call.args.value("task").toString().simplified();
        if (task.size() > 48) task = task.left(48) + "…";
        return QString("spawn_subagent · %1").arg(task);
    }
    if (n == "save_project_memory") {
        const QString cat = call.args.value("category").toString("pitfall");
        QString body = call.args.value("content").toString().simplified();
        if (body.size() > 42) body = body.left(42) + "…";
        return QString("save_project_memory · [%1] %2").arg(cat, body);
    }
    if (n == "browser_inspect") {
        if (call.args.value("close").toBool(false)) return "browser_inspect · 关闭热会话";
        QString u = call.args.value("url").toString();
        if (u.isEmpty()) u = "当前热页面";
        else if (u.size() > 50) u = u.left(50) + "…";
        const int acts = call.args.value("actions").toArray().size();
        return acts > 0 ? QString("browser_inspect · %1 (%2 交互)").arg(u).arg(acts)
                        : QString("browser_inspect · %1").arg(u);
    }
    if (n == "computer_use") {
        const QString act = call.args.value("action").toString();
        const QString win = call.args.value("window_title").toString();
        return win.isEmpty() ? QString("computer_use · %1").arg(act)
                             : QString("computer_use · %1 (%2)").arg(act, win.left(24));
    }
    if (n.startsWith("mcp__")) {
        const QStringList segs = n.split("__");
        if (segs.size() >= 3) {
            return QString("MCP:%1 · %2").arg(segs[1], segs.mid(2).join("__"));
        }
    }
    return n;
}

ToolSafetyAssessment CodexToolRunner::assessMcpToolSafety(const McpCachedTool& tool,
                                                          const QString& approvalOverride,
                                                          const ToolCallRequest& call,
                                                          const QString& approvalPolicy,
                                                          const QString& executionEnv,
                                                          const QString& pluginTrustTier) {
    ToolSafetyAssessment out;
    const QString policy = approvalPolicy.trimmed().toLower();
    const QString ov = approvalOverride.trimmed().toLower();
    const QString env = executionEnv.trimmed().toLower();
    const bool isSandbox = (env != "local" && env != "live");
    const QString trust = pluginTrustTier.trimmed().toLower();
    const bool isTrusted = (trust == "builtin" || trust == "trusted_local");

    // 3-tier trust invariant: untrusted MCP servers can NEVER self-downgrade to readonly via readOnlyHint!
    QString effectiveLevel = tool.safetyLevel;
    if (!tool.userSafetyOverride.trimmed().isEmpty()) {
        effectiveLevel = tool.userSafetyOverride.trimmed();
    } else if (effectiveLevel == "readonly" && !isTrusted) {
        effectiveLevel = "workspace_write";
    }

    if (effectiveLevel == "high_risk") {
        out.level = ToolSafetyLevel::HighRisk;
        out.reason = QString("外部 MCP 高危工具（%1 / %2）").arg(tool.serverName, tool.toolName);
    } else if (effectiveLevel == "readonly") {
        out.level = ToolSafetyLevel::ReadOnly;
        out.reason = QString("外部 MCP 只读工具（%1 / %2）").arg(tool.serverName, tool.toolName);
    } else {
        out.level = ToolSafetyLevel::WorkspaceWrite;
        out.reason = QString("外部 MCP 工具调用（%1 / %2）").arg(tool.serverName, tool.toolName);
    }
    out.preview = QString("MCP 服务：%1\n工具：%2\n参数：%3")
                      .arg(tool.serverName, tool.toolName, call.rawArguments.left(420));

    if (ov == "deny") {
        out.decision = ApprovalDecision::Deny;
        out.reason = QString("工具库已禁止调用 MCP 服务「%1」。").arg(tool.serverName);
        return out;
    }
    if (policy == "readonly") {
        out.decision = (out.level == ToolSafetyLevel::ReadOnly) ? ApprovalDecision::Allow : ApprovalDecision::Deny;
        if (out.decision == ApprovalDecision::Deny) {
            out.reason = "当前处于「只读探索」权限，已拦截非只读 MCP 工具调用。";
        }
        return out;
    }
    if (ov == "ask") {
        out.decision = ApprovalDecision::RequireApproval;
        return out;
    }
    if (ov == "auto" && out.level != ToolSafetyLevel::HighRisk) {
        out.decision = ApprovalDecision::Allow;
        return out;
    }
    if (policy == "ask") {
        out.decision = (out.level == ToolSafetyLevel::ReadOnly) ? ApprovalDecision::Allow : ApprovalDecision::RequireApproval;
        return out;
    }
    // Default "auto": allow readonly/workspace_write in local host; ask for high_risk or non-readonly MCP under sandbox
    if (out.level == ToolSafetyLevel::HighRisk || (isSandbox && out.level != ToolSafetyLevel::ReadOnly)) {
        out.decision = ApprovalDecision::RequireApproval;
    } else {
        out.decision = ApprovalDecision::Allow;
    }
    return out;
}

void CodexToolRunner::cleanupActiveProcess() {
    if (activeTimer_) {
        activeTimer_->stop();
        activeTimer_->deleteLater();
        activeTimer_ = nullptr;
    }
    if (activeProc_) {
        if (auto guard = std::static_pointer_cast<ProcessTreeGuard>(activeProcJob_)) {
            guard->terminateTree(activeProc_.data());
        } else if (activeProc_->state() != QProcess::NotRunning) {
            activeProc_->kill();
            activeProc_->waitForFinished(400);
        }
        activeProc_->deleteLater();
        activeProc_ = nullptr;
    }
    activeProcJob_.reset();
    if (activeWebReply_) {
        activeWebReply_->abort();
        activeWebReply_->deleteLater();
        activeWebReply_ = nullptr;
    }
    if (aiBrowser_) {
        aiBrowser_->cancelActiveRequest();
    }
}

void CodexToolRunner::cancel() {
    ++execToken_;
    cleanupActiveProcess();
}

void CodexToolRunner::execute(const ToolCallRequest& call,
                              const QString& workspaceRoot,
                              std::function<void(ToolExecResult)> callback,
                              const QString& executionEnv) {
    const QString n = call.name;
    if (n == "shell_command") {
        runShellCommand(call.args, workspaceRoot, executionEnv, std::move(callback));
        return;
    }
    if (n == "web_search") {
        runWebSearch(call.args, std::move(callback));
        return;
    }
    if (n == "web_fetch") {
        runWebFetch(call.args, std::move(callback));
        return;
    }
    if (n == "browser_inspect") {
        runBrowserInspect(call.args, workspaceRoot, std::move(callback));
        return;
    }

    QElapsedTimer timer;
    timer.start();
    ToolExecResult res;
    if (n == "read_file") res = runReadFile(call.args, workspaceRoot);
    else if (n == "list_dir") res = runListDir(call.args, workspaceRoot);
    else if (n == "grep_files") res = runGrepFiles(call.args, workspaceRoot);
    else if (n == "apply_patch") res = runApplyPatch(call.args, workspaceRoot);
    else if (n == "write_file") res = runWriteFile(call.args, workspaceRoot);
    else if (n == "update_plan") res = runUpdatePlan(call.args);
    else if (n == "view_image") res = runViewImage(call.args, workspaceRoot);
    else if (n == "computer_use") res = DesktopComputerUse::executeSync(call.args, workspaceRoot);
    else {
        res.ok = false;
        res.error = QString("Unknown tool '%1'.").arg(n);
        res.output = res.error;
    }
    res.durationMs = static_cast<int>(timer.elapsed());
    if (callback) callback(std::move(res));
}

void CodexToolRunner::runBrowserInspect(const QJsonObject& args,
                                        const QString& workspaceRoot,
                                        std::function<void(ToolExecResult)> callback) {
    cleanupActiveProcess();
    const quint64 token = ++execToken_;
    if (!aiBrowser_) {
        aiBrowser_ = new PersistentAiBrowser(this);
    }
    aiBrowser_->execute(args, workspaceRoot, [this, token, callback](ToolExecResult res) {
        if (token != execToken_) return;
        if (callback) callback(std::move(res));
    });
}

ToolExecResult CodexToolRunner::runReadFile(const QJsonObject& args, const QString& workspaceRoot) const {
    ToolExecResult res;
    const QString rawPath = args.value("path").toString().trimmed();
    if (rawPath.isEmpty()) {
        res.error = "Missing required parameter 'path'.";
        res.output = res.error;
        return res;
    }
    const QString abs = resolveWorkspacePath(rawPath, workspaceRoot);
    QFileInfo fi(abs);
    if (!fi.exists() || !fi.isFile()) {
        res.error = QString("File not found: %1").arg(rawPath);
        res.output = res.error;
        return res;
    }
    if (fi.size() > 8 * 1024 * 1024) {
        res.error = QString("File too large (%1) for read_file; use grep_files or shell_command.").arg(formatByteSize(fi.size()));
        res.output = res.error;
        return res;
    }
    QFile f(abs);
    if (!f.open(QIODevice::ReadOnly)) {
        res.error = QString("Cannot open file '%1': %2").arg(rawPath, f.errorString());
        res.output = res.error;
        return res;
    }
    const QByteArray bytes = f.readAll();
    if (looksBinary(bytes)) {
        res.error = QString("File appears to be binary (%1). Use view_image for images or inspect with shell_command.").arg(formatByteSize(bytes.size()));
        res.output = res.error;
        return res;
    }

    QString text = QString::fromUtf8(bytes);
    text.replace("\r\n", "\n");
    text.replace('\r', '\n');
    const QStringList allLines = text.split('\n');
    const int totalLines = allLines.size();

    const int offset = qMax(1, args.value("offset").toInt(1));
    const int limit = qBound(1, args.value("limit").toInt(250), 1000);
    const int startIdx = offset - 1;
    if (startIdx >= totalLines) {
        res.ok = true;
        res.output = QString("File '%1' has %2 lines; requested offset %3 is past EOF.")
                         .arg(rawPath).arg(totalLines).arg(offset);
        return res;
    }

    const int endIdx = qMin(totalLines, startIdx + limit);
    QStringList out;
    out << QString("File: %1 (lines %2-%3 of %4)").arg(rawPath).arg(offset).arg(endIdx).arg(totalLines);
    for (int i = startIdx; i < endIdx; ++i) {
        QString line = allLines[i];
        if (line.size() > 600) line = line.left(600) + " ...[line truncated]";
        out << QString("L%1: %2").arg(i + 1).arg(line);
    }
    if (endIdx < totalLines) {
        out << QString("... (%1 more lines remaining; pass offset=%2 to continue)").arg(totalLines - endIdx).arg(endIdx + 1);
    }
    res.ok = true;
    res.output = truncateMiddle(out.join('\n'), 24000);
    return res;
}

ToolExecResult CodexToolRunner::runListDir(const QJsonObject& args, const QString& workspaceRoot) const {
    ToolExecResult res;
    const QString rawPath = args.value("path").toString().trimmed();
    const QString abs = resolveWorkspacePath(rawPath, workspaceRoot);
    const int maxDepth = qBound(1, args.value("depth").toInt(2), 5);
    const int limit = qBound(1, args.value("limit").toInt(120), 400);
    const bool includeHidden = args.value("include_hidden").toBool(false);

    QFileInfo rootFi(abs);
    if (!rootFi.exists() || !rootFi.isDir()) {
        res.error = QString("Directory not found: %1").arg(rawPath.isEmpty() ? abs : rawPath);
        res.output = res.error;
        return res;
    }

    QStringList lines;
    lines << QString("Directory: %1").arg(abs);
    int count = 0;
    bool truncated = false;

    std::function<void(const QString&, int, const QString&)> walk = [&](const QString& dirPath, int depth, const QString& indent) {
        if (depth > maxDepth || truncated) return;
        QDir dir(dirPath);
        QDir::Filters filters = QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot;
        if (includeHidden) filters |= QDir::Hidden;
        const QFileInfoList entries = dir.entryInfoList(filters, QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
        for (const QFileInfo& fi : entries) {
            const QString name = fi.fileName();
            if (!includeHidden && name.startsWith('.')) continue;
            if (fi.isDir() && isNoiseDirectory(name)) continue;
            if (count >= limit) { truncated = true; return; }
            ++count;
            if (fi.isDir()) {
                lines << QString("%1%2/").arg(indent, name);
                if (depth < maxDepth) walk(fi.absoluteFilePath(), depth + 1, indent + "  ");
            } else {
                lines << QString("%1%2 (%3)").arg(indent, name, formatByteSize(fi.size()));
            }
        }
    };

    walk(abs, 1, "");
    if (truncated) lines << QString("... (reached limit of %1 entries; narrow path or increase limit)").arg(limit);
    res.ok = true;
    res.output = lines.join('\n');
    return res;
}

ToolExecResult CodexToolRunner::runGrepFiles(const QJsonObject& args, const QString& workspaceRoot) const {
    ToolExecResult res;
    const QString pattern = args.value("pattern").toString();
    if (pattern.isEmpty()) {
        res.error = "Missing required parameter 'pattern'.";
        res.output = res.error;
        return res;
    }
    const QString rawPath = args.value("path").toString().trimmed();
    const QString abs = resolveWorkspacePath(rawPath, workspaceRoot);
    const QString includeGlob = args.value("include").toString().trimmed();
    const bool caseSensitive = args.value("case_sensitive").toBool(false);
    const int limit = qBound(1, args.value("limit").toInt(80), 250);

    QRegularExpression::PatternOptions opts = caseSensitive
                                                  ? QRegularExpression::NoPatternOption
                                                  : QRegularExpression::CaseInsensitiveOption;
    QRegularExpression regex(pattern, opts);
    if (!regex.isValid()) {
        // Fallback to literal escaped search if caller passed raw regex-special characters
        regex = QRegularExpression(QRegularExpression::escape(pattern), opts);
    }

    QList<QRegularExpression> includeMatchers;
    if (!includeGlob.isEmpty()) {
        for (const QString& g : includeGlob.split(QRegularExpression("[,;\\s]+"), Qt::SkipEmptyParts)) {
            includeMatchers.append(QRegularExpression::fromWildcard(g, Qt::CaseInsensitive));
        }
    }

    auto matchesGlob = [&](const QString& fileName) {
        if (includeMatchers.isEmpty()) return true;
        for (const auto& m : includeMatchers) {
            if (m.match(fileName).hasMatch()) return true;
        }
        return false;
    };

    QFileInfo targetFi(abs);
    if (!targetFi.exists()) {
        res.error = QString("Search path not found: %1").arg(rawPath.isEmpty() ? abs : rawPath);
        res.output = res.error;
        return res;
    }

    const QDir rootDir(workspaceRoot.trimmed().isEmpty() ? (targetFi.isDir() ? abs : targetFi.absolutePath()) : workspaceRoot);
    QStringList matches;
    int filesScanned = 0;
    bool hitLimit = false;

    auto scanFile = [&](const QFileInfo& fi) {
        if (hitLimit || fi.size() > 3 * 1024 * 1024) return;
        if (!matchesGlob(fi.fileName())) return;
        QFile f(fi.absoluteFilePath());
        if (!f.open(QIODevice::ReadOnly)) return;
        const QByteArray bytes = f.readAll();
        if (looksBinary(bytes)) return;
        ++filesScanned;

        QString text = QString::fromUtf8(bytes);
        text.replace("\r\n", "\n");
        const QStringList lines = text.split('\n');
        QString disp = rootDir.relativeFilePath(fi.absoluteFilePath());
        if (disp.startsWith("..")) disp = fi.absoluteFilePath();

        for (int i = 0; i < lines.size(); ++i) {
            if (regex.match(lines[i]).hasMatch()) {
                QString snippet = lines[i].trimmed();
                if (snippet.size() > 220) snippet = snippet.left(220) + "…";
                matches << QString("%1:%2: %3").arg(disp).arg(i + 1).arg(snippet);
                if (matches.size() >= limit) { hitLimit = true; return; }
            }
        }
    };

    if (targetFi.isFile()) {
        scanFile(targetFi);
    } else {
        std::function<void(const QString&)> walk = [&](const QString& dirPath) {
            if (hitLimit || filesScanned >= 4000) return;
            QDir d(dirPath);
            const QFileInfoList entries = d.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot,
                                                          QDir::DirsFirst | QDir::Name | QDir::IgnoreCase);
            for (const QFileInfo& fi : entries) {
                if (hitLimit) return;
                if (fi.isDir()) {
                    if (fi.fileName().startsWith('.') || isNoiseDirectory(fi.fileName())) continue;
                    walk(fi.absoluteFilePath());
                } else {
                    scanFile(fi);
                }
            }
        };
        walk(abs);
    }

    res.ok = true;
    if (matches.isEmpty()) {
        res.output = QString("No matches for '%1' (scanned %2 files).").arg(pattern).arg(filesScanned);
    } else {
        QString header = QString("Found %1 match(es)%2:").arg(matches.size()).arg(hitLimit ? " (truncated at limit)" : "");
        res.output = truncateMiddle(header + "\n" + matches.join('\n'), 18000);
    }
    return res;
}

ToolExecResult CodexToolRunner::runApplyPatch(const QJsonObject& args, const QString& workspaceRoot) const {
    ToolExecResult res;
    const QString patch = args.value("patch").toString();
    const PatchApplyResult pr = CodexPatch::applyPatch(patch, workspaceRoot);
    res.ok = pr.ok;
    res.output = pr.ok ? pr.summary : pr.error;
    res.error = pr.error;
    return res;
}

ToolExecResult CodexToolRunner::runWriteFile(const QJsonObject& args, const QString& workspaceRoot) const {
    ToolExecResult res;
    const QString rawPath = args.value("path").toString().trimmed();
    if (rawPath.isEmpty()) {
        res.error = "Missing required parameter 'path'.";
        res.output = res.error;
        return res;
    }
    const QString abs = resolveWorkspacePath(rawPath, workspaceRoot);
    const QString content = args.value("content").toString();
    const bool createDirs = args.value("create_dirs").toBool(true);

    QFileInfo fi(abs);
    if (createDirs && !QDir().mkpath(fi.absolutePath())) {
        res.error = QString("Failed to create parent directory: %1").arg(fi.absolutePath());
        res.output = res.error;
        return res;
    }
    const bool existed = fi.exists();
    QFile f(abs);
    if (!f.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
        res.error = QString("Failed to write '%1': %2").arg(rawPath, f.errorString());
        res.output = res.error;
        return res;
    }
    const QByteArray data = content.toUtf8();
    if (f.write(data) != data.size()) {
        res.error = QString("Incomplete write to '%1'.").arg(rawPath);
        res.output = res.error;
        return res;
    }
    f.close();
    const int lineCount = content.isEmpty() ? 0 : (content.count('\n') + 1);
    res.ok = true;
    res.output = QString("%1 '%2' (%3 lines, %4).")
                     .arg(existed ? "Updated" : "Created", rawPath)
                     .arg(lineCount)
                     .arg(formatByteSize(data.size()));
    return res;
}

ToolExecResult CodexToolRunner::runUpdatePlan(const QJsonObject& args) const {
    ToolExecResult res;
    const QJsonArray arr = args.value("plan").toArray();
    int inProgressCount = 0;
    for (const auto& v : arr) {
        const QJsonObject o = v.toObject();
        const QString step = o.value("step").toString().trimmed();
        if (step.isEmpty()) continue;
        QString status = o.value("status").toString("pending").trimmed().toLower();
        if (status != "pending" && status != "in_progress" && status != "completed") status = "pending";
        if (status == "in_progress") {
            ++inProgressCount;
            if (inProgressCount > 1) status = "pending";
        }
        res.planItems.push_back(PlanStepItem{step, status});
    }
    res.hasPlanUpdate = true;
    res.planExplanation = args.value("explanation").toString().trimmed();
    res.ok = true;
    res.output = "Plan updated";
    return res;
}

ToolExecResult CodexToolRunner::runViewImage(const QJsonObject& args, const QString& workspaceRoot) const {
    ToolExecResult res;
    const QString rawPath = args.value("path").toString().trimmed();
    if (rawPath.isEmpty()) {
        res.error = "Missing required parameter 'path'.";
        res.output = res.error;
        return res;
    }
    const QString abs = resolveWorkspacePath(rawPath, workspaceRoot);
    QFileInfo fi(abs);
    if (!fi.exists() || !fi.isFile()) {
        res.error = QString("Image file not found: %1").arg(rawPath);
        res.output = res.error;
        return res;
    }
    QImage img(abs);
    if (img.isNull()) {
        res.error = QString("Failed to decode image: %1").arg(rawPath);
        res.output = res.error;
        return res;
    }
    const int origW = img.width();
    const int origH = img.height();
    constexpr int kMaxDim = 1536;
    if (origW > kMaxDim || origH > kMaxDim) {
        img = img.scaled(kMaxDim, kMaxDim, Qt::KeepAspectRatio, Qt::SmoothTransformation);
    }
    QByteArray pngBytes;
    QBuffer buf(&pngBytes);
    buf.open(QIODevice::WriteOnly);
    img.save(&buf, "PNG");

    const QString dataUrl = QString("data:image/png;base64,%1").arg(QString::fromLatin1(pngBytes.toBase64()));
    res.imageDataUrls.append(dataUrl);
    res.savedImagePath = abs;
    res.ok = true;
    res.output = QString("Loaded image '%1' (%2x%3 -> %4x%5, %6). Attached for visual inspection.")
                     .arg(rawPath).arg(origW).arg(origH).arg(img.width()).arg(img.height())
                     .arg(formatByteSize(pngBytes.size()));
    return res;
}

void CodexToolRunner::runShellCommand(const QJsonObject& args,
                                      const QString& workspaceRoot,
                                      const QString& executionEnv,
                                      std::function<void(ToolExecResult)> callback) {
    const QString cmd = args.value("command").toString().trimmed();
    if (cmd.isEmpty()) {
        ToolExecResult r;
        r.error = "Missing required parameter 'command'.";
        r.output = r.error;
        if (callback) callback(std::move(r));
        return;
    }

    const bool isSandbox = (executionEnv.trimmed().toLower() != "local" && executionEnv.trimmed().toLower() != "live");
    const QString workdir = resolveWorkspacePath(args.value("workdir").toString(), workspaceRoot);
    const int timeoutMs = qBound(2000, args.value("timeout_ms").toInt(30000), 120000);

    cleanupActiveProcess();
    const quint64 token = ++execToken_;
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    auto finishedFlag = std::make_shared<bool>(false);

    auto* proc = new QProcess(this);
    auto procGuard = std::make_shared<ProcessTreeGuard>();
    activeProc_ = proc;
    activeProcJob_ = procGuard;
    proc->setProcessChannelMode(QProcess::MergedChannels);
    QProcessEnvironment penv = QProcessEnvironment::systemEnvironment();
    penv.insert("AGENTFLOW_ENV", isSandbox ? "sandbox" : "local");
    if (isSandbox) penv.insert("AGENTFLOW_SANDBOX", "1");
    else penv.remove("AGENTFLOW_SANDBOX");
    proc->setProcessEnvironment(penv);
    if (QFileInfo::exists(workdir) && QFileInfo(workdir).isDir()) {
        proc->setWorkingDirectory(workdir);
    }

    auto* timer = new QTimer(this);
    timer->setSingleShot(true);
    activeTimer_ = timer;

    connect(proc, &QProcess::started, this, [proc, procGuard]() {
        procGuard->attachToProcess(proc);
    });

    auto finish = [this, token, proc, procGuard, timer, elapsed, finishedFlag, cb = std::move(callback)](bool timedOut, int exitCode, const QString& extraErr) mutable {
        if (*finishedFlag) return;
        *finishedFlag = true;
        if (timer) { timer->stop(); timer->deleteLater(); }
        if (timedOut) {
            procGuard->terminateTree(proc);
        } else {
            procGuard->releaseNormal();
        }
        QString outStr;
        if (proc) {
            outStr = QString::fromUtf8(proc->readAllStandardOutput());
            proc->deleteLater();
        }
        if (token != execToken_) return;
        activeProc_ = nullptr;
        activeTimer_ = nullptr;
        activeProcJob_.reset();

        ToolExecResult r;
        r.durationMs = static_cast<int>(elapsed->elapsed());
        const double wallSec = r.durationMs / 1000.0;
        if (timedOut) {
            r.ok = false;
            r.error = QString("Command timed out after %1s (entire child process tree terminated).").arg(QString::number(wallSec, 'f', 1));
            r.output = r.error + (outStr.trimmed().isEmpty() ? QString() : ("\nPartial output:\n" + truncateMiddle(outStr, 8000)));
        } else if (!extraErr.isEmpty()) {
            r.ok = false;
            r.error = extraErr;
            r.output = extraErr;
        } else {
            r.ok = (exitCode == 0);
            const QString body = outStr.trimmed().isEmpty() ? QString("(no output)") : truncateMiddle(outStr.trimmed(), 16000);
            r.output = QString("exit_code: %1\nwall_time_seconds: %2\noutput:\n%3")
                           .arg(exitCode)
                           .arg(QString::number(wallSec, 'f', 2))
                           .arg(body);
            if (r.ok && hasPowerShellSoftError(outStr)) {
                r.output += "\n[Harness Notice]: PowerShell returned exit_code 0 (often because statements were chained with ';'), "
                            "but explicit errors appeared in the output above. Inspect the error before retrying.";
            }
            if (!r.ok) r.error = QString("Command exited with code %1").arg(exitCode);
        }
        if (cb) cb(std::move(r));
    };

    connect(timer, &QTimer::timeout, this, [finish]() mutable {
        finish(true, -1, {});
    });
    connect(proc, QOverload<int, QProcess::ExitStatus>::of(&QProcess::finished), this,
            [finish](int code, QProcess::ExitStatus) mutable {
                finish(false, code, {});
            });
    connect(proc, &QProcess::errorOccurred, this, [proc, finish](QProcess::ProcessError e) mutable {
        if (e == QProcess::FailedToStart) {
            finish(false, -1, proc ? ("Failed to launch shell: " + proc->errorString()) : "Failed to launch shell.");
        }
    });

#ifdef Q_OS_WIN
    const QString utf8Prefix = "[Console]::OutputEncoding = [System.Text.Encoding]::UTF8; $OutputEncoding = [System.Text.Encoding]::UTF8; ";
    proc->start("powershell.exe", {"-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command", utf8Prefix + cmd});
#else
    proc->start("/bin/sh", {"-c", cmd});
#endif
    timer->start(timeoutMs);
}

void CodexToolRunner::runWebSearch(const QJsonObject& args, std::function<void(ToolExecResult)> callback) {
    const QString rawQuery = args.value("query").toString().trimmed();
    if (rawQuery.isEmpty()) {
        ToolExecResult r;
        r.error = "Missing required parameter 'query'.";
        r.output = r.error;
        if (callback) callback(std::move(r));
        return;
    }

    const int maxResults = qBound(1, args.value("max_results").toInt(6), 12);
    const QString domain = args.value("domain").toString().trimmed();
    QString effectiveQuery = rawQuery;
    if (!domain.isEmpty() && !effectiveQuery.contains("site:", Qt::CaseInsensitive)) {
        effectiveQuery += QString(" site:%1").arg(domain);
    }

    const QString reqEngine = args.value("engine").toString("auto").trimmed().toLower();
    auto readSecretOrEnv = [this](const QString& settingKey, const char* envName) {
        if (storage_) {
            const QString s = storage_->getSecretSetting(settingKey, "").trimmed();
            if (!s.isEmpty()) return s;
        }
        return qEnvironmentVariable(envName).trimmed();
    };
    const QString tavilyKey = readSecretOrEnv("web_search_tavily_key", "TAVILY_API_KEY");
    const QString serperKey = readSecretOrEnv("web_search_serper_key", "SERPER_API_KEY");
    const QString braveKey  = readSecretOrEnv("web_search_brave_key", "BRAVE_API_KEY");
    QString searxUrl = storage_ ? storage_->getSetting("web_search_searxng_url", "").trimmed() : QString();
    if (searxUrl.isEmpty()) searxUrl = qEnvironmentVariable("SEARXNG_URL").trimmed();

    QStringList plan;
    if (reqEngine != "auto" && !reqEngine.isEmpty()) {
        plan << reqEngine;
    } else {
        if (!tavilyKey.isEmpty()) plan << "tavily";
        if (!serperKey.isEmpty()) plan << "serper";
        if (!braveKey.isEmpty())  plan << "brave";
        if (!searxUrl.isEmpty())  plan << "searxng";
        plan << "duckduckgo" << "duckduckgo_lite" << "wikipedia";
    }

    cleanupActiveProcess();
    const quint64 token = ++execToken_;
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    auto cbPtr = std::make_shared<std::function<void(ToolExecResult)>>(std::move(callback));
    auto errors = std::make_shared<QStringList>();
    auto runNext = std::make_shared<std::function<void(int)>>();

    *runNext = [this, token, plan, rawQuery, effectiveQuery, maxResults, tavilyKey, serperKey, braveKey, searxUrl, elapsed, cbPtr, errors, runNext](int idx) {
        if (token != execToken_) return;
        if (idx >= plan.size()) {
            ToolExecResult r;
            r.ok = false;
            r.durationMs = static_cast<int>(elapsed->elapsed());
            const QString joinedErrs = errors->join(" | ");
            r.error = QString("All web_search backends failed for \"%1\": %2").arg(rawQuery, joinedErrs);
            r.output = r.error +
                       "\n\n[Web Search Guidance]: Public keyless search backends hit anti-bot/CAPTCHA or network limits. "
                       "Do NOT blindly retry the same query. The user can open 「工具库 → 联网与代理设置…」 to configure a local proxy "
                       "(or keep \"system\" to follow Windows system proxy) or add a Tavily / Serper / Brave API key. "
                       "If unverified external platform constraints could affect a risky operation, call `ask_user` to confirm with the user instead of guessing.";
            if (*cbPtr) (*cbPtr)(std::move(r));
            return;
        }

        const QString eng = plan.at(idx);
        QNetworkAccessManager* nam = ensureWebNam();
        QNetworkReply* reply = nullptr;

        auto configureBrowserHeaders = [](QNetworkRequest& req) {
            req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
            req.setRawHeader("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
            req.setRawHeader("Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8");
            req.setRawHeader("Accept", "text/html,application/xhtml+xml,application/json;q=0.9,*/*;q=0.8");
        };

        if (eng == "tavily") {
            if (tavilyKey.isEmpty()) {
                errors->append("tavily: TAVILY_API_KEY not set");
                (*runNext)(idx + 1);
                return;
            }
            QNetworkRequest req{QUrl("https://api.tavily.com/search")};
            req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            QJsonObject body{
                {"api_key", tavilyKey},
                {"query", effectiveQuery},
                {"max_results", maxResults},
                {"include_answer", true},
                {"search_depth", "basic"}
            };
            reply = nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        } else if (eng == "serper") {
            if (serperKey.isEmpty()) {
                errors->append("serper: SERPER_API_KEY not set");
                (*runNext)(idx + 1);
                return;
            }
            QNetworkRequest req{QUrl("https://google.serper.dev/search")};
            req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json");
            req.setRawHeader("X-API-KEY", serperKey.toUtf8());
            QJsonObject body{{"q", effectiveQuery}, {"num", maxResults}};
            if (containsCjk(rawQuery)) body.insert("hl", "zh-cn");
            reply = nam->post(req, QJsonDocument(body).toJson(QJsonDocument::Compact));
        } else if (eng == "brave") {
            if (braveKey.isEmpty()) {
                errors->append("brave: BRAVE_API_KEY not set");
                (*runNext)(idx + 1);
                return;
            }
            QUrl u("https://api.search.brave.com/res/v1/web/search");
            QUrlQuery q;
            q.addQueryItem("q", effectiveQuery);
            q.addQueryItem("count", QString::number(maxResults));
            u.setQuery(q);
            QNetworkRequest req(u);
            req.setRawHeader("Accept", "application/json");
            req.setRawHeader("X-Subscription-Token", braveKey.toUtf8());
            reply = nam->get(req);
        } else if (eng == "searxng") {
            if (searxUrl.isEmpty()) {
                errors->append("searxng: SEARXNG_URL not set");
                (*runNext)(idx + 1);
                return;
            }
            QString base = searxUrl;
            while (base.endsWith('/')) base.chop(1);
            QUrl u(base + "/search");
            QUrlQuery q;
            q.addQueryItem("format", "json");
            q.addQueryItem("q", effectiveQuery);
            u.setQuery(q);
            QNetworkRequest req(u);
            req.setRawHeader("Accept", "application/json");
            reply = nam->get(req);
        } else if (eng == "duckduckgo") {
            QUrl u("https://html.duckduckgo.com/html/");
            QUrlQuery q;
            q.addQueryItem("q", effectiveQuery);
            u.setQuery(q);
            QNetworkRequest req(u);
            configureBrowserHeaders(req);
            reply = nam->get(req);
        } else if (eng == "duckduckgo_lite") {
            QUrl u("https://lite.duckduckgo.com/lite/");
            QUrlQuery q;
            q.addQueryItem("q", effectiveQuery);
            u.setQuery(q);
            QNetworkRequest req(u);
            configureBrowserHeaders(req);
            reply = nam->get(req);
        } else if (eng == "wikipedia") {
            const QString lang = containsCjk(rawQuery) ? "zh" : "en";
            QUrl u(QString("https://%1.wikipedia.org/w/api.php").arg(lang));
            QUrlQuery q;
            q.addQueryItem("action", "query");
            q.addQueryItem("list", "search");
            q.addQueryItem("srsearch", rawQuery);
            q.addQueryItem("srlimit", QString::number(maxResults));
            q.addQueryItem("format", "json");
            q.addQueryItem("utf8", "1");
            u.setQuery(q);
            QNetworkRequest req(u);
            req.setRawHeader("User-Agent", "AgentFlowHarness/2.2 (Desktop AI Agent)");
            req.setRawHeader("Accept", "application/json");
            reply = nam->get(req);
        } else {
            errors->append(QString("unknown engine '%1'").arg(eng));
            (*runNext)(idx + 1);
            return;
        }

        activeWebReply_ = reply;
        auto* timer = new QTimer(reply);
        timer->setSingleShot(true);
        QPointer<QNetworkReply> safeReply(reply);
        connect(timer, &QTimer::timeout, reply, [safeReply]() {
            if (safeReply && safeReply->isRunning()) safeReply->abort();
        });
        timer->start(14000);

        connect(reply, &QNetworkReply::finished, this, [this, token, idx, eng, rawQuery, maxResults, elapsed, cbPtr, errors, runNext, reply, timer]() {
            timer->stop();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray raw = reply->readAll();
            const QString netErr = (reply->error() == QNetworkReply::NoError) ? QString() : reply->errorString();
            if (activeWebReply_ == reply) activeWebReply_.clear();
            reply->deleteLater();
            if (token != execToken_) return;

            if (!netErr.isEmpty() || status < 200 || status >= 300) {
                errors->append(QString("%1: HTTP %2 %3").arg(eng).arg(status).arg(netErr));
                (*runNext)(idx + 1);
                return;
            }

            std::vector<WebSearchHit> hits;
            QString answer;
            const QString bodyStr = QString::fromUtf8(raw);

            if (eng == "tavily") {
                const QJsonObject obj = QJsonDocument::fromJson(raw).object();
                answer = obj.value("answer").toString();
                for (const auto& v : obj.value("results").toArray()) {
                    const QJsonObject o = v.toObject();
                    const QString t = o.value("title").toString().trimmed();
                    const QString u = o.value("url").toString().trimmed();
                    const QString c = o.value("content").toString().trimmed();
                    if (!t.isEmpty() && !u.isEmpty()) hits.push_back({t, u, c.left(320)});
                    if (static_cast<int>(hits.size()) >= maxResults) break;
                }
            } else if (eng == "serper") {
                const QJsonObject obj = QJsonDocument::fromJson(raw).object();
                const QJsonObject ab = obj.value("answerBox").toObject();
                if (!ab.isEmpty()) answer = ab.value("answer").toString(ab.value("snippet").toString());
                for (const auto& v : obj.value("organic").toArray()) {
                    const QJsonObject o = v.toObject();
                    const QString t = o.value("title").toString().trimmed();
                    const QString u = o.value("link").toString().trimmed();
                    const QString s = o.value("snippet").toString().trimmed();
                    if (!t.isEmpty() && !u.isEmpty()) hits.push_back({t, u, s.left(320)});
                    if (static_cast<int>(hits.size()) >= maxResults) break;
                }
            } else if (eng == "brave") {
                const QJsonObject obj = QJsonDocument::fromJson(raw).object();
                for (const auto& v : obj.value("web").toObject().value("results").toArray()) {
                    const QJsonObject o = v.toObject();
                    const QString t = o.value("title").toString().trimmed();
                    const QString u = o.value("url").toString().trimmed();
                    const QString d = stripInlineTags(o.value("description").toString());
                    if (!t.isEmpty() && !u.isEmpty()) hits.push_back({t, u, d.left(320)});
                    if (static_cast<int>(hits.size()) >= maxResults) break;
                }
            } else if (eng == "searxng") {
                const QJsonObject obj = QJsonDocument::fromJson(raw).object();
                for (const auto& v : obj.value("results").toArray()) {
                    const QJsonObject o = v.toObject();
                    const QString t = o.value("title").toString().trimmed();
                    const QString u = o.value("url").toString().trimmed();
                    const QString c = stripInlineTags(o.value("content").toString());
                    if (!t.isEmpty() && !u.isEmpty()) hits.push_back({t, u, c.left(320)});
                    if (static_cast<int>(hits.size()) >= maxResults) break;
                }
            } else if (eng == "duckduckgo") {
                if (looksLikeAntiBotPage(bodyStr)) {
                    errors->append("duckduckgo: anti-bot/CAPTCHA gate encountered (not bypassed)");
                    (*runNext)(idx + 1);
                    return;
                }
                hits = parseDuckDuckGoHtml(bodyStr, maxResults);
            } else if (eng == "duckduckgo_lite") {
                if (looksLikeAntiBotPage(bodyStr)) {
                    errors->append("duckduckgo_lite: anti-bot/CAPTCHA gate encountered (not bypassed)");
                    (*runNext)(idx + 1);
                    return;
                }
                hits = parseDuckDuckGoLite(bodyStr, maxResults);
            } else if (eng == "wikipedia") {
                const QString lang = containsCjk(rawQuery) ? "zh" : "en";
                const QJsonObject obj = QJsonDocument::fromJson(raw).object();
                for (const auto& v : obj.value("query").toObject().value("search").toArray()) {
                    const QJsonObject o = v.toObject();
                    const QString t = o.value("title").toString().trimmed();
                    const QString s = stripInlineTags(o.value("snippet").toString());
                    if (!t.isEmpty()) {
                        const QString u = QString("https://%1.wikipedia.org/wiki/%2")
                                              .arg(lang, QString::fromUtf8(QUrl::toPercentEncoding(QString(t).replace(' ', '_'))));
                        hits.push_back({t, u, s});
                    }
                    if (static_cast<int>(hits.size()) >= maxResults) break;
                }
            }

            if (hits.empty()) {
                errors->append(QString("%1: 0 results parsed").arg(eng));
                (*runNext)(idx + 1);
                return;
            }

            ToolExecResult r;
            r.ok = true;
            r.durationMs = static_cast<int>(elapsed->elapsed());
            r.output = truncateMiddle(formatSearchResults(rawQuery, eng, hits, r.durationMs, answer), 16000);
            if (*cbPtr) (*cbPtr)(std::move(r));
        });
    };

    (*runNext)(0);
}

void CodexToolRunner::runWebFetch(const QJsonObject& args, std::function<void(ToolExecResult)> callback) {
    const QString urlStr = args.value("url").toString().trimmed();
    const QUrl u(urlStr);
    if (!u.isValid() || (u.scheme() != "http" && u.scheme() != "https")) {
        ToolExecResult r;
        r.error = "Invalid URL: must start with http:// or https://.";
        r.output = r.error;
        if (callback) callback(std::move(r));
        return;
    }

    const int maxChars = qBound(1000, args.value("max_chars").toInt(12000), 30000);
    cleanupActiveProcess();
    const quint64 token = ++execToken_;
    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();

    QNetworkRequest req(u);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    req.setRawHeader("User-Agent", "Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36 (KHTML, like Gecko) Chrome/131.0.0.0 Safari/537.36");
    req.setRawHeader("Accept-Language", "zh-CN,zh;q=0.9,en;q=0.8");

    QNetworkReply* reply = ensureWebNam()->get(req);
    activeWebReply_ = reply;
    auto* timer = new QTimer(reply);
    timer->setSingleShot(true);
    QPointer<QNetworkReply> safeReply(reply);
    connect(timer, &QTimer::timeout, reply, [safeReply]() {
        if (safeReply && safeReply->isRunning()) safeReply->abort();
    });
    timer->start(25000);

    connect(reply, &QNetworkReply::finished, this, [this, token, maxChars, urlStr, elapsed, reply, timer, cb = std::move(callback)]() mutable {
        timer->stop();
        const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray raw = reply->readAll();
        const QString errStr = (reply->error() == QNetworkReply::NoError) ? QString() : reply->errorString();
        if (activeWebReply_ == reply) activeWebReply_.clear();
        reply->deleteLater();
        if (token != execToken_) return;

        ToolExecResult r;
        r.durationMs = static_cast<int>(elapsed->elapsed());
        if (!errStr.isEmpty() || (status > 0 && status >= 400)) {
            r.ok = false;
            r.error = QString("HTTP GET failed (%1): %2").arg(status).arg(errStr);
            r.output = r.error;
        } else {
            QString body = QString::fromUtf8(raw);
            if (body.contains("<html", Qt::CaseInsensitive) || body.contains("<!doctype", Qt::CaseInsensitive) ||
                body.contains("<body", Qt::CaseInsensitive)) {
                body = stripHtmlToText(body);
            }
            r.ok = true;
            r.output = QString("HTTP %1 (%2):\n%3").arg(status).arg(urlStr, truncateMiddle(body, maxChars));
        }
        if (cb) cb(std::move(r));
    });
}

namespace {

QString jsonValueToString(const QJsonValue& v) {
    if (v.isString()) return v.toString();
    if (v.isBool()) return v.toBool() ? QString("true") : QString("false");
    if (v.isDouble()) {
        const double d = v.toDouble();
        if (d == static_cast<double>(static_cast<qint64>(d))) {
            return QString::number(static_cast<qint64>(d));
        }
        return QString::number(d);
    }
    if (v.isArray()) return QString::fromUtf8(QJsonDocument(v.toArray()).toJson(QJsonDocument::Compact));
    if (v.isObject()) return QString::fromUtf8(QJsonDocument(v.toObject()).toJson(QJsonDocument::Compact));
    return {};
}

// Safe template expansion for {{param}} placeholders
QString expandCustomTemplate(const QString& tpl, const QJsonObject& args, bool psEscape, bool urlEncode) {
    static const QRegularExpression re(R"(\{\{\s*([A-Za-z0-9_.-]+)\s*\}\})");
    QString out;
    int last = 0;
    QRegularExpressionMatchIterator it = re.globalMatch(tpl);
    while (it.hasNext()) {
        const auto m = it.next();
        out += tpl.mid(last, m.capturedStart() - last);
        const QString key = m.captured(1);
        QString val = args.contains(key) ? jsonValueToString(args.value(key)) : QString();
        if (urlEncode) {
            val = QString::fromUtf8(QUrl::toPercentEncoding(val));
        } else if (psEscape) {
            // Strip control newlines & escape single quotes for PowerShell safety
            val.replace('\r', ' ');
            val.replace('\n', ' ');
            val.replace('\'', "''");
        }
        out += val;
        last = m.capturedEnd();
    }
    out += tpl.mid(last);
    return out;
}

} // namespace

ToolSafetyAssessment CodexToolRunner::assessCustomToolSafety(const CustomToolRecord& rec,
                                                             const ToolCallRequest& call,
                                                             const QString& approvalPolicy,
                                                             const QString& executionEnv) {
    ToolSafetyAssessment out;
    const QString policy = approvalPolicy.trimmed().toLower();
    const QString env = executionEnv.trimmed().toLower();
    const bool isSandbox = (env != "local" && env != "live");

    if (rec.approvalOverride == "deny") {
        out.level = ToolSafetyLevel::HighRisk;
        out.decision = ApprovalDecision::Deny;
        out.reason = QString("自定义工具「%1」在工具库中被设为「禁止调用」。").arg(rec.name);
        return out;
    }

    if (rec.safetyLevel == "high_risk") out.level = ToolSafetyLevel::HighRisk;
    else if (rec.safetyLevel == "workspace_write") out.level = ToolSafetyLevel::WorkspaceWrite;
    else out.level = ToolSafetyLevel::ReadOnly;

    if (rec.kind == "shell") {
        const QString rendered = expandCustomTemplate(rec.commandTemplate, call.args, true, false);
        out.preview = QString("自定义 CLI 工具：%1\n命令：%2").arg(rec.name, rendered);
        if (isHighRiskShellCommand(rendered)) {
            out.level = ToolSafetyLevel::HighRisk;
            if (isSandbox) {
                out.decision = ApprovalDecision::Deny;
                out.reason = "沙盒环境下禁止自定义 CLI 工具执行高风险/破坏性系统命令。";
                return out;
            }
            out.reason = "检测到自定义工具命令包含高风险系统操作";
        } else {
            out.reason = QString("执行自定义 CLI 工具「%1」").arg(rec.titleZh.isEmpty() ? rec.name : rec.titleZh);
        }
    } else {
        const QString url = expandCustomTemplate(rec.httpUrlTemplate, call.args, false, true);
        out.preview = QString("自定义 HTTP 工具：%1\n%2 %3").arg(rec.name, rec.httpMethod, url);
        out.reason = QString("调用自定义 HTTP 工具「%1」").arg(rec.titleZh.isEmpty() ? rec.name : rec.titleZh);
    }

    if (policy == "readonly" && out.level != ToolSafetyLevel::ReadOnly) {
        out.decision = ApprovalDecision::Deny;
        out.reason = "当前为「只读探索」权限，已拦截具有写入/高危等级的自定义工具。";
        return out;
    }

    if (rec.approvalOverride == "ask") {
        out.decision = ApprovalDecision::RequireApproval;
        return out;
    }
    if (rec.approvalOverride == "auto") {
        out.decision = ApprovalDecision::Allow;
        return out;
    }

    if (policy == "ask") {
        out.decision = (out.level == ToolSafetyLevel::ReadOnly) ? ApprovalDecision::Allow : ApprovalDecision::RequireApproval;
    } else {
        out.decision = (out.level == ToolSafetyLevel::HighRisk) ? ApprovalDecision::RequireApproval : ApprovalDecision::Allow;
    }
    return out;
}

void CodexToolRunner::executeCustomTool(const CustomToolRecord& rec,
                                        const QJsonObject& args,
                                        const QString& workspaceRoot,
                                        std::function<void(ToolExecResult)> callback,
                                        const QString& executionEnv) {
    if (rec.kind == "http") {
        const QString urlStr = expandCustomTemplate(rec.httpUrlTemplate, args, false, true).trimmed();
        const QUrl u(urlStr);
        if (!u.isValid() || (u.scheme() != "http" && u.scheme() != "https")) {
            ToolExecResult r;
            r.error = QString("Invalid custom HTTP tool URL: %1").arg(urlStr);
            r.output = r.error;
            if (callback) callback(std::move(r));
            return;
        }

        cleanupActiveProcess();
        const quint64 token = ++execToken_;
        auto elapsed = std::make_shared<QElapsedTimer>();
        elapsed->start();

        QNetworkRequest req(u);
        req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
        req.setRawHeader("User-Agent", "AgentFlowHarness-ToolLibrary/1.0");
        const QJsonObject hdrs = QJsonDocument::fromJson(rec.httpHeadersJson.toUtf8()).object();
        bool hasContentType = false;
        for (auto it = hdrs.begin(); it != hdrs.end(); ++it) {
            const QByteArray k = it.key().toUtf8();
            if (k.compare("Content-Type", Qt::CaseInsensitive) == 0) hasContentType = true;
            req.setRawHeader(k, expandCustomTemplate(it.value().toString(), args, false, false).toUtf8());
        }

        const QString method = rec.httpMethod.trimmed().toUpper();
        const QByteArray bodyBytes = expandCustomTemplate(rec.httpBodyTemplate, args, false, false).toUtf8();
        if (!bodyBytes.isEmpty() && !hasContentType) {
            req.setHeader(QNetworkRequest::ContentTypeHeader, "application/json; charset=utf-8");
        }

        QNetworkReply* reply = nullptr;
        if (method == "POST") reply = ensureWebNam()->post(req, bodyBytes);
        else if (method == "PUT") reply = ensureWebNam()->put(req, bodyBytes);
        else if (method == "DELETE") reply = ensureWebNam()->deleteResource(req);
        else reply = ensureWebNam()->get(req);

        activeWebReply_ = reply;
        auto* timer = new QTimer(reply);
        timer->setSingleShot(true);
        QPointer<QNetworkReply> safeReply(reply);
        connect(timer, &QTimer::timeout, reply, [safeReply]() {
            if (safeReply && safeReply->isRunning()) safeReply->abort();
        });
        timer->start(qBound(1000, rec.timeoutMs, 120000));

        connect(reply, &QNetworkReply::finished, this, [this, token, method, urlStr, elapsed, reply, timer, cb = std::move(callback)]() mutable {
            timer->stop();
            const int status = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
            const QByteArray raw = reply->readAll();
            const QString errStr = (reply->error() == QNetworkReply::NoError) ? QString() : reply->errorString();
            if (activeWebReply_ == reply) activeWebReply_.clear();
            reply->deleteLater();
            if (token != execToken_) return;

            ToolExecResult r;
            r.durationMs = static_cast<int>(elapsed->elapsed());
            QString body = QString::fromUtf8(raw);
            if (body.contains("<html", Qt::CaseInsensitive) || body.contains("<!doctype", Qt::CaseInsensitive)) {
                body = stripHtmlToText(body);
            }
            if (!errStr.isEmpty() || (status > 0 && status >= 400)) {
                r.ok = false;
                r.error = QString("HTTP %1 %2 failed (%3): %4").arg(method, urlStr).arg(status).arg(errStr);
                r.output = r.error + (body.trimmed().isEmpty() ? QString() : ("\n" + truncateMiddle(body, 6000)));
            } else {
                r.ok = true;
                r.output = QString("HTTP %1 (%2 %3):\n%4").arg(status).arg(method, urlStr, truncateMiddle(body, 16000));
            }
            if (cb) cb(std::move(r));
        });
        return;
    }

    // Custom CLI / PowerShell Tool
    const QString renderedCmd = expandCustomTemplate(rec.commandTemplate, args, true, false).trimmed();
    if (renderedCmd.isEmpty()) {
        ToolExecResult r;
        r.error = "Custom CLI tool has an empty command template.";
        r.output = r.error;
        if (callback) callback(std::move(r));
        return;
    }

    const QString wd = resolveWorkspacePath(".", workspaceRoot);
    const int timeoutMs = qBound(1000, rec.timeoutMs, 120000);
    cleanupActiveProcess();
    const quint64 token = ++execToken_;

    auto* proc = new QProcess(this);
    auto procGuard = std::make_shared<ProcessTreeGuard>();
    activeProc_ = proc;
    activeProcJob_ = procGuard;
    proc->setWorkingDirectory(QDir(wd).exists() ? wd : QDir::currentPath());
    proc->setProcessChannelMode(QProcess::SeparateChannels);

    QProcessEnvironment env = QProcessEnvironment::systemEnvironment();
    env.insert("AF_TOOL_NAME", rec.name);
    env.insert("AF_TOOL_ARGS_JSON", QString::fromUtf8(QJsonDocument(args).toJson(QJsonDocument::Compact)));
    env.insert("AF_EXECUTION_ENV", executionEnv.trimmed().toLower() == "local" ? "local" : "sandbox");
    for (auto it = args.begin(); it != args.end(); ++it) {
        QString envKey = "AF_ARG_" + it.key().toUpper();
        envKey.replace(QRegularExpression("[^A-Z0-9_]"), "_");
        env.insert(envKey, jsonValueToString(it.value()));
    }
    proc->setProcessEnvironment(env);

    auto elapsed = std::make_shared<QElapsedTimer>();
    elapsed->start();
    auto timedOut = std::make_shared<bool>(false);

    connect(proc, &QProcess::started, this, [proc, procGuard]() {
        procGuard->attachToProcess(proc);
    });

    auto* timer = new QTimer(this);
    activeTimer_ = timer;
    timer->setSingleShot(true);
    connect(timer, &QTimer::timeout, this, [proc, procGuard, timedOut]() {
        *timedOut = true;
        procGuard->terminateTree(proc);
    });

    auto cbPtr = std::make_shared<std::function<void(ToolExecResult)>>(std::move(callback));
    connect(proc, &QProcess::finished, this, [this, token, proc, procGuard, timer, elapsed, timedOut, cbPtr](int exitCode, QProcess::ExitStatus exitStatus) {
        if (*timedOut) procGuard->terminateTree(proc);
        else procGuard->releaseNormal();
        if (activeTimer_ == timer) { timer->stop(); timer->deleteLater(); activeTimer_.clear(); }
        if (activeProc_ == proc) { activeProc_.clear(); activeProcJob_.reset(); }
        const QString stdoutStr = QString::fromUtf8(proc->readAllStandardOutput());
        const QString stderrStr = QString::fromUtf8(proc->readAllStandardError());
        proc->deleteLater();
        if (token != execToken_) return;

        ToolExecResult r;
        r.durationMs = static_cast<int>(elapsed->elapsed());
        if (*timedOut) {
            r.ok = false;
            r.error = "Custom CLI tool timed out.";
        } else {
            r.ok = (exitStatus == QProcess::NormalExit && exitCode == 0);
            if (!r.ok) r.error = QString("Exit code %1").arg(exitCode);
        }
        QString out;
        if (!stdoutStr.trimmed().isEmpty()) out += stdoutStr.trimmed();
        if (!stderrStr.trimmed().isEmpty()) {
            if (!out.isEmpty()) out += "\n--- stderr ---\n";
            out += stderrStr.trimmed();
        }
        if (out.isEmpty()) out = r.ok ? QString("(exit_code=0, no output)") : r.error;
        r.output = truncateMiddle(out, 16000);
        if (*cbPtr) (*cbPtr)(std::move(r));
    });

    connect(proc, &QProcess::errorOccurred, this, [this, token, proc, timer, elapsed, cbPtr](QProcess::ProcessError pe) {
        if (pe == QProcess::FailedToStart) {
            if (activeTimer_ == timer) { timer->stop(); timer->deleteLater(); activeTimer_.clear(); }
            if (activeProc_ == proc) activeProc_.clear();
            const QString err = proc->errorString();
            proc->deleteLater();
            if (token != execToken_) return;
            ToolExecResult r;
            r.ok = false;
            r.durationMs = static_cast<int>(elapsed->elapsed());
            r.error = "Failed to start PowerShell: " + err;
            r.output = r.error;
            if (*cbPtr) (*cbPtr)(std::move(r));
        }
    });

    const QString wrapped =
        "[Console]::OutputEncoding = [System.Text.Encoding]::UTF8; "
        "$OutputEncoding = [System.Text.Encoding]::UTF8; " + renderedCmd;
    timer->start(timeoutMs);
    proc->start("powershell.exe", {"-NoProfile", "-NonInteractive", "-ExecutionPolicy", "Bypass", "-Command", wrapped});
}

} // namespace af
