#pragma once

#include "core/Models.h"
#include <QJsonArray>
#include <QJsonObject>
#include <QMultiHash>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QObject>
#include <QPointer>
#include <QStringList>
#include <functional>
#include <vector>

namespace af {

struct LlmResponse {
    bool ok = false;
    QString text;
    QString finishReason;
    QString error;
    int tokensIn = 0;
    int tokensOut = 0;
    int durationMs = 0;
    QString modelUsed;
};

struct HttpResponse {
    bool ok = false;
    int statusCode = 0;
    QString body;
    QString error;
    int durationMs = 0;
};

// Native multi-turn Tool Calling protocol (OpenAI-compat, Anthropic Claude, Google Gemini)
struct ToolSpecDef {
    QString name;
    QString description;
    QJsonObject parametersSchema; // JSON Schema object {"type":"object","properties":{...},"required":[...]}
};

struct ToolCallRequest {
    QString id;
    QString name;
    QJsonObject args;
    QString rawArguments;
};

struct AgentChatMessage {
    QString role; // "system" | "user" | "assistant" | "tool"
    QString content;
    std::vector<ToolCallRequest> toolCalls; // role == "assistant"
    QString toolCallId;                     // role == "tool"
    QString toolName;                       // role == "tool"
    QStringList imageDataUrls;              // optional data:image/...;base64,... for multimodal view_image
};

struct AgentTurnResponse {
    bool ok = false;
    QString assistantText;
    std::vector<ToolCallRequest> toolCalls;
    QString finishReason;
    QString error;
    int tokensIn = 0;
    int tokensOut = 0;
    int durationMs = 0;
    QString modelUsed;
};

struct LlmStreamDelta {
    QString statusLine;  // Concise status header
    QString phase;       // "thinking" | "tool" | "content"
    QString previewText; // Live rolling text for real-time streaming display
};

// Memory-safe async HTTP/LLM client: every QNetworkReply & timeout QTimer is strictly cleaned via deleteLater().
class LlmClient : public QObject {
    Q_OBJECT
public:
    explicit LlmClient(QObject* parent = nullptr);
    ~LlmClient() override = default;

    void sendChat(
        const ProviderConfig& provider,
        const QString& systemPrompt,
        const QString& userPrompt,
        const QString& modelOverride,
        double temperature,
        int maxTokens,
        int timeoutMs,
        std::function<void(LlmResponse)> callback
    );

    void sendAgentTurn(
        const ProviderConfig& provider,
        const std::vector<AgentChatMessage>& messages,
        const std::vector<ToolSpecDef>& tools,
        const QString& modelOverride,
        double temperature,
        int maxTokens,
        int timeoutMs,
        std::function<void(AgentTurnResponse)> callback,
        std::function<void(const LlmStreamDelta&)> onProgress = nullptr,
        quint64 cancelTag = 0
    );

    // Immediately abort any active in-flight LLM HTTP/SSE replies associated with `cancelTag`
    void abortByTag(quint64 cancelTag);

    void testProvider(const ProviderConfig& provider, std::function<void(LlmResponse)> callback);

    void sendHttpRequest(
        const QString& method,
        const QString& url,
        const QString& body,
        int timeoutMs,
        std::function<void(HttpResponse)> callback
    );

    // Pure helpers (also usable by unit/self-tests)
    static QJsonObject buildOpenAiTurnBody(const std::vector<AgentChatMessage>& messages,
                                           const std::vector<ToolSpecDef>& tools,
                                           const QString& model, double temperature, int maxTokens);
    static QJsonObject buildAnthropicTurnBody(const std::vector<AgentChatMessage>& messages,
                                              const std::vector<ToolSpecDef>& tools,
                                              const QString& model, double temperature, int maxTokens);
    static QJsonObject buildGeminiTurnBody(const std::vector<AgentChatMessage>& messages,
                                           const std::vector<ToolSpecDef>& tools,
                                           double temperature, int maxTokens);
    static AgentTurnResponse parseTurnResponse(const QString& providerType, const QByteArray& raw, const QString& model);

private:
    QNetworkAccessManager* nam_ = nullptr; // owned by QObject parent tree (this)
    QMultiHash<quint64, QPointer<QNetworkReply>> taggedReplies_;
};

} // namespace af
