#pragma once

#include "core/Models.h"
#include "core/Storage.h"

#include <QJsonObject>
#include <QNetworkAccessManager>
#include <QObject>
#include <QString>
#include <functional>

namespace af {

struct CloudAccountState {
    QString serverUrl;
    bool loggedIn = false;
    QString userId;
    QString username;
    QString email;
    QString displayName;
    int lastRevision = 0;
    QString lastSyncAt;
    bool autoSync = true;
};

struct CloudAuthResult {
    bool ok = false;
    QString error;
    CloudAccountState account;
    int serverRevision = 0;
    bool serverHasData = false;
};

struct CloudApplySummary {
    int pluginsMerged = 0;
    int workflowsMerged = 0;
    int blueprintsMerged = 0;
    int customToolsMerged = 0;
    int mcpServersMerged = 0;
    int skillsRestored = 0;
    int providersMerged = 0;
    int settingsApplied = 0;
    int memoriesMerged = 0;
    int localSecretsPreserved = 0;
};

struct CloudSyncResult {
    bool ok = false;
    QString mode; // "smart" | "pull" | "push"
    QString error;
    int revision = 0;
    QString updatedAt;
    CloudApplySummary pulled;
    QJsonObject cloudCounts;
    int strippedSecretCount = 0;
};

// Native C++20 Cloud Account & Zero-Secret Sync Engine for AgentFlowHarness.
// Syncs personal agents (workflows/blueprints), custom tools & policies, MCP/Skill manifests,
// non-secret app settings/provider metadata, and cross-session project memories.
// STRICT ZERO-SECRET POLICY: API keys, MCP env/headers, search keys, and auth tokens
// NEVER leave the local machine and are NEVER overwritten on cloud pull.
class CloudSyncClient : public QObject {
    Q_OBJECT
public:
    static constexpr const char* kDefaultServerUrl = "http://8.152.218.73/cloud/v1";

    explicit CloudSyncClient(Storage* storage, const QString& dataDir, QObject* parent = nullptr);
    ~CloudSyncClient() override = default;

    CloudAccountState accountState() const;
    void setServerUrl(const QString& url);
    void setAutoSyncEnabled(bool enabled);
    static QString defaultDeviceName();

    // Pure deterministic snapshot export & secret-preserving merge (unit-tested!)
    static QJsonObject exportSanitizedSnapshot(Storage* storage, const QString& dataDir);
    static CloudApplySummary applyCloudSnapshot(Storage* storage,
                                                const QString& dataDir,
                                                const QJsonObject& payload);
    static bool containsForbiddenSecretKeys(const QJsonValue& val, QString* offendingKeyOut = nullptr);

    // Async auth & cloud sync calls
    void checkHealth(const QString& serverUrl, std::function<void(bool ok, const QString& info)> cb);
    void registerAccount(const QString& serverUrl,
                         const QString& username,
                         const QString& email,
                         const QString& password,
                         const QString& displayName,
                         std::function<void(CloudAuthResult)> cb);
    void login(const QString& serverUrl,
               const QString& account,
               const QString& password,
               std::function<void(CloudAuthResult)> cb);
    void logout(std::function<void(bool ok)> cb = {});
    void fetchMe(std::function<void(CloudAuthResult)> cb);
    void changePassword(const QString& oldPassword,
                        const QString& newPassword,
                        std::function<void(bool ok, const QString& err)> cb);

    // mode: "smart" (pull+merge -> push), "pull" (pull+merge only), "push" (upload local, optional force)
    void syncNow(const QString& mode,
                 std::function<void(CloudSyncResult)> cb,
                 bool forcePush = false);

signals:
    void accountStateChanged(const af::CloudAccountState& state);
    void syncStatusUpdated(const QString& statusText);
    void syncCompleted(const af::CloudSyncResult& result);

private:
    QNetworkAccessManager* ensureNam();
    QString normalizedBaseUrl(const QString& overrideUrl = {}) const;
    QString loadAccessToken() const;
    QString loadRefreshToken() const;
    void persistAuthSession(const QString& serverUrl,
                            const QJsonObject& userObj,
                            const QString& accessToken,
                            const QString& refreshToken);
    void clearAuthSession();

    void sendJsonRequest(const QString& method,
                         const QString& urlStr,
                         const QJsonObject& body,
                         const QString& bearerToken,
                         int timeoutMs,
                         std::function<void(int httpStatus, const QJsonObject& obj, const QString& netErr)> cb);

    void sendAuthedRequest(const QString& method,
                           const QString& relPath,
                           const QJsonObject& body,
                           bool allowRefreshRetry,
                           std::function<void(int httpStatus, const QJsonObject& obj, const QString& netErr)> cb);

    void pushSnapshotInternal(int baseRevision,
                              bool forcePush,
                              const CloudApplySummary& pulledSoFar,
                              const QString& mode,
                              int conflictRetryLeft,
                              std::function<void(CloudSyncResult)> cb);

    Storage* storage_ = nullptr; // non-owning
    QString dataDir_;
    QNetworkAccessManager* nam_ = nullptr;
};

} // namespace af
