#pragma once

#include <QByteArray>
#include <QJsonObject>
#include <QString>
#include <QStringList>

namespace af {

class SecurityUtils {
public:
    // Strict plugin slug regex: ^[a-z0-9][a-z0-9-]{1,48}$
    static bool isValidPluginSlug(const QString& slug);

    // True if path (or file itself, without dereferencing) is a symlink or Windows NTFS junction/reparse point.
    static bool isReparseOrSymlink(const QString& path);

    // Safely resolve `relPath` strictly inside `rootDir`.
    // Rejects absolute paths, UNC paths, drive-relative paths, `..` escapes, and symlinks/junctions.
    static bool resolvePathInsideRoot(const QString& rootDir,
                                      const QString& relPath,
                                      QString& resolvedOut,
                                      QString* errorOut = nullptr,
                                      bool allowNonExistentLeaf = false);

    // Recursive copy that rejects any symlink / NTFS junction inside srcDir.
    static bool safeCopyDirectoryNoSymlinks(const QString& srcDir,
                                            const QString& dstDir,
                                            QString* errorOut = nullptr,
                                            int maxDepth = 10);

    // Safely delete `targetDir` strictly inside `allowedParentDir`, using `.trash` staging for Windows AV resilience.
    static bool safeRemoveDirectoryInside(const QString& targetDir,
                                          const QString& allowedParentDir,
                                          const QString& trashDir,
                                          QString* errorOut = nullptr);

    // Clean any previously trashed directories left over from Windows file locks.
    static void sweepTrashDirectory(const QString& trashDir);

    // Write a sensitive file restricted strictly to the current OS user (Win32 Protected DACL / POSIX 0600).
    static bool writeOwnerOnlySecretFile(const QString& filePath,
                                         const QByteArray& content,
                                         QString* errorOut = nullptr);

    // Pre-parse secret redactor: scrubs raw secrets (len >= 6), JSON-escaped variants, and URL-encoded variants.
    static QString redactSecrets(QString text, const QStringList& activeSecrets);

    // Collect secret values (len >= 6) from JSON objects (envJson, headersJson, decrypted plugin secret config).
    static QStringList extractSecretValuesFromJson(const QString& jsonText);

    // Deterministic SHA-256 fingerprint for plugin cold-start / reload trust verification:
    // covers manifest + command + argsList + envKeys + all code/config files under pluginRootDir.
    static QString computePluginCodeFingerprint(const QString& pluginRootDir,
                                                const QString& manifestCanonicalJson,
                                                const QString& command,
                                                const QStringList& argsList,
                                                const QStringList& envKeys);

    // BatBadBut (CVE-2024-24576) defense: check whether an arg contains dangerous cmd.exe metacharacters.
    static bool hasUnsafeCmdMetachars(const QString& arg);

    // Constant-time byte comparison for bearer token authentication.
    static bool constantTimeEquals(const QByteArray& a, const QByteArray& b);

    // Generate cryptographically secure random hex token (default 32 bytes = 64 hex chars = 256 bits).
    static QString generateSecureTokenHex(int numBytes = 32);

    // Deterministic per-user, per-port LocalBridge token file path (%LOCALAPPDATA%/AgentFlowHarness/bridge_token_<port>).
    static QString bridgeTokenFilePath(quint16 port);
};

} // namespace af
