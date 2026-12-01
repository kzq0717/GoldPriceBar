#include "AgentService.h"
#include "AgentAiService.h"
#include "AppSettings.h"
#include "Logger.h"

#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QDir>
#include <QFile>
#include <QFileInfo>
#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonParseError>
#include <QProcess>
#include <QCoreApplication>
#include <QRegularExpression>
#include <QMutexLocker>
#include <QTextStream>
#include <QNetworkRequest>
#include <QNetworkReply>
#include <QUrl>
#include <QUrlQuery>

namespace {

QString g_githubSearchEndpointOverride;

QString extractJsonBlockFromText(const QString &raw) {
    QString text = raw.trimmed();
    // 优先剥离 ```json ... ``` 或 ``` ... ``` 代码块围栏
    static QRegularExpression reFence(QStringLiteral("```(?:json)?\\s*([\\s\\S]*?)\\s*```"),
                                      QRegularExpression::CaseInsensitiveOption);
    const auto m = reFence.match(text);
    if (m.hasMatch()) {
        text = m.captured(1).trimmed();
    }
    const int arrIdx = text.indexOf(QLatin1Char('['));
    const int objIdx = text.indexOf(QLatin1Char('{'));
    if (arrIdx >= 0 && (objIdx < 0 || arrIdx < objIdx)) {
        const int arrEnd = text.lastIndexOf(QLatin1Char(']'));
        if (arrEnd > arrIdx) {
            return text.mid(arrIdx, arrEnd - arrIdx + 1);
        }
    } else if (objIdx >= 0) {
        const int objEnd = text.lastIndexOf(QLatin1Char('}'));
        if (objEnd > objIdx) {
            return text.mid(objIdx, objEnd - objIdx + 1);
        }
    }
    return text;
}

} // namespace

QVariantMap AgentTask::toMap() const {
    QVariantMap m;
    m["id"] = id;
    m["name"] = name;
    m["type"] = type;
    m["scheduleRule"] = scheduleRule;
    m["enabled"] = enabled;
    m["content"] = content;
    m["lastRun"] = lastRun.isValid() ? lastRun.toString("yyyy-MM-dd HH:mm:ss") : QString();
    m["nextRun"] = nextRun.isValid() ? nextRun.toString("yyyy-MM-dd HH:mm:ss") : QString();
    m["createdAt"] = createdAt.isValid() ? createdAt.toString("yyyy-MM-dd HH:mm:ss") : QString();
    return m;
}

AgentTask AgentTask::fromMap(const QVariantMap &map) {
    AgentTask t;
    t.id = map.value("id").toString();
    t.name = map.value("name").toString();
    t.type = map.value("type", "reminder").toString();
    t.scheduleRule = map.value("scheduleRule", "10:00").toString();
    t.enabled = map.value("enabled", true).toBool();
    t.content = map.value("content").toMap();
    if (map.contains("lastRun") && !map.value("lastRun").toString().isEmpty()) {
        t.lastRun = QDateTime::fromString(map.value("lastRun").toString(), "yyyy-MM-dd HH:mm:ss");
    }
    if (map.contains("nextRun") && !map.value("nextRun").toString().isEmpty()) {
        t.nextRun = QDateTime::fromString(map.value("nextRun").toString(), "yyyy-MM-dd HH:mm:ss");
    }
    if (map.contains("createdAt") && !map.value("createdAt").toString().isEmpty()) {
        t.createdAt = QDateTime::fromString(map.value("createdAt").toString(), "yyyy-MM-dd HH:mm:ss");
    } else {
        t.createdAt = QDateTime::currentDateTime();
    }
    return t;
}

AgentService& AgentService::instance() {
    static AgentService inst;
    return inst;
}

AgentService::AgentService(QObject *parent)
    : QObject(parent)
    , m_connectionName(QStringLiteral("gold_agents_conn"))
{
}

AgentService::~AgentService() {
    if (m_tickTimer) {
        m_tickTimer->stop();
    }
    closeDatabase();
}

void AgentService::closeDatabase() {
    QMutexLocker locker(&m_mutex);
    if (!QCoreApplication::instance()) {
        m_dbReady = false;
        return;
    }
    if (QSqlDatabase::contains(m_connectionName)) {
        {
            QSqlDatabase db = QSqlDatabase::database(m_connectionName, false);
            if (db.isOpen()) {
                db.close();
            }
        }
        QSqlDatabase::removeDatabase(m_connectionName);
    }
    m_dbReady = false;
}

bool AgentService::init() {
    QMutexLocker locker(&m_mutex);
    if (!ensureDatabase()) {
        Logger::error(QStringLiteral("AgentService database initialization failed"));
        return false;
    }

    loadCurriculum();
    seedDefaultAgents();
    migrateLegacySmartTasks();

    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }

    if (!m_tickTimer) {
        m_tickTimer = new QTimer(this);
        connect(m_tickTimer, &QTimer::timeout, this, &AgentService::onTick);
        m_tickTimer->start(10000); // 每 10 秒轮询一次
    }
    if (QCoreApplication::instance()) {
        connect(QCoreApplication::instance(), &QCoreApplication::aboutToQuit,
                this, &AgentService::closeDatabase, Qt::UniqueConnection);
    }

    Logger::info(QStringLiteral("AgentService initialized successfully, DB: %1").arg(m_dbPath));
    return true;
}

QString AgentService::learningNotesDir() const {
    const QString base = AppSettings::instance().resolvedDatabaseDir();
    const QString dir = QDir(base).filePath(QStringLiteral("learning_notes"));
    QDir().mkpath(dir);
    return dir;
}

QString AgentService::publishCardsDir() const {
    const QString base = AppSettings::instance().resolvedDatabaseDir();
    const QString dir = QDir(base).filePath(QStringLiteral("publish_cards"));
    QDir().mkpath(dir);
    return dir;
}

bool AgentService::ensureDatabase() {
    const QString dataDir = AppSettings::instance().resolvedDatabaseDir();
    QDir().mkpath(dataDir);
    m_dbPath = QDir(dataDir).filePath(QStringLiteral("automation_agents.db"));

    closeDatabase();

    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    db.setDatabaseName(m_dbPath);
    if (!db.open()) {
        Logger::error(QStringLiteral("Failed to open SQLite database: %1, path: %2")
            .arg(db.lastError().text(), m_dbPath));
        return false;
    }

    QSqlQuery q(db);
    // Agent 主表
    const QString createAgentsTable = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS automation_agents ("
        "  id TEXT PRIMARY KEY,"
        "  name TEXT NOT NULL,"
        "  agent_type TEXT NOT NULL,"
        "  schedule_rule TEXT NOT NULL,"
        "  enabled INTEGER NOT NULL DEFAULT 1,"
        "  content_json TEXT NOT NULL,"
        "  last_run TEXT,"
        "  next_run TEXT,"
        "  created_at TEXT NOT NULL"
        ");"
    );
    if (!q.exec(createAgentsTable)) {
        Logger::error(QStringLiteral("Failed to create automation_agents table: %1").arg(q.lastError().text()));
        return false;
    }

    // Agent 执行日志表
    const QString createLogsTable = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS agent_execution_logs ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  agent_id TEXT NOT NULL,"
        "  executed_at TEXT NOT NULL,"
        "  title TEXT NOT NULL,"
        "  detail TEXT,"
        "  status TEXT NOT NULL"
        ");"
    );
    if (!q.exec(createLogsTable)) {
        Logger::error(QStringLiteral("Failed to create agent_execution_logs table: %1").arg(q.lastError().text()));
        return false;
    }

    // GitHub 开源项目雷达持久化与去重表
    const QString createProjectsTable = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS agent_discovered_projects ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  agent_id TEXT NOT NULL,"
        "  repo_full_name TEXT NOT NULL,"
        "  html_url TEXT NOT NULL,"
        "  description TEXT,"
        "  ai_summary TEXT,"
        "  language TEXT,"
        "  stars INTEGER NOT NULL DEFAULT 0,"
        "  forks INTEGER NOT NULL DEFAULT 0,"
        "  topics TEXT,"
        "  repo_created_at TEXT,"
        "  discovered_at TEXT NOT NULL,"
        "  notified INTEGER NOT NULL DEFAULT 1"
        ");"
    );
    if (!q.exec(createProjectsTable)) {
        Logger::error(QStringLiteral("Failed to create agent_discovered_projects table: %1").arg(q.lastError().text()));
        return false;
    }

    const QString createProjectsIndex = QStringLiteral(
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_discovered_agent_repo "
        "ON agent_discovered_projects(agent_id, repo_full_name COLLATE NOCASE);"
    );
    if (!q.exec(createProjectsIndex)) {
        Logger::error(QStringLiteral("Failed to create idx_discovered_agent_repo: %1").arg(q.lastError().text()));
        return false;
    }

    // 多平台分发记录表（按条目 + 平台唯一去重，支持草稿/重试更新）
    const QString createPublishRecordsTable = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS agent_publish_records ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  source_type TEXT NOT NULL,"
        "  source_id TEXT NOT NULL,"
        "  platform TEXT NOT NULL,"
        "  publish_mode TEXT NOT NULL,"
        "  generated_title TEXT,"
        "  generated_desc TEXT,"
        "  generated_body TEXT,"
        "  external_id TEXT,"
        "  status TEXT NOT NULL,"
        "  error_msg TEXT,"
        "  published_at TEXT NOT NULL"
        ");"
    );
    if (!q.exec(createPublishRecordsTable)) {
        Logger::error(QStringLiteral("Failed to create agent_publish_records table: %1").arg(q.lastError().text()));
        return false;
    }

    const QString createPublishIdx = QStringLiteral(
        "CREATE UNIQUE INDEX IF NOT EXISTS idx_publish_unique "
        "ON agent_publish_records(source_type, source_id, platform);"
    );
    if (!q.exec(createPublishIdx)) {
        Logger::error(QStringLiteral("Failed to create idx_publish_unique: %1").arg(q.lastError().text()));
        return false;
    }

    // 多平台发布配置表（本地保存在 SQLite 中，不提交到代码库）
    const QString createPublishConfigTable = QStringLiteral(
        "CREATE TABLE IF NOT EXISTS agent_publish_configs ("
        "  platform TEXT PRIMARY KEY,"
        "  config_json TEXT NOT NULL,"
        "  updated_at TEXT NOT NULL"
        ");"
    );
    if (!q.exec(createPublishConfigTable)) {
        Logger::error(QStringLiteral("Failed to create agent_publish_configs table: %1").arg(q.lastError().text()));
        return false;
    }

    m_dbReady = true;
    return true;
}

void AgentService::loadCurriculum() {
    m_curriculums.clear();
    m_curriculumTopics.clear();

    auto loadJson = [](const QString &resPath, const QString &fileName) -> QVariantList {
        QVariantList list;
        QString jsonContent;
        QFile resFile(resPath);
        if (resFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
            jsonContent = QString::fromUtf8(resFile.readAll());
            resFile.close();
        } else {
            QString localPath = QDir(QCoreApplication::applicationDirPath()).filePath(fileName);
            QFile localFile(localPath);
            if (!localFile.exists()) {
                localPath = QDir::current().filePath(fileName);
                localFile.setFileName(localPath);
            }
            if (localFile.open(QIODevice::ReadOnly | QIODevice::Text)) {
                jsonContent = QString::fromUtf8(localFile.readAll());
                localFile.close();
            }
        }
        if (!jsonContent.isEmpty()) {
            QJsonDocument doc = QJsonDocument::fromJson(jsonContent.toUtf8());
            if (doc.isObject()) {
                QJsonArray topics = doc.object().value(QStringLiteral("topics")).toArray();
                for (const auto &val : topics) {
                    list.append(val.toObject().toVariantMap());
                }
            }
        }
        return list;
    };

    QVariantList cppList = loadJson(QStringLiteral(":/data/cpp_30days_curriculum.json"), QStringLiteral("data/cpp_30days_curriculum.json"));
    m_curriculumTopics = cppList;
    m_curriculums[QStringLiteral("cpp")] = cppList;
    m_curriculums[QStringLiteral("cpp_daily_master")] = cppList;

    QVariantList rustList = loadJson(QStringLiteral(":/data/rust_30days_curriculum.json"), QStringLiteral("data/rust_30days_curriculum.json"));
    m_curriculums[QStringLiteral("rust")] = rustList;
    m_curriculums[QStringLiteral("rust_master_30days")] = rustList;

    Logger::info(QStringLiteral("Loaded %1 C++ and %2 Rust curriculum topics").arg(cppList.size()).arg(rustList.size()));
}

QVariantList AgentService::getCurriculumTopicsForTask(const AgentTask &task) const {
    if (task.content.contains(QStringLiteral("curriculum_topics"))) {
        QVariantList vl = task.content.value(QStringLiteral("curriculum_topics")).toList();
        if (!vl.isEmpty()) return vl;
    }

    const QString idLower = task.id.toLower();
    const QString nameLower = task.name.toLower();
    const QString msgLower = task.content.value(QStringLiteral("message")).toString().toLower();
    const QString promptLower = task.content.value(QStringLiteral("prompt")).toString().toLower();
    const QString curId = task.content.value(QStringLiteral("curriculum_id")).toString().toLower();

    if (idLower.contains(QStringLiteral("rust")) ||
        nameLower.contains(QStringLiteral("rust")) ||
        msgLower.contains(QStringLiteral("rust")) ||
        promptLower.contains(QStringLiteral("rust")) ||
        curId.contains(QStringLiteral("rust"))) {
        return m_curriculums.value(QStringLiteral("rust"));
    }

    return m_curriculums.value(QStringLiteral("cpp"), m_curriculumTopics);
}

QVariantList AgentService::getCurriculumTopicsForAgent(const QString &agentId) const {
    if (agentId.isEmpty() || agentId == QStringLiteral("cpp_daily_master") || agentId == QStringLiteral("cpp")) {
        return m_curriculums.value(QStringLiteral("cpp"), m_curriculumTopics);
    }
    if (agentId.contains(QStringLiteral("rust"), Qt::CaseInsensitive)) {
        return m_curriculums.value(QStringLiteral("rust"));
    }
    AgentTask t = getTask(agentId);
    if (!t.id.isEmpty()) {
        return getCurriculumTopicsForTask(t);
    }
    return m_curriculumTopics;
}

void AgentService::seedDefaultAgents() {
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.exec(QStringLiteral("SELECT COUNT(*) FROM automation_agents;"));
    if (q.next() && q.value(0).toInt() == 0) {
        // 创建内置 30天 C++ 知识点推送 Agent (每天 10:00)
        AgentTask defaultCpp;
        defaultCpp.id = QStringLiteral("cpp_daily_master");
        defaultCpp.name = QStringLiteral("C++ 30天核心知识阶梯通关");
        defaultCpp.type = QStringLiteral("curriculum");
        defaultCpp.scheduleRule = QStringLiteral("workday@10:00");
        defaultCpp.enabled = true;
        defaultCpp.createdAt = QDateTime::currentDateTime();

        QVariantMap content;
        content["current_day"] = 1;
        content["total_days"] = 30;
        content["repeat_when_finished"] = false;
        content["skip_weekends"] = true;
        defaultCpp.content = content;
        defaultCpp.nextRun = calculateNextRun(defaultCpp.scheduleRule, QDateTime::currentDateTime(), true);

        saveTask(defaultCpp);
        Logger::info(QStringLiteral("Seeded default Agent: %1 scheduled at %2")
            .arg(defaultCpp.name, defaultCpp.scheduleRule));
    }
}

void AgentService::migrateLegacySmartTasks() {
    // 兼容历史版本的“智能任务/定时提醒”：若用户按旧版引导创建了带 GitHub/开源检索指令的 reminder 任务，
    // 自动升级为具备真实联网检索 + AI 总结 + 入库去重能力的 ai_agent (github_trending) 任务。
    const QVector<AgentTask> tasks = allTasks();
    for (AgentTask t : tasks) {
        if (t.type != QStringLiteral("reminder")) {
            continue;
        }
        QString prompt = t.content.value(QStringLiteral("prompt")).toString().trimmed();
        if (prompt.isEmpty()) {
            prompt = t.content.value(QStringLiteral("message")).toString().trimmed();
        }
        if (looksLikeGithubDiscoveryIntent(t.name, prompt)) {
            t.type = QStringLiteral("ai_agent");
            t.content[QStringLiteral("task_mode")] = QStringLiteral("github_trending");
            if (!t.content.contains(QStringLiteral("lookback_days"))) {
                t.content[QStringLiteral("lookback_days")] = 7;
            }
            if (!t.content.contains(QStringLiteral("max_results"))) {
                t.content[QStringLiteral("max_results")] = 5;
            }
            if (!t.content.contains(QStringLiteral("keywords"))) {
                t.content[QStringLiteral("keywords")] = QString();
            }
            if (saveTask(t)) {
                logExecution(t.id,
                             QStringLiteral("任务已自动升级为 AI 开源项目雷达"),
                             QStringLiteral("检测到该任务为 GitHub 开源项目检索指令，已自动升级为真正的联网检索 + 去重入库 + AI 总结模式。"),
                             QStringLiteral("INFO"));
                Logger::info(QStringLiteral("Migrated legacy smart task %1 (%2) to ai_agent/github_trending").arg(t.id, t.name));
            }
        }
    }
}

bool AgentService::looksLikeGithubDiscoveryIntent(const QString &name, const QString &prompt) {
    const QString blob = (name + QLatin1Char(' ') + prompt).toLower();
    const bool mentionsSource = blob.contains(QStringLiteral("github"))
                             || blob.contains(QStringLiteral("开源"))
                             || blob.contains(QStringLiteral("仓库"))
                             || blob.contains(QStringLiteral("repository"));
    const bool mentionsAction = blob.contains(QStringLiteral("热门"))
                             || blob.contains(QStringLiteral("热度"))
                             || blob.contains(QStringLiteral("trending"))
                             || blob.contains(QStringLiteral("star"))
                             || blob.contains(QStringLiteral("查找"))
                             || blob.contains(QStringLiteral("检索"))
                             || blob.contains(QStringLiteral("一周"))
                             || blob.contains(QStringLiteral("推荐"));
    return mentionsSource && mentionsAction;
}

QString AgentService::extractKeywordsFromPrompt(const QString &name, const QString &prompt) {
    const QString text = name + QLatin1Char(' ') + prompt;
    QStringList detected;

    auto addUnique = [&detected](const QString &kw) {
        if (!detected.contains(kw, Qt::CaseInsensitive)) {
            detected.append(kw);
        }
    };

    static QRegularExpression reAi(QStringLiteral("(?<![a-zA-Z0-9])AI(?![a-zA-Z0-9])"));
    static QRegularExpression reLlm(QStringLiteral("(?<![a-zA-Z0-9])LLM(?![a-zA-Z0-9])"), QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression reMcp(QStringLiteral("(?<![a-zA-Z0-9])MCP(?![a-zA-Z0-9])"), QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression reRust(QStringLiteral("(?<![a-zA-Z0-9])Rust(?![a-zA-Z0-9])"), QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression rePython(QStringLiteral("(?<![a-zA-Z0-9])Python(?![a-zA-Z0-9])"), QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression reGo(QStringLiteral("(?<![a-zA-Z0-9])(?:Golang|Go语言)(?![a-zA-Z0-9])"), QRegularExpression::CaseInsensitiveOption);
    static QRegularExpression reQt(QStringLiteral("(?<![a-zA-Z0-9])Qt[56]?(?![a-zA-Z0-9])"), QRegularExpression::CaseInsensitiveOption);

    if (text.contains(QStringLiteral("C++"), Qt::CaseInsensitive) || text.contains(QStringLiteral("cpp"), Qt::CaseInsensitive)) {
        addUnique(QStringLiteral("C++"));
    }
    if (reRust.match(text).hasMatch()) {
        addUnique(QStringLiteral("Rust"));
    }
    if (rePython.match(text).hasMatch()) {
        addUnique(QStringLiteral("Python"));
    }
    if (reGo.match(text).hasMatch()) {
        addUnique(QStringLiteral("Golang"));
    }
    if (reQt.match(text).hasMatch()) {
        addUnique(QStringLiteral("Qt"));
    }
    if (reAi.match(text).hasMatch() || text.contains(QStringLiteral("人工智能")) || text.contains(QStringLiteral("大模型")) || reLlm.match(text).hasMatch()) {
        addUnique(QStringLiteral("AI"));
        addUnique(QStringLiteral("LLM"));
        addUnique(QStringLiteral("agent"));
    }
    if (reMcp.match(text).hasMatch()) {
        addUnique(QStringLiteral("MCP"));
    }
    if (text.contains(QStringLiteral("智能体"))) {
        addUnique(QStringLiteral("AI agent"));
    }
    if (text.contains(QStringLiteral("量化")) || text.contains(QStringLiteral("交易"))) {
        addUnique(QStringLiteral("quant"));
        addUnique(QStringLiteral("trading"));
    }

    return detected.join(QStringLiteral(", "));
}

QString AgentService::buildGithubSearchQuery(const QString &keywords,
                                             int lookbackDays,
                                             bool fallbackPushedMode,
                                             const QDate &today)
{
    const int days = qBound(1, lookbackDays, 90);
    const QDate refDate = today.isValid() ? today : QDate::currentDate();
    const QString cutoffStr = refDate.addDays(-days).toString(Qt::ISODate);

    QStringList parts;
    const QString trimmedKw = keywords.trimmed();
    if (!trimmedKw.isEmpty()) {
        const QStringList rawTerms = trimmedKw.split(QRegularExpression(QStringLiteral("[,，;；|]+")), Qt::SkipEmptyParts);
        QStringList formattedTerms;
        for (const QString &raw : rawTerms) {
            const QString term = raw.trimmed();
            if (term.isEmpty()) continue;
            if (term.contains(QLatin1Char(' ')) && !term.contains(QLatin1Char(':'))) {
                formattedTerms.append(QStringLiteral("\"%1\"").arg(term));
            } else {
                formattedTerms.append(term);
            }
        }
        if (formattedTerms.size() == 1) {
            parts.append(formattedTerms.first());
        } else if (formattedTerms.size() > 1) {
            parts.append(QStringLiteral("(%1)").arg(formattedTerms.join(QStringLiteral(" OR "))));
        }
    }

    if (fallbackPushedMode) {
        const QString monthCutoff = refDate.addDays(-30).toString(Qt::ISODate);
        parts.append(QStringLiteral("pushed:>=%1").arg(cutoffStr));
        parts.append(QStringLiteral("created:>=%1").arg(monthCutoff));
        parts.append(QStringLiteral("stars:>=30"));
    } else {
        parts.append(QStringLiteral("created:>=%1").arg(cutoffStr));
        if (trimmedKw.isEmpty()) {
            parts.append(QStringLiteral("stars:>=20"));
        }
    }

    parts.append(QStringLiteral("fork:false"));
    parts.append(QStringLiteral("archived:false"));
    return parts.join(QLatin1Char(' '));
}

QList<QVariantMap> AgentService::parseGithubSearchResponse(const QByteArray &jsonData) {
    QList<QVariantMap> out;
    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonData, &pe);
    if (pe.error != QJsonParseError::NoError || !doc.isObject()) {
        return out;
    }

    const QJsonArray items = doc.object().value(QStringLiteral("items")).toArray();
    for (const QJsonValue &val : items) {
        if (!val.isObject()) continue;
        const QJsonObject obj = val.toObject();
        if (obj.value(QStringLiteral("fork")).toBool() || obj.value(QStringLiteral("archived")).toBool()) {
            continue;
        }
        const QString fullName = obj.value(QStringLiteral("full_name")).toString().trimmed();
        const QString htmlUrl = obj.value(QStringLiteral("html_url")).toString().trimmed();
        if (fullName.isEmpty() || htmlUrl.isEmpty()) {
            continue;
        }

        QStringList topicList;
        const QJsonArray topicsArr = obj.value(QStringLiteral("topics")).toArray();
        for (const QJsonValue &tv : topicsArr) {
            const QString ts = tv.toString().trimmed();
            if (!ts.isEmpty()) topicList.append(ts);
            if (topicList.size() >= 6) break;
        }

        QVariantMap repo;
        repo[QStringLiteral("repoFullName")] = fullName;
        repo[QStringLiteral("htmlUrl")] = htmlUrl;
        repo[QStringLiteral("description")] = obj.value(QStringLiteral("description")).toString().trimmed();
        repo[QStringLiteral("language")] = obj.value(QStringLiteral("language")).toString().trimmed();
        repo[QStringLiteral("stars")] = obj.value(QStringLiteral("stargazers_count")).toInt();
        repo[QStringLiteral("forks")] = obj.value(QStringLiteral("forks_count")).toInt();
        repo[QStringLiteral("topics")] = topicList.join(QStringLiteral(", "));
        repo[QStringLiteral("repoCreatedAt")] = obj.value(QStringLiteral("created_at")).toString().trimmed();
        out.append(repo);
    }
    return out;
}

QMap<QString, QString> AgentService::parseAiProjectSummariesJson(const QString &llmText) {
    QMap<QString, QString> result;
    const QString jsonStr = extractJsonBlockFromText(llmText);
    if (jsonStr.isEmpty()) {
        return result;
    }

    QJsonParseError pe{};
    const QJsonDocument doc = QJsonDocument::fromJson(jsonStr.toUtf8(), &pe);
    if (pe.error != QJsonParseError::NoError) {
        return result;
    }

    if (doc.isArray()) {
        const QJsonArray arr = doc.array();
        for (const QJsonValue &v : arr) {
            if (!v.isObject()) continue;
            const QJsonObject obj = v.toObject();
            QString repo = obj.value(QStringLiteral("full_name")).toString().trimmed();
            if (repo.isEmpty()) repo = obj.value(QStringLiteral("repo")).toString().trimmed();
            if (repo.isEmpty()) repo = obj.value(QStringLiteral("repoFullName")).toString().trimmed();
            QString summary = obj.value(QStringLiteral("summary")).toString().trimmed();
            if (summary.isEmpty()) summary = obj.value(QStringLiteral("description")).toString().trimmed();
            if (!repo.isEmpty() && !summary.isEmpty()) {
                result.insert(repo.toLower(), summary);
            }
        }
    } else if (doc.isObject()) {
        const QJsonObject obj = doc.object();
        if (obj.contains(QStringLiteral("projects")) && obj.value(QStringLiteral("projects")).isArray()) {
            const QJsonArray arr = obj.value(QStringLiteral("projects")).toArray();
            for (const QJsonValue &v : arr) {
                if (!v.isObject()) continue;
                const QJsonObject item = v.toObject();
                QString repo = item.value(QStringLiteral("full_name")).toString().trimmed();
                if (repo.isEmpty()) repo = item.value(QStringLiteral("repo")).toString().trimmed();
                const QString summary = item.value(QStringLiteral("summary")).toString().trimmed();
                if (!repo.isEmpty() && !summary.isEmpty()) {
                    result.insert(repo.toLower(), summary);
                }
            }
        } else {
            for (auto it = obj.constBegin(); it != obj.constEnd(); ++it) {
                if (it.value().isString()) {
                    const QString summary = it.value().toString().trimmed();
                    if (!summary.isEmpty()) {
                        result.insert(it.key().trimmed().toLower(), summary);
                    }
                }
            }
        }
    }
    return result;
}

QString AgentService::formatFallbackProjectSummary(const QVariantMap &repo) {
    const QString desc = repo.value(QStringLiteral("description")).toString().trimmed();
    const QString lang = repo.value(QStringLiteral("language")).toString().trimmed();
    const QString topics = repo.value(QStringLiteral("topics")).toString().trimmed();
    const int stars = repo.value(QStringLiteral("stars")).toInt();

    QStringList parts;
    if (!desc.isEmpty()) {
        parts.append(desc);
    } else {
        parts.append(QStringLiteral("近期 GitHub 热门新晋开源项目（暂无官方简介）"));
    }
    QStringList meta;
    if (!lang.isEmpty()) meta.append(QStringLiteral("语言: %1").arg(lang));
    if (stars > 0) meta.append(QStringLiteral("Star: %1").arg(stars));
    if (!topics.isEmpty()) meta.append(QStringLiteral("标签: %1").arg(topics));
    if (!meta.isEmpty()) {
        parts.append(QStringLiteral("[%1]").arg(meta.join(QStringLiteral(" | "))));
    }
    return parts.join(QStringLiteral(" "));
}

QString AgentService::formatGithubNotificationSummary(const QList<QVariantMap> &projects, bool aiSummarized) {
    if (projects.isEmpty()) {
        return QStringLiteral("本次未检索到新的高热开源项目。");
    }
    QStringList lines;
    lines.append(aiSummarized
                     ? QStringLiteral("已检索并由 AI 总结 %1 个本周高热开源项目（已去重写入数据库）：").arg(projects.size())
                     : QStringLiteral("已检索 %1 个本周高热开源项目（已去重写入数据库）：").arg(projects.size()));
    for (int i = 0; i < projects.size(); ++i) {
        const QVariantMap &p = projects.at(i);
        const QString name = p.value(QStringLiteral("repoFullName")).toString();
        const QString url = p.value(QStringLiteral("htmlUrl")).toString();
        const QString lang = p.value(QStringLiteral("language")).toString();
        const int stars = p.value(QStringLiteral("stars")).toInt();
        const QString sum = p.value(QStringLiteral("aiSummary")).toString().trimmed();
        const QString langTag = lang.isEmpty() ? QStringLiteral("未知语言") : lang;
        lines.append(QStringLiteral("\n%1. %2 (★ %3 · %4)\n   GitHub: %5\n   功能总结: %6")
                         .arg(i + 1)
                         .arg(name)
                         .arg(stars)
                         .arg(langTag, url, sum));
    }
    return lines.join(QStringLiteral("\n"));
}

QDateTime AgentService::calculateNextRun(const QString &rule, const QDateTime &from, bool skipWeekends) {
    const QDateTime now = from.isValid() ? from : QDateTime::currentDateTime();
    const QString r = rule.trimmed();
    const bool workdayOnly = skipWeekends || r.startsWith(QStringLiteral("workday@"), Qt::CaseInsensitive);

    // 格式 1: "10:00" 或 "daily@10:00" 或 "workday@10:00"
    static QRegularExpression reTime(QStringLiteral("^(?:daily@|workday@)?(\\d{1,2}):(\\d{2})$"), QRegularExpression::CaseInsensitiveOption);
    auto match = reTime.match(r);
    if (match.hasMatch()) {
        const int hour = match.captured(1).toInt();
        const int minute = match.captured(2).toInt();
        const QTime t(hour, minute, 0);
        if (t.isValid()) {
            QDateTime target(now.date(), t);
            if (target <= now) {
                target = target.addDays(1);
            }
            if (workdayOnly) {
                while (target.date().dayOfWeek() == Qt::Saturday || target.date().dayOfWeek() == Qt::Sunday) {
                    target = target.addDays(1);
                }
            }
            return target;
        }
    }

    // 格式 2: "interval:30" (分钟) 或 "every_30m"
    static QRegularExpression reInterval(QStringLiteral("^(?:interval:|every_)(\\d+)([smhd])?$"));
    auto matchInt = reInterval.match(r);
    if (matchInt.hasMatch()) {
        const int val = qMax(1, matchInt.captured(1).toInt());
        const QString unit = matchInt.captured(2);
        QDateTime target = now;
        if (unit == QStringLiteral("s")) target = now.addSecs(val);
        else if (unit == QStringLiteral("h")) target = now.addSecs(val * 3600);
        else if (unit == QStringLiteral("d")) target = now.addDays(val);
        else target = now.addSecs(val * 60);

        if (workdayOnly) {
            while (target.date().dayOfWeek() == Qt::Saturday || target.date().dayOfWeek() == Qt::Sunday) {
                target = target.addDays(1);
            }
        }
        return target;
    }

    QDateTime fallback = now.addDays(1);
    if (workdayOnly) {
        while (fallback.date().dayOfWeek() == Qt::Saturday || fallback.date().dayOfWeek() == Qt::Sunday) {
            fallback = fallback.addDays(1);
        }
    }
    return fallback;
}

QVector<AgentTask> AgentService::allTasks() const {
    QMutexLocker locker(&m_mutex);
    QVector<AgentTask> list;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.exec(QStringLiteral("SELECT id, name, agent_type, schedule_rule, enabled, content_json, last_run, next_run, created_at FROM automation_agents ORDER BY created_at ASC;"));
    while (q.next()) {
        AgentTask t;
        t.id = q.value(0).toString();
        t.name = q.value(1).toString();
        t.type = q.value(2).toString();
        t.scheduleRule = q.value(3).toString();
        t.enabled = q.value(4).toInt() != 0;

        QJsonDocument doc = QJsonDocument::fromJson(q.value(5).toString().toUtf8());
        if (doc.isObject()) {
            t.content = doc.object().toVariantMap();
        }

        QString lr = q.value(6).toString();
        if (!lr.isEmpty()) t.lastRun = QDateTime::fromString(lr, "yyyy-MM-dd HH:mm:ss");

        QString nr = q.value(7).toString();
        if (!nr.isEmpty()) t.nextRun = QDateTime::fromString(nr, "yyyy-MM-dd HH:mm:ss");

        QString ca = q.value(8).toString();
        if (!ca.isEmpty()) t.createdAt = QDateTime::fromString(ca, "yyyy-MM-dd HH:mm:ss");

        list.append(t);
    }
    return list;
}

QVariantList AgentService::allTasksVariant() const {
    QVector<AgentTask> list = allTasks();
    QVariantList vl;
    for (const auto &t : list) {
        vl.append(t.toMap());
    }
    return vl;
}

AgentTask AgentService::getTask(const QString &id) const {
    QMutexLocker locker(&m_mutex);
    AgentTask t;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT id, name, agent_type, schedule_rule, enabled, content_json, last_run, next_run, created_at FROM automation_agents WHERE id = :id;"));
    q.bindValue(QStringLiteral(":id"), id);
    if (q.exec() && q.next()) {
        t.id = q.value(0).toString();
        t.name = q.value(1).toString();
        t.type = q.value(2).toString();
        t.scheduleRule = q.value(3).toString();
        t.enabled = q.value(4).toInt() != 0;

        QJsonDocument doc = QJsonDocument::fromJson(q.value(5).toString().toUtf8());
        if (doc.isObject()) {
            t.content = doc.object().toVariantMap();
        }

        QString lr = q.value(6).toString();
        if (!lr.isEmpty()) t.lastRun = QDateTime::fromString(lr, "yyyy-MM-dd HH:mm:ss");

        QString nr = q.value(7).toString();
        if (!nr.isEmpty()) t.nextRun = QDateTime::fromString(nr, "yyyy-MM-dd HH:mm:ss");

        QString ca = q.value(8).toString();
        if (!ca.isEmpty()) t.createdAt = QDateTime::fromString(ca, "yyyy-MM-dd HH:mm:ss");
    }
    return t;
}

bool AgentService::saveTask(const AgentTask &task) {
    QMutexLocker locker(&m_mutex);
    AgentTask tCopy = task;
    const bool skipWk = tCopy.content.value(QStringLiteral("skip_weekends"), false).toBool()
                     || tCopy.scheduleRule.startsWith(QStringLiteral("workday@"), Qt::CaseInsensitive);
    if (tCopy.enabled && (!tCopy.nextRun.isValid() || tCopy.nextRun < QDateTime::currentDateTime())) {
        tCopy.nextRun = calculateNextRun(tCopy.scheduleRule, QDateTime::currentDateTime(), skipWk);
    }

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO automation_agents (id, name, agent_type, schedule_rule, enabled, content_json, last_run, next_run, created_at) "
        "VALUES (:id, :name, :type, :rule, :en, :content, :last, :next, :create) "
        "ON CONFLICT(id) DO UPDATE SET "
        "name=excluded.name, agent_type=excluded.agent_type, schedule_rule=excluded.schedule_rule, "
        "enabled=excluded.enabled, content_json=excluded.content_json, "
        "last_run=COALESCE(excluded.last_run, automation_agents.last_run), "
        "next_run=excluded.next_run;"
    ));
    q.bindValue(QStringLiteral(":id"), tCopy.id);
    q.bindValue(QStringLiteral(":name"), tCopy.name);
    q.bindValue(QStringLiteral(":type"), tCopy.type);
    q.bindValue(QStringLiteral(":rule"), tCopy.scheduleRule);
    q.bindValue(QStringLiteral(":en"), tCopy.enabled ? 1 : 0);
    q.bindValue(QStringLiteral(":content"), QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(tCopy.content)).toJson(QJsonDocument::Compact)));
    q.bindValue(QStringLiteral(":last"), tCopy.lastRun.isValid() ? tCopy.lastRun.toString("yyyy-MM-dd HH:mm:ss") : QVariant());
    q.bindValue(QStringLiteral(":next"), tCopy.nextRun.isValid() ? tCopy.nextRun.toString("yyyy-MM-dd HH:mm:ss") : QVariant());
    q.bindValue(QStringLiteral(":create"), tCopy.createdAt.isValid() ? tCopy.createdAt.toString("yyyy-MM-dd HH:mm:ss") : QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));

    bool ok = q.exec();
    if (ok) {
        emit tasksUpdated();
    } else {
        Logger::error(QStringLiteral("Failed to save AgentTask %1: %2").arg(tCopy.id, q.lastError().text()));
    }
    return ok;
}

bool AgentService::deleteTask(const QString &id) {
    QMutexLocker locker(&m_mutex);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM automation_agents WHERE id = :id;"));
    q.bindValue(QStringLiteral(":id"), id);
    bool ok = q.exec();
    if (ok) {
        emit tasksUpdated();
    }
    return ok;
}

bool AgentService::toggleTask(const QString &id, bool enabled) {
    AgentTask t = getTask(id);
    if (t.id.isEmpty()) return false;
    t.enabled = enabled;
    const bool skipWk = t.content.value(QStringLiteral("skip_weekends"), false).toBool()
                     || t.scheduleRule.startsWith(QStringLiteral("workday@"), Qt::CaseInsensitive);
    if (enabled && (!t.nextRun.isValid() || t.nextRun < QDateTime::currentDateTime())) {
        t.nextRun = calculateNextRun(t.scheduleRule, QDateTime::currentDateTime(), skipWk);
    }
    return saveTask(t);
}

void AgentService::runTaskNow(const QString &id) {
    AgentTask t = getTask(id);
    if (!t.id.isEmpty()) {
        executeTask(t, true);
    }
}

void AgentService::advanceCurriculum(const QString &id) {
    AgentTask t = getTask(id);
    if (!t.id.isEmpty() && t.type == QStringLiteral("curriculum")) {
        int cur = t.content.value("current_day", 1).toInt();
        t.content["current_day"] = cur + 1;
        saveTask(t);
    }
}

void AgentService::setCurriculumDay(const QString &id, int day) {
    AgentTask t = getTask(id);
    if (!t.id.isEmpty() && t.type == QStringLiteral("curriculum")) {
        t.content["current_day"] = qBound(1, day, 30);
        saveTask(t);
    }
}

QVariantMap AgentService::getCurriculumTopic(int day) const {
    return getCurriculumTopic(QStringLiteral("cpp"), day);
}

QVariantMap AgentService::getCurriculumTopic(const QString &agentId, int day) const {
    QVariantList topics = getCurriculumTopicsForAgent(agentId);
    if (day >= 1 && day <= topics.size()) {
        return topics.at(day - 1).toMap();
    }
    return QVariantMap();
}

int AgentService::curriculumTotalDays(const QString &agentId) const {
    QVariantList topics = getCurriculumTopicsForAgent(agentId);
    return topics.size() > 0 ? topics.size() : 30;
}

QString AgentService::getCurriculumWechatSummaryMarkdown(const QString &agentId) const {
    QMutexLocker locker(&m_mutex);
    QVariantList topics = getCurriculumTopicsForAgent(agentId);
    if (topics.isEmpty()) {
        return QStringLiteral("⚠️ 未找到 30 天课程大纲数据");
    }

    bool isRust = agentId.contains(QStringLiteral("rust"), Qt::CaseInsensitive);
    if (!isRust) {
        AgentTask t = getTask(agentId);
        if (!t.id.isEmpty() && (t.name.contains("Rust", Qt::CaseInsensitive) || t.id.contains("rust", Qt::CaseInsensitive))) {
            isRust = true;
        }
    }

    QString md;
    QTextStream out(&md);

    if (isRust) {
        out << QStringLiteral("# 🚀【收藏级】Rust 30天从入门到学通 (含两大实战项目)·全景知识大纲\n\n");
        out << QStringLiteral("> 📌 **导语**：\n");
        out << QStringLiteral("> 本技术路线专为攻坚 Rust 内存安全、零成本抽象与高并发系统开发的工程师量身定制。涵盖**所有权与借用检查、复合类型与模式匹配、Trait特征多态、生命周期标注、智能指针、无畏并发与 Tokio 异步编程**，并最终完整落地**Mini-Ripgrep 多线程搜索工具**与**Mini-Redis 异步高并发内存服务**两大工业级实战项目！建议**星标收藏**，开启每日技术打卡！\n\n");
        out << QStringLiteral("---\n\n");
        out << QStringLiteral("## 🗺️ 30天五大阶梯成长路线总览\n\n");
        out << QStringLiteral("| 阶梯阶段 | 周期规划 | 核心攻坚方向 | 典型代表主题 |\n");
        out << QStringLiteral("| :--- | :--- | :--- | :--- |\n");
        out << QStringLiteral("| **第一阶段** | Day 01 - Day 07 | 语言基石与所有权内存模型 | Cargo工程规范、不可变性、所有权转移、借用规则、切片内存布局 |\n");
        out << QStringLiteral("| **第二阶段** | Day 08 - Day 14 | 复合类型与健壮错误处理 | HashMap底细、Option/Result、泛型单态化、Trait特征、动态分发、生命周期标注 |\n");
        out << QStringLiteral("| **第三阶段** | Day 15 - Day 21 | 高级特征与智能指针基石 | Fn闭包三剑客、惰性迭代器、Box堆分配、Deref/Drop、Rc/Arc、RefCell内部可变性 |\n");
        out << QStringLiteral("| **第四阶段** | Day 22 - Day 26 | 无畏并发与异步编程 | 原生线程与move闭包、mpsc通道通信、Arc<Mutex>并发锁、Send/Sync契约、Tokio异步栈 |\n");
        out << QStringLiteral("| **第五阶段** | Day 27 - Day 30 | 宏系统与两大实战项目 | 声明式宏、Unsafe与FFI、实战一:Mini-Ripgrep搜索器、实战二:Mini-Redis缓存服务 |\n\n");
        out << QStringLiteral("---\n\n");
    } else {
        out << QStringLiteral("# 🚀【收藏级】C++ 30天核心知识阶梯通关·全景知识大纲\n\n");
        out << QStringLiteral("> 📌 **导语**：\n");
        out << QStringLiteral("> 本技术路线专为攻坚现代 C++ 底层内核与高性能架构的开发者量身定制。涵盖**虚拟内存分区、面向对象本质与虚表机制、C++11~20现代核心特性、泛型模板与STL底层剖析，以及高并发多线程与极致性能调优**。每日专注一个深度知识点，30天系统构筑不可动摇的底层技术壁垒！建议**星标收藏**，开启每日技术打卡！\n\n");
        out << QStringLiteral("---\n\n");
        out << QStringLiteral("## 🗺️ 30天五大阶梯成长路线总览\n\n");
        out << QStringLiteral("| 阶梯阶段 | 周期规划 | 核心攻坚方向 | 典型代表主题 |\n");
        out << QStringLiteral("| :--- | :--- | :--- | :--- |\n");
        out << QStringLiteral("| **第一阶段** | Day 01 - Day 07 | 底层内存与指针引用基石 | 虚拟内存分区、引用底层、const不变性、内存对齐 |\n");
        out << QStringLiteral("| **第二阶段** | Day 08 - Day 14 | 面向对象本质与资源管理 (RAII) | 虚函数表底层、菱形继承、RAII哲学、四种类型转换 |\n");
        out << QStringLiteral("| **第三阶段** | Day 15 - Day 21 | 现代 C++ 核心：移动语义与智能指针 | 右值引用与转发、智能指针底层、Lambda与类型推导 |\n");
        out << QStringLiteral("| **第四阶段** | Day 22 - Day 26 | 泛型编程、模板与 STL 底层机制 | 模板元编程、特化偏特化、SFINAE、STL容器底层与失效 |\n");
        out << QStringLiteral("| **第五阶段** | Day 27 - Day 30 | 并发编程、C++20 新特性与极致调优 | 多线程原子操作、无锁队列、C++20协程与性能剖析 |\n\n");
        out << QStringLiteral("---\n\n");
    }

    out << QStringLiteral("## 📅 30天逐日通关知识大纲详解\n\n");

    QString currentStage;
    for (int i = 0; i < topics.size(); ++i) {
        QVariantMap topic = topics.at(i).toMap();
        int day = topic.value(QStringLiteral("day"), i + 1).toInt();
        QString stage = topic.value(QStringLiteral("stage")).toString();
        QString title = topic.value(QStringLiteral("title")).toString();
        int diff = topic.value(QStringLiteral("difficulty"), 1).toInt();
        QString summary = topic.value(QStringLiteral("summary")).toString();
        QVariantList kps = topic.value(QStringLiteral("key_points")).toList();
        QString pitfall = topic.value(QStringLiteral("pitfall_or_interview")).toString();

        if (stage != currentStage) {
            currentStage = stage;
            out << QStringLiteral("### 🌟 %1\n\n").arg(currentStage);
        }

        QString dayStr = QStringLiteral("%1").arg(day, 2, 10, QLatin1Char('0'));
        QString stars = QString(diff, QChar(0x2B50));
        if (stars.isEmpty()) stars = QStringLiteral("⭐");

        out << QStringLiteral("#### 🔹 Day %1 · %2\n").arg(dayStr, title);
        out << QStringLiteral("- **难度星级**：%1\n").arg(stars);
        out << QStringLiteral("- **核心概述**：%1\n").arg(summary);
        if (!kps.isEmpty()) {
            out << QStringLiteral("- **深度要点**：\n");
            for (const QVariant &kp : kps) {
                out << QStringLiteral("  - %1\n").arg(kp.toString());
            }
        }
        if (!pitfall.isEmpty()) {
            out << QStringLiteral("- **💡 避坑与面试重点**：%1\n").arg(pitfall);
        }
        out << QStringLiteral("\n");
    }

    out << QStringLiteral("---\n\n");
    out << QStringLiteral("## 💬 学习打卡与公众号互动\n\n");
    out << QStringLiteral("1. **每日目标**：建议每天投入 15~30 分钟进行理论推敲与代码实战，不求快但求透彻；\n");
    out << QStringLiteral("2. **交流打卡**：欢迎在文末**留言打卡**或提出疑问，与广大技术极客共同交流探讨；\n");
    out << QStringLiteral("3. **关注星标**：敬请关注本公众号，第一时间接收后续每日深度精讲推文更新！\n\n");
    out << QStringLiteral("> ⚙️ *本文档由 GoldPriceBar 自动化 Agent 任务中心课程系统自动导出生成*");

    return md;
}

QString AgentService::getCurriculumDayWechatMarkdown(int day) const {
    return getCurriculumDayWechatMarkdown(QStringLiteral("cpp"), day);
}

QString AgentService::getCurriculumDayWechatMarkdown(const QString &agentId, int day) const {
    QMutexLocker locker(&m_mutex);
    QVariantList topics = getCurriculumTopicsForAgent(agentId);
    if (day < 1 || day > topics.size()) {
        return QStringLiteral("⚠️ 无效的天数编号: %1").arg(day);
    }

    QVariantMap topic = topics.at(day - 1).toMap();
    QString stage = topic.value(QStringLiteral("stage")).toString();
    QString title = topic.value(QStringLiteral("title")).toString();
    int diff = topic.value(QStringLiteral("difficulty"), 1).toInt();
    QString summary = topic.value(QStringLiteral("summary")).toString();
    QVariantList kps = topic.value(QStringLiteral("key_points")).toList();
    QString code = topic.value(QStringLiteral("code_example")).toString();
    QString pitfall = topic.value(QStringLiteral("pitfall_or_interview")).toString();

    bool isRust = agentId.contains(QStringLiteral("rust"), Qt::CaseInsensitive);
    if (!isRust) {
        AgentTask t = getTask(agentId);
        if (!t.id.isEmpty() && (t.name.contains("Rust", Qt::CaseInsensitive) || t.id.contains("rust", Qt::CaseInsensitive))) {
            isRust = true;
        }
    }

    QString coursePrefix = isRust ? QStringLiteral("Rust 30天通关") : QStringLiteral("C++ 30天通关");
    QString codeLang = isRust ? QStringLiteral("rust") : QStringLiteral("cpp");

    QString dayStr = QStringLiteral("%1").arg(day, 2, 10, QLatin1Char('0'));
    QString stars = QString(diff, QChar(0x2B50));
    if (stars.isEmpty()) stars = QStringLiteral("⭐");

    QString md;
    QTextStream out(&md);

    out << QStringLiteral("# 📚 %1 | Day %2 · %3\n\n").arg(coursePrefix, dayStr, title);
    out << QStringLiteral("> 🏷️ **阶段归属**：%1  \n").arg(stage);
    out << QStringLiteral("> 🌟 **难度星级**：%1  \n").arg(stars);
    out << QStringLiteral("> ⏱️ **建议研读时长**：15 分钟  \n\n");
    out << QStringLiteral("---\n\n");

    out << QStringLiteral("## 01 / 核心概念与背景\n\n");
    out << QStringLiteral("%1\n\n").arg(summary);
    out << QStringLiteral("---\n\n");

    if (!kps.isEmpty()) {
        out << QStringLiteral("## 02 / 核心要点深入精析\n\n");
        for (const QVariant &kp : kps) {
            out << QStringLiteral("- **%1**\n").arg(kp.toString());
        }
        out << QStringLiteral("\n---\n\n");
    }

    if (!code.isEmpty()) {
        out << QStringLiteral("## 03 / 经典精辟代码示例\n\n");
        out << QStringLiteral("```%1\n").arg(codeLang);
        out << code;
        out << QStringLiteral("\n```\n\n");
        out << QStringLiteral("---\n\n");
    }

    if (!pitfall.isEmpty()) {
        out << QStringLiteral("## 04 / ⚠️ 常见避坑与面试重点\n\n");
        out << QStringLiteral("> %1\n\n").arg(pitfall);
        out << QStringLiteral("---\n\n");
    }

    out << QStringLiteral("## 05 / 每日自测与思考\n\n");
    out << QStringLiteral("1. 你能否向同伴清晰阐述该核心考点的底层运作机制？\n");
    out << QStringLiteral("2. 在工程实践中，遇到类似场景你通常会如何权衡？\n\n");
    out << QStringLiteral("欢迎在**留言区**写下你的思考或实战体会，与大家一起打卡交流！\n\n");
    out << QStringLiteral("> 💡 *下一期预告：Day %1 即将推送，点击关注不错过！*").arg(day + 1 <= topics.size() ? QStringLiteral("%1").arg(day + 1, 2, 10, QLatin1Char('0')) : QStringLiteral("总结篇"));

    return md;
}

QStringList AgentService::getNoteFiles() const {
    QDir dir(learningNotesDir());
    if (!dir.exists()) return {};
    return dir.entryList(QStringList() << QStringLiteral("*.md"), QDir::Files, QDir::Name);
}

QString AgentService::getNoteContent(const QString &fileName) const {
    QDir dir(learningNotesDir());
    QString cleanName = QFileInfo(fileName).fileName();
    QFile file(dir.filePath(cleanName));
    if (!file.open(QIODevice::ReadOnly | QIODevice::Text)) {
        return QStringLiteral("无法读取笔记文件: %1").arg(cleanName);
    }
    QTextStream in(&file);
    in.setEncoding(QStringConverter::Utf8);
    return in.readAll();
}

bool AgentService::hasDiscoveredProject(const QString &agentId, const QString &repoFullName) const {
    QMutexLocker locker(&m_mutex);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT 1 FROM agent_discovered_projects "
        "WHERE agent_id = :aid AND LOWER(repo_full_name) = LOWER(:repo) LIMIT 1;"
    ));
    q.bindValue(QStringLiteral(":aid"), agentId);
    q.bindValue(QStringLiteral(":repo"), repoFullName.trimmed());
    return q.exec() && q.next();
}

QList<QVariantMap> AgentService::filterUnnotifiedProjects(const QString &agentId,
                                                          const QList<QVariantMap> &candidates,
                                                          int maxResults) const
{
    QList<QVariantMap> filtered;
    const int limit = qMax(1, maxResults);
    QSet<QString> batchSeen;
    for (const QVariantMap &repo : candidates) {
        const QString fullName = repo.value(QStringLiteral("repoFullName")).toString().trimmed();
        if (fullName.isEmpty()) continue;
        const QString key = fullName.toLower();
        if (batchSeen.contains(key)) continue;
        if (hasDiscoveredProject(agentId, fullName)) continue;

        batchSeen.insert(key);
        filtered.append(repo);
        if (filtered.size() >= limit) break;
    }
    return filtered;
}

bool AgentService::saveDiscoveredProjects(const QString &agentId, const QList<QVariantMap> &projects) {
    if (projects.isEmpty()) return true;
    QMutexLocker locker(&m_mutex);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    if (!db.transaction()) {
        Logger::warn(QStringLiteral("AgentService: failed to begin transaction for discovered projects"));
    }

    const QString nowStr = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    bool allOk = true;
    for (const QVariantMap &p : projects) {
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT OR IGNORE INTO agent_discovered_projects "
            "(agent_id, repo_full_name, html_url, description, ai_summary, language, stars, forks, topics, repo_created_at, discovered_at, notified) "
            "VALUES (:aid, :repo, :url, :desc, :sum, :lang, :stars, :forks, :topics, :created, :disc, 1);"
        ));
        q.bindValue(QStringLiteral(":aid"), agentId);
        q.bindValue(QStringLiteral(":repo"), p.value(QStringLiteral("repoFullName")).toString().trimmed());
        q.bindValue(QStringLiteral(":url"), p.value(QStringLiteral("htmlUrl")).toString().trimmed());
        q.bindValue(QStringLiteral(":desc"), p.value(QStringLiteral("description")).toString());
        q.bindValue(QStringLiteral(":sum"), p.value(QStringLiteral("aiSummary")).toString());
        q.bindValue(QStringLiteral(":lang"), p.value(QStringLiteral("language")).toString());
        q.bindValue(QStringLiteral(":stars"), p.value(QStringLiteral("stars")).toInt());
        q.bindValue(QStringLiteral(":forks"), p.value(QStringLiteral("forks")).toInt());
        q.bindValue(QStringLiteral(":topics"), p.value(QStringLiteral("topics")).toString());
        q.bindValue(QStringLiteral(":created"), p.value(QStringLiteral("repoCreatedAt")).toString());
        q.bindValue(QStringLiteral(":disc"), nowStr);
        if (!q.exec()) {
            Logger::error(QStringLiteral("Failed to save discovered project %1: %2")
                              .arg(p.value(QStringLiteral("repoFullName")).toString(), q.lastError().text()));
            allOk = false;
        }
    }

    if (!db.commit()) {
        Logger::warn(QStringLiteral("AgentService: commit failed for discovered projects"));
    }
    emit discoveredProjectsUpdated();
    return allOk;
}

QVariantList AgentService::getDiscoveredProjects(const QString &agentId, int limit) const {
    QMutexLocker locker(&m_mutex);
    QVariantList list;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    const int cappedLimit = qBound(1, limit, 500);
    if (agentId.trimmed().isEmpty()) {
        q.prepare(QStringLiteral(
            "SELECT id, agent_id, repo_full_name, html_url, description, ai_summary, language, stars, forks, topics, repo_created_at, discovered_at "
            "FROM agent_discovered_projects ORDER BY id DESC LIMIT :lim;"
        ));
    } else {
        q.prepare(QStringLiteral(
            "SELECT id, agent_id, repo_full_name, html_url, description, ai_summary, language, stars, forks, topics, repo_created_at, discovered_at "
            "FROM agent_discovered_projects WHERE agent_id = :aid ORDER BY id DESC LIMIT :lim;"
        ));
        q.bindValue(QStringLiteral(":aid"), agentId);
    }
    q.bindValue(QStringLiteral(":lim"), cappedLimit);

    if (q.exec()) {
        while (q.next()) {
            QVariantMap m;
            m[QStringLiteral("id")] = q.value(0).toInt();
            m[QStringLiteral("agentId")] = q.value(1).toString();
            m[QStringLiteral("repoFullName")] = q.value(2).toString();
            m[QStringLiteral("htmlUrl")] = q.value(3).toString();
            m[QStringLiteral("description")] = q.value(4).toString();
            m[QStringLiteral("aiSummary")] = q.value(5).toString();
            m[QStringLiteral("language")] = q.value(6).toString();
            m[QStringLiteral("stars")] = q.value(7).toInt();
            m[QStringLiteral("forks")] = q.value(8).toInt();
            m[QStringLiteral("topics")] = q.value(9).toString();
            m[QStringLiteral("repoCreatedAt")] = q.value(10).toString();
            m[QStringLiteral("discoveredAt")] = q.value(11).toString();
            m[QStringLiteral("publishStatuses")] = getPublishStatusMap(QStringLiteral("github_project"), q.value(2).toString());
            list.append(m);
        }
    }
    return list;
}

bool AgentService::deleteDiscoveredProject(int projectId) {
    QMutexLocker locker(&m_mutex);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM agent_discovered_projects WHERE id = :id;"));
    q.bindValue(QStringLiteral(":id"), projectId);
    const bool ok = q.exec();
    if (ok) {
        emit discoveredProjectsUpdated();
    }
    return ok;
}

bool AgentService::clearDiscoveredProjects(const QString &agentId) {
    QMutexLocker locker(&m_mutex);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    if (agentId.trimmed().isEmpty()) {
        q.prepare(QStringLiteral("DELETE FROM agent_discovered_projects;"));
    } else {
        q.prepare(QStringLiteral("DELETE FROM agent_discovered_projects WHERE agent_id = :aid;"));
        q.bindValue(QStringLiteral(":aid"), agentId);
    }
    const bool ok = q.exec();
    if (ok) {
        emit discoveredProjectsUpdated();
    }
    return ok;
}

QVariantList AgentService::getExecutionLogs(const QString &agentId, int limit) const {
    QMutexLocker locker(&m_mutex);
    QVariantList list;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    const int cappedLimit = qBound(1, limit, 200);
    if (agentId.trimmed().isEmpty()) {
        q.prepare(QStringLiteral(
            "SELECT id, agent_id, executed_at, title, detail, status "
            "FROM agent_execution_logs ORDER BY id DESC LIMIT :lim;"
        ));
    } else {
        q.prepare(QStringLiteral(
            "SELECT id, agent_id, executed_at, title, detail, status "
            "FROM agent_execution_logs WHERE agent_id = :aid ORDER BY id DESC LIMIT :lim;"
        ));
        q.bindValue(QStringLiteral(":aid"), agentId);
    }
    q.bindValue(QStringLiteral(":lim"), cappedLimit);

    if (q.exec()) {
        while (q.next()) {
            QVariantMap m;
            m[QStringLiteral("id")] = q.value(0).toInt();
            m[QStringLiteral("agentId")] = q.value(1).toString();
            m[QStringLiteral("executedAt")] = q.value(2).toString();
            m[QStringLiteral("title")] = q.value(3).toString();
            m[QStringLiteral("detail")] = q.value(4).toString();
            m[QStringLiteral("status")] = q.value(5).toString();
            m[QStringLiteral("publishStatuses")] = getPublishStatusMap(QStringLiteral("ai_log"), QString::number(q.value(0).toInt()));
            list.append(m);
        }
    }
    return list;
}

bool AgentService::savePublishRecord(const QVariantMap &record) {
    {
        QMutexLocker locker(&m_mutex);
        QSqlDatabase db = QSqlDatabase::database(m_connectionName);
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "INSERT INTO agent_publish_records "
            "(source_type, source_id, platform, publish_mode, generated_title, generated_desc, generated_body, external_id, status, error_msg, published_at) "
            "VALUES (:st, :sid, :plat, :mode, :title, :desc, :body, :ext, :status, :err, :ts) "
            "ON CONFLICT(source_type, source_id, platform) DO UPDATE SET "
            "publish_mode=excluded.publish_mode, generated_title=excluded.generated_title, "
            "generated_desc=excluded.generated_desc, generated_body=excluded.generated_body, "
            "external_id=CASE WHEN excluded.external_id != '' THEN excluded.external_id ELSE agent_publish_records.external_id END, "
            "status=excluded.status, error_msg=excluded.error_msg, published_at=excluded.published_at;"
        ));
        q.bindValue(QStringLiteral(":st"), record.value(QStringLiteral("sourceType")).toString());
        q.bindValue(QStringLiteral(":sid"), record.value(QStringLiteral("sourceId")).toString());
        q.bindValue(QStringLiteral(":plat"), record.value(QStringLiteral("platform")).toString().toLower());
        q.bindValue(QStringLiteral(":mode"), record.value(QStringLiteral("publishMode"), QStringLiteral("draft")).toString());
        q.bindValue(QStringLiteral(":title"), record.value(QStringLiteral("generatedTitle")).toString());
        q.bindValue(QStringLiteral(":desc"), record.value(QStringLiteral("generatedDesc")).toString());
        q.bindValue(QStringLiteral(":body"), record.value(QStringLiteral("generatedBody")).toString());
        q.bindValue(QStringLiteral(":ext"), record.value(QStringLiteral("externalId")).toString());
        q.bindValue(QStringLiteral(":status"), record.value(QStringLiteral("status")).toString());
        q.bindValue(QStringLiteral(":err"), record.value(QStringLiteral("errorMsg")).toString());
        const QString ts = record.value(QStringLiteral("publishedAt")).toString();
        q.bindValue(QStringLiteral(":ts"), ts.isEmpty() ? QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")) : ts);

        if (!q.exec()) {
            Logger::error(QStringLiteral("Failed to save publish record: %1").arg(q.lastError().text()));
            return false;
        }
    }
    emit publishRecordsUpdated();
    return true;
}

QVariantList AgentService::getPublishRecords(const QString &sourceType, const QString &sourceId, int limit) const {
    QMutexLocker locker(&m_mutex);
    QVariantList list;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    const int capped = qBound(1, limit, 500);
    if (!sourceType.trimmed().isEmpty() && !sourceId.trimmed().isEmpty()) {
        q.prepare(QStringLiteral(
            "SELECT id, source_type, source_id, platform, publish_mode, generated_title, generated_desc, generated_body, external_id, status, error_msg, published_at "
            "FROM agent_publish_records WHERE source_type = :st AND source_id = :sid ORDER BY id DESC LIMIT :lim;"
        ));
        q.bindValue(QStringLiteral(":st"), sourceType.trimmed());
        q.bindValue(QStringLiteral(":sid"), sourceId.trimmed());
    } else if (!sourceType.trimmed().isEmpty()) {
        q.prepare(QStringLiteral(
            "SELECT id, source_type, source_id, platform, publish_mode, generated_title, generated_desc, generated_body, external_id, status, error_msg, published_at "
            "FROM agent_publish_records WHERE source_type = :st ORDER BY id DESC LIMIT :lim;"
        ));
        q.bindValue(QStringLiteral(":st"), sourceType.trimmed());
    } else {
        q.prepare(QStringLiteral(
            "SELECT id, source_type, source_id, platform, publish_mode, generated_title, generated_desc, generated_body, external_id, status, error_msg, published_at "
            "FROM agent_publish_records ORDER BY id DESC LIMIT :lim;"
        ));
    }
    q.bindValue(QStringLiteral(":lim"), capped);

    if (q.exec()) {
        while (q.next()) {
            QVariantMap m;
            m[QStringLiteral("id")] = q.value(0).toInt();
            m[QStringLiteral("sourceType")] = q.value(1).toString();
            m[QStringLiteral("sourceId")] = q.value(2).toString();
            m[QStringLiteral("platform")] = q.value(3).toString();
            m[QStringLiteral("publishMode")] = q.value(4).toString();
            m[QStringLiteral("generatedTitle")] = q.value(5).toString();
            m[QStringLiteral("generatedDesc")] = q.value(6).toString();
            m[QStringLiteral("generatedBody")] = q.value(7).toString();
            m[QStringLiteral("externalId")] = q.value(8).toString();
            m[QStringLiteral("status")] = q.value(9).toString();
            m[QStringLiteral("errorMsg")] = q.value(10).toString();
            m[QStringLiteral("publishedAt")] = q.value(11).toString();
            list.append(m);
        }
    }
    return list;
}

QVariantMap AgentService::getPublishStatusMap(const QString &sourceType, const QString &sourceId) const {
    QVariantMap result;
    const QVariantList recs = getPublishRecords(sourceType, sourceId, 20);
    for (const QVariant &v : recs) {
        const QVariantMap r = v.toMap();
        const QString plat = r.value(QStringLiteral("platform")).toString();
        if (!plat.isEmpty()) {
            result[plat] = r;
        }
    }
    return result;
}

bool AgentService::savePublishConfig(const QString &platform, const QVariantMap &config) {
    QMutexLocker locker(&m_mutex);
    const QString plat = platform.trimmed().toLower();
    if (plat.isEmpty()) return false;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO agent_publish_configs (platform, config_json, updated_at) "
        "VALUES (:plat, :cfg, :ts) "
        "ON CONFLICT(platform) DO UPDATE SET config_json=excluded.config_json, updated_at=excluded.updated_at;"
    ));
    q.bindValue(QStringLiteral(":plat"), plat);
    q.bindValue(QStringLiteral(":cfg"), QString::fromUtf8(QJsonDocument(QJsonObject::fromVariantMap(config)).toJson(QJsonDocument::Compact)));
    q.bindValue(QStringLiteral(":ts"), QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss")));
    if (!q.exec()) {
        Logger::error(QStringLiteral("Failed to save publish config for %1: %2").arg(plat, q.lastError().text()));
        return false;
    }
    return true;
}

QVariantMap AgentService::getPublishConfig(const QString &platform) const {
    QMutexLocker locker(&m_mutex);
    QVariantMap out;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral("SELECT config_json FROM agent_publish_configs WHERE platform = :plat;"));
    q.bindValue(QStringLiteral(":plat"), platform.trimmed().toLower());
    if (q.exec() && q.next()) {
        const QJsonDocument doc = QJsonDocument::fromJson(q.value(0).toString().toUtf8());
        if (doc.isObject()) {
            out = doc.object().toVariantMap();
        }
    }
    return out;
}

QVariantMap AgentService::getAllPublishConfigs() const {
    QMutexLocker locker(&m_mutex);
    QVariantMap all;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    if (q.exec(QStringLiteral("SELECT platform, config_json FROM agent_publish_configs;"))) {
        while (q.next()) {
            const QString plat = q.value(0).toString();
            const QJsonDocument doc = QJsonDocument::fromJson(q.value(1).toString().toUtf8());
            if (doc.isObject()) {
                all[plat] = doc.object().toVariantMap();
            }
        }
    }
    return all;
}

void AgentService::onTick() {
    const QDateTime now = QDateTime::currentDateTime();
    QVector<AgentTask> tasks = allTasks();
    for (auto &t : tasks) {
        if (!t.enabled) continue;
        if (m_runningAgents.contains(t.id)) continue;
        if (t.nextRun.isValid() && now >= t.nextRun) {
            executeTask(t, false);
        }
    }
}

void AgentService::executeTask(AgentTask &task, bool forced) {
    if (m_runningAgents.contains(task.id)) {
        Logger::info(QStringLiteral("AgentService: task %1 is already executing, skipping duplicate trigger").arg(task.id));
        return;
    }

    const QDateTime now = QDateTime::currentDateTime();
    task.lastRun = now;
    const bool skipWk = task.content.value(QStringLiteral("skip_weekends"), false).toBool()
                     || task.scheduleRule.startsWith(QStringLiteral("workday@"), Qt::CaseInsensitive);
    task.nextRun = calculateNextRun(task.scheduleRule, now, skipWk);

    if (task.type == QStringLiteral("ai_agent") || task.type == QStringLiteral("smart_task")) {
        saveTask(task);
        QString mode = task.content.value(QStringLiteral("task_mode")).toString().trimmed();
        QString prompt = task.content.value(QStringLiteral("prompt")).toString().trimmed();
        if (prompt.isEmpty()) prompt = task.content.value(QStringLiteral("message")).toString().trimmed();
        if (mode.isEmpty() && looksLikeGithubDiscoveryIntent(task.name, prompt)) {
            mode = QStringLiteral("github_trending");
        }
        if (mode == QStringLiteral("github_trending")) {
            executeGithubDiscoveryTask(task, forced);
        } else {
            executeGeneralAiTask(task, forced);
        }
        return;
    }

    if (task.type == QStringLiteral("command")) {
        saveTask(task);
        executeCommandTask(task);
        return;
    }

    QVariantMap notification;
    notification["agentId"] = task.id;
    notification["agentName"] = task.name;
    notification["agentType"] = task.type;
    notification["executedAt"] = now.toString("yyyy-MM-dd HH:mm:ss");

    if (task.type == QStringLiteral("curriculum")) {
        QVariantList topics = getCurriculumTopicsForTask(task);
        int totalDays = topics.size() > 0 ? topics.size() : task.content.value(QStringLiteral("total_days"), 30).toInt();
        int curDay = task.content.value(QStringLiteral("current_day"), 1).toInt();

        if (curDay > totalDays) {
            notification["title"] = QStringLiteral("🎉 恭喜！【%1】30天知识与实战项目已全部学完！").arg(task.name);
            notification["summary"] = QStringLiteral("您已达成整整 %1 天阶梯通关，已掌握从入门到工业级实战项目落地的完整能力。").arg(totalDays);
            notification["day"] = curDay;
            notification["totalDays"] = totalDays;
            notification["isCompleted"] = true;
            logExecution(task.id, notification["title"].toString(), notification["summary"].toString(), QStringLiteral("COMPLETED"));
        } else if (topics.size() >= curDay) {
            QVariantMap topic = topics.at(curDay - 1).toMap();
            QString title = topic.value("title").toString();
            int diff = topic.value("difficulty", 1).toInt();
            QString summary = topic.value("summary").toString();
            QVariantList kps = topic.value("key_points").toList();
            QString codeSnippet = topic.value("code_example").toString();
            QString pitfall = topic.value("pitfall_or_interview").toString();
            QString stage = topic.value("stage").toString();

            notification["day"] = curDay;
            notification["totalDays"] = totalDays;
            notification["stage"] = stage;
            notification["title"] = QStringLiteral("Day %1: %2").arg(QString::number(curDay).rightJustified(2, '0'), title);
            notification["topicTitle"] = title;
            notification["difficulty"] = diff;
            notification["stars"] = QStringLiteral("⭐").repeated(diff);
            notification["summary"] = summary;
            notification["keyPoints"] = kps;
            notification["codeSnippet"] = codeSnippet;
            notification["pitfall"] = pitfall;

            // 写入本地 Markdown 学习笔记
            const QString notesDir = learningNotesDir();
            bool isRust = (task.name.contains("Rust", Qt::CaseInsensitive) || task.id.contains("rust", Qt::CaseInsensitive));
            QString prefix = isRust ? QStringLiteral("Rust") : QStringLiteral("C++");
            QString safeName = QStringLiteral("%1_%2").arg(prefix, title);
            safeName.replace(QRegularExpression(QStringLiteral(R"([\/*?:"<>| ])")), QStringLiteral("_"));
            const QString notePath = QDir(notesDir).filePath(QStringLiteral("Day_%1_%2.md").arg(QString::number(curDay).rightJustified(2, '0'), safeName));

            QFile nf(notePath);
            if (nf.open(QIODevice::WriteOnly | QIODevice::Text)) {
                QTextStream out(&nf);
                out.setEncoding(QStringConverter::Utf8);
                out << "# " << notification["title"].toString() << "\n\n";
                out << "- **所属任务**：" << task.name << "\n";
                out << "- **所属阶段**：" << stage << "\n";
                out << "- **难度等级**：" << notification["stars"].toString() << " (" << diff << "/5)\n";
                out << "- **推送时间**：" << now.toString("yyyy-MM-dd HH:mm:ss") << "\n";
                out << "- **进度归档**：Day " << curDay << " / " << totalDays << " 天\n\n";
                out << "---\n\n## 📌 核心概述\n> " << summary << "\n\n";
                out << "---\n\n## 💡 深度要点\n";
                for (const auto &p : kps) {
                    out << "- **" << p.toString() << "**\n";
                }
                QString lang = isRust ? "rust" : "cpp";
                out << "\n---\n\n## 💻 经典精辟代码示例\n```" << lang << "\n" << codeSnippet << "\n```\n\n";
                out << "---\n\n## ⚠️ 常见避坑与面试重点\n> " << pitfall << "\n\n";
                out << "---\n*💡 GoldPriceBar 自动化学习 Agent 定时推送 · 掌握系统级内功*\n";
                nf.close();
            }
            notification["notePath"] = notePath;

            // 自动推算推进到下一天
            task.content["current_day"] = curDay + 1;
            logExecution(task.id, notification["title"].toString(), QStringLiteral("笔记已保存至: %1").arg(notePath), QStringLiteral("SUCCESS"));
        } else {
            // 没有大纲数据的自定义任务兜底推进
            QString msg = task.content.value("message").toString().trimmed();
            if (msg.isEmpty()) msg = task.content.value("prompt").toString().trimmed();
            if (msg.isEmpty()) msg = task.name;

            notification["day"] = curDay;
            notification["totalDays"] = totalDays;
            notification["stage"] = QStringLiteral("阶梯推进阶段 (Day %1/%2)").arg(curDay).arg(totalDays);
            notification["summary"] = msg;
            notification["prompt"] = msg;
            notification["title"] = QStringLiteral("Day %1: %2").arg(QString::number(curDay).rightJustified(2, '0'), task.name);
            task.content["current_day"] = curDay + 1;
            logExecution(task.id, notification["title"].toString(), msg, QStringLiteral("SUCCESS"));
        }
    } else {
        // 纯定时提醒模式
        QString msg = task.content.value("message").toString().trimmed();
        if (msg.isEmpty()) {
            msg = task.content.value("prompt").toString().trimmed();
        }
        if (msg.isEmpty()) {
            msg = QStringLiteral("自动化任务定时提醒");
        }
        notification["title"] = QStringLiteral("⏰ 任务提醒：%1").arg(task.name);
        notification["summary"] = msg;
        notification["prompt"] = msg;
        logExecution(task.id, notification["title"].toString(), msg, QStringLiteral("SUCCESS"));
    }

    saveTask(task);
    emit agentTriggered(notification);
}

void AgentService::executeCommandTask(const AgentTask &task) {
    const QString cmd = task.content.value(QStringLiteral("command")).toString().trimmed();
    QVariantMap notification;
    notification[QStringLiteral("agentId")] = task.id;
    notification[QStringLiteral("agentName")] = task.name;
    notification[QStringLiteral("agentType")] = task.type;
    notification[QStringLiteral("executedAt")] = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
    notification[QStringLiteral("title")] = QStringLiteral("💻 [%1] 系统脚本已执行").arg(task.name);

    if (cmd.isEmpty()) {
        notification[QStringLiteral("summary")] = QStringLiteral("未配置任何执行命令");
        logExecution(task.id, notification[QStringLiteral("title")].toString(),
                     notification[QStringLiteral("summary")].toString(), QStringLiteral("FAILED"));
        emit agentTriggered(notification);
        return;
    }

    m_runningAgents.insert(task.id);
    auto *proc = new QProcess(this);
    auto *timeoutTimer = new QTimer(proc);
    timeoutTimer->setSingleShot(true);
    connect(timeoutTimer, &QTimer::timeout, proc, [proc]() {
        if (proc->state() != QProcess::NotRunning) {
            proc->kill();
        }
    });

    connect(proc, &QProcess::finished, this, [this, proc, timeoutTimer, task, notification](int exitCode, QProcess::ExitStatus exitStatus) mutable {
        timeoutTimer->stop();
        m_runningAgents.remove(task.id);
        const QString out = QString::fromUtf8(proc->readAllStandardOutput()).trimmed();
        const QString err = QString::fromUtf8(proc->readAllStandardError()).trimmed();
        proc->deleteLater();

        QString summary;
        if (exitStatus == QProcess::CrashExit) {
            summary = err.isEmpty() ? QStringLiteral("命令执行超时或异常终止") : err;
        } else if (!out.isEmpty()) {
            summary = out;
        } else if (!err.isEmpty()) {
            summary = err;
        } else {
            summary = QStringLiteral("执行完成 (退出码 %1，无控制台输出)").arg(exitCode);
        }

        notification[QStringLiteral("summary")] = summary;
        logExecution(task.id, notification[QStringLiteral("title")].toString(), summary,
                     (exitStatus == QProcess::NormalExit && exitCode == 0) ? QStringLiteral("SUCCESS") : QStringLiteral("FAILED"));
        emit agentTriggered(notification);
    });

    connect(proc, &QProcess::errorOccurred, this, [this, proc, timeoutTimer, task, notification](QProcess::ProcessError error) mutable {
        if (error == QProcess::FailedToStart) {
            timeoutTimer->stop();
            m_runningAgents.remove(task.id);
            const QString msg = QStringLiteral("无法启动命令: %1").arg(proc->errorString());
            proc->deleteLater();
            notification[QStringLiteral("summary")] = msg;
            logExecution(task.id, notification[QStringLiteral("title")].toString(), msg, QStringLiteral("FAILED"));
            emit agentTriggered(notification);
        }
    });

    timeoutTimer->start(30000);
    proc->startCommand(cmd);
}

void AgentService::executeGeneralAiTask(const AgentTask &task, bool forced) {
    Q_UNUSED(forced)
    QString prompt = task.content.value(QStringLiteral("prompt")).toString().trimmed();
    if (prompt.isEmpty()) {
        prompt = task.content.value(QStringLiteral("message")).toString().trimmed();
    }
    if (prompt.isEmpty()) {
        prompt = task.name;
    }

    m_runningAgents.insert(task.id);

    const QString sysPrompt = QStringLiteral(
        "你是一个运行在桌面自动化任务中心中的智能 Agent 助手。\n"
        "请直接围绕用户的定时任务指令进行专业整理、思考与回答，给出条理清晰、结构化且可立即使用的中文 Markdown 结果。\n"
        "注意：若任务需要查询未提供给你的实时外部网页数据，请明确说明无法联网获取的部分并给出可落地的替代方案，严禁编造虚构链接或数据。"
    );

    AgentAiService::instance().sendCompletion(
        sysPrompt, prompt, this,
        [this, task, prompt](bool ok, const QString &textOrErr, const QString &prov, const QString &mdl) {
            m_runningAgents.remove(task.id);

            QVariantMap notification;
            notification[QStringLiteral("agentId")] = task.id;
            notification[QStringLiteral("agentName")] = task.name;
            notification[QStringLiteral("agentType")] = QStringLiteral("ai_agent");
            notification[QStringLiteral("taskMode")] = QStringLiteral("general_ai");
            notification[QStringLiteral("executedAt")] = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
            notification[QStringLiteral("prompt")] = prompt;

            if (ok) {
                const QString title = QStringLiteral("🤖 AI 智能任务完成：%1").arg(task.name);
                notification[QStringLiteral("title")] = title;
                notification[QStringLiteral("summary")] = textOrErr;
                logExecution(task.id, title, QStringLiteral("[%1/%2]\n%3").arg(prov, mdl, textOrErr), QStringLiteral("SUCCESS"));
            } else {
                const QString title = QStringLiteral("⚠️ AI 任务执行失败：%1").arg(task.name);
                notification[QStringLiteral("title")] = title;
                notification[QStringLiteral("summary")] = textOrErr;
                logExecution(task.id, title, textOrErr, QStringLiteral("FAILED"));
            }
            emit agentTriggered(notification);
        });
}

void AgentService::executeGithubDiscoveryTask(const AgentTask &task, bool forced) {
    if (!m_nam) {
        m_nam = new QNetworkAccessManager(this);
    }
    m_runningAgents.insert(task.id);

    QString keywords = task.content.value(QStringLiteral("keywords")).toString().trimmed();
    if (keywords.isEmpty()) {
        QString prompt = task.content.value(QStringLiteral("prompt")).toString().trimmed();
        if (prompt.isEmpty()) prompt = task.content.value(QStringLiteral("message")).toString().trimmed();
        keywords = extractKeywordsFromPrompt(task.name, prompt);
    }
    const int lookbackDays = qBound(1, task.content.value(QStringLiteral("lookback_days"), 7).toInt(), 90);
    const int maxResults = qBound(1, task.content.value(QStringLiteral("max_results"), 5).toInt(), 10);

    fetchGithubCandidates(task, keywords, lookbackDays, maxResults, false, QList<QVariantMap>(), forced);
}

void AgentService::setGithubSearchEndpointForTest(const QString &url) {
    g_githubSearchEndpointOverride = url.trimmed();
}

void AgentService::fetchGithubCandidates(const AgentTask &task,
                                         const QString &keywords,
                                         int lookbackDays,
                                         int maxResults,
                                         bool fallbackPushedMode,
                                         const QList<QVariantMap> &accumulated,
                                         bool forced)
{
    const QString queryStr = buildGithubSearchQuery(keywords, lookbackDays, fallbackPushedMode);
    QUrl url(g_githubSearchEndpointOverride.isEmpty()
                 ? QStringLiteral("https://api.github.com/search/repositories")
                 : g_githubSearchEndpointOverride);
    QUrlQuery uq;
    uq.addQueryItem(QStringLiteral("q"), queryStr);
    uq.addQueryItem(QStringLiteral("sort"), QStringLiteral("stars"));
    uq.addQueryItem(QStringLiteral("order"), QStringLiteral("desc"));
    uq.addQueryItem(QStringLiteral("per_page"), QStringLiteral("30"));
    url.setQuery(uq);

    QNetworkRequest req(url);
    req.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GoldPriceBarLite/1.4.0 (GitHub Discovery Agent)"));
    req.setRawHeader("Accept", "application/vnd.github+json");
    req.setRawHeader("X-GitHub-Api-Version", "2022-11-28");
    req.setTransferTimeout(15000);
    req.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);

    Logger::info(QStringLiteral("AgentService: querying GitHub Search API [%1] q=%2")
                     .arg(fallbackPushedMode ? QStringLiteral("fallback") : QStringLiteral("primary"), queryStr));

    QNetworkReply *reply = m_nam->get(req);
    if (!reply) {
        m_runningAgents.remove(task.id);
        const QString err = QStringLiteral("创建 GitHub 检索网络请求失败");
        logExecution(task.id, QStringLiteral("GitHub 热门项目检索失败"), err, QStringLiteral("FAILED"));
        QVariantMap notification;
        notification[QStringLiteral("agentId")] = task.id;
        notification[QStringLiteral("agentName")] = task.name;
        notification[QStringLiteral("agentType")] = QStringLiteral("ai_agent");
        notification[QStringLiteral("taskMode")] = QStringLiteral("github_trending");
        notification[QStringLiteral("title")] = QStringLiteral("⚠️ 开源项目检索失败：%1").arg(task.name);
        notification[QStringLiteral("summary")] = err;
        emit agentTriggered(notification);
        return;
    }

    connect(reply, &QNetworkReply::finished, this, [this, reply, task, keywords, lookbackDays, maxResults, fallbackPushedMode, accumulated, forced]() {
        const auto err = reply->error();
        const QString errStr = reply->errorString();
        const int httpStatus = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
        const QByteArray body = reply->readAll();
        reply->deleteLater();

        if (err != QNetworkReply::NoError && body.isEmpty()) {
            // 若主查询已有部分累积结果且仅仅是 fallback 失败，继续完成已有结果
            if (fallbackPushedMode && !accumulated.isEmpty()) {
                summarizeAndPersistProjects(task, accumulated);
                return;
            }
            m_runningAgents.remove(task.id);
            QString hint;
            if (err == QNetworkReply::ProxyConnectionRefusedError || errStr.contains(QStringLiteral("Proxy"), Qt::CaseInsensitive)) {
                hint = QStringLiteral("无法连接本地代理 (127.0.0.1:%1)，请确认代理已开启或调整代理设置").arg(AppSettings::instance().proxyPort());
            } else {
                hint = QStringLiteral("访问 GitHub Search API 失败: %1 (HTTP %2)").arg(errStr, QString::number(httpStatus));
            }
            logExecution(task.id, QStringLiteral("GitHub 热门项目检索失败"), hint, QStringLiteral("FAILED"));
            QVariantMap notification;
            notification[QStringLiteral("agentId")] = task.id;
            notification[QStringLiteral("agentName")] = task.name;
            notification[QStringLiteral("agentType")] = QStringLiteral("ai_agent");
            notification[QStringLiteral("taskMode")] = QStringLiteral("github_trending");
            notification[QStringLiteral("title")] = QStringLiteral("⚠️ 开源项目检索失败：%1").arg(task.name);
            notification[QStringLiteral("summary")] = hint;
            emit agentTriggered(notification);
            return;
        }

        if (httpStatus >= 400) {
            if (fallbackPushedMode && !accumulated.isEmpty()) {
                summarizeAndPersistProjects(task, accumulated);
                return;
            }
            m_runningAgents.remove(task.id);
            QString apiMsg;
            const QJsonDocument errDoc = QJsonDocument::fromJson(body);
            if (errDoc.isObject()) {
                apiMsg = errDoc.object().value(QStringLiteral("message")).toString();
            }
            const QString hint = QStringLiteral("GitHub API 返回 HTTP %1: %2")
                                     .arg(httpStatus)
                                     .arg(apiMsg.isEmpty() ? errStr : apiMsg);
            logExecution(task.id, QStringLiteral("GitHub API 响应异常"), hint, QStringLiteral("FAILED"));
            QVariantMap notification;
            notification[QStringLiteral("agentId")] = task.id;
            notification[QStringLiteral("agentName")] = task.name;
            notification[QStringLiteral("agentType")] = QStringLiteral("ai_agent");
            notification[QStringLiteral("taskMode")] = QStringLiteral("github_trending");
            notification[QStringLiteral("title")] = QStringLiteral("⚠️ 开源项目检索受限：%1").arg(task.name);
            notification[QStringLiteral("summary")] = hint;
            emit agentTriggered(notification);
            return;
        }

        const QList<QVariantMap> parsed = parseGithubSearchResponse(body);
        QList<QVariantMap> merged = accumulated;
        QSet<QString> seenBatch;
        for (const QVariantMap &item : merged) {
            seenBatch.insert(item.value(QStringLiteral("repoFullName")).toString().toLower());
        }

        const QList<QVariantMap> fresh = filterUnnotifiedProjects(task.id, parsed, maxResults);
        for (const QVariantMap &item : fresh) {
            const QString key = item.value(QStringLiteral("repoFullName")).toString().toLower();
            if (!seenBatch.contains(key)) {
                seenBatch.insert(key);
                merged.append(item);
                if (merged.size() >= maxResults) break;
            }
        }

        // 若近期新建仓库不足 maxResults（比如大部分已提醒过或关键词较窄），自动补充近期高活跃仓库
        if (merged.size() < maxResults && !fallbackPushedMode) {
            fetchGithubCandidates(task, keywords, lookbackDays, maxResults, true, merged, forced);
            return;
        }

        if (merged.isEmpty()) {
            m_runningAgents.remove(task.id);
            const QString msg = QStringLiteral("本次检索到的热门 GitHub 项目均已提醒并归档在数据库中（共去重过滤），相同项目不重复推送。");
            logExecution(task.id, QStringLiteral("暂无新的高热开源项目"), msg, QStringLiteral("SKIPPED"));
            if (forced) {
                QVariantMap notification;
                notification[QStringLiteral("agentId")] = task.id;
                notification[QStringLiteral("agentName")] = task.name;
                notification[QStringLiteral("agentType")] = QStringLiteral("ai_agent");
                notification[QStringLiteral("taskMode")] = QStringLiteral("github_trending");
                notification[QStringLiteral("title")] = QStringLiteral("✅ %1：暂无新的未推送项目").arg(task.name);
                notification[QStringLiteral("summary")] = msg;
                emit agentTriggered(notification);
            }
            return;
        }

        summarizeAndPersistProjects(task, merged);
    });
}

void AgentService::summarizeAndPersistProjects(const AgentTask &task, const QList<QVariantMap> &selected) {
    auto finalizeAndNotify = [this, task](QList<QVariantMap> enriched, bool aiUsed) {
        for (QVariantMap &repo : enriched) {
            if (repo.value(QStringLiteral("aiSummary")).toString().trimmed().isEmpty()) {
                repo[QStringLiteral("aiSummary")] = formatFallbackProjectSummary(repo);
            }
        }

        saveDiscoveredProjects(task.id, enriched);

        const QString summaryText = formatGithubNotificationSummary(enriched, aiUsed);
        const QString title = QStringLiteral("🔥 发现 %1 个本周高热开源项目（已去重入库）").arg(enriched.size());
        logExecution(task.id, title, summaryText, QStringLiteral("SUCCESS"));

        QVariantList projectList;
        for (const QVariantMap &repo : enriched) {
            projectList.append(repo);
        }

        QVariantMap notification;
        notification[QStringLiteral("agentId")] = task.id;
        notification[QStringLiteral("agentName")] = task.name;
        notification[QStringLiteral("agentType")] = QStringLiteral("ai_agent");
        notification[QStringLiteral("taskMode")] = QStringLiteral("github_trending");
        notification[QStringLiteral("executedAt")] = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        notification[QStringLiteral("title")] = title;
        notification[QStringLiteral("summary")] = summaryText;
        notification[QStringLiteral("projects")] = projectList;
        notification[QStringLiteral("hasProjects")] = true;

        m_runningAgents.remove(task.id);
        emit agentTriggered(notification);
    };

    if (AgentAiService::instance().defaultApiKey().isEmpty()) {
        Logger::info(QStringLiteral("AgentService: no AI API key configured, using structured GitHub metadata summary"));
        finalizeAndNotify(selected, false);
        return;
    }

    QStringList repoBlocks;
    for (int i = 0; i < selected.size(); ++i) {
        const QVariantMap &r = selected.at(i);
        repoBlocks.append(QStringLiteral(
            "%1. full_name: %2\n"
            "   url: %3\n"
            "   language: %4\n"
            "   stars: %5\n"
            "   topics: %6\n"
            "   description: %7")
            .arg(i + 1)
            .arg(r.value(QStringLiteral("repoFullName")).toString(),
                 r.value(QStringLiteral("htmlUrl")).toString(),
                 r.value(QStringLiteral("language")).toString(),
                 QString::number(r.value(QStringLiteral("stars")).toInt()),
                 r.value(QStringLiteral("topics")).toString(),
                 r.value(QStringLiteral("description")).toString()));
    }

    const QString sysPrompt = QStringLiteral(
        "你是资深开源技术情报分析专家。请根据提供的 GitHub 仓库元数据，为每个项目撰写简洁、准确、客观的中文功能总结。\n"
        "要求：\n"
        "1. 严格基于给定的 description / topics / language 事实归纳其核心功能、适用场景与技术亮点，严禁编造未提及的功能；\n"
        "2. 每个项目总结控制在 40~80 个汉字；\n"
        "3. 必须且仅输出合法 JSON 数组，格式：[{\"full_name\": \"owner/repo\", \"summary\": \"中文功能总结\"}]。"
    );

    const QString userPrompt = QStringLiteral("请为以下 %1 个 GitHub 热门项目生成中文功能总结：\n\n%2")
                                   .arg(selected.size())
                                   .arg(repoBlocks.join(QStringLiteral("\n\n")));

    AgentAiService::instance().sendCompletion(
        sysPrompt, userPrompt, this,
        [selected, finalizeAndNotify](bool ok, const QString &textOrErr, const QString &, const QString &) mutable {
            QList<QVariantMap> enriched = selected;
            bool aiUsed = false;
            if (ok) {
                const QMap<QString, QString> summaryMap = parseAiProjectSummariesJson(textOrErr);
                if (!summaryMap.isEmpty()) {
                    aiUsed = true;
                    for (QVariantMap &repo : enriched) {
                        const QString key = repo.value(QStringLiteral("repoFullName")).toString().toLower();
                        if (summaryMap.contains(key)) {
                            repo[QStringLiteral("aiSummary")] = summaryMap.value(key);
                        }
                    }
                } else {
                    Logger::warn(QStringLiteral("AgentService: failed to parse AI project summaries JSON, using fallback"));
                }
            } else {
                Logger::warn(QStringLiteral("AgentService: AI summarization failed (%1), falling back to metadata").arg(textOrErr));
            }
            finalizeAndNotify(enriched, aiUsed);
        },
        QString(), QString(), QString(), QString(), 35000);
}

void AgentService::logExecution(const QString &agentId, const QString &title, const QString &detail, const QString &status) {
    {
        QMutexLocker locker(&m_mutex);
        QSqlDatabase db = QSqlDatabase::database(m_connectionName);
        QSqlQuery q(db);
        q.prepare(QStringLiteral("INSERT INTO agent_execution_logs (agent_id, executed_at, title, detail, status) VALUES (:id, :ts, :title, :detail, :status);"));
        q.bindValue(QStringLiteral(":id"), agentId);
        q.bindValue(QStringLiteral(":ts"), QDateTime::currentDateTime().toString("yyyy-MM-dd HH:mm:ss"));
        q.bindValue(QStringLiteral(":title"), title);
        q.bindValue(QStringLiteral(":detail"), detail);
        q.bindValue(QStringLiteral(":status"), status);
        q.exec();
    }
    emit executionLogsUpdated();
}
