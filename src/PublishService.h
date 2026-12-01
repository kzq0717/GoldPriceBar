#ifndef PUBLISHSERVICE_H
#define PUBLISHSERVICE_H

#include <QObject>
#include <QString>
#include <QStringList>
#include <QVariantMap>
#include <QVariantList>
#include <QUrl>
#include <QDateTime>
#include <QNetworkAccessManager>
#include <functional>

class PublishService : public QObject {
    Q_OBJECT

public:
    static PublishService& instance();

    // 为单个条目调用 AI 自动生成多平台差异化标题、描述与正文
    void generatePlatformDrafts(const QString &requestId, const QVariantMap &item);

    // 渲染高清竖版图文卡片 PNG（抖音/头条配图）与微信公众号横版封面 PNG
    QStringList renderVisualCards(const QVariantMap &item,
                                  const QVariantMap &douyinDraft,
                                  QString &outWechatCoverPath,
                                  QString *outDirPath = nullptr) const;

    // 手动一键分发到选定平台
    void publishToPlatforms(const QString &requestId,
                            const QVariantMap &item,
                            const QVariantMap &draftsByPlatform,
                            const QStringList &platforms,
                            const QString &modeOverride = QString());

    // 可单测纯工具函数
    static int estimateXTextLength(const QString &text);
    static QString truncateXText(const QString &text, int maxLen = 280);
    static QVariantMap buildFallbackDrafts(const QVariantMap &item);
    static QVariantMap parseMultiPlatformDraftsJson(const QString &llmText, const QVariantMap &fallbackDrafts);
    static QString markdownToWechatHtml(const QString &title, const QString &mdOrText, const QString &sourceUrl = QString());
    static QByteArray buildOAuth1AuthorizationHeader(const QString &httpMethod,
                                                     const QUrl &url,
                                                     const QString &consumerKey,
                                                     const QString &consumerSecret,
                                                     const QString &token,
                                                     const QString &tokenSecret,
                                                     const QString &nonce = QString(),
                                                     const QString &timestamp = QString());
    static void setTestEndpoints(const QString &wechatBaseUrl, const QString &xTweetUrl);

signals:
    void draftsGenerated(const QString &requestId, bool ok, const QVariantMap &drafts, const QString &noteOrError);
    void cardsGenerated(const QString &requestId, const QStringList &imagePaths, const QString &coverPath, const QString &dirPath);
    void platformPublishFinished(const QString &requestId,
                                 const QString &platform,
                                 bool ok,
                                 const QString &status,
                                 const QString &message,
                                 const QString &externalId);

private:
    explicit PublishService(QObject *parent = nullptr);
    ~PublishService() override = default;

    void publishToWechat(const QString &requestId,
                         const QVariantMap &item,
                         const QVariantMap &draft,
                         const QString &mode);
    void ensureWechatAccessToken(const QString &appId,
                                 const QString &appSecret,
                                 std::function<void(bool ok, const QString &tokenOrErr)> callback);
    void uploadWechatCoverImage(const QString &accessToken,
                                const QString &coverPath,
                                std::function<void(bool ok, const QString &mediaIdOrErr)> callback);
    void submitWechatDraft(const QString &requestId,
                           const QVariantMap &item,
                           const QVariantMap &draft,
                           const QString &mode,
                           const QString &accessToken,
                           const QString &thumbMediaId,
                           const QString &author);

    void publishToX(const QString &requestId,
                    const QVariantMap &item,
                    const QVariantMap &draft,
                    const QString &mode);

    void publishViaRpaOrAssist(const QString &requestId,
                               const QString &platform,
                               const QVariantMap &item,
                               const QVariantMap &draft,
                               const QString &mode);

    static QString resolveRpaScriptPath();
    void recordResult(const QVariantMap &item,
                      const QString &platform,
                      const QString &mode,
                      const QVariantMap &draft,
                      const QString &status,
                      const QString &externalId,
                      const QString &errorMsg);

    QNetworkAccessManager *m_directNam = nullptr; // 国内微信 API 直连，避免代理导致 IP 白名单变动
    QNetworkAccessManager *m_proxyNam = nullptr;  // 海外 X API 继承全局代理设置

    QString m_cachedWechatAppId;
    QString m_cachedWechatToken;
    QDateTime m_cachedWechatTokenExpiresAt;
};

#endif // PUBLISHSERVICE_H
