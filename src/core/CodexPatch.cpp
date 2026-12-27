#include "core/CodexPatch.h"

#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QHash>
#include <QStringConverter>
#include <algorithm>
#include <map>

namespace af {

namespace {

constexpr const char* kBeginPatch = "*** Begin Patch";
constexpr const char* kEndPatch = "*** End Patch";
constexpr const char* kAddFile = "*** Add File: ";
constexpr const char* kDeleteFile = "*** Delete File: ";
constexpr const char* kUpdateFile = "*** Update File: ";
constexpr const char* kMoveTo = "*** Move to: ";
constexpr const char* kEofMarker = "*** End of File";

QString rstripLine(const QString& s) {
    int end = s.size();
    while (end > 0 && (s[end - 1].isSpace())) --end;
    return s.left(end);
}

QString normalizeUnicodePunct(const QString& s) {
    QString out;
    const QString t = s.trimmed();
    out.reserve(t.size());
    for (QChar ch : t) {
        const ushort u = ch.unicode();
        if ((u >= 0x2010 && u <= 0x2015) || u == 0x2212) {
            out.append('-');
        } else if (u >= 0x2018 && u <= 0x201B) {
            out.append('\'');
        } else if (u >= 0x201C && u <= 0x201F) {
            out.append('"');
        } else if (u == 0x00A0 || (u >= 0x2002 && u <= 0x200A) || u == 0x202F || u == 0x205F || u == 0x3000) {
            out.append(' ');
        } else {
            out.append(ch);
        }
    }
    return out;
}

QString stripOptionalWrappers(const QString& raw) {
    QString text = raw;
    text.replace("\r\n", "\n");
    text.replace('\r', '\n');
    QString trimmed = text.trimmed();

    // Strip markdown code fence if model wrapped patch in ```...```
    if (trimmed.startsWith("```")) {
        const int nl = trimmed.indexOf('\n');
        if (nl > 0) {
            trimmed = trimmed.mid(nl + 1);
            if (trimmed.endsWith("```")) {
                trimmed.chop(3);
                trimmed = trimmed.trimmed();
            }
        }
    }

    // Strip heredoc wrapper if present (lenient mode matching codex-rs/apply-patch/src/parser.rs)
    const QStringList lines = trimmed.split('\n');
    if (lines.size() >= 4) {
        const QString first = lines.first().trimmed();
        const QString last = lines.last().trimmed();
        if ((first == "<<EOF" || first == "<<'EOF'" || first == "<<\"EOF\"") && last.endsWith("EOF")) {
            QStringList inner = lines.mid(1, lines.size() - 2);
            return inner.join('\n').trimmed();
        }
    }
    return trimmed;
}

QString resolvePath(const QString& rawPath, const QString& workspaceRoot) {
    const QString clean = rawPath.trimmed();
    QFileInfo fi(clean);
    if (fi.isAbsolute()) return QDir::cleanPath(fi.absoluteFilePath());
    const QString base = workspaceRoot.trimmed().isEmpty() ? QDir::currentPath() : workspaceRoot.trimmed();
    return QDir::cleanPath(QDir(base).absoluteFilePath(clean));
}

QString displayRelPath(const QString& absPath, const QString& workspaceRoot) {
    if (workspaceRoot.trimmed().isEmpty()) return absPath;
    const QDir root(workspaceRoot);
    const QString rel = root.relativeFilePath(absPath);
    if (!rel.startsWith("..")) return rel;
    return absPath;
}

struct PlannedWrite {
    bool isDelete = false;
    bool isAdd = false;
    QString originalPath;
    QString targetPath;
    QByteArray contentBytes;
};

} // namespace

std::optional<int> CodexPatch::seekSequence(const QStringList& lines,
                                            const QStringList& pattern,
                                            int start,
                                            bool eof) {
    if (pattern.isEmpty()) return qBound(0, start, static_cast<int>(lines.size()));
    if (pattern.size() > lines.size()) return std::nullopt;

    const int maxStart = lines.size() - pattern.size();
    const int clampedStart = qMax(0, start);
    if (clampedStart > maxStart) return std::nullopt;

    auto searchFrom = [&](int beginIdx) -> std::optional<int> {
        if (beginIdx > maxStart) return std::nullopt;

        // Pass 1: Exact match
        for (int i = beginIdx; i <= maxStart; ++i) {
            bool ok = true;
            for (int j = 0; j < pattern.size(); ++j) {
                if (lines[i + j] != pattern[j]) { ok = false; break; }
            }
            if (ok) return i;
        }
        // Pass 2: Ignore trailing whitespace (rstrip)
        for (int i = beginIdx; i <= maxStart; ++i) {
            bool ok = true;
            for (int j = 0; j < pattern.size(); ++j) {
                if (rstripLine(lines[i + j]) != rstripLine(pattern[j])) { ok = false; break; }
            }
            if (ok) return i;
        }
        // Pass 3: Trim both sides
        for (int i = beginIdx; i <= maxStart; ++i) {
            bool ok = true;
            for (int j = 0; j < pattern.size(); ++j) {
                if (lines[i + j].trimmed() != pattern[j].trimmed()) { ok = false; break; }
            }
            if (ok) return i;
        }
        // Pass 4: Normalize Unicode dashes, curly quotes, and special spaces
        for (int i = beginIdx; i <= maxStart; ++i) {
            bool ok = true;
            for (int j = 0; j < pattern.size(); ++j) {
                if (normalizeUnicodePunct(lines[i + j]) != normalizeUnicodePunct(pattern[j])) { ok = false; break; }
            }
            if (ok) return i;
        }
        return std::nullopt;
    };

    if (eof) {
        const int eofStart = qMax(clampedStart, maxStart);
        if (auto found = searchFrom(eofStart)) return found;
    }
    return searchFrom(clampedStart);
}

PatchParseResult CodexPatch::parsePatch(const QString& rawPatch) {
    PatchParseResult res;
    const QString cleaned = stripOptionalWrappers(rawPatch);
    if (cleaned.isEmpty()) {
        res.error = "Patch text is empty.";
        return res;
    }

    const QStringList lines = cleaned.split('\n');
    int firstIdx = -1;
    int lastIdx = -1;
    for (int i = 0; i < lines.size(); ++i) {
        if (lines[i].trimmed() == kBeginPatch) { firstIdx = i; break; }
    }
    for (int i = lines.size() - 1; i >= 0; --i) {
        if (lines[i].trimmed() == kEndPatch) { lastIdx = i; break; }
    }
    if (firstIdx < 0) {
        res.error = "Invalid patch: missing '*** Begin Patch' header.";
        return res;
    }
    if (lastIdx <= firstIdx) {
        res.error = "Invalid patch: missing '*** End Patch' footer.";
        return res;
    }

    int i = firstIdx + 1;
    while (i < lastIdx) {
        const QString lineTrim = lines[i].trimmed();
        if (lineTrim.isEmpty()) { ++i; continue; }

        if (lineTrim.startsWith("*** Environment ID:")) {
            ++i;
            continue;
        }

        if (lineTrim.startsWith(kAddFile)) {
            PatchHunk h;
            h.kind = PatchHunkKind::AddFile;
            h.path = lineTrim.mid(QString(kAddFile).size()).trimmed();
            if (h.path.isEmpty()) {
                res.error = QString("Invalid Add File hunk at line %1: missing file path.").arg(i + 1);
                return res;
            }
            ++i;
            QStringList added;
            while (i < lastIdx) {
                const QString& ln = lines[i];
                if (ln.trimmed().startsWith("*** ")) break;
                if (ln.startsWith('+')) {
                    added.append(ln.mid(1));
                } else {
                    res.error = QString("Invalid Add File line at line %1: every added line must start with '+'.").arg(i + 1);
                    return res;
                }
                ++i;
            }
            h.addContents = added.join('\n');
            if (!added.isEmpty()) h.addContents.append('\n');
            res.hunks.push_back(std::move(h));
            continue;
        }

        if (lineTrim.startsWith(kDeleteFile)) {
            PatchHunk h;
            h.kind = PatchHunkKind::DeleteFile;
            h.path = lineTrim.mid(QString(kDeleteFile).size()).trimmed();
            if (h.path.isEmpty()) {
                res.error = QString("Invalid Delete File hunk at line %1: missing file path.").arg(i + 1);
                return res;
            }
            res.hunks.push_back(std::move(h));
            ++i;
            continue;
        }

        if (lineTrim.startsWith(kUpdateFile)) {
            PatchHunk h;
            h.kind = PatchHunkKind::UpdateFile;
            h.path = lineTrim.mid(QString(kUpdateFile).size()).trimmed();
            if (h.path.isEmpty()) {
                res.error = QString("Invalid Update File hunk at line %1: missing file path.").arg(i + 1);
                return res;
            }
            ++i;
            if (i < lastIdx && lines[i].trimmed().startsWith(kMoveTo)) {
                h.movePath = lines[i].trimmed().mid(QString(kMoveTo).size()).trimmed();
                ++i;
            }

            while (i < lastIdx) {
                const QString curTrim = lines[i].trimmed();
                if (curTrim.startsWith(kAddFile) || curTrim.startsWith(kDeleteFile) ||
                    curTrim.startsWith(kUpdateFile) || curTrim == kEndPatch) {
                    break;
                }
                if (curTrim.isEmpty() && h.chunks.empty()) {
                    ++i;
                    continue;
                }

                UpdateFileChunk chunk;
                if (lines[i] == "@@" || lines[i].startsWith("@@ ")) {
                    const QString ctx = lines[i].mid(2).trimmed();
                    if (!ctx.isEmpty()) chunk.changeContext = ctx;
                    ++i;
                }

                int parsedDiffLines = 0;
                while (i < lastIdx) {
                    const QString& ln = lines[i];
                    const QString t = ln.trimmed();
                    if (t == kEofMarker) {
                        chunk.isEndOfFile = true;
                        ++i;
                        break;
                    }
                    if (t.startsWith(kAddFile) || t.startsWith(kDeleteFile) ||
                        t.startsWith(kUpdateFile) || t == kEndPatch) {
                        break;
                    }
                    if (ln == "@@" || ln.startsWith("@@ ")) {
                        break;
                    }
                    if (ln.isEmpty()) {
                        // Lenient mode: empty line treated as context empty line
                        chunk.oldLines.append(QString());
                        chunk.newLines.append(QString());
                        ++parsedDiffLines;
                        ++i;
                    } else if (ln[0] == ' ') {
                        const QString body = ln.mid(1);
                        chunk.oldLines.append(body);
                        chunk.newLines.append(body);
                        ++parsedDiffLines;
                        ++i;
                    } else if (ln[0] == '-') {
                        chunk.oldLines.append(ln.mid(1));
                        ++parsedDiffLines;
                        ++i;
                    } else if (ln[0] == '+') {
                        chunk.newLines.append(ln.mid(1));
                        ++parsedDiffLines;
                        ++i;
                    } else {
                        if (parsedDiffLines == 0) {
                            res.error = QString("Invalid Update File line at line %1: expected ' ', '+', '-', or '@@'.").arg(i + 1);
                            return res;
                        }
                        break;
                    }
                }

                if (parsedDiffLines > 0) {
                    h.chunks.push_back(std::move(chunk));
                } else {
                    break;
                }
            }

            if (h.chunks.empty() && !h.movePath.has_value()) {
                res.error = QString("Update File hunk for '%1' contains no changes.").arg(h.path);
                return res;
            }
            res.hunks.push_back(std::move(h));
            continue;
        }

        res.error = QString("Unexpected patch directive at line %1: '%2'").arg(i + 1).arg(lineTrim.left(80));
        return res;
    }

    if (res.hunks.empty()) {
        res.error = "Patch contains no file hunks.";
        return res;
    }
    res.ok = true;
    return res;
}

QStringList CodexPatch::previewAffectedPaths(const QString& rawPatch, const QString& workspaceRoot, QString* errorOut) {
    const auto parsed = parsePatch(rawPatch);
    if (!parsed.ok) {
        if (errorOut) *errorOut = parsed.error;
        return {};
    }
    QStringList out;
    for (const auto& h : parsed.hunks) {
        const QString p1 = resolvePath(h.path, workspaceRoot);
        if (!out.contains(p1)) out.append(p1);
        if (h.movePath.has_value() && !h.movePath->isEmpty()) {
            const QString p2 = resolvePath(*h.movePath, workspaceRoot);
            if (!out.contains(p2)) out.append(p2);
        }
    }
    return out;
}

PatchApplyResult CodexPatch::applyPatch(const QString& rawPatch, const QString& workspaceRoot) {
    PatchApplyResult res;
    const auto parsed = parsePatch(rawPatch);
    if (!parsed.ok) {
        res.error = parsed.error;
        return res;
    }

    // Phase 1: Pre-flight verification & in-memory materialization of ALL hunks (100% atomic!)
    std::vector<PlannedWrite> plan;
    QHash<QString, QString> virtualText; // Supports multiple hunks touching the same file cleanly
    QHash<QString, bool> virtualCrlf;

    for (const auto& h : parsed.hunks) {
        const QString absPath = resolvePath(h.path, workspaceRoot);

        if (h.kind == PatchHunkKind::AddFile) {
            PlannedWrite pw;
            pw.isAdd = true;
            pw.originalPath = absPath;
            pw.targetPath = absPath;
            pw.contentBytes = h.addContents.toUtf8();
            virtualText.insert(absPath, h.addContents);
            virtualCrlf.insert(absPath, false);
            plan.push_back(std::move(pw));
            continue;
        }

        if (h.kind == PatchHunkKind::DeleteFile) {
            if (!QFileInfo::exists(absPath) && !virtualText.contains(absPath)) {
                res.error = QString("Cannot delete file (does not exist): %1").arg(h.path);
                return res;
            }
            PlannedWrite pw;
            pw.isDelete = true;
            pw.originalPath = absPath;
            pw.targetPath = absPath;
            virtualText.remove(absPath);
            plan.push_back(std::move(pw));
            continue;
        }

        // UpdateFile
        QString fileText;
        bool useCrlf = false;
        if (virtualText.contains(absPath)) {
            fileText = virtualText.value(absPath);
            useCrlf = virtualCrlf.value(absPath, false);
        } else {
            QFile f(absPath);
            if (!f.open(QIODevice::ReadOnly)) {
                res.error = QString("Failed to read file '%1': %2").arg(h.path, f.errorString());
                return res;
            }
            const QByteArray rawBytes = f.readAll();
            useCrlf = rawBytes.contains("\r\n");
            fileText = QString::fromUtf8(rawBytes);
        }

        fileText.replace("\r\n", "\n");
        fileText.replace('\r', '\n');
        const bool hadTrailingNewline = fileText.endsWith('\n');
        QStringList origLines = fileText.split('\n');
        if (hadTrailingNewline && !origLines.isEmpty() && origLines.last().isEmpty()) {
            origLines.removeLast();
        }

        // Compute replacements sequentially (just like codex-rs/apply-patch/src/lib.rs compute_replacements)
        struct Replacement {
            int startIdx = 0;
            int oldLen = 0;
            QStringList newLines;
        };
        std::vector<Replacement> replacements;
        int lineCursor = 0;

        for (const auto& chunk : h.chunks) {
            if (chunk.changeContext.has_value() && !chunk.changeContext->isEmpty()) {
                const auto ctxPos = seekSequence(origLines, QStringList{*chunk.changeContext}, lineCursor, false);
                if (!ctxPos.has_value()) {
                    res.error = QString("Failed to find context '%1' in '%2'.").arg(*chunk.changeContext, h.path);
                    return res;
                }
                lineCursor = *ctxPos + 1;
            }

            if (chunk.oldLines.isEmpty()) {
                const int insertAt = static_cast<int>(origLines.size());
                replacements.push_back(Replacement{insertAt, 0, chunk.newLines});
                continue;
            }

            QStringList pattern = chunk.oldLines;
            QStringList replacementLines = chunk.newLines;
            auto found = seekSequence(origLines, pattern, lineCursor, chunk.isEndOfFile);

            // Codex edge case: retry without trailing empty sentinel line if present
            if (!found.has_value() && !pattern.isEmpty() && pattern.last().isEmpty()) {
                pattern.removeLast();
                if (!replacementLines.isEmpty() && replacementLines.last().isEmpty()) {
                    replacementLines.removeLast();
                }
                found = seekSequence(origLines, pattern, lineCursor, chunk.isEndOfFile);
            }

            if (!found.has_value()) {
                res.error = QString("Failed to find expected lines in '%1':\n%2")
                                .arg(h.path, chunk.oldLines.mid(0, 6).join('\n'));
                return res;
            }

            replacements.push_back(Replacement{*found, static_cast<int>(pattern.size()), replacementLines});
            lineCursor = *found + static_cast<int>(pattern.size());
        }

        // Apply replacements in reverse index order so earlier indices stay valid!
        std::sort(replacements.begin(), replacements.end(), [](const Replacement& a, const Replacement& b) {
            return a.startIdx < b.startIdx;
        });
        QStringList nextLines = origLines;
        for (int rIdx = static_cast<int>(replacements.size()) - 1; rIdx >= 0; --rIdx) {
            const auto& r = replacements[rIdx];
            for (int k = 0; k < r.oldLen && r.startIdx < nextLines.size(); ++k) {
                nextLines.removeAt(r.startIdx);
            }
            for (int k = 0; k < r.newLines.size(); ++k) {
                nextLines.insert(r.startIdx + k, r.newLines[k]);
            }
        }

        const QString eol = useCrlf ? QString("\r\n") : QString("\n");
        QString outText = nextLines.join(eol);
        if (hadTrailingNewline || !nextLines.isEmpty()) outText.append(eol);

        const QString destPath = (h.movePath.has_value() && !h.movePath->isEmpty())
                                     ? resolvePath(*h.movePath, workspaceRoot)
                                     : absPath;

        PlannedWrite pw;
        pw.originalPath = absPath;
        pw.targetPath = destPath;
        pw.contentBytes = outText.toUtf8();
        if (destPath != absPath) virtualText.remove(absPath);
        virtualText.insert(destPath, outText);
        virtualCrlf.insert(destPath, useCrlf);
        plan.push_back(std::move(pw));
    }

    // Phase 2: Commit verified writes/moves/deletes to disk
    for (const auto& pw : plan) {
        if (pw.isDelete) {
            if (!QFile::remove(pw.originalPath)) {
                res.error = QString("Failed to delete file: %1").arg(pw.originalPath);
                return res;
            }
            res.deletedFiles.append(displayRelPath(pw.originalPath, workspaceRoot));
            continue;
        }

        const QFileInfo fi(pw.targetPath);
        if (!QDir().mkpath(fi.absolutePath())) {
            res.error = QString("Failed to create parent directory for: %1").arg(pw.targetPath);
            return res;
        }
        QFile out(pw.targetPath);
        if (!out.open(QIODevice::WriteOnly | QIODevice::Truncate)) {
            res.error = QString("Failed to write '%1': %2").arg(pw.targetPath, out.errorString());
            return res;
        }
        if (out.write(pw.contentBytes) != pw.contentBytes.size()) {
            res.error = QString("Incomplete write to '%1'.").arg(pw.targetPath);
            return res;
        }
        out.close();

        if (!pw.isAdd && pw.originalPath != pw.targetPath && QFileInfo::exists(pw.originalPath)) {
            QFile::remove(pw.originalPath);
        }

        const QString disp = displayRelPath(pw.targetPath, workspaceRoot);
        if (pw.isAdd) res.addedFiles.append(disp);
        else res.modifiedFiles.append(disp);
    }

    QStringList lines;
    lines << "Success. Updated the following files:";
    for (const QString& f : res.addedFiles) lines << ("A " + f);
    for (const QString& f : res.modifiedFiles) lines << ("M " + f);
    for (const QString& f : res.deletedFiles) lines << ("D " + f);
    res.summary = lines.join('\n');
    res.ok = true;
    return res;
}

QString CodexPatch::formatInstructions() {
    return QStringLiteral(
        "Use `apply_patch` for targeted file edits with the exact Codex patch envelope:\n"
        "*** Begin Patch\n"
        "*** Update File: path/to/file.ext\n"
        "@@ optional_context_anchor\n"
        " unchanged line\n"
        "-removed line\n"
        "+added line\n"
        "*** Add File: path/to/new_file.ext\n"
        "+first line\n"
        "*** Delete File: path/to/old_file.ext\n"
        "*** End Patch\n"
        "Rules: prefix unchanged lines with a single space ' ', removals with '-', additions with '+'. "
        "Include ~3 lines of surrounding context so each hunk matches uniquely."
    );
}

} // namespace af
