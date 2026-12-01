#include "AgentService.h"
#include "AgentAiService.h"
#include "AppSettings.h"
#include "Logger.h"

#include <QApplication>
#include <QEventLoop>
#include <QJsonArray>
#include <QJsonDocument>
#include <QJsonObject>
#include <QNetworkProxy>
#include <QTcpServer>
#include <QTcpSocket>
#include <QTemporaryDir>
#include <QTimer>
#include <QSqlDatabase>
#include <QSqlQuery>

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
    QApplication::setApplicationName(QStringLiteral("GoldPriceBarLiteAgentTest"));

    QTemporaryDir tempDir;
    CHECK(tempDir.isValid());
    AppSettings::instance().setDatabaseDir(tempDir.path());
    AppSettings::instance().setXaiApiKey(QString()); // 确保测试不触发外网 LLM 请求
    Logger::init();

    // 1. 调度时间计算测试
    {
        const QDateTime thuMorning(QDate(2026, 11, 26), QTime(9, 30, 0)); // Thursday
        const QDateTime nextSameDay = AgentService::calculateNextRun(QStringLiteral("10:00"), thuMorning, false);
        CHECK(nextSameDay == QDateTime(QDate(2026, 11, 26), QTime(10, 0, 0)));

        const QDateTime friAfter(QDate(2026, 11, 27), QTime(10, 5, 0)); // Friday
        const QDateTime nextWorkday = AgentService::calculateNextRun(QStringLiteral("workday@10:00"), friAfter, true);
        CHECK(nextWorkday == QDateTime(QDate(2026, 11, 30), QTime(10, 0, 0))); // 跳过周六周日到周一

        const QDateTime nextInt = AgentService::calculateNextRun(QStringLiteral("interval:30"), thuMorning, false);
        CHECK(nextInt == thuMorning.addSecs(30 * 60));

        const QDateTime nextHours = AgentService::calculateNextRun(QStringLiteral("every_2h"), thuMorning, false);
        CHECK(nextHours == thuMorning.addSecs(2 * 3600));

        const QDateTime badTime = AgentService::calculateNextRun(QStringLiteral("25:99"), thuMorning, false);
        CHECK(badTime.isValid());
    }

    // 2. GitHub 开源检索意图识别
    {
        CHECK(AgentService::looksLikeGithubDiscoveryIntent(
            QStringLiteral("查找开源项目"),
            QStringLiteral("查找最近一周内热度比较高的相关项目，给我整理github的路径，总结该项目的功能，相同项目只需要提醒一遍，将信息写入到数据库，同步弹出提示")));
        CHECK(!AgentService::looksLikeGithubDiscoveryIntent(
            QStringLiteral("健康喝水提醒"),
            QStringLiteral("记得喝温水活动肩颈")));
        CHECK(!AgentService::looksLikeGithubDiscoveryIntent(
            QStringLiteral("C++ 总结"),
            QStringLiteral("总结智能指针底层原理")));

        CHECK(AgentService::extractKeywordsFromPrompt(
            QStringLiteral("查找开源项目"),
            QStringLiteral("查找最近一周内热度比较高的AI相关项目")) == QStringLiteral("AI, LLM, agent"));
        CHECK(AgentService::extractKeywordsFromPrompt(
            QStringLiteral("Rust/C++雷达"),
            QStringLiteral("关注 Rust 和 C++ 项目")) == QStringLiteral("C++, Rust"));
        CHECK(AgentService::extractKeywordsFromPrompt(
            QStringLiteral("查找开源项目"),
            QStringLiteral("查找最近一周内热度比较高的相关项目")).isEmpty());
    }

    // 3. GitHub Search Query 构建
    {
        const QDate ref(2026, 12, 1);
        const QString qEmpty = AgentService::buildGithubSearchQuery(QString(), 7, false, ref);
        CHECK(qEmpty.contains(QStringLiteral("created:>=2026-11-24")));
        CHECK(qEmpty.contains(QStringLiteral("stars:>=20")));
        CHECK(qEmpty.contains(QStringLiteral("fork:false")));
        CHECK(qEmpty.contains(QStringLiteral("archived:false")));

        const QString qKw = AgentService::buildGithubSearchQuery(QStringLiteral("C++, Rust, AI agent"), 7, false, ref);
        CHECK(qKw.contains(QStringLiteral("(C++ OR Rust OR \"AI agent\")")));
        CHECK(qKw.contains(QStringLiteral("created:>=2026-11-24")));

        const QString qFallback = AgentService::buildGithubSearchQuery(QStringLiteral("Rust"), 7, true, ref);
        CHECK(qFallback.contains(QStringLiteral("pushed:>=2026-11-24")));
        CHECK(qFallback.contains(QStringLiteral("created:>=2026-11-01")));
        CHECK(qFallback.contains(QStringLiteral("stars:>=30")));
    }

    // 4. GitHub JSON 响应解析（过滤 fork/archived）
    {
        const QByteArray json = R"({
            "total_count": 3,
            "items": [
                {
                    "full_name": "acme/super-agent",
                    "html_url": "https://github.com/acme/super-agent",
                    "description": "Fast autonomous agent framework",
                    "language": "Rust",
                    "stargazers_count": 1520,
                    "forks_count": 110,
                    "topics": ["agent", "rust", "llm"],
                    "created_at": "2026-11-28T10:00:00Z",
                    "fork": false,
                    "archived": false
                },
                {
                    "full_name": "someone/forked-repo",
                    "html_url": "https://github.com/someone/forked-repo",
                    "description": "A fork",
                    "language": "C++",
                    "stargazers_count": 999,
                    "fork": true,
                    "archived": false
                },
                {
                    "full_name": "someone/archived-repo",
                    "html_url": "https://github.com/someone/archived-repo",
                    "description": "Archived",
                    "language": "C++",
                    "stargazers_count": 500,
                    "fork": false,
                    "archived": true
                }
            ]
        })";
        const auto repos = AgentService::parseGithubSearchResponse(json);
        CHECK(repos.size() == 1);
        CHECK(repos.first().value(QStringLiteral("repoFullName")).toString() == QStringLiteral("acme/super-agent"));
        CHECK(repos.first().value(QStringLiteral("stars")).toInt() == 1520);
        CHECK(repos.first().value(QStringLiteral("topics")).toString() == QStringLiteral("agent, rust, llm"));
    }

    // 5. AI 项目总结 JSON 解析与降级总结
    {
        const QString fenced = QStringLiteral(
            "好的，以下是总结：\n```json\n"
            "[{\"full_name\": \"Acme/Super-Agent\", \"summary\": \"基于 Rust 的高性能自主智能体框架。\"}]\n"
            "```");
        const auto parsed = AgentService::parseAiProjectSummariesJson(fenced);
        CHECK(parsed.size() == 1);
        CHECK(parsed.value(QStringLiteral("acme/super-agent")) == QStringLiteral("基于 Rust 的高性能自主智能体框架。"));

        QVariantMap repo;
        repo[QStringLiteral("description")] = QStringLiteral("Lightweight SQLite vector search");
        repo[QStringLiteral("language")] = QStringLiteral("C++");
        repo[QStringLiteral("stars")] = 320;
        const QString fb = AgentService::formatFallbackProjectSummary(repo);
        CHECK(fb.contains(QStringLiteral("Lightweight SQLite vector search")));
        CHECK(fb.contains(QStringLiteral("C++")));
        CHECK(fb.contains(QStringLiteral("320")));
    }

    // 6. AgentAiService 辅助函数测试
    {
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("gemini"), QStringLiteral("grok-2")) == QStringLiteral("gemini-2.5-flash"));
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("gemini"), QStringLiteral("gemini-3.5-flash-lite")) == QStringLiteral("gemini-3.5-flash-lite"));
        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("deepseek"), QStringLiteral("deepseek-chat"), QStringLiteral("k"), QString()).toString()
              == QStringLiteral("https://api.deepseek.com/chat/completions"));
        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("custom"), QStringLiteral("m"), QStringLiteral("k"), QStringLiteral("http://localhost:8080/v1/chat/completions")).toString()
              == QStringLiteral("http://localhost:8080/v1/chat/completions"));

        QString outText, outErr;
        const QByteArray geminiOk = R"({"candidates":[{"content":{"parts":[{"text":"测试回答内容"}]}}]})";
        CHECK(AgentAiService::parseGeminiResponseText(geminiOk, outText, outErr));
        CHECK(outText == QStringLiteral("测试回答内容"));

        const QByteArray oaiErr = R"({"error":{"message":"Invalid key"}})";
        CHECK(!AgentAiService::parseOpenAiResponseText(QStringLiteral("openai"), oaiErr, outText, outErr));
        CHECK(outErr.contains(QStringLiteral("Invalid key")));
    }

    // 7. 预置遗留 reminder 任务 -> init() 自动迁移 -> 去重入库 -> 删改查测试
    {
        const QString dbFile = QDir(tempDir.path()).filePath(QStringLiteral("automation_agents.db"));
        {
            QSqlDatabase seedDb = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), QStringLiteral("seed_legacy_conn"));
            seedDb.setDatabaseName(dbFile);
            CHECK(seedDb.open());
            QSqlQuery sq(seedDb);
            CHECK(sq.exec(QStringLiteral(
                "CREATE TABLE automation_agents ("
                "id TEXT PRIMARY KEY, name TEXT NOT NULL, agent_type TEXT NOT NULL, schedule_rule TEXT NOT NULL,"
                "enabled INTEGER NOT NULL DEFAULT 1, content_json TEXT NOT NULL, last_run TEXT, next_run TEXT, created_at TEXT NOT NULL);")));
            sq.prepare(QStringLiteral(
                "INSERT INTO automation_agents VALUES (:id, :name, :type, :rule, 1, :content, NULL, '2026-12-01 10:00:00', '2026-11-18 15:22:39');"));
            sq.bindValue(QStringLiteral(":id"), QStringLiteral("agent_mwlsjmg8"));
            sq.bindValue(QStringLiteral(":name"), QStringLiteral("查找开源项目"));
            sq.bindValue(QStringLiteral(":type"), QStringLiteral("reminder"));
            sq.bindValue(QStringLiteral(":rule"), QStringLiteral("workday@10:00"));
            sq.bindValue(QStringLiteral(":content"), QStringLiteral("{\"message\":\"查找最近一周内热度比较高的相关项目，给我整理github的路径，总结该项目的功能，相同项目只需要提醒一遍，将信息写入到数据库，同步弹出提示\",\"prompt\":\"查找最近一周内热度比较高的相关项目，给我整理github的路径，总结该项目的功能，相同项目只需要提醒一遍，将信息写入到数据库，同步弹出提示\",\"skip_weekends\":true}"));
            CHECK(sq.exec());
            seedDb.close();
        }
        QSqlDatabase::removeDatabase(QStringLiteral("seed_legacy_conn"));

        CHECK(AgentService::instance().init());

        // 验证旧任务已被自动迁移为 ai_agent + github_trending
        const AgentTask migrated = AgentService::instance().getTask(QStringLiteral("agent_mwlsjmg8"));
        CHECK(migrated.type == QStringLiteral("ai_agent"));
        CHECK(migrated.content.value(QStringLiteral("task_mode")).toString() == QStringLiteral("github_trending"));
        CHECK(migrated.scheduleRule == QStringLiteral("workday@10:00"));

        // 验证写入项目表与严格大小写不敏感去重
        QVariantMap p1;
        p1[QStringLiteral("repoFullName")] = QStringLiteral("OwnerA/RepoOne");
        p1[QStringLiteral("htmlUrl")] = QStringLiteral("https://github.com/OwnerA/RepoOne");
        p1[QStringLiteral("description")] = QStringLiteral("First repo");
        p1[QStringLiteral("aiSummary")] = QStringLiteral("第一个测试项目");
        p1[QStringLiteral("language")] = QStringLiteral("C++");
        p1[QStringLiteral("stars")] = 1000;

        QVariantMap p2;
        p2[QStringLiteral("repoFullName")] = QStringLiteral("OwnerB/RepoTwo");
        p2[QStringLiteral("htmlUrl")] = QStringLiteral("https://github.com/OwnerB/RepoTwo");
        p2[QStringLiteral("description")] = QStringLiteral("Second repo");
        p2[QStringLiteral("aiSummary")] = QStringLiteral("第二个测试项目");
        p2[QStringLiteral("language")] = QStringLiteral("Rust");
        p2[QStringLiteral("stars")] = 800;

        CHECK(AgentService::instance().saveDiscoveredProjects(QStringLiteral("agent_mwlsjmg8"), {p1, p2}));
        CHECK(AgentService::instance().hasDiscoveredProject(QStringLiteral("agent_mwlsjmg8"), QStringLiteral("ownera/repoone")));
        CHECK(!AgentService::instance().hasDiscoveredProject(QStringLiteral("other_agent"), QStringLiteral("OwnerA/RepoOne")));

        QVariantMap p1DiffCase = p1;
        p1DiffCase[QStringLiteral("repoFullName")] = QStringLiteral("ownera/repoone");
        QVariantMap p3 = p2;
        p3[QStringLiteral("repoFullName")] = QStringLiteral("OwnerC/RepoThree");
        p3[QStringLiteral("htmlUrl")] = QStringLiteral("https://github.com/OwnerC/RepoThree");
        QVariantMap p3Dup = p3;
        p3Dup[QStringLiteral("repoFullName")] = QStringLiteral("ownerc/repothree");
        QVariantMap p4 = p2;
        p4[QStringLiteral("repoFullName")] = QStringLiteral("OwnerD/RepoFour");
        p4[QStringLiteral("htmlUrl")] = QStringLiteral("https://github.com/OwnerD/RepoFour");

        const auto unnotified = AgentService::instance().filterUnnotifiedProjects(
            QStringLiteral("agent_mwlsjmg8"), {p1DiffCase, p2, p3, p3Dup, p4}, 5);
        CHECK(unnotified.size() == 2);
        CHECK(unnotified.at(0).value(QStringLiteral("repoFullName")).toString() == QStringLiteral("OwnerC/RepoThree"));
        CHECK(unnotified.at(1).value(QStringLiteral("repoFullName")).toString() == QStringLiteral("OwnerD/RepoFour"));

        const auto savedList = AgentService::instance().getDiscoveredProjects(QStringLiteral("agent_mwlsjmg8"), 50);
        CHECK(savedList.size() == 2);
        const int firstId = savedList.first().toMap().value(QStringLiteral("id")).toInt();
        CHECK(AgentService::instance().deleteDiscoveredProject(firstId));
        CHECK(AgentService::instance().getDiscoveredProjects(QStringLiteral("agent_mwlsjmg8"), 50).size() == 1);
        CHECK(AgentService::instance().clearDiscoveredProjects(QStringLiteral("agent_mwlsjmg8")));
        CHECK(AgentService::instance().getDiscoveredProjects(QStringLiteral("agent_mwlsjmg8"), 50).isEmpty());
    }

    // 8. 异步命令任务执行测试
    {
        AgentTask cmdTask;
        cmdTask.id = QStringLiteral("cmd_test_1");
        cmdTask.name = QStringLiteral("Echo Test");
        cmdTask.type = QStringLiteral("command");
        cmdTask.scheduleRule = QStringLiteral("10:00");
        cmdTask.enabled = true;
        cmdTask.content[QStringLiteral("command")] = QStringLiteral("cmd /c echo agent_ok_123");
        CHECK(AgentService::instance().saveTask(cmdTask));

        QVariantMap received;
        QEventLoop loop;
        QTimer guardTimer;
        guardTimer.setSingleShot(true);
        QObject::connect(&guardTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
        auto conn = QObject::connect(&AgentService::instance(), &AgentService::agentTriggered,
                                     &loop, [&](const QVariantMap &notif) {
            if (notif.value(QStringLiteral("agentId")).toString() == QStringLiteral("cmd_test_1")) {
                received = notif;
                loop.quit();
            }
        });
        guardTimer.start(5000);
        AgentService::instance().runTaskNow(QStringLiteral("cmd_test_1"));
        loop.exec();
        QObject::disconnect(conn);

        CHECK(received.value(QStringLiteral("summary")).toString().contains(QStringLiteral("agent_ok_123")));
    }

    // 9. 端到端 Mock GitHub HTTP 检索 + 写库 + 第二次同项目严格去重跳过测试
    {
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        QTcpServer mockServer;
        CHECK(mockServer.listen(QHostAddress::LocalHost, 0));

        const QByteArray mockBody = R"({
            "total_count": 2,
            "items": [
                {
                    "full_name": "demo/fast-cpp-radar",
                    "html_url": "https://github.com/demo/fast-cpp-radar",
                    "description": "High-performance C++ observability tool",
                    "language": "C++",
                    "stargazers_count": 2345,
                    "forks_count": 120,
                    "topics": ["cpp", "observability"],
                    "created_at": "2026-11-28T08:00:00Z",
                    "fork": false,
                    "archived": false
                },
                {
                    "full_name": "demo/rust-mini-db",
                    "html_url": "https://github.com/demo/rust-mini-db",
                    "description": "Embedded transactional key-value engine in Rust",
                    "language": "Rust",
                    "stargazers_count": 1890,
                    "forks_count": 88,
                    "topics": ["rust", "database"],
                    "created_at": "2026-11-27T12:00:00Z",
                    "fork": false,
                    "archived": false
                }
            ]
        })";

        QObject::connect(&mockServer, &QTcpServer::newConnection, &mockServer, [&mockServer, mockBody]() {
            while (QTcpSocket *sock = mockServer.nextPendingConnection()) {
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, mockBody]() {
                    sock->readAll();
                    const QByteArray resp =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: " + QByteArray::number(mockBody.size()) + "\r\n"
                        "Connection: close\r\n\r\n" + mockBody;
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QTcpSocket::deleteLater);
            }
        });

        AgentService::setGithubSearchEndpointForTest(
            QStringLiteral("http://127.0.0.1:%1/search/repositories").arg(mockServer.serverPort()));

        // 确保 max_results=2，避免触发 secondary fallback 请求混淆统计
        AgentTask radarTask = AgentService::instance().getTask(QStringLiteral("agent_mwlsjmg8"));
        radarTask.content[QStringLiteral("max_results")] = 2;
        CHECK(AgentService::instance().saveTask(radarTask));

        // 第一次执行：应写入 2 条项目并发出包含 projects 的弹窗信号
        QVariantMap firstNotif;
        {
            QEventLoop loop;
            QTimer timer;
            timer.setSingleShot(true);
            QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
            auto c = QObject::connect(&AgentService::instance(), &AgentService::agentTriggered,
                                      &loop, [&](const QVariantMap &n) {
                if (n.value(QStringLiteral("agentId")).toString() == QStringLiteral("agent_mwlsjmg8")) {
                    firstNotif = n;
                    loop.quit();
                }
            });
            timer.start(8000);
            AgentService::instance().runTaskNow(QStringLiteral("agent_mwlsjmg8"));
            loop.exec();
            QObject::disconnect(c);
        }
        CHECK(firstNotif.value(QStringLiteral("hasProjects")).toBool());
        CHECK(firstNotif.value(QStringLiteral("projects")).toList().size() == 2);
        CHECK(AgentService::instance().getDiscoveredProjects(QStringLiteral("agent_mwlsjmg8"), 50).size() == 2);

        // 第二次执行（返回相同项目）：应全部去重过滤，数据库保持 2 条不增加，且提示无新项目
        QVariantMap secondNotif;
        {
            QEventLoop loop;
            QTimer timer;
            timer.setSingleShot(true);
            QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
            auto c = QObject::connect(&AgentService::instance(), &AgentService::agentTriggered,
                                      &loop, [&](const QVariantMap &n) {
                if (n.value(QStringLiteral("agentId")).toString() == QStringLiteral("agent_mwlsjmg8")) {
                    secondNotif = n;
                    loop.quit();
                }
            });
            timer.start(8000);
            AgentService::instance().runTaskNow(QStringLiteral("agent_mwlsjmg8"));
            loop.exec();
            QObject::disconnect(c);
        }
        CHECK(!secondNotif.value(QStringLiteral("hasProjects")).toBool());
        CHECK(secondNotif.value(QStringLiteral("title")).toString().contains(QStringLiteral("暂无新的未推送项目")));
        CHECK(AgentService::instance().getDiscoveredProjects(QStringLiteral("agent_mwlsjmg8"), 50).size() == 2);

        // 验证编辑保存不传递 lastRun 时不清空已有执行时间
        AgentTask editWithoutLastRun = AgentService::instance().getTask(QStringLiteral("agent_mwlsjmg8"));
        const QDateTime prevLastRun = editWithoutLastRun.lastRun;
        CHECK(prevLastRun.isValid());
        editWithoutLastRun.lastRun = QDateTime();
        CHECK(AgentService::instance().saveTask(editWithoutLastRun));
        CHECK(AgentService::instance().getTask(QStringLiteral("agent_mwlsjmg8")).lastRun == prevLastRun);

        AgentService::setGithubSearchEndpointForTest(QString());
    }

    AgentService::instance().closeDatabase();
    std::cout << "ALL AGENT TESTS PASSED (" << g_passed << " assertions)" << std::endl;
    return 0;
}
