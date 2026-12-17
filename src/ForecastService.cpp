#include "ForecastService.h"
#include "AgentAiService.h"
#include "AppSettings.h"
#include "ExtremeDatabase.h"
#include "HistoryCache.h"
#include "EventCalendar.h"
#include "SentimentService.h"
#include "TradingSession.h"
#include "ForecastTracker.h"
#include "Logger.h"
#include "goldsdk/forecast.hpp"
#include <vector>

#include <QUrl>
#include <QUrlQuery>
#include <QJsonObject>
#include <QJsonArray>
#include <QJsonDocument>
#include <QRegularExpression>

struct ForecastLocalSnapshot {
    double predHigh = 0.0;
    double predLow = 0.0;
    QString predHighTimeWindow;
    QString predLowTimeWindow;
    double highAlreadyInProb = 0.0;
    double lowAlreadyInProb = 0.0;
    double peakWindowProb = 0.0;
};

namespace {
bool isDomesticSourceQ(const QString& src) {
    const QString s = src.trimmed().toLower();
    return !(s == QStringLiteral("gj") || s == QStringLiteral("xau") || s == QStringLiteral("london"));
}

bool isWindowEstablished(const QString& win) {
    return win.contains(QStringLiteral("已确立"))
           || win.contains(QStringLiteral("已现"))
           || win.contains(QStringLiteral("大概率已"));
}

bool parseTimeWindowRange(const QString& win, QTime& outStart, QTime& outEnd) {
    static const QRegularExpression re(QStringLiteral("(\\d{1,2}):(\\d{2})\\s*[-–~]\\s*(\\d{1,2}):(\\d{2})"));
    const auto m = re.match(win);
    if (!m.hasMatch())
        return false;
    int sh = m.captured(1).toInt();
    int sm = m.captured(2).toInt();
    int eh = m.captured(3).toInt();
    int em = m.captured(4).toInt();
    if (eh == 24 && em == 0) {
        eh = 23;
        em = 59;
    }
    outStart = QTime(qBound(0, sh, 23), qBound(0, sm, 59));
    outEnd = QTime(qBound(0, eh, 23), qBound(0, em, 59));
    return outStart.isValid() && outEnd.isValid();
}

double computeDayFrac(const QString& src, const QTime& nowT) {
    if (!isDomesticSourceQ(src)) {
        return nowT.msecsSinceStartOfDay() / (24.0 * 3600.0 * 1000.0);
    }
    const int nowM = nowT.hour() * 60 + nowT.minute();
    // 国内积存金夜市延续 00:00 - 02:30 归属尾盘进度 (0.90 ~ 0.99)，不再误判为早盘开盘前 0.05
    if (nowM <= 2 * 60 + 30) {
        return 0.90 + 0.09 * (static_cast<double>(nowM) / 150.0);
    }
    const int startM = 9 * 60;
    const int endM = 23 * 60 + 30;
    if (nowM <= startM) return 0.02;
    if (nowM >= endM) return 0.94;
    return 0.02 + 0.90 * static_cast<double>(nowM - startM) / static_cast<double>(endM - startM);
}

int eodHorizonSeconds(const QString& src, const QDateTime& now = QDateTime::currentDateTime()) {
    const bool domestic = isDomesticSourceQ(src);
    if (domestic && now.time() <= QTime(2, 30, 0)) {
        const QDateTime nightEnd(now.date(), QTime(2, 35, 0));
        return static_cast<int>(qBound(1800LL, now.secsTo(nightEnd), 10800LL));
    }
    const QTime endT = domestic ? QTime(23, 35, 0) : QTime(23, 55, 0);
    const QDateTime endDt(now.date(), endT);
    if (endDt <= now) {
        // 晚于 23:35 时仍收敛到当日 23:59:00，避免 mature_at 跨日导致结算错位
        const QDateTime dayTail(now.date(), QTime(23, 59, 0));
        return static_cast<int>(qMax(60LL, now.secsTo(dayTail)));
    }
    const qint64 secs = now.secsTo(endDt);
    return static_cast<int>(qBound(1800LL, secs, 54000LL));
}

goldsdk::ForecastContext buildForecastContext(const QString& src,
                                              double actH,
                                              double actL,
                                              double dayFrac) {
    goldsdk::ForecastContext ctx;
    ctx.source = src.toStdString();
    ctx.isDomesticGold = isDomesticSourceQ(src);
    ctx.actHigh = actH;
    ctx.actLow = actL;
    ctx.dayFraction = dayFrac;
    auto& db = ExtremeDatabase::instance();
    ctx.atr = db.computeAtr(10, src);
    ctx.prevClose = db.previousClose(src);
    ctx.dailyBars = db.loadRecentDailyBars(45, src);
    if (ctx.dailyBars.size() >= 10) {
        ctx.multiDayTrend = goldsdk::ForecastEngine::multiDayTrendFromBars(ctx.dailyBars);
    } else {
        std::vector<double> closes;
        const QDate to = QDate::currentDate();
        const auto rows = db.loadDailyClosesRange(to.addDays(-90), to, src);
        closes.reserve(static_cast<size_t>(rows.size()));
        for (const auto& r : rows) {
            if (r.second > 0.0) closes.push_back(r.second);
        }
        ctx.multiDayTrend = goldsdk::ForecastEngine::multiDayTrend(closes);
    }
    ctx.historicalPeakBucketCounts = db.loadHistoricalPeakBucketCounts(60, src);
    ctx.historicalBucketVarWeights = db.loadHistoricalBucketVarWeights(20, src);
    ctx.crossMarketLeadSignal = db.computeCrossMarketLeadSignal(src);
    ctx.sentimentScore = SentimentService::instance().recentMarketImpact(6).decayedScore;
    const auto confRes = db.computeAsymmetricConformalScale(src, 30);
    ctx.conformalScale = confRes.symmetricScale;
    ctx.conformalHighScale = confRes.highScale;
    ctx.conformalLowScale = confRes.lowScale;
    return ctx;
}
} // namespace

ForecastService& ForecastService::instance() {
    static ForecastService s_instance;
    return s_instance;
}

ForecastService::ForecastService(QObject* parent) : QObject(parent) {
    m_nam = new QNetworkAccessManager(this);
    connect(&SentimentService::instance(), &SentimentService::updated, this, [this]() {
        if (!m_currentSource.isEmpty()) {
            requestForecast(m_currentSource, false);
        }
    });
}

ForecastService::~ForecastService() {
    cancelPending();
}

void ForecastService::cancelPending() {
    if (m_pendingReply) {
        m_pendingReply->disconnect(this);
        m_pendingReply->abort();
        m_pendingReply->deleteLater();
        m_pendingReply.clear();
    }
}

void ForecastService::resetForSourceSwitch() {
    cancelPending();
    m_lastResult = ForecastResult{};
    m_lastRequestMs = 0;
    m_currentSource.clear();
}

void ForecastService::requestForecast(const QString& source, bool forceOnline) {
    const QString src = source.trimmed().isEmpty() ? AppSettings::instance().dataSource() : source.trimmed();
    ensureSeededFromDb(src);
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    // 节流：同品种有大模型配置时，节流间隔根据用户配置的 forecastIntervalSec（最低 30 秒），避免消耗额度过频
    const int minThrottleMs = (AppSettings::instance().forecastOnline() && !AppSettings::instance().xaiApiKey().trimmed().isEmpty())
                                  ? qMax(30000, AppSettings::instance().forecastIntervalSec() * 1000)
                                  : 8000;
    if (!forceOnline && m_lastRequestMs > 0 && (nowMs - m_lastRequestMs < minThrottleMs) && (src == m_currentSource)) {
        return;
    }
    m_lastRequestMs = nowMs;
    m_currentSource = src;

    const auto &ai = AgentAiService::instance();
    const bool online = AppSettings::instance().forecastOnline();
    const QString apiKey = ai.defaultApiKey();

    if (!online || apiKey.isEmpty()) {
        const QString tag = apiKey.isEmpty() ? tr("无Key·本地算法") : tr("本地算法");
        fallbackLocal(src, tag);
        return;
    }

    cancelPending();

    m_provider = ai.defaultProvider();
    m_modelName = ai.defaultModel();
    const QString customEndpoint = ai.defaultCustomEndpoint();

    // 收集多维度上下文数据
    double actH = 0.0, actL = 0.0;
    QDateTime actHTime, actLTime;
    HistoryCache::instance().todayHighPoint(actHTime, actH);
    HistoryCache::instance().todayLowPoint(actLTime, actL);

    const auto ptsSamples = ExtremeDatabase::instance().loadIntradaySamples(QDate::currentDate(), src);
    double lastPrice = 0.0;
    if (!ptsSamples.isEmpty()) {
        lastPrice = ptsSamples.last().second;
    } else if (actH > 0.0) {
        lastPrice = (actH + actL) * 0.5;
    }

    if (actH <= 0.0) actH = lastPrice;
    if (actL <= 0.0) actL = lastPrice;

    // 最近 25 根样本序列
    QString seriesText;
    const int n = ptsSamples.size();
    const int take = qMin(25, n);
    for (int i = n - take; i < n; ++i) {
        const auto& pt = ptsSamples.at(i);
        seriesText += QStringLiteral("%1 %2\n")
                          .arg(pt.first.toString(QStringLiteral("HH:mm")))
                          .arg(pt.second, 0, 'f', 2);
    }

    const double atr10 = ExtremeDatabase::instance().computeAtr(10, src);
    const double prevClose = ExtremeDatabase::instance().previousClose(src);
    const QString sessionDesc = TradingSession::statusText(src, QDateTime::currentDateTime());
    const QString macroEvents = EventCalendar::summaryNear();
    const QString pendingAlert = EventCalendar::pendingAlertText();

    QString sentimentSummary;
    const auto impact = SentimentService::instance().recentMarketImpact(12);
    sentimentSummary = QStringLiteral("【核心消息面研判】%1 (多空净分: %2)\n")
                           .arg(impact.summary, QString::number(impact.netScore));
    const auto sItems = SentimentService::instance().items();
    const int sTake = qMin(5, sItems.size());
    for (int i = 0; i < sTake; ++i) {
        sentimentSummary += QStringLiteral("• [%1] %2 (%3)\n")
                                .arg(sItems.at(i).published.toString(QStringLiteral("HH:mm")),
                                     sItems.at(i).title,
                                     sItems.at(i).bias);
    }
    if (sItems.isEmpty()) {
        sentimentSummary += QStringLiteral("暂无异动\n");
    }

    const QString nowStr = QDateTime::currentDateTime().toString(QStringLiteral("yyyy-MM-dd HH:mm"));

    const QString systemPrompt = QStringLiteral(
        "你是资深黄金/贵金属量化交易与宏观分析师。\n"
        "【核心交易与实战盈利原则（最高优先级）】：\n"
        "1. 资金防守与防追高：若日内早盘已冲高回落、长时间未能破高且已形成阻力，必须果断评估高点是否已确立，严禁盲目向外推高预测价误导用户追高！\n"
        "2. 尊重国内积存金(zs/ms)特征：国内早盘 09:00-10:30 集中释放隔夜外盘情绪，极易形成全日脉冲最高点或最低点；国际美盘(20:30-22:30)为外盘主要博弈时段。不可忽视国内早盘极值！\n"
        "3. 严禁无脑平摊 ATR：震荡或收敛行情下全日总振幅可能显著低于 ATR，禁止机械式为了凑够 ATR 振幅而两头虚报不切实际的极端价格。\n"
        "4. 本地引擎事实为基准硬约束：本地引擎已基于微观形态、衰减速度及概率桶计算好基准，LLM 仅在宏观/突发事件明确时适度校准，禁止盲目偏离。\n"
        "5. 【消息面与宏观深度融合】：\n"
        "   - 若消息面为【利空消息驱动】或重大宏观压力（如金价重挫破位、美元暴涨、地缘缓和、非农/CPI超预期压制）：严禁虚报反弹高点！必须将全日最高价严密压制在阻力位附近，提示高点大概率已现、防范回落风险；\n"
        "   - 若消息面为【利多消息驱动】（如地缘突发升级、避险飙升、央行大举购金）：可适度扩展上方阻力目标，提示关注主升突破，但仍须注意高位兑现节奏；\n"
        "   - 保持极值预测在全日区间的权威稳定性，严禁在几分钟内因价格微小噪点大幅反复跳变修改全日极值；若 pred_high > 已出现今高 + 1.5，说明仍有上行预期，pred_high_time_window 必须给出未来时段（如 \"13:30-14:00\"），严禁自相矛盾地填写 \"已于HH:mm确立\"。\n\n"
        "任务目标：推测全日实际最高价与最低价、极值最可能出现的【精准时间节点/窗口】、核心驱动催化剂及操作演变路径。\n\n"
        "输出规范：\n"
        "必须且仅输出单行合法 JSON 对象，严禁 Markdown 代码块、严禁包含思考过程与列表。字段定义：\n"
        "{\n"
        "  \"pred_high\": number, // 预期全日最高价。必须 >= 已出现今高；若判断高点已确立，则略高于或等于今高\n"
        "  \"pred_low\": number,  // 预期全日最低价。必须 <= 已出现今低；若判断低点已确立，则略低于或等于今低\n"
        "  \"pred_high_time_window\": string, // 预期高点时段(格式\"HH:mm-HH:mm\"或\"已于HH:mm确立\")\n"
        "  \"pred_low_time_window\": string,  // 预期低点时段(格式\"HH:mm-HH:mm\"或\"已于HH:mm确立\")\n"
        "  \"daily_path_scenario\": string,   // 20-30字简短全日演变指引\n"
        "  \"key_catalyst\": string,          // 15字以内核心催化剂关键词(严禁长句或段落)\n"
        "  \"bias\": string,                  // \"偏多\" | \"偏空\" | \"震荡\"\n"
        "  \"brief\": string,                 // 35字内实战要点(强调盈利与防守)\n"
        "  \"confidence\": number             // 0.0 到 1.0 置信度\n"
        "}\n"
        "【时间规范 - 极高优先级】：\n"
        "1. 所有时间必须采用严格的 24 小时制两位数格式（HH:mm 格式，如 \"09:00-10:00\"、\"20:30-22:30\" 或 \"已于09:08确立\"）；\n"
        "2. 严禁使用 12 小时制、严禁出现 AM / PM、严禁出现「下午」「晚上」等非 24 小时制字眼；小时数必须为两位数。");

    // 本地引擎事实（硬约束，注入 LLM）
    QString localEngineBlock = QStringLiteral("（本地引擎暂无有效结果）");
    {
        std::vector<goldsdk::IntradayPoint> pts;
        pts.reserve(static_cast<size_t>(ptsSamples.size()));
        for (const auto& pt : ptsSamples) {
            goldsdk::IntradayPoint ip;
            ip.epochMs = pt.first.toMSecsSinceEpoch();
            ip.price = pt.second;
            pts.push_back(ip);
        }
        const QTime nowT = QTime::currentTime();
        const double dayFrac = computeDayFrac(src, nowT);
        goldsdk::ForecastContext fctx = buildForecastContext(src, actH, actL, dayFrac);
        if (atr10 > 0.0) fctx.atr = atr10;
        if (prevClose > 0.0) fctx.prevClose = prevClose;
        const auto fr = goldsdk::ForecastEngine::dayRangeWithContext(pts, fctx);
        QString multi = QStringLiteral("样本不足");
        if (fctx.multiDayTrend.valid) {
            multi = QStringLiteral("%1(score=%2,RSI=%3,ER=%4,状态=%5)")
                        .arg(QString::fromUtf8(fctx.multiDayTrend.label()))
                        .arg(fctx.multiDayTrend.score, 0, 'f', 2)
                        .arg(fctx.multiDayTrend.rsi14, 0, 'f', 1)
                        .arg(fctx.multiDayTrend.efficiencyRatio, 0, 'f', 2)
                        .arg(QString::fromUtf8(goldsdk::MultiDayTrend::regimeLabel(fctx.multiDayTrend.regime)));
        }
        if (fr.valid) {
            QString alertNote;
            const bool lateTradingSession = (nowT.hour() >= 21 || dayFrac >= 0.80);
            if (fr.highAlreadyInProb >= 0.75 && lateTradingSession) {
                alertNote = QStringLiteral("\n【重点警示】：本地引擎检测到高点大概率已在盘中确立（已现概率约 %1%，时段: %2），剩余上行空间极小，切勿大幅虚高预测误导追高！")
                                .arg(fr.highAlreadyInProb * 100.0, 0, 'f', 0)
                                .arg(QString::fromStdString(fr.predHighTimeWindow));
            } else if (fr.lowAlreadyInProb >= 0.75 && lateTradingSession) {
                alertNote = QStringLiteral("\n【重点警示】：本地引擎检测到低点大概率已探明企稳（已现概率约 %1%，时段: %2），支撑有效。")
                                .arg(fr.lowAlreadyInProb * 100.0, 0, 'f', 0)
                                .arg(QString::fromStdString(fr.predLowTimeWindow));
            } else if (fr.highAlreadyInProb <= 0.35) {
                alertNote = QStringLiteral("\n【盘面特征】：短线处于活跃交易与多头推进阶段，日内高点尚未确立，重点预测欧美盘主浪高点时间窗口与上行阻力目标。");
            }

            localEngineBlock = QStringLiteral(
                "本地预测高=%1 本地预测低=%2\n"
                "高点时段=%3 (概率约%4%)\n"
                "低点时段=%5\n"
                "高点已现概率约%6% 低点已现概率约%7% 剩余上行约%8\n"
                "量化指标: HAR-RV预期振幅=%9 | 卡尔曼速度Z=%10 | 跨市场领先信号=%11 | 共形校准=%12\n"
                "情景=%13\n"
                "多日趋势=%14%15\n"
                "请在本地预测基准上微调，切勿大幅脱离事实。")
                .arg(fr.predHigh, 0, 'f', 2)
                .arg(fr.predLow, 0, 'f', 2)
                .arg(QString::fromStdString(fr.predHighTimeWindow))
                .arg(fr.peakWindowProb * 100.0, 0, 'f', 0)
                .arg(QString::fromStdString(fr.predLowTimeWindow))
                .arg(fr.highAlreadyInProb * 100.0, 0, 'f', 0)
                .arg(fr.lowAlreadyInProb * 100.0, 0, 'f', 0)
                .arg(fr.remainingUpside, 0, 'f', 2)
                .arg(fr.harExpectedRange, 0, 'f', 2)
                .arg(fr.kalmanVelocityZ, 0, 'f', 2)
                .arg(fctx.crossMarketLeadSignal, 0, 'f', 2)
                .arg(fctx.conformalScale, 0, 'f', 2)
                .arg(QString::fromStdString(fr.scenario), multi, alertNote);
        }
    }

    QString prevAnchorBlock;
    if (m_lastResult.valid && m_lastResult.timestamp.date() == QDate::currentDate()) {
        prevAnchorBlock = QStringLiteral(
            "【上一轮有效推演基准（保持连贯性，无实质破位或重大新催化勿频繁跳变）】\n"
            "上轮预高=%1 | 上轮预低=%2 | 上轮高点时段=%3 | 上轮低点时段=%4\n")
            .arg(m_lastResult.predHigh, 0, 'f', 2)
            .arg(m_lastResult.predLow, 0, 'f', 2)
            .arg(m_lastResult.predHighTimeWindow, m_lastResult.predLowTimeWindow);
    }

    const QString userPrompt = QStringLiteral(
        "时间(本地): %1\n"
        "品种代码: %2（zs/ms=积存金元/克，gj=伦敦金美元/盎司）\n"
        "现价: %3\n"
        "已出现今高: %4 (发生时间: %5)\n"
        "已出现今低: %6 (发生时间: %7)\n"
        "前日收盘价: %8\n"
        "近10日ATR(真实波幅均值): %9\n"
        "当前交易时段: %10\n"
        "今日宏观事件: %11%12\n"
        "最新要闻舆情:\n%13\n"
        "%14"
        "【本地引擎结构化事实】\n%15\n"
        "最近分时采样:\n%16\n"
        "请按要求输出 JSON。")
        .arg(nowStr, src)
        .arg(lastPrice, 0, 'f', 2)
        .arg(actH, 0, 'f', 2)
        .arg(actHTime.isValid() ? actHTime.toString(QStringLiteral("HH:mm:ss")) : QStringLiteral("开盘"))
        .arg(actL, 0, 'f', 2)
        .arg(actLTime.isValid() ? actLTime.toString(QStringLiteral("HH:mm:ss")) : QStringLiteral("开盘"))
        .arg(prevClose > 0 ? QString::number(prevClose, 'f', 2) : QStringLiteral("未知"))
        .arg(atr10 > 0 ? QString::number(atr10, 'f', 2) : QStringLiteral("未知"))
        .arg(sessionDesc)
        .arg(macroEvents, pendingAlert.isEmpty() ? QString() : (QStringLiteral(" [预警: ") + pendingAlert + QStringLiteral("]")))
        .arg(sentimentSummary)
        .arg(prevAnchorBlock)
        .arg(localEngineBlock)
        .arg(seriesText);

    const QUrl url = AgentAiService::resolveEndpointUrl(m_provider, m_modelName, apiKey, customEndpoint);
    if (!url.isValid() || url.isEmpty()) {
        Logger::warn(QStringLiteral("ForecastService: invalid/empty endpoint for provider=%1").arg(m_provider));
        fallbackLocal(src, tr("未配置兼容端点·本地算法"));
        return;
    }

    QNetworkRequest request;
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GoldPriceBarLite/1.0"));
    request.setTransferTimeout(60000);
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setUrl(url);
    request.setHeader(QNetworkRequest::ContentTypeHeader, QStringLiteral("application/json"));

    if (m_provider == QStringLiteral("gemini")) {
        QString model = m_modelName;
        if (model.startsWith(QStringLiteral("models/"))) {
            model = model.mid(7);
        }

        QJsonObject body;
        QJsonArray contents;
        QJsonObject userMsg;
        userMsg.insert(QStringLiteral("role"), QStringLiteral("user"));
        QJsonArray parts;
        parts.append(QJsonObject{{QStringLiteral("text"), systemPrompt + QStringLiteral("\n\n") + userPrompt}});
        userMsg.insert(QStringLiteral("parts"), parts);
        contents.append(userMsg);
        body.insert(QStringLiteral("contents"), contents);

        QJsonObject genCfg;
        genCfg.insert(QStringLiteral("temperature"), 0.2);
        genCfg.insert(QStringLiteral("maxOutputTokens"), 4096);
        genCfg.insert(QStringLiteral("responseMimeType"), QStringLiteral("application/json"));

        QJsonObject schema;
        schema.insert(QStringLiteral("type"), QStringLiteral("object"));
        QJsonObject props;
        props.insert(QStringLiteral("pred_high"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}});
        props.insert(QStringLiteral("pred_low"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}});
        props.insert(QStringLiteral("pred_high_time_window"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
        props.insert(QStringLiteral("pred_low_time_window"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
        props.insert(QStringLiteral("daily_path_scenario"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
        props.insert(QStringLiteral("key_catalyst"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
        props.insert(QStringLiteral("bias"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
        props.insert(QStringLiteral("brief"), QJsonObject{{QStringLiteral("type"), QStringLiteral("string")}});
        props.insert(QStringLiteral("confidence"), QJsonObject{{QStringLiteral("type"), QStringLiteral("number")}});
        schema.insert(QStringLiteral("properties"), props);
        QJsonArray req;
        req.append(QStringLiteral("pred_high"));
        req.append(QStringLiteral("pred_low"));
        req.append(QStringLiteral("pred_high_time_window"));
        req.append(QStringLiteral("pred_low_time_window"));
        schema.insert(QStringLiteral("required"), req);
        genCfg.insert(QStringLiteral("responseSchema"), schema);

        // 仅对支持 thinkingBudget=0 的 Gemini 2.5 Flash 系列禁用思考消耗，避免 2.5-pro 或 3.x 模型返回 400 INVALID_ARGUMENT
        if (model.contains(QStringLiteral("2.5-flash"), Qt::CaseInsensitive)) {
            QJsonObject thinking;
            thinking.insert(QStringLiteral("thinkingBudget"), 0);
            genCfg.insert(QStringLiteral("thinkingConfig"), thinking);
        }

        body.insert(QStringLiteral("generationConfig"), genCfg);

        Logger::info(QStringLiteral("ForecastService: sending Gemini request model=%1").arg(model));
        m_pendingReply = m_nam->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    } else {
        request.setRawHeader("Authorization", QByteArray("Bearer ") + apiKey.toUtf8());

        QJsonObject body;
        body.insert(QStringLiteral("model"), m_modelName);
        body.insert(QStringLiteral("temperature"), 0.3);
        body.insert(QStringLiteral("max_tokens"), m_modelName.contains(QStringLiteral("-8k"), Qt::CaseInsensitive) ? 2048 : 4096);
        QJsonArray messages;
        messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("system")}, {QStringLiteral("content"), systemPrompt}});
        messages.append(QJsonObject{{QStringLiteral("role"), QStringLiteral("user")}, {QStringLiteral("content"), userPrompt}});
        body.insert(QStringLiteral("messages"), messages);

        Logger::info(QStringLiteral("ForecastService: sending %1 request model=%2 url=%3").arg(m_provider, m_modelName, url.toString()));
        m_pendingReply = m_nam->post(request, QJsonDocument(body).toJson(QJsonDocument::Compact));
    }

    if (m_pendingReply) {
        connect(m_pendingReply, &QNetworkReply::finished, this, &ForecastService::onReplyFinished);
    } else {
        Logger::warn(QStringLiteral("ForecastService: post returned null"));
        fallbackLocal(src, tr("在线失败·本地算法"));
    }
}

QString ForecastService::normalizeTo24HourTime(const QString& raw) {
    if (raw.trimmed().isEmpty()) return raw;
    QString s = raw.trimmed();

    auto replaceMatch = [](const QString& str, const QRegularExpression& re, auto func) -> QString {
        QString out;
        int lastPos = 0;
        auto it = re.globalMatch(str);
        while (it.hasNext()) {
            auto m = it.next();
            out += str.mid(lastPos, m.capturedStart() - lastPos);
            out += func(m);
            lastPos = m.capturedEnd();
        }
        out += str.mid(lastPos);
        return out;
    };

    // 1. 中文带上下午、晚上、夜间等前缀的清洗
    static const QRegularExpression rePmZh(QStringLiteral("(?:下午|晚上|夜间)\\s*(\\d{1,2})(?:[:点](\\d{1,2}))?(?:分)?"));
    s = replaceMatch(s, rePmZh, [](const QRegularExpressionMatch& m) -> QString {
        int h = m.captured(1).toInt();
        int min = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
        if (h < 12) h += 12;
        return QString::asprintf("%02d:%02d", h, min);
    });

    static const QRegularExpression reAmZh(QStringLiteral("(?:上午|早晨|凌晨)\\s*(\\d{1,2})(?:[:点](\\d{1,2}))?(?:分)?"));
    s = replaceMatch(s, reAmZh, [](const QRegularExpressionMatch& m) -> QString {
        int h = m.captured(1).toInt();
        int min = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
        if (h == 12) h = 0;
        return QString::asprintf("%02d:%02d", h, min);
    });

    // 2. 英文 AM / PM 后缀清洗
    static const QRegularExpression reEnPm(QStringLiteral("(\\d{1,2})(?::(\\d{2}))?\\s*(?:PM|pm)\\b"));
    s = replaceMatch(s, reEnPm, [](const QRegularExpressionMatch& m) -> QString {
        int h = m.captured(1).toInt();
        int min = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
        if (h < 12) h += 12;
        return QString::asprintf("%02d:%02d", h, min);
    });

    static const QRegularExpression reEnAm(QStringLiteral("(\\d{1,2})(?::(\\d{2}))?\\s*(?:AM|am)\\b"));
    s = replaceMatch(s, reEnAm, [](const QRegularExpressionMatch& m) -> QString {
        int h = m.captured(1).toInt();
        int min = m.captured(2).isEmpty() ? 0 : m.captured(2).toInt();
        if (h == 12) h = 0;
        return QString::asprintf("%02d:%02d", h, min);
    });

    // 3. 转换中文 "20点30分" 或 "20点" 为 "20:30" / "20:00"
    static const QRegularExpression rePointMin(QStringLiteral("(\\d{1,2})点(\\d{1,2})分?"));
    s = replaceMatch(s, rePointMin, [](const QRegularExpressionMatch& m) -> QString {
        int h = m.captured(1).toInt();
        int min = m.captured(2).toInt();
        return QString::asprintf("%02d:%02d", h, min);
    });
    static const QRegularExpression rePointOnly(QStringLiteral("(\\d{1,2})点\\b"));
    s = replaceMatch(s, rePointOnly, [](const QRegularExpressionMatch& m) -> QString {
        int h = m.captured(1).toInt();
        return QString::asprintf("%02d:00", h);
    });

    // 4. 补齐单数小时：如 "9:30" 转换为 "09:30"
    static const QRegularExpression reSingleHour(QStringLiteral("(?<!\\d)(\\d):([0-5]\\d)"));
    s.replace(reSingleHour, QStringLiteral("0\\1:\\2"));

    return s;
}

void ForecastService::onReplyFinished() {
    QNetworkReply* reply = qobject_cast<QNetworkReply*>(sender());
    if (!reply) return;

    if (m_pendingReply.data() == reply) {
        m_pendingReply.clear();
    }

    const auto err = reply->error();
    const QString errStr = reply->errorString();
    const int statusCode = reply->attribute(QNetworkRequest::HttpStatusCodeAttribute).toInt();
    QByteArray raw;
    if (reply->isOpen()) {
        raw = reply->readAll();
    }

    reply->disconnect(this);
    reply->deleteLater();

    if (err != QNetworkReply::NoError) {
        const QString friendlyError = AgentAiService::formatNetworkErrorMessage(
            m_provider, m_modelName, err, errStr, statusCode, 60000, 60000, raw);

        Logger::warn(QStringLiteral("ForecastService HTTP error: %1 (status %2) body=%3")
                         .arg(friendlyError, QString::number(statusCode), QString::fromUtf8(raw.left(400))));
        fallbackLocal(m_currentSource, tr("大模型连接异常（%1）·本地算法兜底").arg(friendlyError));
        return;
    }

    parseLlmResponse(raw);
}

void ForecastService::parseLlmResponse(const QByteArray& raw) {
    QString content;
    QString parseErr;
    const bool parsedOk = (m_provider == QStringLiteral("gemini"))
                              ? AgentAiService::parseGeminiResponseText(raw, content, parseErr)
                              : AgentAiService::parseOpenAiResponseText(m_provider, raw, content, parseErr);
    if (!parsedOk) {
        Logger::warn(QStringLiteral("ForecastService: failed to extract LLM text (%1)").arg(parseErr));
        fallbackLocal(m_currentSource, tr("解析失败·本地算法"));
        return;
    }

    content = content.trimmed();
    if (content.startsWith(QStringLiteral("```"))) {
        const int nl = content.indexOf(QLatin1Char('\n'));
        if (nl > 0) content = content.mid(nl + 1);
        if (content.endsWith(QStringLiteral("```"))) content.chop(3);
        content = content.trimmed();
    }
    const QString rawContent = content;
    const int a = content.indexOf(QLatin1Char('{'));
    const int b = content.lastIndexOf(QLatin1Char('}'));
    if (a >= 0 && b > a) {
        content = content.mid(a, b - a + 1).trimmed();
    } else if (a >= 0 && b < a) {
        // 若末尾因 Token 截断缺失引号或花括号，尝试平滑自愈
        content = content.mid(a).trimmed();
        if (!content.endsWith(QLatin1Char('"')) && content.count(QLatin1Char('"')) % 2 != 0) {
            content += QLatin1Char('"');
        }
        content += QLatin1Char('}');
    }

    QJsonParseError pe2{};
    QJsonDocument jdoc = QJsonDocument::fromJson(content.toUtf8(), &pe2);
    if (pe2.error != QJsonParseError::NoError || !jdoc.isObject()) {
        // 若模型输出了多个 JSON 对象或前后夹杂废文本，从后往前定位最后一个完整包含 pred_high 的 JSON 对象
        int scanEnd = rawContent.length();
        while (scanEnd > 0) {
            const int endBrace = rawContent.lastIndexOf(QLatin1Char('}'), scanEnd - 1);
            if (endBrace < 0) break;
            const int startBrace = rawContent.lastIndexOf(QRegularExpression(QStringLiteral("\\{\\s*\"pred_")), endBrace);
            if (startBrace >= 0 && endBrace > startBrace) {
                const QString cand = rawContent.mid(startBrace, endBrace - startBrace + 1);
                QJsonParseError peTry{};
                QJsonDocument docTry = QJsonDocument::fromJson(cand.toUtf8(), &peTry);
                if (peTry.error == QJsonParseError::NoError && docTry.isObject()) {
                    jdoc = docTry;
                    pe2 = peTry;
                    break;
                }
            }
            scanEnd = endBrace;
        }
    }

    double predHigh = 0.0;
    double predLow  = 0.0;
    QString highTime, lowTime, scenario, catalyst, bias, brief;
    double conf = 0.8;

    if (pe2.error == QJsonParseError::NoError && jdoc.isObject()) {
        const QJsonObject jo = jdoc.object();
        auto num = [&](std::initializer_list<const char*> keys) -> double {
            for (const char* k : keys) {
                if (jo.contains(QLatin1String(k))) {
                    const QJsonValue v = jo.value(QLatin1String(k));
                    if (v.isDouble() || v.isString()) {
                        bool ok = false;
                        const double d = v.toVariant().toDouble(&ok);
                        if (ok && d > 0.0) return d;
                    }
                }
            }
            return 0.0;
        };

        predHigh = num({"pred_high", "predHigh", "high", "max"});
        predLow  = num({"pred_low", "predLow", "low", "min"});
        highTime = normalizeTo24HourTime(jo.value(QStringLiteral("pred_high_time_window")).toString());
        if (highTime.isEmpty()) highTime = normalizeTo24HourTime(jo.value(QStringLiteral("high_time")).toString());
        lowTime = normalizeTo24HourTime(jo.value(QStringLiteral("pred_low_time_window")).toString());
        if (lowTime.isEmpty()) lowTime = normalizeTo24HourTime(jo.value(QStringLiteral("low_time")).toString());
        scenario = jo.value(QStringLiteral("daily_path_scenario")).toString();
        if (scenario.isEmpty()) scenario = jo.value(QStringLiteral("scenario")).toString();
        catalyst = jo.value(QStringLiteral("key_catalyst")).toString();
        if (catalyst.isEmpty()) catalyst = jo.value(QStringLiteral("catalyst")).toString();
        bias = jo.value(QStringLiteral("bias")).toString();
        brief = jo.value(QStringLiteral("brief")).toString();
        if (brief.isEmpty()) brief = jo.value(QStringLiteral("reason")).toString();
        conf = jo.value(QStringLiteral("confidence")).toDouble(0.8);
    } else {
        // 关键增强：大模型正则保底容错提取，杜绝截断时直接丢弃极值预测
        Logger::warn(QStringLiteral("ForecastService: JSON parse warning (%1), attempting regex recovery from text").arg(pe2.errorString()));
        static const QRegularExpression reH(QStringLiteral("\"pred_high\"\\s*:\\s*([0-9.]+)"));
        static const QRegularExpression reL(QStringLiteral("\"pred_low\"\\s*:\\s*([0-9.]+)"));
        static const QRegularExpression reHT(QStringLiteral("\"pred_high_time_window\"\\s*:\\s*\"([^\"]+)\""));
        static const QRegularExpression reLT(QStringLiteral("\"pred_low_time_window\"\\s*:\\s*\"([^\"]+)\""));
        static const QRegularExpression reSc(QStringLiteral("\"daily_path_scenario\"\\s*:\\s*\"([^\"]+)\""));
        static const QRegularExpression reCat(QStringLiteral("\"key_catalyst\"\\s*:\\s*\"([^\"]+)\""));

        auto mH = reH.match(content);
        auto mL = reL.match(content);
        if (mH.hasMatch() && mL.hasMatch()) {
            predHigh = mH.captured(1).toDouble();
            predLow = mL.captured(1).toDouble();
            auto mHT = reHT.match(content); if (mHT.hasMatch()) highTime = normalizeTo24HourTime(mHT.captured(1));
            auto mLT = reLT.match(content); if (mLT.hasMatch()) lowTime = normalizeTo24HourTime(mLT.captured(1));
            auto mSc = reSc.match(content); if (mSc.hasMatch()) scenario = mSc.captured(1);
            auto mCat = reCat.match(content); if (mCat.hasMatch()) catalyst = mCat.captured(1);
            Logger::info(QStringLiteral("ForecastService: Regex extraction succeeded! high=%1 low=%2").arg(predHigh).arg(predLow));
        } else {
            Logger::warn(QStringLiteral("ForecastService: LLM text not valid JSON: %1").arg(content.left(300)));
            fallbackLocal(m_currentSource, tr("JSON无效·本地算法"));
            return;
        }
    }

    if (predHigh <= 0.0 || predLow <= 0.0 || predHigh < predLow) {
        Logger::warn(QStringLiteral("ForecastService: invalid high/low values high=%1 low=%2").arg(predHigh).arg(predLow));
        fallbackLocal(m_currentSource, tr("数值异常·本地算法"));
        return;
    }

    // 联合 HistoryCache 与当日分时样本获取最新真实今高/今低与现价
    double actH = 0.0, actL = 0.0;
    QDateTime actHTime, actLTime;
    HistoryCache::instance().todayHighPoint(actHTime, actH);
    HistoryCache::instance().todayLowPoint(actLTime, actL);
    const auto ptsSamples = ExtremeDatabase::instance().loadIntradaySamples(
        QDate::currentDate(), m_currentSource);
    std::vector<goldsdk::IntradayPoint> pts;
    pts.reserve(static_cast<size_t>(ptsSamples.size()));
    for (const auto& pt : ptsSamples) {
        if (pt.second <= 0.0) continue;
        goldsdk::IntradayPoint ip;
        ip.epochMs = pt.first.toMSecsSinceEpoch();
        ip.price = pt.second;
        pts.push_back(ip);
        if (actH <= 0.0 || pt.second > actH) {
            actH = pt.second;
            actHTime = pt.first;
        }
        if (actL <= 0.0 || pt.second < actL) {
            actL = pt.second;
            actLTime = pt.first;
        }
    }
    const double curPrice = !pts.empty() ? pts.back().price : (actH > 0.0 ? (actH + actL) * 0.5 : predHigh);

    if (predHigh < predLow) {
        qSwap(predHigh, predLow);
    }

    auto cleanField = [](QString s, int maxLen) -> QString {
        static const QRegularExpression reHtml(QStringLiteral("<[^>]*>?"));
        const int htmlIdx = s.indexOf(QLatin1Char('<'));
        if (htmlIdx >= 0) s = s.left(htmlIdx);
        const int jsonIdx = s.indexOf(QStringLiteral("{\""));
        if (jsonIdx >= 0) s = s.left(jsonIdx);
        s.remove(reHtml);
        s = s.simplified();
        if (s.length() > maxLen) s = s.left(maxLen - 1) + QStringLiteral("…");
        return s;
    };
    scenario = cleanField(scenario, 60);
    catalyst = cleanField(catalyst, 32);
    brief    = cleanField(brief, 60);

    const ForecastResult prevSnapshot = m_lastResult;
    ForecastResult nextRes;
    nextRes.valid = true;
    nextRes.source = m_currentSource;
    nextRes.predHigh = predHigh;
    nextRes.predLow = predLow;
    nextRes.predHighTimeWindow = highTime.isEmpty() ? QStringLiteral("20:30 - 22:30 (美盘主浪)") : highTime;
    nextRes.predLowTimeWindow  = lowTime.isEmpty()  ? QStringLiteral("15:00 - 16:30 (欧盘探底)") : lowTime;
    nextRes.scenario = scenario;
    nextRes.keyCatalyst = catalyst;
    nextRes.bias = bias.isEmpty() ? tr("震荡") : bias;
    nextRes.brief = brief.isEmpty() ? scenario : brief;
    nextRes.confidence = conf;

    // LLM 路径每次均实时重算本地概率与尾盘校准（修复原 peakWindowProb<=0 导致概率与校准永久僵死的缺陷）
    {
        const QTime nowT = QTime::currentTime();
        const double dayFrac = computeDayFrac(m_currentSource, nowT);
        const auto fctx = buildForecastContext(m_currentSource, actH, actL, dayFrac);
        const auto& trend = fctx.multiDayTrend;
        if (trend.valid)
            nextRes.multiDayBias = QString::fromUtf8(trend.label());

        const auto fr = goldsdk::ForecastEngine::dayRangeWithContext(pts, fctx);
        ForecastLocalSnapshot snap;
        if (fr.valid) {
            nextRes.highAlreadyInProb = fr.highAlreadyInProb;
            nextRes.lowAlreadyInProb = fr.lowAlreadyInProb;
            nextRes.remainingUpside = fr.remainingUpside;
            nextRes.peakWindowProb = fr.peakWindowProb;

            snap.predHigh = fr.predHigh;
            snap.predLow = fr.predLow;
            snap.predHighTimeWindow = normalizeTo24HourTime(QString::fromStdString(fr.predHighTimeWindow));
            snap.predLowTimeWindow = normalizeTo24HourTime(QString::fromStdString(fr.predLowTimeWindow));
            snap.highAlreadyInProb = fr.highAlreadyInProb;
            snap.lowAlreadyInProb = fr.lowAlreadyInProb;
            snap.peakWindowProb = fr.peakWindowProb;

            const bool lateTradingSession = (nowT.hour() >= 21 || dayFrac >= 0.80);
            if (fr.highAlreadyInProb >= 0.75 && lateTradingSession && nextRes.predHigh > fr.predHigh + 0.5) {
                Logger::info(QStringLiteral("ForecastService: highAlreadyInProb=%1 in late session, calibrating LLM predHigh %2 to %3")
                                 .arg(fr.highAlreadyInProb, 0, 'f', 2)
                                 .arg(nextRes.predHigh, 0, 'f', 2)
                                 .arg(fr.predHigh, 0, 'f', 2));
                nextRes.predHigh = qMax(actH, fr.predHigh);
                nextRes.predHighTimeWindow = snap.predHighTimeWindow;
            }
            nextRes.remainingUpside = qMax(0.0, nextRes.predHigh - curPrice);
        }

        stabilizeAndEnsureConsistency(nextRes, actH, actL, actHTime, actLTime, curPrice, fctx.atr, fr.valid, fr.valid ? &snap : nullptr);

        // 形态识别
        goldsdk::PatternConfig pcfg;
        pcfg.isDomesticGold = isDomesticSourceQ(m_currentSource);
        pcfg.feeRate = pcfg.isDomesticGold ? AppSettings::instance().feeRate() : 0.0;
        pcfg.highAlreadyInProb = nextRes.highAlreadyInProb;
        pcfg.lowAlreadyInProb = nextRes.lowAlreadyInProb;
        pcfg.predHigh = nextRes.predHigh;
        pcfg.predLow = nextRes.predLow;
        pcfg.atr = fctx.atr;
        pcfg.multiDayBias = trend.valid ? trend.bias : goldsdk::TrendBias::Range;
        const auto pat = goldsdk::ForecastEngine::identifyPattern(pts, pcfg);
        if (pat.valid) {
            nextRes.patternName = QString::fromStdString(pat.name);
            nextRes.patternBias = QString::fromStdString(pat.bias);
            nextRes.patternStrategy = QString::fromStdString(pat.strategy);
            nextRes.patternResistance = pat.resistance;
            nextRes.patternSupport = pat.support;
            nextRes.patternBreakoutTarget = pat.breakoutTarget;
            nextRes.patternFib50 = pat.fib50;
            nextRes.patternFib618 = pat.fib618;
            nextRes.patternRrr = pat.rrr;
            nextRes.patternNetReward = pat.netReward;
            nextRes.patternNetRisk = pat.netRisk;
            nextRes.patternTrailingStop = pat.atrTrailingStop;
        }
    }
    nextRes.modeTag = AgentAiService::providerDisplayName(m_provider);
    nextRes.timestamp = QDateTime::currentDateTime();

    const auto impact = SentimentService::instance().recentMarketImpact(6);
    if (impact.hasImpact) {
        if (impact.bias == QStringLiteral("bullish") && !nextRes.keyCatalyst.contains(QStringLiteral("利多"))) {
            nextRes.keyCatalyst = QStringLiteral("🟢【利多消息驱动】%1 (%2) | %3")
                                      .arg(impact.topTitle,
                                           impact.topTime.isValid() ? impact.topTime.toString(QStringLiteral("HH:mm")) : QStringLiteral("近期"),
                                           nextRes.keyCatalyst);
        } else if (impact.bias == QStringLiteral("bearish") && !nextRes.keyCatalyst.contains(QStringLiteral("利空"))) {
            nextRes.keyCatalyst = QStringLiteral("🔴【利空消息驱动】%1 (%2) | %3")
                                      .arg(impact.topTitle,
                                           impact.topTime.isValid() ? impact.topTime.toString(QStringLiteral("HH:mm")) : QStringLiteral("近期"),
                                           nextRes.keyCatalyst);
        }
    }

    m_lastResult = nextRes;

    // 存库与统计（若相对上次记录变化微弱且在间隔内，避免刷屏重复写入）
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const int horizonSec = eodHorizonSeconds(m_currentSource, m_lastResult.timestamp);
    if (shouldPersistLog(prevSnapshot, m_lastResult, nowMs)) {
        ExtremeDatabase::instance().insertForecastLog(
            m_lastResult.timestamp, m_currentSource, m_lastResult.modeTag,
            m_lastResult.predHigh, m_lastResult.predLow,
            curPrice,
            m_lastResult.brief,
            m_lastResult.predHighTimeWindow,
            m_lastResult.predLowTimeWindow,
            m_lastResult.keyCatalyst,
            horizonSec);

        ForecastTracker::instance().recordDayRange(
            m_lastResult.timestamp, horizonSec, m_lastResult.predHigh, m_lastResult.predLow, m_lastResult.modeTag);
        m_lastLoggedMs = nowMs;
    }

    Logger::info(QStringLiteral("ForecastService: LLM forecast success! high=%1 (%2) low=%3 (%4) catalyst=%5")
                     .arg(m_lastResult.predHigh, 0, 'f', 2).arg(m_lastResult.predHighTimeWindow)
                     .arg(m_lastResult.predLow, 0, 'f', 2).arg(m_lastResult.predLowTimeWindow)
                     .arg(catalyst));

    emit forecastUpdated(m_lastResult);
}

void ForecastService::fallbackLocal(const QString& source, const QString& tag) {
    const QString src = source.isEmpty() ? AppSettings::instance().dataSource() : source;
    ensureSeededFromDb(src);

    double actH = 0.0, actL = 0.0;
    QDateTime hTime, lTime;
    HistoryCache::instance().todayHighPoint(hTime, actH);
    HistoryCache::instance().todayLowPoint(lTime, actL);

    const auto ptsSamples = ExtremeDatabase::instance().loadIntradaySamples(QDate::currentDate(), src);
    std::vector<goldsdk::IntradayPoint> pts;
    pts.reserve(ptsSamples.size());
    for (const auto& p : ptsSamples) {
        pts.push_back({p.first.toMSecsSinceEpoch(), p.second});
        if (actH <= 0.0 || p.second > actH) { actH = p.second; hTime = p.first; }
        if (actL <= 0.0 || p.second < actL) { actL = p.second; lTime = p.first; }
    }

    double curPrice = 0.0;
    if (!pts.empty()) {
        curPrice = pts.back().price;
    } else if (actH > 0.0) {
        curPrice = (actH + actL) * 0.5;
    }
    if (actH <= 0.0) actH = curPrice;
    if (actL <= 0.0) actL = curPrice;

    const QTime nowT = QTime::currentTime();
    const double dayFrac = computeDayFrac(src, nowT);
    const auto fctx = buildForecastContext(src, actH, actL, dayFrac);
    const double atr = fctx.atr;
    const auto fr = goldsdk::ForecastEngine::dayRangeWithContext(pts, fctx);
    if (!fr.valid) {
        Logger::warn(QStringLiteral("ForecastService: local forecastEngine returned invalid"));
        emit forecastFailed(tr("分时数据不足"));
        return;
    }

    const goldsdk::MultiDayTrend& trend = fctx.multiDayTrend;

    // 若为大模型临时网络/解析异常，且当日 45 分钟内已有同品种有效推演未被突破，保持原区间与时段不剧烈跳变
    const bool isTransientLlmError = tag.contains(QStringLiteral("异常"))
                                     || tag.contains(QStringLiteral("失败"))
                                     || tag.contains(QStringLiteral("无效"));
    const QDateTime nowDt = QDateTime::currentDateTime();
    if (isTransientLlmError
        && m_lastResult.valid
        && (m_lastResult.source.isEmpty() || m_lastResult.source == src)
        && m_lastResult.timestamp.date() == QDate::currentDate()
        && m_lastResult.timestamp.secsTo(nowDt) <= 2700
        && (actH <= 0.0 || actH <= m_lastResult.predHigh + 0.10)
        && (actL <= 0.0 || actL >= m_lastResult.predLow - 0.10)) {
        m_lastResult.highAlreadyInProb = fr.highAlreadyInProb;
        m_lastResult.lowAlreadyInProb = fr.lowAlreadyInProb;
        m_lastResult.remainingUpside = std::max(0.0, m_lastResult.predHigh - curPrice);
        m_lastResult.peakWindowProb = fr.peakWindowProb;
        if (trend.valid) {
            m_lastResult.multiDayBias = QString::fromUtf8(trend.label());
        }
        goldsdk::PatternConfig pcfg;
        pcfg.isDomesticGold = isDomesticSourceQ(src);
        pcfg.feeRate = pcfg.isDomesticGold ? AppSettings::instance().feeRate() : 0.0;
        pcfg.highAlreadyInProb = m_lastResult.highAlreadyInProb;
        pcfg.lowAlreadyInProb = m_lastResult.lowAlreadyInProb;
        pcfg.predHigh = m_lastResult.predHigh;
        pcfg.predLow = m_lastResult.predLow;
        pcfg.atr = atr;
        pcfg.multiDayBias = trend.valid ? trend.bias : goldsdk::TrendBias::Range;
        const auto pat = goldsdk::ForecastEngine::identifyPattern(pts, pcfg);
        if (pat.valid) {
            m_lastResult.patternName = QString::fromStdString(pat.name);
            m_lastResult.patternBias = QString::fromStdString(pat.bias);
            m_lastResult.patternStrategy = QString::fromStdString(pat.strategy);
            m_lastResult.patternResistance = pat.resistance;
            m_lastResult.patternSupport = pat.support;
            m_lastResult.patternBreakoutTarget = pat.breakoutTarget;
            m_lastResult.patternFib50 = pat.fib50;
            m_lastResult.patternFib618 = pat.fib618;
            m_lastResult.patternRrr = pat.rrr;
            m_lastResult.patternNetReward = pat.netReward;
            m_lastResult.patternNetRisk = pat.netRisk;
            m_lastResult.patternTrailingStop = pat.atrTrailingStop;
        }
        Logger::info(QStringLiteral("ForecastService: transient LLM error, keeping recent valid forecast high=%1 (%2)")
                         .arg(m_lastResult.predHigh, 0, 'f', 2)
                         .arg(m_lastResult.predHighTimeWindow));
        emit forecastUpdated(m_lastResult);
        return;
    }

    const ForecastResult prevSnapshot = m_lastResult;
    ForecastResult nextRes;
    nextRes.valid = true;
    nextRes.source = src;
    nextRes.predHigh = fr.predHigh;
    nextRes.predLow = fr.predLow;
    nextRes.predHighTimeWindow = normalizeTo24HourTime(QString::fromStdString(fr.predHighTimeWindow));
    nextRes.predLowTimeWindow = normalizeTo24HourTime(QString::fromStdString(fr.predLowTimeWindow));
    nextRes.scenario = QString::fromStdString(fr.scenario);
    nextRes.keyCatalyst = QString::fromStdString(fr.keyCatalyst);

    QString multiBias = tr("震荡");
    bool allowLong = true;
    if (trend.valid) {
        multiBias = QString::fromUtf8(trend.label());
        allowLong = trend.allowLongBias();
        const QString regimeTag = QString::fromUtf8(goldsdk::MultiDayTrend::regimeLabel(trend.regime));
        if (!allowLong) {
            nextRes.scenario = tr("多日%1[%2]·不追高，以观望或保护利润为主；%3")
                                   .arg(multiBias, regimeTag, nextRes.scenario);
        } else {
            nextRes.scenario = tr("多日%1[%2]·可顺势关注高点窗口；%3")
                                   .arg(multiBias, regimeTag, nextRes.scenario);
        }
    }

    nextRes.bias = allowLong
                       ? ((fr.predHigh - actH > actL - fr.predLow) ? tr("偏多") : tr("震荡"))
                       : tr("偏空");
    nextRes.confidence = fr.confidence > 0.0 ? fr.confidence : 0.65;
    nextRes.highAlreadyInProb = fr.highAlreadyInProb;
    nextRes.lowAlreadyInProb = fr.lowAlreadyInProb;
    nextRes.remainingUpside = fr.remainingUpside;
    nextRes.peakWindowProb = fr.peakWindowProb;
    nextRes.multiDayBias = multiBias;
    nextRes.modeTag = tag;
    nextRes.timestamp = nowDt;

    const auto impact = SentimentService::instance().recentMarketImpact(6);
    if (impact.hasImpact) {
        if (impact.bias == QStringLiteral("bullish")) {
            nextRes.keyCatalyst = QStringLiteral("🟢【利多消息驱动】%1 (%2)")
                                      .arg(impact.topTitle,
                                           impact.topTime.isValid() ? impact.topTime.toString(QStringLiteral("HH:mm")) : QStringLiteral("近期"));
            nextRes.scenario = tr("利多消息驱动·注意阻力位突破；%1").arg(nextRes.scenario);
            nextRes.bias = tr("偏多(利多驱动)");
            nextRes.remainingUpside = qMax(nextRes.remainingUpside, 1.2);
        } else if (impact.bias == QStringLiteral("bearish")) {
            nextRes.keyCatalyst = QStringLiteral("🔴【利空消息驱动】%1 (%2)")
                                      .arg(impact.topTitle,
                                           impact.topTime.isValid() ? impact.topTime.toString(QStringLiteral("HH:mm")) : QStringLiteral("近期"));
            nextRes.scenario = tr("利空消息承压·注意防守回落；%1").arg(nextRes.scenario);
            nextRes.bias = tr("偏空(利空承压)");
            nextRes.highAlreadyInProb = qMax(nextRes.highAlreadyInProb, 0.70);
        }
    }
    nextRes.brief = nextRes.scenario;

    ForecastLocalSnapshot snap;
    snap.predHigh = fr.predHigh;
    snap.predLow = fr.predLow;
    snap.predHighTimeWindow = nextRes.predHighTimeWindow;
    snap.predLowTimeWindow = nextRes.predLowTimeWindow;
    snap.highAlreadyInProb = fr.highAlreadyInProb;
    snap.lowAlreadyInProb = fr.lowAlreadyInProb;
    snap.peakWindowProb = fr.peakWindowProb;

    stabilizeAndEnsureConsistency(nextRes, actH, actL, hTime, lTime, curPrice, atr, true, &snap);

    goldsdk::PatternConfig pcfg;
    pcfg.isDomesticGold = isDomesticSourceQ(src);
    pcfg.feeRate = pcfg.isDomesticGold ? AppSettings::instance().feeRate() : 0.0;
    pcfg.highAlreadyInProb = nextRes.highAlreadyInProb;
    pcfg.lowAlreadyInProb = nextRes.lowAlreadyInProb;
    pcfg.predHigh = nextRes.predHigh;
    pcfg.predLow = nextRes.predLow;
    pcfg.atr = atr;
    pcfg.multiDayBias = trend.valid ? trend.bias : goldsdk::TrendBias::Range;
    const auto pat = goldsdk::ForecastEngine::identifyPattern(pts, pcfg);
    if (pat.valid) {
        nextRes.patternName = QString::fromStdString(pat.name);
        nextRes.patternBias = QString::fromStdString(pat.bias);
        nextRes.patternStrategy = QString::fromStdString(pat.strategy);
        nextRes.patternResistance = pat.resistance;
        nextRes.patternSupport = pat.support;
        nextRes.patternBreakoutTarget = pat.breakoutTarget;
        nextRes.patternFib50 = pat.fib50;
        nextRes.patternFib618 = pat.fib618;
        nextRes.patternRrr = pat.rrr;
        nextRes.patternNetReward = pat.netReward;
        nextRes.patternNetRisk = pat.netRisk;
        nextRes.patternTrailingStop = pat.atrTrailingStop;
    }

    m_lastResult = nextRes;

    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();
    const int horizonSec = eodHorizonSeconds(src, m_lastResult.timestamp);
    if (shouldPersistLog(prevSnapshot, m_lastResult, nowMs)) {
        ExtremeDatabase::instance().insertForecastLog(
            m_lastResult.timestamp, src, m_lastResult.modeTag,
            m_lastResult.predHigh, m_lastResult.predLow,
            curPrice,
            m_lastResult.brief,
            m_lastResult.predHighTimeWindow,
            m_lastResult.predLowTimeWindow,
            m_lastResult.keyCatalyst,
            horizonSec);

        ForecastTracker::instance().recordDayRange(
            m_lastResult.timestamp, horizonSec, m_lastResult.predHigh, m_lastResult.predLow, m_lastResult.modeTag);
        m_lastLoggedMs = nowMs;
    }

    Logger::info(QStringLiteral("ForecastService: local forecast ready high=%1 (%2) low=%3 (%4)")
                     .arg(m_lastResult.predHigh, 0, 'f', 2).arg(m_lastResult.predHighTimeWindow)
                     .arg(m_lastResult.predLow, 0, 'f', 2).arg(m_lastResult.predLowTimeWindow));

    emit forecastUpdated(m_lastResult);
}

void ForecastService::ensureSeededFromDb(const QString& source) {
    if (m_lastResult.valid && m_lastResult.timestamp.date() == QDate::currentDate() && m_currentSource == source)
        return;
    if (!ExtremeDatabase::instance().isOpen())
        return;
    const auto logs = ExtremeDatabase::instance().loadForecastLogsForDay(QDate::currentDate(), source);
    if (logs.isEmpty())
        return;

    const ForecastLogEntry* chosen = &logs.last();
    for (int i = logs.size() - 1; i >= 0; --i) {
        const auto& e = logs.at(i);
        if (e.mode.contains(QStringLiteral("大模型")) && !e.mode.contains(QStringLiteral("异常"))
            && e.madeAt.secsTo(logs.last().madeAt) <= 2700) {
            chosen = &e;
            break;
        }
    }

    m_lastResult = ForecastResult{};
    m_lastResult.valid = true;
    m_lastResult.predHigh = chosen->predHigh;
    m_lastResult.predLow = chosen->predLow;
    m_lastResult.predHighTimeWindow = normalizeTo24HourTime(chosen->predHighTime);
    m_lastResult.predLowTimeWindow = normalizeTo24HourTime(chosen->predLowTime);
    m_lastResult.keyCatalyst = chosen->catalyst;
    m_lastResult.brief = chosen->brief;
    m_lastResult.scenario = chosen->brief;
    m_lastResult.modeTag = chosen->mode;
    m_lastResult.timestamp = chosen->madeAt.isValid() ? chosen->madeAt : QDateTime::currentDateTime();
    m_lastLoggedMs = logs.last().madeAt.isValid() ? logs.last().madeAt.toMSecsSinceEpoch() : 0;
    if (m_currentSource.isEmpty())
        m_currentSource = source;
}

void ForecastService::stabilizeAndEnsureConsistency(ForecastResult& next,
                                                    double actH,
                                                    double actL,
                                                    const QDateTime& actHTime,
                                                    const QDateTime& actLTime,
                                                    double curPrice,
                                                    double atr,
                                                    bool hasLocalFr,
                                                    const ForecastLocalSnapshot* localSnap) {
    const ForecastResult& prev = m_lastResult;
    const bool hasPrevToday = prev.valid
                              && prev.timestamp.date() == QDate::currentDate()
                              && prev.predHigh > 0.0
                              && prev.predLow > 0.0;

    const double refPx = curPrice > 0.0 ? curPrice : next.predHigh;
    const double effAtr = (atr > 0.1) ? atr : (refPx > 1000.0 ? 25.0 : 5.0);
    const double highGapTol = qMax(1.2, effAtr * 0.12);
    const double minGap = qMax(refPx * 0.0008, 0.15);

    if (hasPrevToday) {
        if (actH > prev.predHigh) {
            next.predHigh = qMax(actH + minGap * 0.5, next.predHigh);
        } else {
            next.predHigh = qRound((prev.predHigh * 0.68 + next.predHigh * 0.32) * 100.0) / 100.0;
        }
        if (actL > 0.0 && actL < prev.predLow) {
            next.predLow = qMin(actL - minGap * 0.5, next.predLow);
        } else {
            next.predLow = qRound((prev.predLow * 0.68 + next.predLow * 0.32) * 100.0) / 100.0;
        }
    }

    if (actH > 0.0) next.predHigh = qMax(next.predHigh, actH);
    if (actL > 0.0) next.predLow  = qMin(next.predLow, actL);
    if (next.predHigh < next.predLow) qSwap(next.predHigh, next.predLow);

    const QTime nowT = QTime::currentTime();
    const qint64 secsSincePrev = hasPrevToday ? prev.timestamp.secsTo(QDateTime::currentDateTime()) : 999999;

    // 1) 高点时段一致性与防抖滞回
    const bool newEstHigh = isWindowEstablished(next.predHighTimeWindow);
    const bool oldEstHigh = hasPrevToday && isWindowEstablished(prev.predHighTimeWindow);
    const double highProb = hasLocalFr && localSnap ? localSnap->highAlreadyInProb : next.highAlreadyInProb;
    const QString fallbackFutureHigh = (hasLocalFr && localSnap && !localSnap->predHighTimeWindow.isEmpty()
                                        && !isWindowEstablished(localSnap->predHighTimeWindow))
                                           ? localSnap->predHighTimeWindow
                                           : QStringLiteral("20:30 - 22:30 (美盘主浪)");

    QTime prevHStart, prevHEnd;
    const bool prevHighIsFuture = hasPrevToday && !oldEstHigh
                                  && parseTimeWindowRange(prev.predHighTimeWindow, prevHStart, prevHEnd)
                                  && (prevHEnd > nowT.addSecs(600));

    if (newEstHigh) {
        if (actH > 0.0 && next.predHigh > actH + highGapTol) {
            // 预高仍显著高于今高，禁止输出“高点已确立”造成逻辑矛盾
            next.predHighTimeWindow = prevHighIsFuture ? prev.predHighTimeWindow : fallbackFutureHigh;
        } else if (nowT.hour() < 15 && highProb < 0.55 && prevHighIsFuture && (actH - curPrice < qMax(4.0, effAtr * 0.35))) {
            // 亚盘早段欧/美盘未开，避免在缺乏足够回撤时从未来高点窗轻率切换为“已确立”
            next.predHighTimeWindow = prev.predHighTimeWindow;
        } else if (actHTime.isValid()) {
            next.predHighTimeWindow = QStringLiteral("已于%1确立").arg(actHTime.toString(QStringLiteral("HH:mm")));
        }
    } else {
        if (oldEstHigh && actH > 0.0 && curPrice < actH - qMax(1.5, effAtr * 0.12)
            && actH <= prev.predHigh && next.predHigh <= actH + highGapTol * 1.5) {
            next.predHighTimeWindow = prev.predHighTimeWindow;
        } else if (prevHighIsFuture && secsSincePrev <= 2700 && actH <= prev.predHigh) {
            next.predHighTimeWindow = prev.predHighTimeWindow;
        }
    }

    // 2) 低点时段一致性与防抖滞回
    const bool newEstLow = isWindowEstablished(next.predLowTimeWindow);
    const bool oldEstLow = hasPrevToday && isWindowEstablished(prev.predLowTimeWindow);
    const QString fallbackFutureLow = (hasLocalFr && localSnap && !localSnap->predLowTimeWindow.isEmpty()
                                       && !isWindowEstablished(localSnap->predLowTimeWindow))
                                          ? localSnap->predLowTimeWindow
                                          : QStringLiteral("15:00 - 16:30 (欧盘探底)");
    QTime prevLStart, prevLEnd;
    const bool prevLowIsFuture = hasPrevToday && !oldEstLow
                                 && parseTimeWindowRange(prev.predLowTimeWindow, prevLStart, prevLEnd)
                                 && (prevLEnd > nowT.addSecs(600));

    if (newEstLow) {
        if (actL > 0.0 && next.predLow < actL - highGapTol) {
            next.predLowTimeWindow = prevLowIsFuture ? prev.predLowTimeWindow : fallbackFutureLow;
        } else if (actLTime.isValid()) {
            next.predLowTimeWindow = QStringLiteral("已于%1确立").arg(actLTime.toString(QStringLiteral("HH:mm")));
        }
    } else {
        if (oldEstLow && actL > 0.0 && curPrice > actL + qMax(1.5, effAtr * 0.12)
            && actL >= prev.predLow && next.predLow >= actL - highGapTol * 1.5) {
            next.predLowTimeWindow = prev.predLowTimeWindow;
        } else if (prevLowIsFuture && secsSincePrev <= 2700 && (actL <= 0.0 || actL >= prev.predLow)) {
            next.predLowTimeWindow = prev.predLowTimeWindow;
        }
    }

    next.remainingUpside = (curPrice > 0.0) ? qMax(0.0, next.predHigh - curPrice) : next.remainingUpside;
}

bool ForecastService::shouldPersistLog(const ForecastResult& prev, const ForecastResult& next, qint64 nowMs) const {
    if (!prev.valid || prev.timestamp.date() != QDate::currentDate() || m_lastLoggedMs <= 0)
        return true;
    if ((nowMs - m_lastLoggedMs) >= 1200000LL) // 至少每 20 分钟记一条基准日志
        return true;
    if (qAbs(next.predHigh - prev.predHigh) >= 0.30 || qAbs(next.predLow - prev.predLow) >= 0.30)
        return true;
    if (next.predHighTimeWindow != prev.predHighTimeWindow || next.predLowTimeWindow != prev.predLowTimeWindow)
        return true;
    if (next.bias != prev.bias)
        return true;
    return false;
}
