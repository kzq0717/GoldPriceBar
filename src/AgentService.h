#ifndef AGENTSERVICE_H
#define AGENTSERVICE_H

#include <QObject>
#include <QString>
#include <QVariantMap>
#include <QVariantList>
#include <QDateTime>
#include <QDate>
#include <QVector>
#include <QList>
#include <QMap>
#include <QSet>
#include <QTimer>
#include <QRecursiveMutex>
#include <QNetworkAccessManager>

struct AgentTask {
    QString id;
    QString name;
    QString type;           // "ai_agent", "curriculum", "reminder", "command"
    QString scheduleRule;   // "10:00", "daily@10:00", "workday@10:00", "interval:60"
    bool enabled = true;
    QVariantMap content;
    QDateTime lastRun;
    QDateTime nextRun;
    QDateTime createdAt;

    QVariantMap toMap() const;
    static AgentTask fromMap(const QVariantMap &map);
};

class AgentService : public QObject {
    Q_OBJECT

public:
    static AgentService& instance();

    bool init();
    void closeDatabase();
    QString databasePath() const { return m_dbPath; }
    QString learningNotesDir() const;
    QString publishCardsDir() const;

    QVector<AgentTask> allTasks() const;
    QVariantList allTasksVariant() const;
    AgentTask getTask(const QString &id) const;

    bool saveTask(const AgentTask &task);
    bool deleteTask(const QString &id);
    bool toggleTask(const QString &id, bool enabled);

    void runTaskNow(const QString &id);
    void advanceCurriculum(const QString &id);
    void setCurriculumDay(const QString &id, int day);

    QVariantList getCurriculumCourses(const QString &language = QString()) const;
    QVariantMap getCurriculumCourseMeta(const QString &courseOrAgentId) const;
    QString resolveCurriculumCourseId(const QString &courseOrAgentId) const;
    bool setCurriculumTaskCourse(const QString &agentId, const QString &courseId, bool resetToDayOne = true);
    bool saveCurriculumCourse(const QVariantMap &courseData);
    bool saveCurriculumTopic(const QString &courseId, const QVariantMap &topicData);
    bool reloadCurriculumFromDatabase();

    QVariantList getCurriculumTopicsForTask(const AgentTask &task) const;
    QVariantList getCurriculumTopicsForAgent(const QString &agentId) const;

    QVariantMap getCurriculumTopic(int day) const;
    QVariantMap getCurriculumTopic(const QString &agentId, int day) const;
    int curriculumTotalDays(const QString &agentId = QString()) const;
    QString getCurriculumWechatSummaryMarkdown(const QString &agentId = QString()) const;
    QString getCurriculumDayWechatMarkdown(int day) const;
    QString getCurriculumDayWechatMarkdown(const QString &agentId, int day) const;

    QStringList getNoteFiles() const;
    QString getNoteContent(const QString &fileName) const;

    // 开源项目雷达数据库 & 执行日志查询接口
    bool hasDiscoveredProject(const QString &agentId, const QString &repoFullName) const;
    QList<QVariantMap> filterUnnotifiedProjects(const QString &agentId, const QList<QVariantMap> &candidates, int maxResults) const;
    bool saveDiscoveredProjects(const QString &agentId, const QList<QVariantMap> &projects);
    QVariantList getDiscoveredProjects(const QString &agentId = QString(), int limit = 100) const;
    bool deleteDiscoveredProject(int projectId);
    bool clearDiscoveredProjects(const QString &agentId = QString());
    QVariantList getExecutionLogs(const QString &agentId = QString(), int limit = 60) const;

    // 多平台发布记录与凭据配置存储
    bool savePublishRecord(const QVariantMap &record);
    QVariantList getPublishRecords(const QString &sourceType = QString(), const QString &sourceId = QString(), int limit = 100) const;
    QVariantMap getPublishStatusMap(const QString &sourceType, const QString &sourceId) const;
    bool savePublishConfig(const QString &platform, const QVariantMap &config);
    QVariantMap getPublishConfig(const QString &platform) const;
    QVariantMap getAllPublishConfigs() const;

    // 可单测的纯逻辑工具函数
    static QDateTime calculateNextRun(const QString &rule, const QDateTime &from = QDateTime::currentDateTime(), bool skipWeekends = false);
    static bool looksLikeGithubDiscoveryIntent(const QString &name, const QString &prompt);
    static QString extractKeywordsFromPrompt(const QString &name, const QString &prompt);
    static QString buildGithubSearchQuery(const QString &keywords, int lookbackDays, bool fallbackPushedMode, const QDate &today = QDate::currentDate());
    static QList<QVariantMap> parseGithubSearchResponse(const QByteArray &jsonData);
    static QMap<QString, QString> parseAiProjectSummariesJson(const QString &llmText);
    static QString formatFallbackProjectSummary(const QVariantMap &repo);
    static QString formatGithubNotificationSummary(const QList<QVariantMap> &projects, bool aiSummarized);
    static void setGithubSearchEndpointForTest(const QString &url);

signals:
    void agentTriggered(const QVariantMap &notification);
    void tasksUpdated();
    void curriculumsUpdated();
    void discoveredProjectsUpdated();
    void executionLogsUpdated();
    void publishRecordsUpdated();

private slots:
    void onTick();

private:
    explicit AgentService(QObject *parent = nullptr);
    ~AgentService() override;

    bool ensureDatabase();
    void seedCurriculumsToDatabase();
    void seedDefaultAgents();
    void migrateLegacyCurriculums();
    void migrateLegacySmartTasks();
    void loadCurriculum();
    QString resolveCourseIdForTask(const AgentTask &task) const;
    void executeTask(AgentTask &task, bool forced);
    void executeCommandTask(const AgentTask &task);
    void executeGeneralAiTask(const AgentTask &task, bool forced);
    void executeGithubDiscoveryTask(const AgentTask &task, bool forced);
    void fetchGithubCandidates(const AgentTask &task,
                               const QString &keywords,
                               int lookbackDays,
                               int maxResults,
                               bool fallbackPushedMode,
                               const QList<QVariantMap> &accumulated,
                               bool forced);
    void summarizeAndPersistProjects(const AgentTask &task, const QList<QVariantMap> &selected);
    void logExecution(const QString &agentId, const QString &title, const QString &detail, const QString &status);

    QString m_connectionName;
    QString m_dbPath;
    bool m_dbReady = false;
    QTimer *m_tickTimer = nullptr;
    QNetworkAccessManager *m_nam = nullptr;
    QSet<QString> m_runningAgents;
    QList<QVariantMap> m_courseMetaList;
    QMap<QString, QVariantMap> m_courseMetas;
    QMap<QString, QVariantList> m_curriculums;
    QVariantList m_curriculumTopics;
    mutable QRecursiveMutex m_mutex;
};

#endif // AGENTSERVICE_H
