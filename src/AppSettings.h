#ifndef APPSETTINGS_H
#define APPSETTINGS_H

#include <QObject>
#include <QString>
#include <QTime>

/** 持仓扣费前后浮动盈亏核算结果 */
struct PositionPnL {
    bool valid = false;
    double feeRate = 0.0;
    double totalCost = 0.0;
    double grossValue = 0.0;
    double sellFee = 0.0;
    double netValue = 0.0;
    double grossPnl = 0.0;
    double netPnl = 0.0;
    double netPct = 0.0;
};

class AppSettings : public QObject {
    Q_OBJECT

  public:
    static AppSettings &instance();

    int refreshIntervalMs() const;
    void setRefreshIntervalMs(int ms);

    QString dataSource() const;
    void setDataSource(const QString &source);

    double opacity() const;
    void setOpacity(double value);

    bool autoStart() const;
    void setAutoStart(bool enable);

    bool forecastOnline() const;
    bool sentimentEnabled() const;
    void setSentimentEnabled(bool on);
    bool sentimentAutoRefresh() const;
    void setSentimentAutoRefresh(bool enable);
    int sentimentIntervalMinutes() const;
    void setSentimentIntervalMinutes(int min);
    void setForecastOnline(bool online);
    /** 大模型请求最小间隔（秒），默认 60，改后立即生效 */
    int forecastIntervalSec() const;
    void setForecastIntervalSec(int sec);

    QString xaiApiKey() const;
    void setXaiApiKey(const QString &key);

    QString xaiModel() const;
    void setXaiModel(const QString &model);

    /** 大模型提供方：deepseek | glm | qwen | moonshot | nvidia | xai | gemini | openai | custom */
    QString llmProvider() const;
    void setLlmProvider(const QString &provider);

    /** OpenAI 兼容端点 URL（或 Gemini 反代地址，留空使用服务商默认端点） */
    QString llmCustomEndpoint() const;
    void setLlmCustomEndpoint(const QString &endpoint);

    QString databaseDir() const;
    void setDatabaseDir(const QString &dir);
    QString resolvedDatabaseDir() const;

    double alertHigh() const;
    /** 交易计划：买入观察价 / 卖出观察价 / 失效价（跌破或升破则计划作废） */
    bool planEnabled() const;
    void setPlanEnabled(bool on);
    double planBuyPrice() const;
    void setPlanBuyPrice(double v);
    double planSellPrice() const;
    void setPlanSellPrice(double v);
    double planInvalidPrice() const;
    void setPlanInvalidPrice(double v);

    void setAlertHigh(double v);
    double alertLow() const;
    void setAlertLow(double v);

    int alertCooldownSec() const;
    void setAlertCooldownSec(int sec);

    bool trayNotifyOnAlert() const;
    void setTrayNotifyOnAlert(bool on);

    bool showSecondaryPrice() const;
    void setShowSecondaryPrice(bool on);

    bool darkTheme() const;
    void setDarkTheme(bool on);

    bool showMovingAverage() const;
    void setShowMovingAverage(bool on);

    bool alertSound() const;
    void setAlertSound(bool on);

    /** 全局热键 Ctrl+Shift+G 显隐价格条 */
    bool hotkeyEnabled() const;
    void setHotkeyEnabled(bool on);

    /** 免打扰：该时段内不托盘通知、不闪点、不蜂鸣 */
    bool quietHoursEnabled() const;
    void setQuietHoursEnabled(bool on);
    QTime quietStart() const;
    void setQuietStart(const QTime &t);
    QTime quietEnd() const;
    void setQuietEnd(const QTime &t);
    /** 当前是否处于免打扰 */
    bool isInQuietHours(const QTime &now = QTime::currentTime()) const;

    /**
     * 定投提醒：每月几号（1～28），0=关闭
     * 当天首次检查时托盘提醒一次
     */
    int dcaDayOfMonth() const;
    void setDcaDayOfMonth(int day);
    QString dcaNote() const; // 如金额说明
    void setDcaNote(const QString &note);
    QString dcaLastNotifiedDate() const; // yyyy-MM-dd
    void setDcaLastNotifiedDate(const QString &isoDate);
    QString dcaLastExecutedDate() const;
    void setDcaLastExecutedDate(const QString &isoDate);

    bool proxyEnabled() const;
    void setProxyEnabled(bool on);
    QString proxyHost() const;
    void setProxyHost(const QString &host);
    int proxyPort() const;
    void setProxyPort(int port);
    /** 应用 QNetworkProxy::setApplicationProxy */
    void applyNetworkProxy() const;

    /** 行情 URL（可在 ini 中改，%1=品种 zs/ms/gj） */
    QString primaryPriceUrl() const;
    void setPrimaryPriceUrl(const QString &u);
    QString chartUrl() const;
    void setChartUrl(const QString &u);
    QString backupPriceUrl1() const;
    void setBackupPriceUrl1(const QString &u);
    QString backupPriceUrl2() const;
    void setBackupPriceUrl2(const QString &u);

    /** 智能预警：相对 MA5日 / 近20日分位 */
    bool smartAlertMa() const;
    void setSmartAlertMa(bool on);
    bool smartAlertPercentile() const;
    void setSmartAlertPercentile(bool on);
    int percentileLow() const; // 0-50，默认 20
    void setPercentileLow(int v);
    int percentileHigh() const; // 50-100，默认 80
    void setPercentileHigh(int v);

    /** 本地持仓：克数 + 成本价（元/克） */
    double positionGrams() const;
    void setPositionGrams(double g);
    double positionCost() const;
    void setPositionCost(double c);

    /** 自动策略专属持仓：仅限自动算法买入的克数与成本，严格与手动持仓隔离 */
    double autoPositionGrams() const;
    void setAutoPositionGrams(double g);
    double autoPositionCost() const;
    void setAutoPositionCost(double c);

    /** 浙商银行卖出手续费率（默认 0.4%，即 0.004） */

    /** 决策模拟交易：自动买入/卖出联动开关与单笔克数 */
    bool autoSimulateTrading() const;
    void setAutoSimulateTrading(bool on);
    double simulateTradeBatchGrams() const;
    void setSimulateTradeBatchGrams(double g);

    double feeRate() const;
    void setFeeRate(double rate);

    /** 按品种返回实际生效的卖出手续费率（伦敦金 gj/xau/london 为 0，其余取 feeRate()） */
    double effectiveSellFeeRate(const QString &source = QString()) const;

    /** 核算持仓扣费后净浮盈亏（净盈亏 = 市值 - 卖出手续费 - 持仓成本） */
    static PositionPnL calculatePositionPnL(double price, double grams, double cost, double feeRate);
    PositionPnL calculateCurrentPositionPnL(double price) const;

    /** 溢价监测：主/对照价比值偏离近窗均值超过阈值则提醒（百分比） */
    bool premiumAlertEnabled() const;
    void setPremiumAlertEnabled(bool on);
    double premiumThresholdPct() const;
    void setPremiumThresholdPct(double pct);

    /** 收盘日报：每天指定时刻托盘摘要一次 */
    bool dailyReportEnabled() const;
    void setDailyReportEnabled(bool on);
    QTime dailyReportTime() const;
    void setDailyReportTime(const QTime &t);
    QString dailyReportLastDate() const;
    void setDailyReportLastDate(const QString &iso);

    bool eventAlertEnabled() const;
    void setEventAlertEnabled(bool on);
    QString eventAlertLastKey() const;
    void setEventAlertLastKey(const QString &k);

    void load();
    void save();

  signals:
    void settingsChanged();

  private:
    explicit AppSettings(QObject *parent = nullptr);
    Q_DISABLE_COPY(AppSettings)

    int m_refreshIntervalMs = 5000;
    QString m_dataSource = "zs";
    double m_opacity = 0.95;
    bool m_autoStart = false;
    bool m_forecastOnline = false;
    bool m_sentimentEnabled = false;
    bool m_sentimentAutoRefresh = true;
    int m_sentimentIntervalMinutes = 10;
    int m_forecastIntervalSec = 60;
    QString m_xaiApiKey;
    QString m_xaiModel;
    QString m_llmProvider = "deepseek";
    QString m_llmCustomEndpoint;
    QString m_databaseDir;
    double m_alertHigh = 0.0;
    bool m_planEnabled = false;
    double m_planBuyPrice = 0.0;
    double m_planSellPrice = 0.0;
    double m_planInvalidPrice = 0.0;

    double m_alertLow = 0.0;
    int m_alertCooldownSec = 120;
    bool m_trayNotifyOnAlert = true;
    bool m_showSecondaryPrice = false;
    bool m_darkTheme = true;
    bool m_showMovingAverage = true;
    bool m_alertSound = false;
    bool m_hotkeyEnabled = false;
    bool m_quietHoursEnabled = false;
    QTime m_quietStart = QTime(22, 0);
    QTime m_quietEnd = QTime(8, 0);
    int m_dcaDayOfMonth = 0;
    QString m_dcaNote;
    QString m_dcaLastNotifiedDate;
    QString m_dcaLastExecutedDate;
    bool m_proxyEnabled = false;
    QString m_proxyHost;
    int m_proxyPort = 7890;
    QString m_primaryPriceUrl;
    QString m_chartUrl;
    QString m_backupPriceUrl1;
    QString m_backupPriceUrl2;

    bool m_smartAlertMa = true;
    bool m_smartAlertPercentile = true;
    int m_percentileLow = 20;
    int m_percentileHigh = 80;
    double m_positionGrams = 0.0;
    double m_positionCost = 0.0;
    double m_autoPositionGrams = 0.0;
    double m_autoPositionCost = 0.0;
    bool m_autoSimulateTrading = false;
    double m_simulateTradeBatchGrams = 10.0;
    double m_feeRate = 0.004;
    bool m_premiumAlertEnabled = true;
    double m_premiumThresholdPct = 2.0;
    bool m_dailyReportEnabled = true;
    QTime m_dailyReportTime = QTime(15, 5);
    QString m_dailyReportLastDate;
    bool m_eventAlertEnabled = true;
    QString m_eventAlertLastKey;
};

#endif // APPSETTINGS_H
