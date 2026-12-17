#ifndef AGENTAISERVICE_H
#define AGENTAISERVICE_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantList>
#include <QPointer>
#include <QUrl>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <functional>

class AgentAiService : public QObject {
    Q_OBJECT

public:
    using CompletionCallback = std::function<void(bool ok, const QString &contentOrError, const QString &provider, const QString &model)>;

    static AgentAiService& instance();

    void askQuestion(const QString &question,
                     const QString &contextTopic = QString(),
                     const QString &provider = QString(),
                     const QString &model = QString(),
                     const QString &apiKey = QString(),
                     const QString &customEndpoint = QString());

    // Independent async completion for background Agent tasks (does not interrupt interactive chat)
    void sendCompletion(const QString &systemPrompt,
                        const QString &userPrompt,
                        QObject *receiver,
                        CompletionCallback callback,
                        const QString &provider = QString(),
                        const QString &model = QString(),
                        const QString &apiKey = QString(),
                        const QString &customEndpoint = QString(),
                        int timeoutMs = 45000);

    void cancel();
    bool isBusy() const;

    QString defaultProvider() const;
    QString defaultApiKey() const;
    QString defaultModel() const;
    QString defaultCustomEndpoint() const;

    static QString normalizeProvider(const QString &provider);
    static QVariantList providerOptions();
    static QString providerDisplayName(const QString &provider);
    static QString providerPlaceholder(const QString &provider);
    static QString defaultProviderEndpoint(const QString &provider);
    static QStringList defaultModelsForProvider(const QString &provider);
    static QString resolveModelForProvider(const QString &provider, const QString &requestedModel);
    static QUrl resolveEndpointUrl(const QString &provider, const QString &model, const QString &apiKey, const QString &customEndpoint = QString());
    static QUrl resolveModelsEndpointUrl(const QString &provider, const QString &apiKey, const QString &customEndpoint = QString());
    static bool parseModelListResponse(const QString &provider, const QByteArray &data, QStringList &outModels, QString &outError);
    static QString selectSystemPromptForContext(const QString &contextTopic, const QString &question);
    static QString extractApiErrorMessage(const QByteArray &data);
    static QString formatNetworkErrorMessage(const QString &provider,
                                             const QString &model,
                                             QNetworkReply::NetworkError err,
                                             const QString &errStr,
                                             int statusCode,
                                             qint64 elapsedMs,
                                             int timeoutMs,
                                             const QByteArray &responseData);
    static bool parseGeminiResponseText(const QByteArray &data, QString &outText, QString &outError);
    static bool parseOpenAiResponseText(const QString &provider, const QByteArray &data, QString &outText, QString &outError);

signals:
    void answerStarted(const QString &question);
    void answerFinished(const QString &question, const QString &answer, const QString &provider, const QString &model);
    void answerFailed(const QString &question, const QString &error);

private:
    explicit AgentAiService(QObject *parent = nullptr);
    ~AgentAiService() override;

    void resolveCallConfig(const QString &provider,
                           const QString &model,
                           const QString &apiKey,
                           const QString &customEndpoint,
                           QString &outProv,
                           QString &outModel,
                           QString &outKey,
                           QString &outEndpoint) const;

    QNetworkReply* dispatchCompletionRequest(const QString &systemPrompt,
                                             const QString &userContent,
                                             const QString &prov,
                                             const QString &mdl,
                                             const QString &key,
                                             const QString &customEndpoint,
                                             int timeoutMs,
                                             CompletionCallback callback);

    QNetworkAccessManager *m_nam = nullptr;
    QPointer<QNetworkReply> m_currentReply;
    QString m_activeQuestion;
    QString m_activeProvider;
    QString m_activeModel;
};

#endif // AGENTAISERVICE_H
