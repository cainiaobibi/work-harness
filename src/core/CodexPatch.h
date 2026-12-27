#pragma once

#include <QString>
#include <QStringList>
#include <optional>
#include <vector>

namespace af {

// Direct C++20 port of OpenAI's open-source `openai/codex` apply-patch engine
// (`codex-rs/apply-patch/src/parser.rs` + `seek_sequence.rs` + atomic file applier).

struct UpdateFileChunk {
    std::optional<QString> changeContext; // Optional @@ header line to narrow match region
    QStringList oldLines;
    QStringList newLines;
    bool isEndOfFile = false;
};

enum class PatchHunkKind {
    AddFile,
    DeleteFile,
    UpdateFile
};

struct PatchHunk {
    PatchHunkKind kind = PatchHunkKind::UpdateFile;
    QString path;
    std::optional<QString> movePath; // For UpdateFile with *** Move to:
    QString addContents;             // For AddFile
    std::vector<UpdateFileChunk> chunks;
};

struct PatchParseResult {
    bool ok = false;
    std::vector<PatchHunk> hunks;
    QString error;
};

struct PatchApplyResult {
    bool ok = false;
    QString summary;
    QString error;
    QStringList addedFiles;
    QStringList modifiedFiles;
    QStringList deletedFiles;
};

class CodexPatch {
public:
    // Codex's 4-pass fuzzy line sequence matcher (Exact -> rstrip -> trim -> Unicode punctuation normalize).
    static std::optional<int> seekSequence(const QStringList& lines,
                                           const QStringList& pattern,
                                           int start,
                                           bool eof);

    // Parses Codex Lark grammar (*** Begin Patch ... *** End Patch).
    static PatchParseResult parsePatch(const QString& rawPatch);

    // Extracts all target file paths (resolved against workspaceRoot) before applying, for approval checks.
    static QStringList previewAffectedPaths(const QString& rawPatch, const QString& workspaceRoot, QString* errorOut = nullptr);

    // Atomically verifies all hunks in memory, then writes/moves/deletes files cleanly preserving CRLF/LF.
    static PatchApplyResult applyPatch(const QString& rawPatch, const QString& workspaceRoot);

    // Official concise Codex apply_patch format instructions injected into the Default Agent system prompt.
    static QString formatInstructions();
};

} // namespace af
