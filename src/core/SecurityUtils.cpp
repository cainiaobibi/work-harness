#include "core/SecurityUtils.h"

#include <QCryptographicHash>
#include <QDir>
#include <QDirIterator>
#include <QFile>
#include <QFileInfo>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QRandomGenerator>
#include <QRegularExpression>
#include <QSaveFile>
#include <QSet>
#include <QStandardPaths>
#include <QUrl>
#include <QUuid>
#include <algorithm>

#ifdef Q_OS_WIN
#include <windows.h>
#include <aclapi.h>
#include <sddl.h>
#else
#include <sys/stat.h>
#endif

namespace af {

bool SecurityUtils::isValidPluginSlug(const QString& slug) {
    static const QRegularExpression re(QStringLiteral("^[a-z0-9][a-z0-9-]{1,48}$"));
    return re.match(slug).hasMatch();
}

bool SecurityUtils::isReparseOrSymlink(const QString& path) {
    if (path.trimmed().isEmpty()) return false;
    QFileInfo fi(path);
    if (fi.isSymLink()) return true;
#ifdef Q_OS_WIN
    const std::wstring wpath = QDir::toNativeSeparators(path).toStdWString();
    const DWORD attrs = GetFileAttributesW(wpath.c_str());
    if (attrs != INVALID_FILE_ATTRIBUTES && (attrs & FILE_ATTRIBUTE_REPARSE_POINT) != 0) {
        return true;
    }
#endif
    return false;
}

bool SecurityUtils::resolvePathInsideRoot(const QString& rootDir,
                                          const QString& relPath,
                                          QString& resolvedOut,
                                          QString* errorOut,
                                          bool allowNonExistentLeaf) {
    resolvedOut.clear();
    const QString trimmedRel = relPath.trimmed();
    if (rootDir.trimmed().isEmpty()) {
        if (errorOut) *errorOut = "插件根目录为空";
        return false;
    }
    if (trimmedRel.isEmpty()) {
        if (errorOut) *errorOut = "路径为空";
        return false;
    }
    if (trimmedRel.startsWith('/') || trimmedRel.startsWith('\\') || trimmedRel.startsWith("\\\\")) {
        if (errorOut) *errorOut = QString("禁止绝对或 UNC 路径：%1").arg(trimmedRel);
        return false;
    }
    if (QDir::isAbsolutePath(trimmedRel) || (trimmedRel.size() >= 2 && trimmedRel[1] == ':')) {
        if (errorOut) *errorOut = QString("禁止盘符或绝对路径：%1").arg(trimmedRel);
        return false;
    }

    // Reject explicit parent traversal segments early
    const QString normalizedRel = QString(trimmedRel).replace('\\', '/');
    const QStringList segs = normalizedRel.split('/', Qt::SkipEmptyParts);
    for (const QString& seg : segs) {
        if (seg == ".." || seg.contains('\0')) {
            if (errorOut) *errorOut = QString("路径包含非法越界段：%1").arg(trimmedRel);
            return false;
        }
    }

    QFileInfo rootFi(rootDir);
    if (!rootFi.exists() || !rootFi.isDir()) {
        if (errorOut) *errorOut = QString("根目录不存在：%1").arg(rootDir);
        return false;
    }
    const QString canonRoot = QDir::cleanPath(rootFi.canonicalFilePath());
    if (canonRoot.isEmpty()) {
        if (errorOut) *errorOut = "无法规范化根目录";
        return false;
    }

    // Walk component-by-component to catch intermediate symlinks / NTFS junctions
    QString cur = canonRoot;
    for (int i = 0; i < segs.size(); ++i) {
        cur = QDir::cleanPath(cur + "/" + segs[i]);
        if (isReparseOrSymlink(cur)) {
            if (errorOut) *errorOut = QString("检测到符号链接或 NTFS Junction，已拒绝：%1").arg(trimmedRel);
            return false;
        }
        const QFileInfo cfi(cur);
        if (!cfi.exists()) {
            if (allowNonExistentLeaf && i == segs.size() - 1) {
                resolvedOut = cur;
                return true;
            }
            if (errorOut) *errorOut = QString("目标路径不存在：%1").arg(trimmedRel);
            return false;
        }
    }

    const QString canonTarget = QDir::cleanPath(QFileInfo(cur).canonicalFilePath());
    if (canonTarget.isEmpty()) {
        if (errorOut) *errorOut = QString("无法解析规范路径：%1").arg(trimmedRel);
        return false;
    }
    const Qt::CaseSensitivity cs =
#ifdef Q_OS_WIN
        Qt::CaseInsensitive;
#else
        Qt::CaseSensitive;
#endif
    const bool inside = (canonTarget.compare(canonRoot, cs) == 0) ||
                        canonTarget.startsWith(canonRoot + "/", cs);
    if (!inside) {
        if (errorOut) *errorOut = QString("路径越出插件目录围栏：%1").arg(trimmedRel);
        return false;
    }
    resolvedOut = canonTarget;
    return true;
}

bool SecurityUtils::safeCopyDirectoryNoSymlinks(const QString& srcDir,
                                                const QString& dstDir,
                                                QString* errorOut,
                                                int maxDepth) {
    if (maxDepth < 0) {
        if (errorOut) *errorOut = "目录嵌套层级超限";
        return false;
    }
    if (isReparseOrSymlink(srcDir)) {
        if (errorOut) *errorOut = QString("源目录是符号链接/Junction，拒绝复制：%1").arg(srcDir);
        return false;
    }
    QDir src(srcDir);
    if (!src.exists()) {
        if (errorOut) *errorOut = QString("源目录不存在：%1").arg(srcDir);
        return false;
    }
    if (!QDir().mkpath(dstDir)) {
        if (errorOut) *errorOut = QString("无法创建目标目录：%1").arg(dstDir);
        return false;
    }

    static const QSet<QString> kSkip = {
        ".git", "node_modules", "__pycache__", ".venv", "venv", ".pytest_cache"
    };
    const QFileInfoList entries = src.entryInfoList(
        QDir::Dirs | QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot | QDir::NoSymLinks);
    // Also inspect including symlinks so we REJECT malicious symlinks instead of silently ignoring them!
    const QFileInfoList allEntries = src.entryInfoList(
        QDir::Dirs | QDir::Files | QDir::Hidden | QDir::NoDotAndDotDot);
    Q_UNUSED(entries);

    for (const QFileInfo& fi : allEntries) {
        const QString name = fi.fileName();
        if (kSkip.contains(name)) continue;
        const QString absSrc = fi.absoluteFilePath();
        if (isReparseOrSymlink(absSrc)) {
            if (errorOut) *errorOut = QString("插件包内包含非法符号链接/NTFS Junction，已拒绝安装：%1").arg(name);
            return false;
        }
        const QString target = QDir(dstDir).filePath(name);
        if (fi.isDir()) {
            if (!safeCopyDirectoryNoSymlinks(absSrc, target, errorOut, maxDepth - 1)) {
                return false;
            }
        } else {
            if (QFile::exists(target)) QFile::remove(target);
            if (!QFile::copy(absSrc, target)) {
                if (errorOut) *errorOut = QString("复制文件失败：%1").arg(name);
                return false;
            }
        }
    }
    return true;
}

bool SecurityUtils::safeRemoveDirectoryInside(const QString& targetDir,
                                              const QString& allowedParentDir,
                                              const QString& trashDir,
                                              QString* errorOut) {
    if (targetDir.trimmed().isEmpty() || allowedParentDir.trimmed().isEmpty()) {
        if (errorOut) *errorOut = "删除路径参数为空";
        return false;
    }
    if (isReparseOrSymlink(targetDir)) {
        if (errorOut) *errorOut = "拒绝删除符号链接/NTFS Junction 目录";
        return false;
    }
    const QFileInfo parentFi(allowedParentDir);
    const QFileInfo targetFi(targetDir);
    if (!targetFi.exists()) return true;
    if (!parentFi.exists()) {
        if (errorOut) *errorOut = "受控父目录不存在";
        return false;
    }
    const QString canonParent = QDir::cleanPath(parentFi.canonicalFilePath());
    const QString canonTarget = QDir::cleanPath(targetFi.canonicalFilePath());
    const Qt::CaseSensitivity cs =
#ifdef Q_OS_WIN
        Qt::CaseInsensitive;
#else
        Qt::CaseSensitive;
#endif
    if (canonParent.isEmpty() || canonTarget.isEmpty() ||
        !canonTarget.startsWith(canonParent + "/", cs) ||
        canonTarget.compare(canonParent, cs) == 0) {
        if (errorOut) *errorOut = "目标路径不在受控卸载目录内，已拦截删除";
        return false;
    }

    // Two-phase Windows-safe removal: move into .trash first, then best-effort recursive delete
    if (!trashDir.trimmed().isEmpty()) {
        QDir().mkpath(trashDir);
        const QString trashedPath = QDir(trashDir).filePath(
            QString("%1_%2").arg(targetFi.fileName(), QUuid::createUuid().toString(QUuid::Id128).left(8)));
        if (QDir().rename(canonTarget, trashedPath)) {
            QDir(trashedPath).removeRecursively();
            return true;
        }
    }

    if (QDir(canonTarget).removeRecursively()) return true;
    if (errorOut) *errorOut = QString("目录被占用，暂时无法删除：%1").arg(canonTarget);
    return false;
}

void SecurityUtils::sweepTrashDirectory(const QString& trashDir) {
    QDir td(trashDir);
    if (!td.exists()) return;
    for (const QFileInfo& fi : td.entryInfoList(QDir::Dirs | QDir::Files | QDir::NoDotAndDotDot)) {
        if (isReparseOrSymlink(fi.absoluteFilePath())) continue;
        if (fi.isDir()) QDir(fi.absoluteFilePath()).removeRecursively();
        else QFile::remove(fi.absoluteFilePath());
    }
}

bool SecurityUtils::writeOwnerOnlySecretFile(const QString& filePath,
                                             const QByteArray& content,
                                             QString* errorOut) {
    const QFileInfo fi(filePath);
    if (!QDir().mkpath(fi.absolutePath())) {
        if (errorOut) *errorOut = QString("无法创建密钥文件目录：%1").arg(fi.absolutePath());
        return false;
    }

    QSaveFile sf(filePath);
    if (!sf.open(QIODevice::WriteOnly)) {
        if (errorOut) *errorOut = QString("无法打开密钥文件写入：%1").arg(sf.errorString());
        return false;
    }
    if (sf.write(content) != content.size() || !sf.commit()) {
        if (errorOut) *errorOut = QString("写入密钥文件失败：%1").arg(sf.errorString());
        return false;
    }

#ifdef Q_OS_WIN
    // Strip all inherited NTFS DACLs and grant GENERIC_ALL strictly to current process user SID
    HANDLE hToken = nullptr;
    if (!OpenProcessToken(GetCurrentProcess(), TOKEN_QUERY, &hToken)) {
        if (errorOut) *errorOut = "OpenProcessToken failed when securing token file";
        return false;
    }
    DWORD needed = 0;
    GetTokenInformation(hToken, TokenUser, nullptr, 0, &needed);
    std::vector<BYTE> buf(needed);
    bool aclOk = false;
    if (needed > 0 && GetTokenInformation(hToken, TokenUser, buf.data(), needed, &needed)) {
        auto* tokenUser = reinterpret_cast<TOKEN_USER*>(buf.data());
        EXPLICIT_ACCESSW ea{};
        ea.grfAccessPermissions = GENERIC_ALL;
        ea.grfAccessMode = SET_ACCESS;
        ea.grfInheritance = NO_INHERITANCE;
        ea.Trustee.TrusteeForm = TRUSTEE_IS_SID;
        ea.Trustee.TrusteeType = TRUSTEE_IS_USER;
        ea.Trustee.ptstrName = reinterpret_cast<LPWSTR>(tokenUser->User.Sid);

        PACL pNewDacl = nullptr;
        if (SetEntriesInAclW(1, &ea, nullptr, &pNewDacl) == ERROR_SUCCESS && pNewDacl != nullptr) {
            const std::wstring wpath = QDir::toNativeSeparators(filePath).toStdWString();
            const DWORD rc = SetNamedSecurityInfoW(
                const_cast<LPWSTR>(wpath.c_str()),
                SE_FILE_OBJECT,
                DACL_SECURITY_INFORMATION | PROTECTED_DACL_SECURITY_INFORMATION,
                nullptr, nullptr, pNewDacl, nullptr);
            aclOk = (rc == ERROR_SUCCESS);
            LocalFree(pNewDacl);
        }
    }
    CloseHandle(hToken);
    if (!aclOk) {
        if (errorOut) *errorOut = "SetNamedSecurityInfoW failed to lock token file DACL";
        return false;
    }
    return true;
#else
    const QByteArray native = QFile::encodeName(filePath);
    if (::chmod(native.constData(), 0600) != 0) {
        if (errorOut) *errorOut = "chmod 0600 failed on token file";
        return false;
    }
    return true;
#endif
}

QString SecurityUtils::redactSecrets(QString text, const QStringList& activeSecrets) {
    if (text.isEmpty() || activeSecrets.isEmpty()) return text;
    // Sort longest first so longer secrets are masked before shorter substrings
    QStringList sorted = activeSecrets;
    sorted.removeDuplicates();
    std::sort(sorted.begin(), sorted.end(), [](const QString& a, const QString& b) {
        return a.size() > b.size();
    });

    static const QString kMask = QStringLiteral("[REDACTED_SECRET]");
    for (const QString& secret : sorted) {
        const QString s = secret.trimmed();
        if (s.size() < 6) continue;
        // 1. Raw secret
        text.replace(s, kMask);
        // 2. JSON-escaped form (handles quotes, backslashes, newlines, slashes)
        const QByteArray jsonWrapped = QJsonDocument(QJsonArray{s}).toJson(QJsonDocument::Compact);
        if (jsonWrapped.size() > 4) {
            const QString jsonEscaped = QString::fromUtf8(jsonWrapped.mid(2, jsonWrapped.size() - 4));
            if (jsonEscaped != s && jsonEscaped.size() >= 6) {
                text.replace(jsonEscaped, kMask);
            }
        }
        // 3. URL percent-encoded form
        const QString urlEncoded = QString::fromLatin1(QUrl::toPercentEncoding(s));
        if (urlEncoded != s && urlEncoded.size() >= 6) {
            text.replace(urlEncoded, kMask);
        }
    }
    return text;
}

QStringList SecurityUtils::extractSecretValuesFromJson(const QString& jsonText) {
    QStringList out;
    if (jsonText.trimmed().isEmpty()) return out;
    const QJsonDocument doc = QJsonDocument::fromJson(jsonText.toUtf8());
    if (!doc.isObject()) return out;
    const QJsonObject obj = doc.object();
    for (auto it = obj.begin(); it != obj.end(); ++it) {
        const QString v = it.value().toString().trimmed();
        if (v.size() >= 6) {
            out << v;
            // Also extract bare bearer token if header is "Bearer <token>"
            if (v.startsWith("Bearer ", Qt::CaseInsensitive) && v.mid(7).trimmed().size() >= 6) {
                out << v.mid(7).trimmed();
            }
        }
    }
    out.removeDuplicates();
    return out;
}

QString SecurityUtils::computePluginCodeFingerprint(const QString& pluginRootDir,
                                                    const QString& manifestCanonicalJson,
                                                    const QString& command,
                                                    const QStringList& argsList,
                                                    const QStringList& envKeys) {
    QCryptographicHash hash(QCryptographicHash::Sha256);
    hash.addData("AF_PLUGIN_FP_V1\n");
    hash.addData(manifestCanonicalJson.toUtf8());
    hash.addData("\nCMD:");
    hash.addData(command.trimmed().toUtf8());
    hash.addData("\nARGS:");
    for (const QString& a : argsList) {
        hash.addData(a.toUtf8());
        hash.addData(QByteArrayView("\0", 1));
    }
    QStringList sortedKeys = envKeys;
    sortedKeys.sort();
    hash.addData("\nENVKEYS:");
    for (const QString& k : sortedKeys) {
        hash.addData(k.toUtf8());
        hash.addData(QByteArrayView("\0", 1));
    }

    if (!pluginRootDir.trimmed().isEmpty() && QDir(pluginRootDir).exists()) {
        const QString canonRoot = QDir::cleanPath(QFileInfo(pluginRootDir).canonicalFilePath());
        static const QSet<QString> kSkipDirs = {
            ".git", "__pycache__", "node_modules", ".venv", "venv", ".pytest_cache"
        };
        QStringList relFiles;
        QDirIterator it(canonRoot, QDir::Files | QDir::NoDotAndDotDot, QDirIterator::Subdirectories);
        while (it.hasNext()) {
            const QString fp = QDir::cleanPath(it.next());
            if (isReparseOrSymlink(fp)) continue;
            const QString rel = QDir(canonRoot).relativeFilePath(fp);
            const QStringList parts = rel.split('/', Qt::SkipEmptyParts);
            bool skip = false;
            for (const QString& p : parts) {
                if (kSkipDirs.contains(p)) { skip = true; break; }
            }
            if (skip) continue;
            relFiles << rel;
        }
        relFiles.sort();
        for (const QString& rel : relFiles) {
            const QString abs = QDir(canonRoot).filePath(rel);
            QFile f(abs);
            if (f.size() > 2 * 1024 * 1024) continue; // skip large binary blobs
            if (f.open(QIODevice::ReadOnly)) {
                hash.addData("\nFILE:");
                hash.addData(rel.toUtf8());
                hash.addData("\n");
                hash.addData(f.readAll());
            }
        }
    }
    return QString::fromLatin1(hash.result().toHex());
}

bool SecurityUtils::hasUnsafeCmdMetachars(const QString& arg) {
    static const QString kBad = QStringLiteral("&|^<>%!\"()\r\n");
    for (const QChar ch : arg) {
        if (kBad.contains(ch)) return true;
    }
    return false;
}

bool SecurityUtils::constantTimeEquals(const QByteArray& a, const QByteArray& b) {
    if (a.size() != b.size() || a.isEmpty()) return false;
    unsigned char diff = 0;
    for (int i = 0; i < a.size(); ++i) {
        diff |= static_cast<unsigned char>(a.at(i) ^ b.at(i));
    }
    return diff == 0;
}

QString SecurityUtils::generateSecureTokenHex(int numBytes) {
    QByteArray raw(qBound(16, numBytes, 64), Qt::Uninitialized);
    auto* rng = QRandomGenerator::system();
    for (int i = 0; i < raw.size(); i += 4) {
        const quint32 v = rng->generate();
        for (int b = 0; b < 4 && (i + b) < raw.size(); ++b) {
            raw[i + b] = static_cast<char>((v >> (b * 8)) & 0xFF);
        }
    }
    return QString::fromLatin1(raw.toHex());
}

QString SecurityUtils::bridgeTokenFilePath(quint16 port) {
#ifdef Q_OS_WIN
    QString base = qEnvironmentVariable("LOCALAPPDATA").trimmed();
    if (base.isEmpty()) {
        base = QStandardPaths::writableLocation(QStandardPaths::GenericDataLocation);
    }
    return QDir::cleanPath(QDir(base).filePath(QString("AgentFlowHarness/bridge_token_%1").arg(port)));
#else
    return QDir::cleanPath(QDir::home().filePath(QString(".agentflow/bridge_token_%1").arg(port)));
#endif
}

} // namespace af
