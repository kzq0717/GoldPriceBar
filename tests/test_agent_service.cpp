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
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickWindow>
#include <QMetaObject>
#include <memory>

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

class TestQmlBridge : public QObject {
    Q_OBJECT
public:
    explicit TestQmlBridge(QObject *parent = nullptr) : QObject(parent) {}

    Q_INVOKABLE QVariantList getAgentTasks() const { return AgentService::instance().allTasksVariant(); }
    Q_INVOKABLE QVariantList getCurriculumCourses(const QString &lang = QString()) const {
        return AgentService::instance().getCurriculumCourses(lang);
    }
    Q_INVOKABLE QVariantMap getCurriculumCourseMeta(const QString &id) const {
        return AgentService::instance().getCurriculumCourseMeta(id);
    }
    Q_INVOKABLE int getCurriculumTotalDaysForAgent(const QString &id) const {
        return AgentService::instance().curriculumTotalDays(id);
    }
    Q_INVOKABLE QVariantMap getCurriculumTopicForAgent(const QString &id, int day) const {
        return AgentService::instance().getCurriculumTopic(id, day);
    }
    Q_INVOKABLE QVariantMap getCurriculumTopic(int day) const {
        return AgentService::instance().getCurriculumTopic(day);
    }
    Q_INVOKABLE bool setCurriculumTaskCourse(const QString &taskId, const QString &courseId, bool reset = true) {
        return AgentService::instance().setCurriculumTaskCourse(taskId, courseId, reset);
    }
    Q_INVOKABLE void setCurriculumDay(const QString &taskId, int day) {
        AgentService::instance().setCurriculumDay(taskId, day);
    }
    Q_INVOKABLE QString getAgentDatabasePath() const { return AgentService::instance().databasePath(); }
    Q_INVOKABLE QStringList getNoteFiles() const { return AgentService::instance().getNoteFiles(); }
    Q_INVOKABLE QString getNoteContent(const QString &f) const { return AgentService::instance().getNoteContent(f); }
    Q_INVOKABLE QVariantList getDiscoveredProjects(const QString &a = QString(), int l = 100) const {
        return AgentService::instance().getDiscoveredProjects(a, l);
    }
    Q_INVOKABLE QVariantList getAgentExecutionLogs(const QString &a = QString(), int l = 60) const {
        return AgentService::instance().getExecutionLogs(a, l);
    }
    Q_INVOKABLE QVariantList getPublishRecords(const QString &st = QString(), const QString &sid = QString(), int l = 100) const {
        return AgentService::instance().getPublishRecords(st, sid, l);
    }
    Q_INVOKABLE QVariantMap getAllPublishConfigs() const { return AgentService::instance().getAllPublishConfigs(); }
    Q_INVOKABLE int estimateXLength(const QString &) const { return 0; }

signals:
    void requestShowAgentWindow();
    void requestCloseAgentWindow();
    void agentTasksUpdated();
    void curriculumsUpdated();
    void discoveredProjectsUpdated();
    void agentExecutionLogsUpdated();
    void publishRecordsUpdated();
    void requestOpenPublishDialog(const QVariantMap &item);
    void requestOpenAgentTab(int tabIndex, const QString &agentId);
    void requestOpenNoteInAgentWindow(const QString &fileName);
    void agentNotificationTriggered(const QVariantMap &data);
    void publishDraftsGenerated(const QString &reqId, bool ok, const QVariantMap &drafts, const QString &err);
    void publishCardsGenerated(const QString &reqId, const QStringList &imgs, const QString &cover, const QString &dir);
    void publishPlatformFinished(const QString &reqId, const QString &plat, bool ok, const QString &status, const QString &msg, const QString &ext);
};

int main(int argc, char *argv[]) {
    qputenv("QT_QUICK_CONTROLS_STYLE", "Basic");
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

    // 6. AgentAiService 辅助函数与兼容端点解析测试
    {
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("gemini"), QStringLiteral("grok-2")) == QStringLiteral("gemini-2.5-flash"));
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("gemini"), QStringLiteral("gemini-3.5-flash-lite")) == QStringLiteral("gemini-3.5-flash-lite"));
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("moonshot"), QStringLiteral("kimi-k2.5")) == QStringLiteral("kimi-k2.5"));
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("moonshot"), QStringLiteral("moonshotai/kimi-k3.1-pro")) == QStringLiteral("moonshotai/kimi-k3.1-pro"));
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("nvidia"), QStringLiteral("moonshotai/kimi-k3.1-pro")) == QStringLiteral("moonshotai/kimi-k3.1-pro"));
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("custom"), QStringLiteral("moonshotai/kimi-k3.1-pro")) == QStringLiteral("moonshotai/kimi-k3.1-pro"));
        CHECK(AgentAiService::resolveModelForProvider(QStringLiteral("openai"), QStringLiteral("o3-mini")) == QStringLiteral("o3-mini"));

        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("deepseek"), QStringLiteral("deepseek-chat"), QStringLiteral("k"), QString()).toString()
              == QStringLiteral("https://api.deepseek.com/chat/completions"));
        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("nvidia"), QStringLiteral("moonshotai/kimi-k3.1-pro"), QStringLiteral("k"), QString()).toString()
              == QStringLiteral("https://integrate.api.nvidia.com/v1/chat/completions"));
        CHECK(!AgentAiService::resolveEndpointUrl(QStringLiteral("custom"), QStringLiteral("m"), QStringLiteral("k"), QString()).isValid());
        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("custom"), QStringLiteral("m"), QStringLiteral("k"), QStringLiteral("http://localhost:8080/v1/chat/completions")).toString()
              == QStringLiteral("http://localhost:8080/v1/chat/completions"));
        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("custom"), QStringLiteral("m"), QStringLiteral("k"), QStringLiteral("https://integrate.api.nvidia.com/v1/")).toString()
              == QStringLiteral("https://integrate.api.nvidia.com/v1/chat/completions"));
        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("custom"), QStringLiteral("m"), QStringLiteral("k"), QStringLiteral("http://localhost:11434")).toString()
              == QStringLiteral("http://localhost:11434/v1/chat/completions"));
        CHECK(AgentAiService::resolveEndpointUrl(QStringLiteral("gemini"), QStringLiteral("gemini-2.5-flash"), QStringLiteral("k"), QStringLiteral("https://gemini-proxy.example.com/v1beta")).toString()
              == QStringLiteral("https://gemini-proxy.example.com/v1beta/models/gemini-2.5-flash:generateContent?key=k"));

        CHECK(AgentAiService::resolveModelsEndpointUrl(QStringLiteral("custom"), QStringLiteral("k"), QStringLiteral("https://integrate.api.nvidia.com/v1/chat/completions")).toString()
              == QStringLiteral("https://integrate.api.nvidia.com/v1/models"));
        CHECK(AgentAiService::resolveModelsEndpointUrl(QStringLiteral("custom"), QStringLiteral("k"), QStringLiteral("http://localhost:11434")).toString()
              == QStringLiteral("http://localhost:11434/v1/models"));
        CHECK(AgentAiService::resolveModelsEndpointUrl(QStringLiteral("nvidia"), QStringLiteral("k"), QString()).toString()
              == QStringLiteral("https://integrate.api.nvidia.com/v1/models"));

        QStringList parsedModels;
        QString parseModelErr;
        const QByteArray oaiModelsJson = R"({"data":[{"id":"moonshotai/kimi-k3.1-pro"},{"id":"deepseek-ai/deepseek-r1"}]})";
        CHECK(AgentAiService::parseModelListResponse(QStringLiteral("custom"), oaiModelsJson, parsedModels, parseModelErr));
        CHECK(parsedModels.size() == 2);
        CHECK(parsedModels.contains(QStringLiteral("moonshotai/kimi-k3.1-pro")));

        QString outText, outErr;
        const QByteArray geminiOk = R"({"candidates":[{"content":{"parts":[{"thought":true,"text":"内部思考"},{"text":"测试回答内容"}]}}]})";
        CHECK(AgentAiService::parseGeminiResponseText(geminiOk, outText, outErr));
        CHECK(outText == QStringLiteral("测试回答内容"));

        const QByteArray oaiArrayContent = R"({"choices":[{"message":{"content":[{"type":"text","text":"Kimi3 回答"}]}}]})";
        CHECK(AgentAiService::parseOpenAiResponseText(QStringLiteral("custom"), oaiArrayContent, outText, outErr));
        CHECK(outText == QStringLiteral("Kimi3 回答"));

        const QByteArray oaiErr = R"({"error":{"message":"Invalid key"}})";
        CHECK(!AgentAiService::parseOpenAiResponseText(QStringLiteral("openai"), oaiErr, outText, outErr));
        CHECK(outErr.contains(QStringLiteral("Invalid key")));

        const QByteArray nimOverload = R"({"message":"Service temporarily overloaded","type":"Overloaded","code":529})";
        CHECK(AgentAiService::extractApiErrorMessage(nimOverload) == QStringLiteral("Service temporarily overloaded"));
        const QString msg529 = AgentAiService::formatNetworkErrorMessage(
            QStringLiteral("nvidia"), QStringLiteral("moonshotai/kimi-k3.1-pro"),
            QNetworkReply::UnknownNetworkError, QStringLiteral("Host overloaded"), 529, 35000, 45000, nimOverload);
        CHECK(msg529.contains(QStringLiteral("529")));
        CHECK(msg529.contains(QStringLiteral("Service temporarily overloaded")));

        const QString msgTimeout = AgentAiService::formatNetworkErrorMessage(
            QStringLiteral("nvidia"), QStringLiteral("moonshotai/kimi-k3.1-pro"),
            QNetworkReply::OperationCanceledError, QStringLiteral("Operation canceled"), 0, 45002, 45000, QByteArray());
        CHECK(msgTimeout.contains(QStringLiteral("超时")));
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

            // 同时预置一个已学完的旧版 Rust 课程任务，验证升级后保留进度且自动补全 course_id
            sq.prepare(QStringLiteral(
                "INSERT INTO automation_agents VALUES (:id, :name, :type, :rule, 1, :content, NULL, '2026-12-01 09:30:00', '2026-11-04 10:00:00');"));
            sq.bindValue(QStringLiteral(":id"), QStringLiteral("agent_rust_legacy"));
            sq.bindValue(QStringLiteral(":name"), QStringLiteral("Rust"));
            sq.bindValue(QStringLiteral(":type"), QStringLiteral("curriculum"));
            sq.bindValue(QStringLiteral(":rule"), QStringLiteral("workday@9:30"));
            sq.bindValue(QStringLiteral(":content"), QStringLiteral("{\"current_day\":31,\"total_days\":30,\"skip_weekends\":true}"));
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

    // 10. 全局统一 AI 模型配置 + Mock OpenAI 兼容端点 (Kimi 3) 端到端请求测试
    {
        QNetworkProxy::setApplicationProxy(QNetworkProxy(QNetworkProxy::NoProxy));
        QTcpServer aiMockServer;
        CHECK(aiMockServer.listen(QHostAddress::LocalHost, 0));

        QByteArray capturedRequest;
        QObject::connect(&aiMockServer, &QTcpServer::newConnection, &aiMockServer, [&aiMockServer, &capturedRequest]() {
            while (QTcpSocket *sock = aiMockServer.nextPendingConnection()) {
                QObject::connect(sock, &QTcpSocket::readyRead, sock, [sock, &capturedRequest]() {
                    capturedRequest.append(sock->readAll());
                    const int hdrEnd = capturedRequest.indexOf("\r\n\r\n");
                    if (hdrEnd < 0) return;
                    const QByteArray hdrs = capturedRequest.left(hdrEnd);
                    int contentLen = 0;
                    for (const QByteArray &line : hdrs.split('\n')) {
                        if (line.toLower().startsWith("content-length:")) {
                            contentLen = line.mid(15).trimmed().toInt();
                        }
                    }
                    if (capturedRequest.size() < hdrEnd + 4 + contentLen) return;

                    const QByteArray respBody = R"({"choices":[{"message":{"content":"MOCK_KIMI3_OK"}}]})";
                    const QByteArray resp =
                        "HTTP/1.1 200 OK\r\n"
                        "Content-Type: application/json\r\n"
                        "Content-Length: " + QByteArray::number(respBody.size()) + "\r\n"
                        "Connection: close\r\n\r\n" + respBody;
                    sock->write(resp);
                    sock->flush();
                    sock->disconnectFromHost();
                });
                QObject::connect(sock, &QTcpSocket::disconnected, sock, &QTcpSocket::deleteLater);
            }
        });

        auto &settings = AppSettings::instance();
        settings.setLlmProvider(QStringLiteral("custom"));
        settings.setLlmCustomEndpoint(QStringLiteral("http://127.0.0.1:%1/v1").arg(aiMockServer.serverPort()));
        settings.setXaiModel(QStringLiteral("moonshotai/kimi-k3.1-pro"));
        settings.setXaiApiKey(QStringLiteral("nvapi-mock-key-123"));

        CHECK(AgentAiService::instance().defaultProvider() == QStringLiteral("custom"));
        CHECK(AgentAiService::instance().defaultModel() == QStringLiteral("moonshotai/kimi-k3.1-pro"));
        CHECK(AgentAiService::instance().defaultCustomEndpoint()
              == QStringLiteral("http://127.0.0.1:%1/v1").arg(aiMockServer.serverPort()));

        bool cbOk = false;
        QString cbText, cbProv, cbModel;
        QEventLoop loop;
        QTimer guardTimer;
        guardTimer.setSingleShot(true);
        QObject::connect(&guardTimer, &QTimer::timeout, &loop, &QEventLoop::quit);
        guardTimer.start(5000);

        AgentAiService::instance().sendCompletion(
            QStringLiteral("system test"),
            QStringLiteral("user test"),
            nullptr,
            [&](bool ok, const QString &textOrErr, const QString &prov, const QString &mdl) {
                cbOk = ok;
                cbText = textOrErr;
                cbProv = prov;
                cbModel = mdl;
                loop.quit();
            });
        loop.exec();

        CHECK(cbOk);
        CHECK(cbText == QStringLiteral("MOCK_KIMI3_OK"));
        CHECK(cbProv == QStringLiteral("custom"));
        CHECK(cbModel == QStringLiteral("moonshotai/kimi-k3.1-pro"));
        CHECK(capturedRequest.contains("POST /v1/chat/completions "));
        CHECK(capturedRequest.contains("Authorization: Bearer nvapi-mock-key-123"));
        CHECK(capturedRequest.contains("\"model\":\"moonshotai/kimi-k3.1-pro\""));

        settings.setXaiApiKey(QString());
        settings.setLlmCustomEndpoint(QString());
        settings.setXaiModel(QString());
        settings.setLlmProvider(QStringLiteral("deepseek"));
    }

    // 11. 数据库化多级别课程体系（C++/Rust 初级、中级、高级）存储、迁移与自由切换测试
    {
        // 验证 6 套课程均已写入 SQLite 表 curriculum_courses 与 curriculum_topics（每套 30 天，共 180 条）
        {
            QSqlDatabase db = QSqlDatabase::database(QStringLiteral("gold_agents_conn"));
            QSqlQuery cq(db);
            CHECK(cq.exec(QStringLiteral("SELECT COUNT(*) FROM curriculum_courses;")) && cq.next());
            CHECK(cq.value(0).toInt() == 6);

            QSqlQuery tq(db);
            CHECK(tq.exec(QStringLiteral("SELECT COUNT(*) FROM curriculum_topics;")) && tq.next());
            CHECK(tq.value(0).toInt() == 180);
        }

        const QVariantList allCourses = AgentService::instance().getCurriculumCourses();
        CHECK(allCourses.size() == 6);
        CHECK(AgentService::instance().getCurriculumCourses(QStringLiteral("cpp")).size() == 3);
        CHECK(AgentService::instance().getCurriculumCourses(QStringLiteral("rust")).size() == 3);

        // 验证旧版 Rust 课程已自动补全为 rust_beginner 且不覆盖原有进度 (current_day = 31)
        const AgentTask legacyRust = AgentService::instance().getTask(QStringLiteral("agent_rust_legacy"));
        CHECK(legacyRust.content.value(QStringLiteral("course_id")).toString() == QStringLiteral("rust_beginner"));
        CHECK(legacyRust.content.value(QStringLiteral("current_day")).toInt() == 31);

        // 验证中级/高级课程可正常读取与生成公众号排版
        const QVariantMap cppMidDay1 = AgentService::instance().getCurriculumTopic(QStringLiteral("cpp_intermediate"), 1);
        CHECK(!cppMidDay1.value(QStringLiteral("title")).toString().isEmpty());
        CHECK(cppMidDay1.value(QStringLiteral("title")).toString().contains(QStringLiteral("Rule of Five")));

        const QVariantMap rustAdvDay30 = AgentService::instance().getCurriculumTopic(QStringLiteral("rust_advanced"), 30);
        CHECK(rustAdvDay30.value(QStringLiteral("title")).toString().contains(QStringLiteral("Raft")));

        const QString midSummaryMd = AgentService::instance().getCurriculumWechatSummaryMarkdown(QStringLiteral("cpp_intermediate"));
        CHECK(midSummaryMd.contains(QStringLiteral("中级")));
        CHECK(midSummaryMd.contains(QStringLiteral("Rule of Five")));

        const QString advDayMd = AgentService::instance().getCurriculumDayWechatMarkdown(QStringLiteral("rust_advanced"), 15);
        CHECK(advDayMd.contains(QStringLiteral("Rust 高级")));
        CHECK(advDayMd.contains(QStringLiteral("```rust")));

        // 验证自由切换课程级别（初级 -> 中级 -> 高级）并手动设置天数
        CHECK(AgentService::instance().setCurriculumTaskCourse(QStringLiteral("agent_rust_legacy"), QStringLiteral("rust_intermediate"), true));
        const AgentTask switchedMid = AgentService::instance().getTask(QStringLiteral("agent_rust_legacy"));
        CHECK(switchedMid.content.value(QStringLiteral("course_id")).toString() == QStringLiteral("rust_intermediate"));
        CHECK(switchedMid.content.value(QStringLiteral("course_level")).toString() == QStringLiteral("intermediate"));
        CHECK(switchedMid.content.value(QStringLiteral("current_day")).toInt() == 1);

        // 手动设置天数及边界限制 (0 -> 1, 99 -> 30, 15 -> 15)
        AgentService::instance().setCurriculumDay(QStringLiteral("agent_rust_legacy"), 0);
        CHECK(AgentService::instance().getTask(QStringLiteral("agent_rust_legacy")).content.value(QStringLiteral("current_day")).toInt() == 1);
        AgentService::instance().setCurriculumDay(QStringLiteral("agent_rust_legacy"), 99);
        CHECK(AgentService::instance().getTask(QStringLiteral("agent_rust_legacy")).content.value(QStringLiteral("current_day")).toInt() == 30);
        AgentService::instance().setCurriculumDay(QStringLiteral("agent_rust_legacy"), 15);
        CHECK(AgentService::instance().getTask(QStringLiteral("agent_rust_legacy")).content.value(QStringLiteral("current_day")).toInt() == 15);

        // 切换至高级并执行一次任务，验证通知携带高级元信息与生成对应级别笔记文件
        CHECK(AgentService::instance().setCurriculumTaskCourse(QStringLiteral("agent_rust_legacy"), QStringLiteral("rust_advanced"), true));
        QVariantMap curNotif;
        {
            QEventLoop loop;
            QTimer timer;
            timer.setSingleShot(true);
            QObject::connect(&timer, &QTimer::timeout, &loop, &QEventLoop::quit);
            auto conn = QObject::connect(&AgentService::instance(), &AgentService::agentTriggered,
                                         &loop, [&](const QVariantMap &n) {
                if (n.value(QStringLiteral("agentId")).toString() == QStringLiteral("agent_rust_legacy")) {
                    curNotif = n;
                    loop.quit();
                }
            });
            timer.start(5000);
            AgentService::instance().runTaskNow(QStringLiteral("agent_rust_legacy"));
            loop.exec();
            QObject::disconnect(conn);
        }
        CHECK(curNotif.value(QStringLiteral("courseId")).toString() == QStringLiteral("rust_advanced"));
        CHECK(curNotif.value(QStringLiteral("levelLabel")).toString() == QStringLiteral("高级"));
        CHECK(curNotif.value(QStringLiteral("day")).toInt() == 1);
        CHECK(curNotif.value(QStringLiteral("notePath")).toString().contains(QStringLiteral("Rust_高级")));

        // 验证直接修改数据库中的课程内容，重新从数据库加载后立刻生效（证明运行时数据源为 SQLite）
        QVariantMap editedTopic = AgentService::instance().getCurriculumTopic(QStringLiteral("cpp_beginner"), 1);
        editedTopic[QStringLiteral("title")] = QStringLiteral("DB_OVERRIDE_CPP_DAY1");
        CHECK(AgentService::instance().saveCurriculumTopic(QStringLiteral("cpp_beginner"), editedTopic));
        CHECK(AgentService::instance().getCurriculumTopic(QStringLiteral("cpp_beginner"), 1).value(QStringLiteral("title")).toString()
              == QStringLiteral("DB_OVERRIDE_CPP_DAY1"));

        // 验证自定义无内置大纲任务不误加载 C++ 课程
        AgentTask customCurTask;
        customCurTask.id = QStringLiteral("custom_cur_1");
        customCurTask.name = QStringLiteral("系统设计 30天");
        customCurTask.type = QStringLiteral("curriculum");
        customCurTask.scheduleRule = QStringLiteral("10:00");
        customCurTask.enabled = true;
        customCurTask.content[QStringLiteral("course_id")] = QStringLiteral("custom");
        customCurTask.content[QStringLiteral("current_day")] = 1;
        customCurTask.content[QStringLiteral("total_days")] = 30;
        CHECK(AgentService::instance().saveTask(customCurTask));
        CHECK(AgentService::instance().getCurriculumTopicsForAgent(QStringLiteral("custom_cur_1")).isEmpty());
    }

    // 12. QML 界面组件加载与交互集成测试（级别切换 + 手动输入天数跳转）
    {
        QQmlApplicationEngine engine;
        TestQmlBridge qmlBridge;
        engine.rootContext()->setContextProperty(QStringLiteral("bridge"), &qmlBridge);

        const QString qmlDir = QDir(QStringLiteral(GOLDBAR_SOURCE_DIR)).filePath(QStringLiteral("qml"));
        QQmlComponent cardComp(&engine, QUrl::fromLocalFile(QDir(qmlDir).filePath(QStringLiteral("AgentNotificationCard.qml"))));
        if (cardComp.isError()) {
            for (const auto &e : cardComp.errors()) std::cerr << e.toString().toStdString() << std::endl;
        }
        CHECK(cardComp.status() == QQmlComponent::Ready);
        std::unique_ptr<QObject> cardObj(cardComp.create());
        CHECK(cardObj != nullptr);

        QQmlComponent winComp(&engine, QUrl::fromLocalFile(QDir(qmlDir).filePath(QStringLiteral("AgentWindow.qml"))));
        if (winComp.isError()) {
            for (const auto &e : winComp.errors()) std::cerr << e.toString().toStdString() << std::endl;
        }
        CHECK(winComp.status() == QQmlComponent::Ready);
        std::unique_ptr<QObject> winObj(winComp.create());
        CHECK(winObj != nullptr);

        // 验证课程列表已加载 6 套课程，并可自由切换至 C++ 中级与 Rust 高级
        CHECK(winObj->property("curriculumCourses").toList().size() == 6);
        CHECK(QMetaObject::invokeMethod(winObj.get(), "selectCurriculumCourse",
                                        Q_ARG(QVariant, QStringLiteral("cpp")),
                                        Q_ARG(QVariant, QStringLiteral("intermediate")),
                                        Q_ARG(QVariant, false)));
        CHECK(winObj->property("currentCurriculumAgentId").toString() == QStringLiteral("cpp_intermediate"));
        CHECK(winObj->property("previewDay").toInt() == 1);
        CHECK(winObj->property("previewTopic").toMap().value(QStringLiteral("title")).toString().contains(QStringLiteral("Rule of Five")));

        CHECK(QMetaObject::invokeMethod(winObj.get(), "selectCurriculumCourse",
                                        Q_ARG(QVariant, QStringLiteral("rust")),
                                        Q_ARG(QVariant, QStringLiteral("advanced")),
                                        Q_ARG(QVariant, false)));
        CHECK(winObj->property("currentCurriculumAgentId").toString() == QStringLiteral("rust_advanced"));

        // 查找 previewDayInput 并模拟手动输入 "22" 后提交跳转
        QObject *previewInputObj = winObj->findChild<QObject *>(QStringLiteral("previewDayInput"));
        CHECK(previewInputObj != nullptr);
        previewInputObj->setProperty("text", QStringLiteral("22"));
        CHECK(QMetaObject::invokeMethod(winObj.get(), "commitPreviewDayInput"));
        CHECK(winObj->property("previewDay").toInt() == 22);
        CHECK(winObj->property("previewTopic").toMap().value(QStringLiteral("title")).toString().contains(QStringLiteral("io_uring")));
    }

    AgentService::instance().closeDatabase();
    std::cout << "ALL AGENT TESTS PASSED (" << g_passed << " assertions)" << std::endl;
    return 0;
}

#include "test_agent_service.moc"
