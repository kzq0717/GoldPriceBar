#include "PublishService.h"
#include "AgentService.h"
#include "AppSettings.h"
#include "Logger.h"

#include <QApplication>
#include <QEventLoop>
#include <QFile>
#include <QImage>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>

#include <iostream>

namespace {

int g_passed = 0;

#define CHECK(cond)                                                                                \
    do {                                                                                           \
        if (!(cond)) {                                                                             \
            std::cerr << "[FAIL] " << __FILE__ << ":" << __LINE__ << " -> " << #cond << std::endl; \
            return 1;                                                                              \
        }                                                                                          \
        ++g_passed;                                                                                \
    } while (0)

} // namespace

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("GoldPriceBarLiteTest"));
    QApplication::setApplicationName(QStringLiteral("GoldPriceBarLitePublishTest"));

    QTemporaryDir tempDir;
    CHECK(tempDir.isValid());
    struct DbGuard { ~DbGuard() { AgentService::instance().closeDatabase(); } } dbGuard;
    AppSettings::instance().setDatabaseDir(tempDir.path());
    AppSettings::instance().setXaiApiKey(QString());
    Logger::init();
    CHECK(AgentService::instance().init());

    // 1. X 字符预算估算与截断保留 URL 测试
    {
        CHECK(PublishService::estimateXTextLength(QStringLiteral("Hello")) == 5);
        CHECK(PublishService::estimateXTextLength(QStringLiteral("开源")) == 4);
        CHECK(PublishService::estimateXTextLength(QStringLiteral("See https://github.com/acme/demo-repo")) == (4 + 23));

        const QString longText = QString(160, QChar(0x4E2D)) + QStringLiteral(" https://github.com/acme/demo-repo");
        const QString truncated = PublishService::truncateXText(longText, 280);
        CHECK(PublishService::estimateXTextLength(truncated) <= 280);
        CHECK(truncated.contains(QStringLiteral("https://github.com/acme/demo-repo")));
    }

    // 2. 微信公众号 Markdown -> 内联样式 HTML 转换测试
    {
        const QString md = QStringLiteral(
            "## 特性\n"
            "- **高性能** 引擎\n"
            "> 引用提示\n"
            "```cpp\nstd::vector<int> v;\n```\n");
        const QString html = PublishService::markdownToWechatHtml(
            QStringLiteral("测试 <标题>"), md, QStringLiteral("https://github.com/acme/demo"));
        CHECK(html.contains(QStringLiteral("&lt;标题&gt;")));
        CHECK(html.contains(QStringLiteral("std::vector&lt;int&gt; v;")));
        CHECK(html.contains(QStringLiteral("<strong>高性能</strong>")));
        CHECK(html.contains(QStringLiteral("https://github.com/acme/demo")));
    }

    // 3. 降级多平台文案 + JSON 解析测试
    {
        QVariantMap item;
        item[QStringLiteral("sourceType")] = QStringLiteral("github_project");
        item[QStringLiteral("sourceId")] = QStringLiteral("acme/fast-ai");
        item[QStringLiteral("title")] = QStringLiteral("acme/fast-ai");
        item[QStringLiteral("url")] = QStringLiteral("https://github.com/acme/fast-ai");
        item[QStringLiteral("language")] = QStringLiteral("Rust");
        item[QStringLiteral("stars")] = 3210;
        item[QStringLiteral("summary")] = QStringLiteral("轻量级 Rust 推理引擎，支持本地部署与并发调度。");

        const QVariantMap fb = PublishService::buildFallbackDrafts(item);
        CHECK(!fb.value(QStringLiteral("wechat")).toMap().value(QStringLiteral("title")).toString().isEmpty());
        CHECK(!fb.value(QStringLiteral("wechat")).toMap().value(QStringLiteral("desc")).toString().isEmpty());
        CHECK(PublishService::estimateXTextLength(fb.value(QStringLiteral("x")).toMap().value(QStringLiteral("desc")).toString()) <= 280);
        CHECK(!fb.value(QStringLiteral("toutiao")).toMap().value(QStringLiteral("body")).toString().isEmpty());
        CHECK(fb.value(QStringLiteral("douyin")).toMap().value(QStringLiteral("slides")).toStringList().size() >= 3);

        const QString aiJson = QStringLiteral(
            "```json\n"
            "{"
            "\"wechat\":{\"title\":\"AI 精讲：fast-ai\",\"desc\":\"公众号自动描述\",\"body\":\"公众号正文\"},"
            "\"x\":{\"text\":\"Fast AI in Rust https://github.com/acme/fast-ai #Rust #AI\"},"
            "\"toutiao\":{\"title\":\"头条标题\",\"desc\":\"头条导语\",\"body\":\"头条正文\"},"
            "\"douyin\":{\"title\":\"抖音首图\",\"desc\":\"抖音自动描述 #开源\",\"tags\":[\"#AI\",\"#Rust\"],\"slides\":[\"页1\",\"页2\",\"页3\"]}"
            "}\n```");
        const QVariantMap parsed = PublishService::parseMultiPlatformDraftsJson(aiJson, fb);
        CHECK(parsed.value(QStringLiteral("wechat")).toMap().value(QStringLiteral("desc")).toString() == QStringLiteral("公众号自动描述"));
        CHECK(parsed.value(QStringLiteral("x")).toMap().value(QStringLiteral("desc")).toString().contains(QStringLiteral("#Rust")));
        CHECK(parsed.value(QStringLiteral("douyin")).toMap().value(QStringLiteral("slides")).toStringList().size() == 3);
    }

    // 4. OAuth 1.0a HMAC-SHA1 签名头生成测试
    {
        const QByteArray auth = PublishService::buildOAuth1AuthorizationHeader(
            QStringLiteral("POST"),
            QUrl(QStringLiteral("https://api.twitter.com/2/tweets")),
            QStringLiteral("ckey"), QStringLiteral("csecret"),
            QStringLiteral("tok"), QStringLiteral("toksec"),
            QStringLiteral("fixednonce123"), QStringLiteral("1700000000"));
        CHECK(auth.startsWith("OAuth "));
        CHECK(auth.contains("oauth_consumer_key=\"ckey\""));
        CHECK(auth.contains("oauth_nonce=\"fixednonce123\""));
        CHECK(auth.contains("oauth_signature_method=\"HMAC-SHA1\""));
        CHECK(auth.contains("oauth_timestamp=\"1700000000\""));
        CHECK(auth.contains("oauth_signature=\""));
    }

    // 5. PNG 图文卡片与公众号封面渲染测试
    {
        QVariantMap item;
        item[QStringLiteral("title")] = QStringLiteral("acme/fast-ai");
        item[QStringLiteral("url")] = QStringLiteral("https://github.com/acme/fast-ai");
        item[QStringLiteral("language")] = QStringLiteral("Rust");
        item[QStringLiteral("stars")] = 3210;
        item[QStringLiteral("summary")] = QStringLiteral("高性能 Rust AI 推理框架");

        QVariantMap dyDraft;
        dyDraft[QStringLiteral("title")] = QStringLiteral("Rust 推理新星");
        dyDraft[QStringLiteral("slides")] = QStringList{QStringLiteral("亮点一"), QStringLiteral("亮点二"), QStringLiteral("亮点三")};

        QString coverPath;
        QString outDir;
        const QStringList cards = PublishService::instance().renderVisualCards(item, dyDraft, coverPath, &outDir);
        CHECK(cards.size() == 3);
        CHECK(QFile::exists(coverPath));
        QImage coverImg(coverPath);
        CHECK(!coverImg.isNull() && coverImg.width() == 900 && coverImg.height() == 383);
        QImage cardImg(cards.first());
        CHECK(!cardImg.isNull() && cardImg.width() == 1080 && cardImg.height() == 1440);
    }

    // 6. 数据库发布记录去重更新 + 项目状态关联查询测试
    {
        QVariantMap proj;
        proj[QStringLiteral("repoFullName")] = QStringLiteral("acme/fast-ai");
        proj[QStringLiteral("htmlUrl")] = QStringLiteral("https://github.com/acme/fast-ai");
        proj[QStringLiteral("description")] = QStringLiteral("desc");
        proj[QStringLiteral("aiSummary")] = QStringLiteral("summary");
        proj[QStringLiteral("language")] = QStringLiteral("Rust");
        proj[QStringLiteral("stars")] = 3210;
        CHECK(AgentService::instance().saveDiscoveredProjects(QStringLiteral("agent_test"), {proj}));

        QVariantMap rec1;
        rec1[QStringLiteral("sourceType")] = QStringLiteral("github_project");
        rec1[QStringLiteral("sourceId")] = QStringLiteral("acme/fast-ai");
        rec1[QStringLiteral("platform")] = QStringLiteral("wechat");
        rec1[QStringLiteral("publishMode")] = QStringLiteral("draft");
        rec1[QStringLiteral("status")] = QStringLiteral("DRAFT");
        rec1[QStringLiteral("externalId")] = QStringLiteral("media_1");
        CHECK(AgentService::instance().savePublishRecord(rec1));

        // 同一条目+同平台再次写入应更新而非新增重复行
        rec1[QStringLiteral("status")] = QStringLiteral("SUCCESS");
        CHECK(AgentService::instance().savePublishRecord(rec1));
        const QVariantList recs = AgentService::instance().getPublishRecords(QStringLiteral("github_project"), QStringLiteral("acme/fast-ai"), 10);
        CHECK(recs.size() == 1);
        CHECK(recs.first().toMap().value(QStringLiteral("status")).toString() == QStringLiteral("SUCCESS"));

        const QVariantList projects = AgentService::instance().getDiscoveredProjects(QStringLiteral("agent_test"), 10);
        CHECK(projects.size() == 1);
        const QVariantMap stMap = projects.first().toMap().value(QStringLiteral("publishStatuses")).toMap();
        CHECK(stMap.value(QStringLiteral("wechat")).toMap().value(QStringLiteral("status")).toString() == QStringLiteral("SUCCESS"));
    }

    // 7. Mock HTTP 端到端一键发布测试：微信公众号草稿箱 + X 发推
    {
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        QTcpServer server;
        CHECK(server.listen(QHostAddress::LocalHost, 0));

        bool sawTokenReq = false;
        bool sawUploadReq = false;
        bool sawDraftReq = false;
        bool sawXReq = false;
        QByteArray capturedXAuth;

        QObject::connect(&server, &QTcpServer::newConnection, &server, [&]() {
            while (QTcpSocket *sock = server.nextPendingConnection()) {
                auto bufPtr = std::make_shared<QByteArray>();
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [&, sock, bufPtr]() {
                    bufPtr->append(sock->readAll());
                    const int hdrEnd = bufPtr->indexOf("\r\n\r\n");
                    if (hdrEnd < 0) return;

                    const QByteArray hdrs = bufPtr->left(hdrEnd);
                    int contentLen = 0;
                    for (const QByteArray &line : hdrs.split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            contentLen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (bufPtr->size() < hdrEnd + 4 + contentLen) return;

                    const QByteArray firstLine = hdrs.split('\n').first().trimmed();
                    QByteArray respBody;
                    QByteArray statusLine = "HTTP/1.1 200 OK";

                    if (firstLine.contains("/cgi-bin/token")) {
                        sawTokenReq = true;
                        respBody = R"({"access_token":"wx_mock_token","expires_in":7200})";
                    } else if (firstLine.contains("/cgi-bin/material/add_material")) {
                        sawUploadReq = true;
                        respBody = R"({"media_id":"wx_cover_999","url":"http://mmbiz.qpic.cn/mock"})";
                    } else if (firstLine.contains("/cgi-bin/draft/add")) {
                        sawDraftReq = true;
                        respBody = R"({"media_id":"wx_draft_777"})";
                    } else if (firstLine.contains("/2/tweets")) {
                        sawXReq = true;
                        for (const QByteArray &line : hdrs.split('\n')) {
                            if (line.toLower().startsWith("authorization:")) {
                                capturedXAuth = line.mid(14).trimmed();
                            }
                        }
                        statusLine = "HTTP/1.1 201 Created";
                        respBody = R"({"data":{"id":"199888777666"}})";
                    }

                    const QByteArray httpResp =
                        statusLine + "\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: " + QByteArray::number(respBody.size()) + "\r\n"
                        "Connection: close\r\n\r\n" + respBody;
                    sock->write(httpResp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QTcpSocket::deleteLater);
            }
        });

        const QString base = QStringLiteral("http://127.0.0.1:%1").arg(server.serverPort());
        PublishService::setTestEndpoints(base, base + QStringLiteral("/2/tweets"));

        QVariantMap wxCfg;
        wxCfg[QStringLiteral("appId")] = QStringLiteral("wx123");
        wxCfg[QStringLiteral("appSecret")] = QStringLiteral("sec456");
        wxCfg[QStringLiteral("defaultMode")] = QStringLiteral("draft");
        CHECK(AgentService::instance().savePublishConfig(QStringLiteral("wechat"), wxCfg));

        QVariantMap xCfg;
        xCfg[QStringLiteral("authMode")] = QStringLiteral("oauth1");
        xCfg[QStringLiteral("apiKey")] = QStringLiteral("k1");
        xCfg[QStringLiteral("apiSecret")] = QStringLiteral("s1");
        xCfg[QStringLiteral("accessToken")] = QStringLiteral("t1");
        xCfg[QStringLiteral("accessTokenSecret")] = QStringLiteral("ts1");
        CHECK(AgentService::instance().savePublishConfig(QStringLiteral("x"), xCfg));

        QVariantMap item;
        item[QStringLiteral("sourceType")] = QStringLiteral("github_project");
        item[QStringLiteral("sourceId")] = QStringLiteral("acme/mock-item");
        item[QStringLiteral("title")] = QStringLiteral("acme/mock-item");
        item[QStringLiteral("url")] = QStringLiteral("https://github.com/acme/mock-item");
        item[QStringLiteral("summary")] = QStringLiteral("Mock integration test project");

        const QVariantMap drafts = PublishService::buildFallbackDrafts(item);
        int doneCount = 0;
        QMap<QString, QString> gotStatus;
        QMap<QString, QString> gotExt;

        QEventLoop loop;
        QTimer guard;
        guard.setSingleShot(true);
        QObject::connect(&guard, &QTimer::timeout, &loop, &QEventLoop::quit);
        auto conn = QObject::connect(&PublishService::instance(), &PublishService::platformPublishFinished,
                                     &loop, [&](const QString &reqId, const QString &plat, bool ok, const QString &st, const QString &, const QString &ext) {
            if (reqId == QStringLiteral("pub_mock_1") && ok) {
                gotStatus[plat] = st;
                gotExt[plat] = ext;
                if (++doneCount >= 2) loop.quit();
            }
        });
        guard.start(8000);
        PublishService::instance().publishToPlatforms(
            QStringLiteral("pub_mock_1"), item, drafts, {QStringLiteral("wechat"), QStringLiteral("x")});
        loop.exec();
        QObject::disconnect(conn);

        CHECK(sawTokenReq && sawUploadReq && sawDraftReq && sawXReq);
        CHECK(capturedXAuth.startsWith("OAuth "));
        CHECK(gotStatus.value(QStringLiteral("wechat")) == QStringLiteral("DRAFT"));
        CHECK(gotExt.value(QStringLiteral("wechat")) == QStringLiteral("wx_draft_777"));
        CHECK(gotStatus.value(QStringLiteral("x")) == QStringLiteral("SUCCESS"));
        CHECK(gotExt.value(QStringLiteral("x")) == QStringLiteral("199888777666"));

        const QVariantMap savedStatus = AgentService::instance().getPublishStatusMap(QStringLiteral("github_project"), QStringLiteral("acme/mock-item"));
        CHECK(savedStatus.value(QStringLiteral("wechat")).toMap().value(QStringLiteral("externalId")).toString() == QStringLiteral("wx_draft_777"));
        CHECK(savedStatus.value(QStringLiteral("x")).toMap().value(QStringLiteral("externalId")).toString() == QStringLiteral("199888777666"));

        PublishService::setTestEndpoints(QString(), QString());
    }

    AgentService::instance().closeDatabase();
    std::cout << "ALL PUBLISH TESTS PASSED (" << g_passed << " assertions)" << std::endl;
    return 0;
}
