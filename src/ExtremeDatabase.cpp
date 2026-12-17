#include "ExtremeDatabase.h"
#include "AppSettings.h"
#include "Logger.h"

#include <QSqlDatabase>
#include <QSqlQuery>
#include <QSqlError>
#include <QDir>
#include <QDebug>
#include <QDateTime>
#include <QMutex>
#include <QMutexLocker>
#include <QVariant>
#include <QMap>
#include "goldsdk/forecast.hpp"
#include <algorithm>
#include <cmath>

ExtremeDatabase& ExtremeDatabase::instance()
{
    static ExtremeDatabase inst;
    return inst;
}

ExtremeDatabase::ExtremeDatabase(QObject* parent)
    : QObject(parent)
    , m_connectionName(QStringLiteral("gold_extremes_conn"))
{
}

bool ExtremeDatabase::open()
{
    if (m_open) {
        QSqlDatabase::database(m_connectionName).close();
        QSqlDatabase::removeDatabase(m_connectionName);
        m_open = false;
    }

    const QString dataDir = AppSettings::instance().resolvedDatabaseDir();
    if (!QDir().mkpath(dataDir)) {
        qWarning() << "Cannot create database dir:" << dataDir;
        return false;
    }

    m_dbPath = QDir(dataDir).filePath(QStringLiteral("gold_extremes.db"));

    if (QSqlDatabase::contains(m_connectionName))
        QSqlDatabase::removeDatabase(m_connectionName);

    QSqlDatabase db = QSqlDatabase::addDatabase(QStringLiteral("QSQLITE"), m_connectionName);
    db.setDatabaseName(m_dbPath);
    if (!db.open()) {
        qWarning() << "SQLite open failed:" << db.lastError().text() << m_dbPath;
        return false;
    }
    if (!ensureSchema()) {
        db.close();
        return false;
    }
    m_open = true;
    qInfo() << "SQLite ready:" << m_dbPath;
    return true;
}

bool ExtremeDatabase::ensureSchema()
{
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);

    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS daily_extremes ("
            "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
            "  trade_date TEXT NOT NULL,"
            "  source TEXT NOT NULL,"
            "  high_time TEXT NOT NULL,"
            "  high_price REAL NOT NULL,"
            "  low_time TEXT NOT NULL,"
            "  low_price REAL NOT NULL,"
            "  updated_at TEXT NOT NULL,"
            "  UNIQUE(trade_date, source)"
            ")"))) {
        qWarning() << "CREATE daily_extremes failed:" << q.lastError().text();
        return false;
    }
    q.exec(QStringLiteral(
        "CREATE INDEX IF NOT EXISTS idx_daily_extremes_date ON daily_extremes(trade_date)"));

    // 分时抽样：昨日对比（按分钟去重）
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS intraday_samples ("
            "  trade_date TEXT NOT NULL,"
            "  minute_key TEXT NOT NULL,"
            "  source TEXT NOT NULL,"
            "  ts TEXT NOT NULL,"
            "  price REAL NOT NULL,"
            "  PRIMARY KEY(trade_date, minute_key, source)"
            ")"))) {
        qWarning() << "CREATE intraday_samples failed:" << q.lastError().text();
        return false;
    }

    // 日线：月份曲线用
    if (!q.exec(QStringLiteral(
            "CREATE TABLE IF NOT EXISTS daily_bars ("
            "  trade_date TEXT NOT NULL,"
            "  source TEXT NOT NULL,"
            "  open_price REAL NOT NULL,"
            "  high_price REAL NOT NULL,"
            "  low_price REAL NOT NULL,"
            "  close_price REAL NOT NULL,"
            "  updated_at TEXT NOT NULL,"
            "  unit TEXT,"
            "  PRIMARY KEY(trade_date, source)"
            ")"))) {
        qWarning() << "CREATE daily_bars failed:" << q.lastError().text();
        return false;
    }
    // 兼容旧库：补 unit 列
    q.exec(QStringLiteral("ALTER TABLE daily_bars ADD COLUMN unit TEXT"));
    q.exec(QStringLiteral(
        "UPDATE daily_bars SET unit='CNY/g' WHERE (unit IS NULL OR unit='') "
        "AND (source='zs' OR source='ms')"));
    q.exec(QStringLiteral(
        "UPDATE daily_bars SET unit='USD/oz' WHERE (unit IS NULL OR unit='') "
        "AND (source='gj' OR source='xau')"));

    // ---- 建模扩展表 ----
    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS quote_samples ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ts TEXT NOT NULL,"
        "  source TEXT NOT NULL,"
        "  price REAL NOT NULL,"
        "  change_pct REAL,"
        "  UNIQUE(ts, source)"
        ")"));
    q.exec(QStringLiteral(
        "CREATE INDEX IF NOT EXISTS idx_quote_samples_src_ts ON quote_samples(source, ts)"));

    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS secondary_quotes ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ts TEXT NOT NULL,"
        "  primary_source TEXT NOT NULL,"
        "  primary_price REAL NOT NULL,"
        "  secondary_source TEXT NOT NULL,"
        "  secondary_price REAL NOT NULL,"
        "  ratio REAL,"
        "  UNIQUE(ts, primary_source, secondary_source)"
        ")"));

    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS forecast_logs ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  made_at TEXT NOT NULL,"
        "  mature_at TEXT NOT NULL,"
        "  source TEXT NOT NULL,"
        "  mode TEXT,"
        "  pred_high REAL NOT NULL,"
        "  pred_low REAL NOT NULL,"
        "  base_price REAL,"
        "  actual_high REAL,"
        "  actual_low REAL,"
        "  settled INTEGER DEFAULT 0,"
        "  settled_at TEXT"
        ")"));
    q.exec(QStringLiteral(
        "CREATE INDEX IF NOT EXISTS idx_forecast_unsettled ON forecast_logs(settled, mature_at)"));
    // 兼容旧库：补充 brief、极值时间窗口与催化事件字段
    {
        QSqlQuery qa(db);
        qa.exec(QStringLiteral("ALTER TABLE forecast_logs ADD COLUMN brief TEXT"));
        qa.exec(QStringLiteral("ALTER TABLE forecast_logs ADD COLUMN pred_high_time TEXT"));
        qa.exec(QStringLiteral("ALTER TABLE forecast_logs ADD COLUMN pred_low_time TEXT"));
        qa.exec(QStringLiteral("ALTER TABLE forecast_logs ADD COLUMN catalyst TEXT"));
    }

    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS alert_events ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ts TEXT NOT NULL,"
        "  source TEXT NOT NULL,"
        "  kind TEXT NOT NULL,"
        "  price REAL,"
        "  threshold REAL,"
        "  note TEXT"
        ")"));
    q.exec(QStringLiteral(
        "CREATE INDEX IF NOT EXISTS idx_alert_ts ON alert_events(ts)"));

    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS session_marks ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  ts TEXT NOT NULL,"
        "  source TEXT NOT NULL,"
        "  is_open INTEGER NOT NULL,"
        "  status TEXT,"
        "  UNIQUE(ts, source)"
        ")"));


    q.exec(QStringLiteral(
        "CREATE TABLE IF NOT EXISTS simulated_trades ("
        "  id INTEGER PRIMARY KEY AUTOINCREMENT,"
        "  trade_time TEXT NOT NULL,"
        "  source TEXT NOT NULL,"
        "  action TEXT NOT NULL,"
        "  decision_tag TEXT,"
        "  price REAL NOT NULL,"
        "  grams REAL NOT NULL,"
        "  amount REAL NOT NULL,"
        "  fee REAL NOT NULL,"
        "  realized_pnl REAL DEFAULT 0,"
        "  remaining_grams REAL,"
        "  remaining_cost REAL,"
        "  note TEXT"
        ")"));
    q.exec(QStringLiteral("CREATE INDEX IF NOT EXISTS idx_sim_trades_time ON simulated_trades(trade_time)"));

    // 修复历史跨日误结算的预测记录（用对应交易日真实 daily_extremes / daily_bars 高低覆盖错配的次日数据）
    q.exec(QStringLiteral(
        "UPDATE forecast_logs SET "
        "  actual_high = (SELECT de.high_price FROM daily_extremes de "
        "                 WHERE de.trade_date = substr(forecast_logs.made_at, 1, 10) "
        "                   AND de.source = forecast_logs.source LIMIT 1), "
        "  actual_low  = (SELECT de.low_price FROM daily_extremes de "
        "                 WHERE de.trade_date = substr(forecast_logs.made_at, 1, 10) "
        "                   AND de.source = forecast_logs.source LIMIT 1) "
        "WHERE settled = 1 AND settled_at IS NOT NULL "
        "  AND substr(made_at, 1, 10) < substr(settled_at, 1, 10) "
        "  AND EXISTS (SELECT 1 FROM daily_extremes de "
        "              WHERE de.trade_date = substr(forecast_logs.made_at, 1, 10) "
        "                AND de.source = forecast_logs.source "
        "                AND de.high_price > 0 AND de.low_price > 0)"));

    return true;
}

bool ExtremeDatabase::upsertDayExtremes(const QDate& tradeDate,
                                        const QString& source,
                                        const QDateTime& highTime, double highPrice,
                                        const QDateTime& lowTime, double lowPrice)
{
    static QMutex s_mutex;
    QMutexLocker locker(&s_mutex);

    if (!m_open && !open())
        return false;
    if (!tradeDate.isValid() || highPrice <= 0.0 || lowPrice <= 0.0)
        return false;

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastWriteMs > 0 && (nowMs - m_lastWriteMs) < kMinWriteIntervalMs)
        return true;
    m_lastWriteMs = nowMs;

    if (!QSqlDatabase::contains(m_connectionName) ||
        !QSqlDatabase::database(m_connectionName).isOpen()) {
        m_open = false;
        if (!open())
            return false;
    }

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO daily_extremes "
        "(trade_date, source, high_time, high_price, low_time, low_price, updated_at) "
        "VALUES (?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(trade_date, source) DO UPDATE SET "
        "  high_time=excluded.high_time, high_price=excluded.high_price, "
        "  low_time=excluded.low_time, low_price=excluded.low_price, "
        "  updated_at=excluded.updated_at"));

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    q.addBindValue(tradeDate.toString(Qt::ISODate));
    q.addBindValue(src);
    q.addBindValue(highTime.toString(Qt::ISODateWithMs));
    q.addBindValue(highPrice);
    q.addBindValue(lowTime.toString(Qt::ISODateWithMs));
    q.addBindValue(lowPrice);
    q.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    if (!q.exec()) {
        qWarning() << "upsertDayExtremes failed:" << q.lastError().text();
        return false;
    }
    return true;
}

bool ExtremeDatabase::upsertDailyBar(const QDate& tradeDate, const QString& source, double price,
                                     const QDateTime& when)
{
    Q_UNUSED(when);
    if (!m_open && !open())
        return false;
    if (!tradeDate.isValid() || price <= 0.0)
        return false;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QString unit = defaultUnitForSource(src);
    const QString dateStr = tradeDate.toString(Qt::ISODate);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);

    q.prepare(QStringLiteral(
        "SELECT open_price, high_price, low_price FROM daily_bars WHERE trade_date=? AND source=?"));
    q.addBindValue(dateStr);
    q.addBindValue(src);
    double openP = price, highP = price, lowP = price;
    if (q.exec() && q.next()) {
        openP = q.value(0).toDouble();
        highP = qMax(q.value(1).toDouble(), price);
        lowP = qMin(q.value(2).toDouble(), price);
    }

    QSqlQuery u(db);
    u.prepare(QStringLiteral(
        "INSERT INTO daily_bars (trade_date, source, open_price, high_price, low_price, close_price, updated_at, unit) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(trade_date, source) DO UPDATE SET "
        "  high_price=excluded.high_price, "
        "  low_price=excluded.low_price, "
        "  close_price=excluded.close_price, "
        "  unit=excluded.unit, "
        "  updated_at=excluded.updated_at"));
    u.addBindValue(dateStr);
    u.addBindValue(src);
    u.addBindValue(openP);
    u.addBindValue(highP);
    u.addBindValue(lowP);
    u.addBindValue(price);
    u.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODateWithMs));
    u.addBindValue(unit);
    if (!u.exec()) {
        qWarning() << "upsertDailyBar failed:" << u.lastError().text();
        return false;
    }
    return true;
}

bool ExtremeDatabase::refreshDailyBarFromPoints(const QDate& tradeDate, const QString& source,
                                                const QVector<QPair<qint64, double>>& points)
{
    if (!m_open && !open())
        return false;
    if (!tradeDate.isValid() || points.isEmpty())
        return false;

    double openP = 0, highP = 0, lowP = 0, closeP = 0;
    bool first = true;
    for (const auto& pt : points) {
        if (pt.second <= 0.0)
            continue;
        if (first) {
            openP = highP = lowP = closeP = pt.second;
            first = false;
        } else {
            highP = qMax(highP, pt.second);
            lowP = qMin(lowP, pt.second);
            closeP = pt.second;
        }
    }
    if (first)
        return false;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QString unit = defaultUnitForSource(src);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery u(db);
    u.prepare(QStringLiteral(
        "INSERT INTO daily_bars (trade_date, source, open_price, high_price, low_price, close_price, updated_at, unit) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(trade_date, source) DO UPDATE SET "
        "  open_price=excluded.open_price, high_price=excluded.high_price, "
        "  low_price=excluded.low_price, close_price=excluded.close_price, "
        "  unit=excluded.unit, updated_at=excluded.updated_at"));
    u.addBindValue(tradeDate.toString(Qt::ISODate));
    u.addBindValue(src);
    u.addBindValue(openP);
    u.addBindValue(highP);
    u.addBindValue(lowP);
    u.addBindValue(closeP);
    u.addBindValue(QDateTime::currentDateTime().toString(Qt::ISODate));
    u.addBindValue(unit);
    if (!u.exec()) {
        qWarning() << "refreshDailyBarFromPoints failed:" << u.lastError().text();
        return false;
    }
    return true;
}



QVector<QPair<QDateTime, double>> ExtremeDatabase::loadMonthCloses(int year, int month,
                                                                   const QString& source) const
{
    QVector<QPair<QDateTime, double>> out;
    if (!m_open || year < 1970 || month < 1 || month > 12)
        return out;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QString prefix = QStringLiteral("%1-%2")
                               .arg(year, 4, 10, QChar('0'))
                               .arg(month, 2, 10, QChar('0'));
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT trade_date, close_price FROM daily_bars "
        "WHERE source=? AND trade_date LIKE ? AND close_price>0 "
        "ORDER BY trade_date ASC"));
    q.addBindValue(src);
    q.addBindValue(prefix + QStringLiteral("-%"));
    if (!q.exec())
        return out;
    while (q.next()) {
        const QDate d = QDate::fromString(q.value(0).toString(), Qt::ISODate);
        const double c = q.value(1).toDouble();
        if (!d.isValid() || c <= 0.0)
            continue;
        out.append({QDateTime(d, QTime(12, 0)), c});
    }
    return out;
}

bool ExtremeDatabase::monthRange(int year, int month, const QString& source,
                                 double& outHigh, double& outLow, int& outDays) const
{
    outHigh = outLow = 0;
    outDays = 0;
    if (!m_open)
        return false;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QString prefix = QStringLiteral("%1-%2")
                               .arg(year, 4, 10, QChar('0'))
                               .arg(month, 2, 10, QChar('0'));
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT MAX(high_price), MIN(low_price), COUNT(*) FROM daily_bars "
        "WHERE source=? AND trade_date LIKE ?"));
    q.addBindValue(src);
    q.addBindValue(prefix + QStringLiteral("-%"));
    if (!q.exec() || !q.next())
        return false;
    outHigh = q.value(0).toDouble();
    outLow = q.value(1).toDouble();
    outDays = q.value(2).toInt();
    return outDays > 0 && outHigh > 0.0;
}

bool ExtremeDatabase::insertIntradaySample(const QDateTime& ts, const QString& source, double price)
{
    if (!m_open && !open())
        return false;
    if (!ts.isValid() || price <= 0.0)
        return false;

    // 节流：全局至少间隔 20s 写一次抽样（与实时刷新解耦）
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    static qint64 s_lastSampleMs = 0;
    if (s_lastSampleMs > 0 && (nowMs - s_lastSampleMs) < 20000)
        return true;
    s_lastSampleMs = nowMs;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QString dateStr = ts.date().toString(Qt::ISODate);
    const QString minuteKey = ts.toString(QStringLiteral("HH:mm"));

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery u(db);
    u.prepare(QStringLiteral(
        "INSERT INTO intraday_samples (trade_date, minute_key, source, ts, price) "
        "VALUES (?, ?, ?, ?, ?) "
        "ON CONFLICT(trade_date, minute_key, source) DO UPDATE SET "
        "  ts=excluded.ts, price=excluded.price"));
    u.addBindValue(dateStr);
    u.addBindValue(minuteKey);
    u.addBindValue(src);
    u.addBindValue(ts.toString(Qt::ISODateWithMs));
    u.addBindValue(price);
    if (!u.exec()) {
        qWarning() << "insertIntradaySample failed:" << u.lastError().text();
        return false;
    }
    return true;
}

bool ExtremeDatabase::backfillIntradaySamplesFromChart(
    const QDate& tradeDate, const QString& source,
    const QVector<QPair<qint64, double>>& points)
{
    if (!m_open && !open())
        return false;
    if (!tradeDate.isValid() || points.isEmpty())
        return false;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QString fallbackDateStr = tradeDate.toString(Qt::ISODate);

    // 按分钟归并（严格校验时间戳日期与 tradeDate 一致，避免盘前/节假日用上一交易日覆盖今日分时）
    QMap<QString, QPair<QDateTime, double>> bucketMap;
    for (const auto& pt : points) {
        if (pt.first <= 0 || pt.second <= 0.0)
            continue;
        const QDateTime rawDt = QDateTime::fromSecsSinceEpoch(pt.first);
        if (!rawDt.isValid() || rawDt.date() != tradeDate)
            continue;
        const QString minuteKey = rawDt.toString(QStringLiteral("HH:mm"));
        bucketMap.insert(minuteKey, {rawDt, pt.second});
    }
    if (bucketMap.isEmpty())
        return false;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    db.transaction();
    QSqlQuery u(db);
    u.prepare(QStringLiteral(
        "INSERT INTO intraday_samples (trade_date, minute_key, source, ts, price) "
        "VALUES (?, ?, ?, ?, ?) "
        "ON CONFLICT(trade_date, minute_key, source) DO UPDATE SET "
        "  ts=excluded.ts, price=excluded.price"));
    for (auto it = bucketMap.cbegin(); it != bucketMap.cend(); ++it) {
        u.addBindValue(fallbackDateStr);
        u.addBindValue(it.key());
        u.addBindValue(src);
        u.addBindValue(it.value().first.toString(Qt::ISODateWithMs));
        u.addBindValue(it.value().second);
        u.exec();
    }
    return db.commit();
}

QVector<QPair<QDateTime, double>> ExtremeDatabase::loadIntradaySamples(
    const QDate& day, const QString& source) const
{
    QVector<QPair<QDateTime, double>> out;
    if (!m_open || !day.isValid())
        return out;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT ts, price, minute_key FROM intraday_samples "
        "WHERE trade_date=? AND source=? ORDER BY minute_key ASC"));
    q.addBindValue(day.toString(Qt::ISODate));
    q.addBindValue(src);
    if (!q.exec())
        return out;
    while (q.next()) {
        const QString tsStr = q.value(0).toString();
        QDateTime dt = QDateTime::fromString(tsStr, Qt::ISODateWithMs);
        if (!dt.isValid())
            dt = QDateTime::fromString(tsStr, Qt::ISODate);
        if (!dt.isValid())
            dt = QDateTime::fromString(tsStr, QStringLiteral("yyyy-MM-dd HH:mm:ss"));
        if (!dt.isValid()) {
            const QString mKey = q.value(2).toString();
            const QTime t = QTime::fromString(mKey, QStringLiteral("HH:mm"));
            if (t.isValid())
                dt = QDateTime(day, t);
        }
        const double p = q.value(1).toDouble();
        if (dt.isValid() && p > 0.0) {
            const QTime localTime = dt.toLocalTime().time();
            out.append({QDateTime(day, localTime), p});
        }
    }
    return out;
}

bool ExtremeDatabase::purgeIntradayOlderThan(int keepDays)
{
    if (!m_open && !open())
        return false;
    const QDate cut = QDate::currentDate().addDays(-qMax(1, keepDays));
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral("DELETE FROM intraday_samples WHERE trade_date < ?"));
    q.addBindValue(cut.toString(Qt::ISODate));
    return q.exec();
}


QVector<QPair<QDateTime, double>> ExtremeDatabase::loadDailyClosesRange(
    const QDate& from, const QDate& to, const QString& source) const
{
    QVector<QPair<QDateTime, double>> out;
    if (!m_open || !from.isValid() || !to.isValid() || from > to)
        return out;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT trade_date, close_price, high_price, low_price FROM daily_bars "
        "WHERE source=? AND trade_date>=? AND trade_date<=? ORDER BY trade_date ASC"));
    q.addBindValue(src);
    q.addBindValue(from.toString(Qt::ISODate));
    q.addBindValue(to.toString(Qt::ISODate));
    if (!q.exec()) {
        qWarning() << "loadDailyClosesRange:" << q.lastError().text();
        return out;
    }
    while (q.next()) {
        const QDate d = QDate::fromString(q.value(0).toString(), Qt::ISODate);
        const double close = q.value(1).toDouble();
        if (!d.isValid() || close <= 0.0)
            continue;
        out.append({QDateTime(d, QTime(15, 0)), close});
    }
    return out;
}

double ExtremeDatabase::computeAtr(int days, const QString& source) const
{
    if (!m_open || days <= 0)
        return 0.0;
    const auto bars = loadRecentDailyBars(days * 3, source);
    if (bars.size() < 2)
        return 0.0;

    // Wilder 平滑 ATR（旧→新递推，对节假日跳空单日异常 TR 有天然衰减抗噪性）
    std::vector<double> trs;
    trs.reserve(bars.size());
    for (size_t i = 0; i < bars.size(); ++i) {
        const auto& b = bars[i];
        double tr = std::max(0.0, b.high - b.low);
        if (i > 0 && bars[i - 1].close > 0.0) {
            const double prevC = bars[i - 1].close;
            tr = std::max({tr, std::abs(b.high - prevC), std::abs(b.low - prevC)});
        }
        trs.push_back(tr);
    }
    if (trs.empty())
        return 0.0;

    const int initLen = std::min(days, static_cast<int>(trs.size()));
    double atr = 0.0;
    for (int i = 0; i < initLen; ++i)
        atr += trs[static_cast<size_t>(i)];
    atr /= static_cast<double>(initLen);

    for (size_t i = static_cast<size_t>(initLen); i < trs.size(); ++i) {
        atr = (atr * static_cast<double>(initLen - 1) + trs[i]) / static_cast<double>(initLen);
    }
    return atr;
}

std::vector<goldsdk::DailyBar> ExtremeDatabase::loadRecentDailyBars(int maxDays, const QString& source) const
{
    std::vector<goldsdk::DailyBar> out;
    if (!m_open || maxDays <= 0)
        return out;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT trade_date, open_price, high_price, low_price, close_price FROM daily_bars "
        "WHERE source=? AND trade_date < ? AND high_price > 0 AND low_price > 0 AND close_price > 0 "
        "ORDER BY trade_date DESC LIMIT ?"));
    q.addBindValue(src);
    q.addBindValue(QDate::currentDate().toString(Qt::ISODate));
    q.addBindValue(maxDays);
    if (!q.exec())
        return out;

    while (q.next()) {
        goldsdk::DailyBar b;
        b.tradeDate = q.value(0).toString().toStdString();
        b.source = src.toStdString();
        b.open = q.value(1).toDouble();
        b.high = q.value(2).toDouble();
        b.low = q.value(3).toDouble();
        b.close = q.value(4).toDouble();
        if (b.open <= 0.0) b.open = b.close;
        out.push_back(b);
    }
    std::reverse(out.begin(), out.end()); // 旧 → 新
    return out;
}

std::vector<int> ExtremeDatabase::loadHistoricalPeakBucketCounts(int lookbackDays, const QString& source) const
{
    std::vector<int> counts(48, 0);
    if (!m_open || lookbackDays <= 0)
        return counts;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QDate fromDate = QDate::currentDate().addDays(-lookbackDays);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT high_time FROM daily_extremes "
        "WHERE source=? AND trade_date>=? AND trade_date<?"));
    q.addBindValue(src);
    q.addBindValue(fromDate.toString(Qt::ISODate));
    q.addBindValue(QDate::currentDate().toString(Qt::ISODate));
    if (!q.exec())
        return counts;

    while (q.next()) {
        const QString ts = q.value(0).toString();
        QDateTime dt = QDateTime::fromString(ts, Qt::ISODateWithMs);
        if (!dt.isValid()) dt = QDateTime::fromString(ts, Qt::ISODate);
        if (!dt.isValid()) continue;
        const QTime t = dt.time();
        const int mins = t.hour() * 60 + t.minute();
        const int bucket = std::clamp(mins / 30, 0, 47);
        counts[static_cast<size_t>(bucket)] += 1;
    }
    return counts;
}

std::vector<double> ExtremeDatabase::loadHistoricalBucketVarWeights(int lookbackDays, const QString& source) const
{
    std::vector<double> varSum(48, 0.0);
    if (!m_open || lookbackDays <= 0)
        return varSum;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QDate fromDate = QDate::currentDate().addDays(-lookbackDays);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT trade_date, minute_key, price FROM intraday_samples "
        "WHERE source=? AND trade_date>=? AND trade_date<? AND price>0 "
        "ORDER BY trade_date ASC, minute_key ASC"));
    q.addBindValue(src);
    q.addBindValue(fromDate.toString(Qt::ISODate));
    q.addBindValue(QDate::currentDate().toString(Qt::ISODate));
    if (!q.exec())
        return varSum;

    QString prevDay;
    double prevPx = 0.0;
    int prevMins = -1;
    std::vector<int> bucketSamples(48, 0);

    while (q.next()) {
        const QString day = q.value(0).toString();
        const QString mKey = q.value(1).toString();
        const double px = q.value(2).toDouble();
        const QTime t = QTime::fromString(mKey, QStringLiteral("HH:mm"));
        if (!t.isValid() || px <= 0.0)
            continue;
        const int mins = t.hour() * 60 + t.minute();
        const int bucket = std::clamp(mins / 30, 0, 47);

        if (day == prevDay && prevPx > 0.0 && prevMins >= 0) {
            const int dt = mins - prevMins;
            if (dt > 0 && dt <= 15) {
                // 对单步异常毛刺做 ±4% 缩尾处理，防止脏点拉偏整条方差曲线
                const double r = std::clamp((px - prevPx) / prevPx, -0.04, 0.04);
                const double r2 = (r * r) / static_cast<double>(dt);
                varSum[static_cast<size_t>(bucket)] += r2;
                bucketSamples[static_cast<size_t>(bucket)] += 1;
            }
        }
        prevDay = day;
        prevPx = px;
        prevMins = mins;
    }

    std::vector<double> meanVar(48, 0.0);
    double total = 0.0;
    for (int i = 0; i < 48; ++i) {
        // 至少 3 个有效分钟差样本才计入，避免孤立噪声点主导桶权重
        if (bucketSamples[static_cast<size_t>(i)] >= 3) {
            meanVar[static_cast<size_t>(i)] = varSum[static_cast<size_t>(i)] / static_cast<double>(bucketSamples[static_cast<size_t>(i)]);
            total += meanVar[static_cast<size_t>(i)];
        }
    }
    if (total > 1e-18) {
        for (double& v : meanVar) v /= total;
    } else {
        std::fill(meanVar.begin(), meanVar.end(), 0.0);
    }
    return meanVar;
}

double ExtremeDatabase::computeCrossMarketLeadSignal(const QString& primarySource) const
{
    if (!m_open)
        return 0.0;
    const QString src = primarySource.isEmpty() ? QStringLiteral("zs") : primarySource;
    const bool isPrimaryLondon = (src == QStringLiteral("gj") || src == QStringLiteral("xau"));
    const QString expectedSec = isPrimaryLondon ? QStringLiteral("zs") : QStringLiteral("gj");

    // 仅取当日最近 60 条且匹配对照品种的样本，避免跨日汇率跳空与混源污染
    const QString todayStart = QDate::currentDate().toString(Qt::ISODate) + QStringLiteral("T00:00:00");
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT primary_price, secondary_price FROM secondary_quotes "
        "WHERE primary_source=? AND secondary_source=? AND ts>=? "
        "AND primary_price > 0 AND secondary_price > 0 "
        "ORDER BY id DESC LIMIT 60"));
    q.addBindValue(src);
    q.addBindValue(expectedSec);
    q.addBindValue(todayStart);
    if (!q.exec())
        return 0.0;

    // 转为旧 → 新顺序，计算与汇率水平无关的短窗对数收益差（log-return spread）
    std::vector<std::pair<double, double>> quotes;
    while (q.next()) {
        const double p1 = q.value(0).toDouble();
        const double p2 = q.value(1).toDouble();
        if (p1 > 0.0 && p2 > 0.0)
            quotes.push_back({p1, p2});
    }
    if (quotes.size() < 12)
        return 0.0;
    std::reverse(quotes.begin(), quotes.end());

    // 滚动 5 步（约 2.5~5 分钟）相对收益领先差：对 USD/CNY 慢变汇率水平天然免疫
    const size_t lag = std::min<size_t>(5, quotes.size() / 3);
    std::vector<double> spreads;
    spreads.reserve(quotes.size() - lag);
    for (size_t i = lag; i < quotes.size(); ++i) {
        const double rPrimary = std::log(quotes[i].first / quotes[i - lag].first);
        const double rSecondary = std::log(quotes[i].second / quotes[i - lag].second);
        // 国内为主源时：外盘涨幅 - 内盘涨幅 > 0 => 国内存在向上补涨领先信号
        // 伦敦金为主源时：内盘涨幅 - 外盘涨幅（方向保持一致语义）
        const double leadDiff = isPrimaryLondon ? (rPrimary - rSecondary) : (rSecondary - rPrimary);
        spreads.push_back(leadDiff);
    }
    if (spreads.size() < 8)
        return 0.0;

    const double latest = spreads.back();
    const size_t histN = spreads.size() - 1;
    double sum = 0.0;
    for (size_t i = 0; i < histN; ++i) sum += spreads[i];
    const double mean = sum / static_cast<double>(histN);
    double var = 0.0;
    for (size_t i = 0; i < histN; ++i) {
        const double d = spreads[i] - mean;
        var += d * d;
    }
    // 施加 0.0004 (4bp) 最小标准差底线，防止窄幅横盘时微小报价抖动触发 ±3 极端假信号
    const double sd = std::max(0.0004, std::sqrt(var / static_cast<double>(std::max<size_t>(1, histN - 1))));
    const double z = (latest - mean) / sd;
    return std::clamp(z, -3.0, 3.0);
}

goldsdk::ConformalScaleResult ExtremeDatabase::computeAsymmetricConformalScale(const QString& source, int maxDays) const
{
    goldsdk::ConformalScaleResult defRes;
    if (!m_open || maxDays <= 0)
        return defRes;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    // 按交易日聚合（1 交易日 = 1 独立样本），彻底避免盘中高频日志使单日垄断最近 30 条校准窗口
    q.prepare(QStringLiteral(
        "SELECT substr(made_at, 1, 10) AS d, "
        "       AVG(pred_high), AVG(pred_low), MAX(actual_high), MIN(actual_low) "
        "FROM forecast_logs "
        "WHERE settled=1 AND source=? "
        "  AND pred_high > pred_low AND pred_low > 0 "
        "  AND actual_high IS NOT NULL AND actual_low IS NOT NULL "
        "  AND actual_high >= actual_low AND actual_low > 0 "
        "GROUP BY d "
        "ORDER BY d DESC LIMIT ?"));
    q.addBindValue(src);
    q.addBindValue(maxDays);
    if (!q.exec())
        return defRes;

    std::vector<double> ph, pl, ah, al;
    while (q.next()) {
        const double pH = q.value(1).toDouble();
        const double pL = q.value(2).toDouble();
        const double aH = q.value(3).toDouble();
        const double aL = q.value(4).toDouble();
        if (pH > pL && aH >= aL && pL > 0.0 && aL > 0.0) {
            ph.push_back(pH);
            pl.push_back(pL);
            ah.push_back(aH);
            al.push_back(aL);
        }
    }
    if (ph.size() < 5)
        return defRes;

    return goldsdk::ForecastEngine::computeAsymmetricConformalScale(ph, pl, ah, al, 0.80);
}

double ExtremeDatabase::computeAdaptiveConformalScale(const QString& source, int limit) const
{
    return computeAsymmetricConformalScale(source, limit).symmetricScale;
}

double ExtremeDatabase::previousClose(const QString& source) const
{
    if (!m_open)
        return 0.0;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "SELECT close_price FROM daily_bars "
        "WHERE source=? AND trade_date < ? AND close_price > 0 "
        "ORDER BY trade_date DESC LIMIT 1"));
    q.addBindValue(src);
    q.addBindValue(QDate::currentDate().toString(Qt::ISODate));
    if (q.exec() && q.next()) {
        return q.value(0).toDouble();
    }
    return 0.0;
}

QVector<QPair<QDate, double>> ExtremeDatabase::loadRecentDailyCloses(
    int maxDays, const QString& source) const
{
    QVector<QPair<QDate, double>> out;
    if (!m_open || maxDays <= 0)
        return out;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    // 取最近 maxDays 条再正序
    q.prepare(QStringLiteral(
        "SELECT trade_date, close_price FROM daily_bars "
        "WHERE source=? AND close_price>0 "
        "ORDER BY trade_date DESC LIMIT ?"));
    q.addBindValue(src);
    q.addBindValue(maxDays);
    if (!q.exec())
        return out;
    QVector<QPair<QDate, double>> rev;
    while (q.next()) {
        const QDate d = QDate::fromString(q.value(0).toString(), Qt::ISODate);
        const double c = q.value(1).toDouble();
        if (d.isValid() && c > 0.0)
            rev.append({d, c});
    }
    for (int i = rev.size() - 1; i >= 0; --i)
        out.append(rev.at(i));
    return out;
}

bool ExtremeDatabase::upsertHistoricalClose(const QDate& tradeDate, const QString& source, double close,
                                              const QString& unit)
{
    if (!m_open && !open())
        return false;
    if (!tradeDate.isValid() || close <= 0.0)
        return false;
    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QString u = unit.isEmpty() ? defaultUnitForSource(src) : unit;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO daily_bars (trade_date, source, open_price, high_price, low_price, close_price, updated_at, unit) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?) "
        "ON CONFLICT(trade_date, source) DO UPDATE SET "
        "  close_price=excluded.close_price, "
        "  unit=excluded.unit, "
        "  updated_at=excluded.updated_at"));
    const QString now = QDateTime::currentDateTime().toString(Qt::ISODate);
    q.addBindValue(tradeDate.toString(Qt::ISODate));
    q.addBindValue(src);
    q.addBindValue(close);
    q.addBindValue(close);
    q.addBindValue(close);
    q.addBindValue(close);
    q.addBindValue(now);
    q.addBindValue(u);
    if (!q.exec()) {
        qWarning() << "upsertHistoricalClose failed:" << q.lastError().text();
        return false;
    }
    return true;
}


QString ExtremeDatabase::defaultUnitForSource(const QString& source)
{
    const QString s = source.trimmed().toLower();
    if (s == QStringLiteral("gj") || s == QStringLiteral("xau"))
        return QStringLiteral("USD/oz");
    return QStringLiteral("CNY/g");
}

double ExtremeDatabase::usdOzToCnyG(double usdPerOz, double usdCny)
{
    if (usdPerOz <= 0.0 || usdCny <= 0.0)
        return 0.0;
    constexpr double kOzToG = 31.1034768;
    return usdPerOz * usdCny / kOzToG;
}

bool ExtremeDatabase::insertQuoteSample(const QDateTime& ts, const QString& source,
                                        double price, double change)
{
    if (!m_open || price <= 0.0 || source.isEmpty())
        return false;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastQuoteSampleMs > 0 && (nowMs - m_lastQuoteSampleMs) < kQuoteSampleIntervalMs)
        return false;
    m_lastQuoteSampleMs = nowMs;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO quote_samples (ts, source, price, change_pct) "
        "VALUES (?, ?, ?, ?)"));
    q.addBindValue(ts.toString(Qt::ISODate));
    q.addBindValue(source);
    q.addBindValue(price);
    q.addBindValue(change);
    if (!q.exec()) {
        qWarning() << "insertQuoteSample:" << q.lastError().text();
        return false;
    }
    return true;
}

bool ExtremeDatabase::insertSecondaryQuote(const QDateTime& ts, const QString& primarySource,
                                           double primaryPrice, const QString& secondarySource,
                                           double secondaryPrice)
{
    if (!m_open || primaryPrice <= 0.0 || secondaryPrice <= 0.0)
        return false;
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    if (m_lastSecondaryMs > 0 && (nowMs - m_lastSecondaryMs) < kSecondarySampleIntervalMs)
        return false;
    m_lastSecondaryMs = nowMs;

    const double ratio = primaryPrice / secondaryPrice;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT OR REPLACE INTO secondary_quotes "
        "(ts, primary_source, primary_price, secondary_source, secondary_price, ratio) "
        "VALUES (?, ?, ?, ?, ?, ?)"));
    q.addBindValue(ts.toString(Qt::ISODate));
    q.addBindValue(primarySource);
    q.addBindValue(primaryPrice);
    q.addBindValue(secondarySource);
    q.addBindValue(secondaryPrice);
    q.addBindValue(ratio);
    if (!q.exec()) {
        qWarning() << "insertSecondaryQuote:" << q.lastError().text();
        return false;
    }
    return true;
}

qint64 ExtremeDatabase::insertForecastLog(const QDateTime& madeAt, const QString& source,
                                          const QString& mode, double predHigh, double predLow,
                                          double basePrice, const QString& brief,
                                          const QString& predHighTime, const QString& predLowTime,
                                          const QString& catalyst, int horizonSec)
{
    if (!m_open || predHigh <= 0.0 || predLow <= 0.0)
        return 0;
    const int effHorizon = std::max(1800, horizonSec);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO forecast_logs "
        "(made_at, mature_at, source, mode, pred_high, pred_low, base_price, brief, "
        " pred_high_time, pred_low_time, catalyst, settled) "
        "VALUES (?, ?, ?, ?, ?, ?, ?, ?, ?, ?, ?, 0)"));
    q.addBindValue(madeAt.toString(Qt::ISODate));
    q.addBindValue(madeAt.addSecs(effHorizon).toString(Qt::ISODate));
    q.addBindValue(source);
    q.addBindValue(mode);
    q.addBindValue(predHigh);
    q.addBindValue(predLow);
    q.addBindValue(basePrice);
    q.addBindValue(brief);
    q.addBindValue(predHighTime);
    q.addBindValue(predLowTime);
    q.addBindValue(catalyst);
    if (!q.exec()) {
        qWarning() << "insertForecastLog:" << q.lastError().text();
        return 0;
    }
    return q.lastInsertId().toLongLong();
}

QVector<ForecastLogEntry> ExtremeDatabase::loadForecastLogsForDay(const QDate& day,
                                                                  const QString& source) const
{
    QVector<ForecastLogEntry> out;
    if (!m_open || !day.isValid())
        return out;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    const QString day0 = day.toString(Qt::ISODate) + QStringLiteral("T00:00:00");
    const QString day1 = day.addDays(1).toString(Qt::ISODate) + QStringLiteral("T00:00:00");
    if (source.isEmpty()) {
        q.prepare(QStringLiteral(
            "SELECT id, made_at, source, mode, brief, pred_high, pred_low, base_price, "
            "pred_high_time, pred_low_time, catalyst "
            "FROM forecast_logs WHERE made_at>=? AND made_at<? ORDER BY made_at ASC, id ASC"));
        q.addBindValue(day0);
        q.addBindValue(day1);
    } else {
        q.prepare(QStringLiteral(
            "SELECT id, made_at, source, mode, brief, pred_high, pred_low, base_price, "
            "pred_high_time, pred_low_time, catalyst "
            "FROM forecast_logs WHERE made_at>=? AND made_at<? AND source=? "
            "ORDER BY made_at ASC, id ASC"));
        q.addBindValue(day0);
        q.addBindValue(day1);
        q.addBindValue(source);
    }
    if (!q.exec()) {
        qWarning() << "loadForecastLogsForDay:" << q.lastError().text();
        return out;
    }
    while (q.next()) {
        ForecastLogEntry e;
        e.id = q.value(0).toLongLong();
        e.madeAt = QDateTime::fromString(q.value(1).toString(), Qt::ISODate);
        if (!e.madeAt.isValid())
            e.madeAt = QDateTime::fromString(q.value(1).toString(), Qt::ISODateWithMs);
        e.source = q.value(2).toString();
        e.mode = q.value(3).toString();
        e.brief = q.value(4).toString();
        e.predHigh = q.value(5).toDouble();
        e.predLow = q.value(6).toDouble();
        e.basePrice = q.value(7).toDouble();
        e.predHighTime = q.value(8).toString();
        e.predLowTime = q.value(9).toString();
        e.catalyst = q.value(10).toString();
        out.append(e);
    }
    return out;
}

QVector<ForecastLogEntry> ExtremeDatabase::loadSettledForecasts(int limit,
                                                                const QString& source) const
{
    QVector<ForecastLogEntry> out;
    if (!m_open || limit <= 0)
        return out;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    if (source.isEmpty()) {
        q.prepare(QStringLiteral(
            "SELECT id, made_at, source, mode, brief, pred_high, pred_low, base_price, "
            "actual_high, actual_low FROM forecast_logs "
            "WHERE settled=1 AND actual_high IS NOT NULL AND actual_low IS NOT NULL "
            "AND actual_high>0 AND actual_low>0 "
            "ORDER BY id DESC LIMIT ?"));
        q.addBindValue(limit);
    } else {
        q.prepare(QStringLiteral(
            "SELECT id, made_at, source, mode, brief, pred_high, pred_low, base_price, "
            "actual_high, actual_low FROM forecast_logs "
            "WHERE settled=1 AND source=? AND actual_high IS NOT NULL AND actual_low IS NOT NULL "
            "AND actual_high>0 AND actual_low>0 "
            "ORDER BY id DESC LIMIT ?"));
        q.addBindValue(source);
        q.addBindValue(limit);
    }
    if (!q.exec()) {
        qWarning() << "loadSettledForecasts:" << q.lastError().text();
        return out;
    }
    while (q.next()) {
        ForecastLogEntry e;
        e.id = q.value(0).toLongLong();
        e.madeAt = QDateTime::fromString(q.value(1).toString(), Qt::ISODate);
        e.source = q.value(2).toString();
        e.mode = q.value(3).toString();
        e.brief = q.value(4).toString();
        e.predHigh = q.value(5).toDouble();
        e.predLow = q.value(6).toDouble();
        e.basePrice = q.value(7).toDouble();
        e.actualHigh = q.value(8).toDouble();
        e.actualLow = q.value(9).toDouble();
        out.append(e);
    }
    return out;
}

int ExtremeDatabase::settleForecasts(const QString& source, double actualHigh, double actualLow,
                                     const QDateTime& now)
{
    if (!m_open)
        return 0;

    const QString src = source.isEmpty() ? QStringLiteral("zs") : source;
    const QDateTime effNow = now.isValid() ? now : QDateTime::currentDateTime();
    const QString todayStr = effNow.date().toString(Qt::ISODate);
    const QString nowStr = effNow.toString(Qt::ISODate);
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    int totalSettled = 0;

    // 1) 历史未结算预测（made_at 早于今日）：严格使用对应 trade_date 当日的真实日线/极值记录结算，
    //    绝不允许用“次日早盘价格”去错位结算“昨天的预测”！
    {
        QSqlQuery pastDatesQ(db);
        pastDatesQ.prepare(QStringLiteral(
            "SELECT DISTINCT substr(made_at, 1, 10) FROM forecast_logs "
            "WHERE settled=0 AND source=? AND substr(made_at, 1, 10) < ? AND mature_at<=?"));
        pastDatesQ.addBindValue(src);
        pastDatesQ.addBindValue(todayStr);
        pastDatesQ.addBindValue(nowStr);
        if (pastDatesQ.exec()) {
            QStringList pastDates;
            while (pastDatesQ.next()) {
                const QString d = pastDatesQ.value(0).toString();
                if (!d.isEmpty()) pastDates.append(d);
            }
            for (const QString& d : pastDates) {
                double histH = 0.0, histL = 0.0;
                QSqlQuery barQ(db);
                barQ.prepare(QStringLiteral(
                    "SELECT high_price, low_price FROM daily_bars "
                    "WHERE trade_date=? AND source=? AND high_price>0 AND low_price>0"));
                barQ.addBindValue(d);
                barQ.addBindValue(src);
                if (barQ.exec() && barQ.next()) {
                    histH = barQ.value(0).toDouble();
                    histL = barQ.value(1).toDouble();
                }
                if (histH <= 0.0 || histL <= 0.0) {
                    QSqlQuery extQ(db);
                    extQ.prepare(QStringLiteral(
                        "SELECT high_price, low_price FROM daily_extremes "
                        "WHERE trade_date=? AND source=? AND high_price>0 AND low_price>0"));
                    extQ.addBindValue(d);
                    extQ.addBindValue(src);
                    if (extQ.exec() && extQ.next()) {
                        histH = extQ.value(0).toDouble();
                        histL = extQ.value(1).toDouble();
                    }
                }
                if (histH > 0.0 && histL > 0.0 && histH >= histL) {
                    QSqlQuery uPast(db);
                    uPast.prepare(QStringLiteral(
                        "UPDATE forecast_logs SET actual_high=?, actual_low=?, settled=1, settled_at=? "
                        "WHERE settled=0 AND source=? AND substr(made_at, 1, 10)=? AND mature_at<=?"));
                    uPast.addBindValue(histH);
                    uPast.addBindValue(histL);
                    uPast.addBindValue(nowStr);
                    uPast.addBindValue(src);
                    uPast.addBindValue(d);
                    uPast.addBindValue(nowStr);
                    if (uPast.exec()) {
                        totalSettled += uPast.numRowsAffected();
                    }
                } else {
                    // 缺失该历史日真实高低点：标记 settled=-1（过期作废），防止永久滞留或污染共形校准
                    QSqlQuery uExp(db);
                    uExp.prepare(QStringLiteral(
                        "UPDATE forecast_logs SET settled=-1, settled_at=? "
                        "WHERE settled=0 AND source=? AND substr(made_at, 1, 10)=? AND mature_at<=?"));
                    uExp.addBindValue(nowStr);
                    uExp.addBindValue(src);
                    uExp.addBindValue(d);
                    uExp.addBindValue(nowStr);
                    uExp.exec();
                }
            }
        }
    }

    // 2) 当日已到期预测：仅限 substr(made_at, 1, 10) == todayStr，使用今日实际高低点结算
    if (actualHigh > 0.0 && actualLow > 0.0 && actualHigh >= actualLow) {
        QSqlQuery q(db);
        q.prepare(QStringLiteral(
            "UPDATE forecast_logs SET actual_high=?, actual_low=?, settled=1, settled_at=? "
            "WHERE settled=0 AND source=? AND substr(made_at, 1, 10)=? AND mature_at<=?"));
        q.addBindValue(actualHigh);
        q.addBindValue(actualLow);
        q.addBindValue(nowStr);
        q.addBindValue(src);
        q.addBindValue(todayStr);
        q.addBindValue(nowStr);
        if (!q.exec()) {
            qWarning() << "settleForecasts:" << q.lastError().text();
        } else {
            totalSettled += q.numRowsAffected();
        }
    }
    return totalSettled;
}

bool ExtremeDatabase::insertAlertEvent(const QDateTime& ts, const QString& source,
                                       const QString& kind, double price, double threshold,
                                       const QString& note)
{
    if (!m_open || kind.isEmpty())
        return false;
    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO alert_events (ts, source, kind, price, threshold, note) "
        "VALUES (?, ?, ?, ?, ?, ?)"));
    q.addBindValue(ts.toString(Qt::ISODate));
    q.addBindValue(source);
    q.addBindValue(kind);
    q.addBindValue(price);
    q.addBindValue(threshold);
    q.addBindValue(note);
    if (!q.exec()) {
        qWarning() << "insertAlertEvent:" << q.lastError().text();
        return false;
    }
    return true;
}

bool ExtremeDatabase::insertSessionMark(const QDateTime& ts, const QString& source,
                                        bool isOpen, const QString& status)
{
    if (!m_open)
        return false;
    const QString key = source + QLatin1Char('|') + (isOpen ? QStringLiteral("1") : QStringLiteral("0"))
                        + QLatin1Char('|') + status;
    if (m_lastSessionKey == key)
        return false;
    m_lastSessionKey = key;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT OR IGNORE INTO session_marks (ts, source, is_open, status) VALUES (?, ?, ?, ?)"));
    q.addBindValue(ts.toString(Qt::ISODate));
    q.addBindValue(source);
    q.addBindValue(isOpen ? 1 : 0);
    q.addBindValue(status);
    if (!q.exec()) {
        qWarning() << "insertSessionMark:" << q.lastError().text();
        return false;
    }
    return true;
}


bool ExtremeDatabase::insertSimulatedTrade(const SimulatedTradeEntry& entry)
{
    static QMutex s_mutex;
    QMutexLocker locker(&s_mutex);

    if (!m_open && !open())
        return false;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    q.prepare(QStringLiteral(
        "INSERT INTO simulated_trades (trade_time, source, action, decision_tag, price, grams, amount, fee, realized_pnl, remaining_grams, remaining_cost, note) "
        "VALUES (:ts, :src, :action, :tag, :price, :grams, :amount, :fee, :pnl, :rem_grams, :rem_cost, :note)"));
    q.bindValue(QStringLiteral(":ts"), entry.tradeTime.toString(Qt::ISODateWithMs));
    q.bindValue(QStringLiteral(":src"), entry.source);
    q.bindValue(QStringLiteral(":action"), entry.action);
    q.bindValue(QStringLiteral(":tag"), entry.decisionTag);
    q.bindValue(QStringLiteral(":price"), entry.price);
    q.bindValue(QStringLiteral(":grams"), entry.grams);
    q.bindValue(QStringLiteral(":amount"), entry.amount);
    q.bindValue(QStringLiteral(":fee"), entry.fee);
    q.bindValue(QStringLiteral(":pnl"), entry.realizedPnl);
    q.bindValue(QStringLiteral(":rem_grams"), entry.remainingGrams);
    q.bindValue(QStringLiteral(":rem_cost"), entry.remainingCost);
    q.bindValue(QStringLiteral(":note"), entry.note);

    if (!q.exec()) {
        Logger::error(QStringLiteral("insertSimulatedTrade failed: %1").arg(q.lastError().text()));
        return false;
    }
    return true;
}

QVector<SimulatedTradeEntry> ExtremeDatabase::loadSimulatedTrades(int limit, const QString& source) const
{
    static QMutex s_mutex;
    QMutexLocker locker(&s_mutex);

    QVector<SimulatedTradeEntry> out;
    if (!m_open && !const_cast<ExtremeDatabase*>(this)->open())
        return out;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    QString sql = QStringLiteral("SELECT id, trade_time, source, action, decision_tag, price, grams, amount, fee, realized_pnl, remaining_grams, remaining_cost, note FROM simulated_trades ");
    if (!source.isEmpty()) {
        sql += QStringLiteral("WHERE source = :src ");
    }
    sql += QStringLiteral("ORDER BY id DESC LIMIT :lim");
    q.prepare(sql);
    if (!source.isEmpty()) {
        q.bindValue(QStringLiteral(":src"), source);
    }
    q.bindValue(QStringLiteral(":lim"), limit > 0 ? limit : 100);

    if (q.exec()) {
        while (q.next()) {
            SimulatedTradeEntry e;
            e.id = q.value(0).toLongLong();
            e.tradeTime = QDateTime::fromString(q.value(1).toString(), Qt::ISODateWithMs);
            if (!e.tradeTime.isValid())
                e.tradeTime = QDateTime::fromString(q.value(1).toString(), Qt::ISODate);
            e.source = q.value(2).toString();
            e.action = q.value(3).toString();
            e.decisionTag = q.value(4).toString();
            e.price = q.value(5).toDouble();
            e.grams = q.value(6).toDouble();
            e.amount = q.value(7).toDouble();
            e.fee = q.value(8).toDouble();
            e.realizedPnl = q.value(9).toDouble();
            e.remainingGrams = q.value(10).toDouble();
            e.remainingCost = q.value(11).toDouble();
            e.note = q.value(12).toString();
            out.append(e);
        }
    }
    return out;
}

double ExtremeDatabase::totalRealizedPnl(const QString& source) const
{
    static QMutex s_mutex;
    QMutexLocker locker(&s_mutex);

    if (!m_open && !const_cast<ExtremeDatabase*>(this)->open())
        return 0.0;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    QString sql = QStringLiteral("SELECT SUM(realized_pnl) FROM simulated_trades");
    if (!source.isEmpty()) {
        sql += QStringLiteral(" WHERE source = :src");
        q.prepare(sql);
        q.bindValue(QStringLiteral(":src"), source);
    } else {
        q.prepare(sql);
    }
    if (q.exec() && q.next()) {
        return q.value(0).toDouble();
    }
    return 0.0;
}

bool ExtremeDatabase::clearSimulatedTrades()
{
    static QMutex s_mutex;
    QMutexLocker locker(&s_mutex);

    if (!m_open && !open())
        return false;

    QSqlDatabase db = QSqlDatabase::database(m_connectionName);
    QSqlQuery q(db);
    return q.exec(QStringLiteral("DELETE FROM simulated_trades"));
}
