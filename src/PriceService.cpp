#include "PriceService.h"
#include "AppSettings.h"
#include "HistoryCache.h"
#include "ExtremeDatabase.h"
#include "Logger.h"

#include <QJsonDocument>
#include <QJsonObject>
#include <QJsonArray>
#include <QUrl>
#include <QNetworkRequest>
#include <QNetworkProxy>
#include <QDebug>
#include <QDateTime>
#include <QDate>

namespace {
bool isDefaultJinPrimaryUrl(const QString &rawUrl) {
    const QString trimmed = rawUrl.trimmed();
    return trimmed.isEmpty() || trimmed.contains(QStringLiteral("jin.20021002.xyz"), Qt::CaseInsensitive);
}

double jsonNumberOrString(const QJsonValue &val) {
    if (val.isDouble())
        return val.toDouble();
    return val.toString().toDouble();
}
} // namespace

QVector<PriceFetchCandidate> PriceService::buildCandidates(const QString &type) {
    const QString t = type.trimmed().toLower();
    const QString norm = (t == QStringLiteral("xau")) ? QStringLiteral("gj") : t;
    QVector<PriceFetchCandidate> out;

    auto appendJinPrimary = [&](int timeoutMs) {
        const QString tpl = AppSettings::instance().primaryPriceUrl();
        const QUrl u(tpl.arg(norm));
        if (u.isValid()) {
            PriceFetchCandidate c;
            c.url = u;
            c.allowProxy = !isDefaultJinPrimaryUrl(tpl);
            c.timeoutMs = timeoutMs;
            c.slot = out.size();
            out.append(c);
        }
    };

    if (norm == QStringLiteral("cmb")) {
        appendJinPrimary(3000);
        PriceFetchCandidate cmbOfficial;
        cmbOfficial.url = QUrl(QStringLiteral("https://m.cmbchina.com/api/rate/gold"));
        cmbOfficial.allowProxy = false;
        cmbOfficial.timeoutMs = 3000;
        cmbOfficial.slot = out.size();
        out.append(cmbOfficial);
        return out;
    }

    if (norm == QStringLiteral("gj")) {
        const QString rawPrimary = AppSettings::instance().primaryPriceUrl();
        const bool customPrimary = !isDefaultJinPrimaryUrl(rawPrimary);
        if (customPrimary) {
            appendJinPrimary(3000);
        }

        // Direct Sina Global XAU feed (~0.1-0.25s, live uncached) ahead of default jin wrapper
        PriceFetchCandidate sina;
        sina.url = QUrl(QStringLiteral("https://hq.sinajs.cn/list=hf_XAU"));
        sina.referer = QStringLiteral("https://finance.sina.com.cn");
        sina.allowProxy = false;
        sina.timeoutMs = 2500;
        sina.slot = out.size();
        out.append(sina);

        const QUrl b1(AppSettings::instance().backupPriceUrl1());
        if (b1.isValid()) {
            PriceFetchCandidate c1;
            c1.url = b1;
            c1.allowProxy = true;
            c1.timeoutMs = 3500;
            c1.slot = out.size();
            out.append(c1);
        }

        if (!customPrimary) {
            appendJinPrimary(2500);
        }

        const QUrl b2(AppSettings::instance().backupPriceUrl2());
        if (b2.isValid()) {
            PriceFetchCandidate c2;
            c2.url = b2;
            c2.allowProxy = true;
            c2.timeoutMs = 3500;
            c2.slot = out.size();
            out.append(c2);
        }
        return out;
    }

    // Domestic single-bank accumulation gold (zs, ms, cib, icbc, ccb, abc, boc, cgb, jd)
    appendJinPrimary(3500);
    return out;
}

void PriceService::configureProxyForCandidate(QNetworkAccessManager *nam,
                                              const PriceFetchCandidate &cand,
                                              bool forceDirectFallback) {
    if (!nam)
        return;
    const auto &s = AppSettings::instance();
    const bool wantProxy = cand.allowProxy && !forceDirectFallback
                           && s.proxyEnabled()
                           && !s.proxyHost().trimmed().isEmpty()
                           && s.proxyPort() > 0;
    if (wantProxy) {
        const QNetworkProxy cur = nam->proxy();
        if (cur.type() != QNetworkProxy::HttpProxy
            || cur.hostName() != s.proxyHost().trimmed()
            || cur.port() != static_cast<quint16>(s.proxyPort())) {
            nam->setProxy(QNetworkProxy(QNetworkProxy::HttpProxy,
                                        s.proxyHost().trimmed(),
                                        static_cast<quint16>(s.proxyPort())));
        }
    } else if (nam->proxy().type() != QNetworkProxy::NoProxy) {
        nam->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    }
}

bool PriceService::parseQuotePayload(const QByteArray &data,
                                     const QString &type,
                                     double &outPrice,
                                     double &outChange,
                                     QString &outName,
                                     QString &outCurrency) {
    outPrice = 0.0;
    outChange = 0.0;
    outName.clear();
    outCurrency.clear();

    const QString norm = (type.trimmed().toLower() == QStringLiteral("xau"))
                             ? QStringLiteral("gj")
                             : type.trimmed().toLower();
    const bool isIntl = (norm == QStringLiteral("gj"));

    // 1. 新浪财经国际金返回格式 (纯文本: var hq_str_hf_XAU="...";)
    if (data.contains("var hq_str_") && isIntl) {
        const QString text = QString::fromLocal8Bit(data);
        const int q1 = text.indexOf(QLatin1Char('"'));
        const int q2 = text.lastIndexOf(QLatin1Char('"'));
        if (q1 != -1 && q2 > q1 && text.contains(QStringLiteral("hf_XAU"))) {
            const QString payload = text.mid(q1 + 1, q2 - q1 - 1);
            const QStringList parts = payload.split(QLatin1Char(','));
            if (parts.size() >= 2) {
                const double price = parts.at(0).toDouble();
                double prevClose = parts.at(1).toDouble();
                if (prevClose <= 0.0 && parts.size() > 7)
                    prevClose = parts.at(7).toDouble();
                if (price > 0.0) {
                    outPrice = price;
                    outChange = (prevClose > 0.0) ? (price - prevClose) : 0.0;
                    outName = canonicalSourceName(norm);
                    outCurrency = QStringLiteral("USD");
                    return true;
                }
            }
        }
    }

    // 2. JSON 格式解析
    QJsonParseError parseError;
    const QJsonDocument doc = QJsonDocument::fromJson(data, &parseError);
    if (parseError.error != QJsonParseError::NoError || !doc.isObject())
        return false;

    const QJsonObject root = doc.object();

    // 2.1 jin 格式: {"code":200, "data":{"price":..., "change":..., "name":...}}
    if (root.contains(QStringLiteral("data")) && root.value(QStringLiteral("data")).isObject()) {
        const QJsonObject d = root.value(QStringLiteral("data")).toObject();
        if (d.contains(QStringLiteral("price"))) {
            const double price = jsonNumberOrString(d.value(QStringLiteral("price")));
            if (price > 0.0) {
                outPrice = price;
                outChange = jsonNumberOrString(d.value(QStringLiteral("change")));
                outName = d.value(QStringLiteral("name")).toString();
                if (outName.isEmpty())
                    outName = canonicalSourceName(norm);
                outCurrency = d.value(QStringLiteral("currency")).toString();
                return true;
            }
        }
    }

    // 2.2 招行官方接口: {"body":{"data":[{"variety":"Au99.99", "curPrice":...}]}}
    if (root.contains(QStringLiteral("body")) && norm == QStringLiteral("cmb")) {
        const QJsonArray items =
            root.value(QStringLiteral("body")).toObject().value(QStringLiteral("data")).toArray();
        for (const QJsonValue &v : items) {
            const QJsonObject it = v.toObject();
            if (it.value(QStringLiteral("variety")).toString() == QStringLiteral("Au99.99")) {
                const double price = jsonNumberOrString(it.value(QStringLiteral("curPrice")));
                const double change = jsonNumberOrString(it.value(QStringLiteral("upDown")));
                if (price > 0.0) {
                    outPrice = price;
                    outChange = change;
                    outName = canonicalSourceName(norm);
                    outCurrency = QStringLiteral("¥");
                    return true;
                }
                break;
            }
        }
    }

    // 2.3 gold-api.com 格式 (国际金): {"price": 4336.5, ...}
    if (root.contains(QStringLiteral("price")) && !root.contains(QStringLiteral("data")) && isIntl) {
        const double price = jsonNumberOrString(root.value(QStringLiteral("price")));
        if (price > 0.0) {
            outPrice = price;
            outChange = 0.0;
            outName = root.value(QStringLiteral("name")).toString();
            if (outName.isEmpty())
                outName = canonicalSourceName(norm);
            outCurrency = QStringLiteral("USD");
            return true;
        }
    }

    // 2.4 goldprice.dev 格式 (国际金): {"symbols":[{"price": ...}]}
    if (root.contains(QStringLiteral("symbols")) && isIntl) {
        const QJsonArray arr = root.value(QStringLiteral("symbols")).toArray();
        if (!arr.isEmpty()) {
            const double price = jsonNumberOrString(arr.at(0).toObject().value(QStringLiteral("price")));
            if (price > 0.0) {
                outPrice = price;
                outChange = 0.0;
                outName = canonicalSourceName(norm);
                outCurrency = QStringLiteral("USD");
                return true;
            }
        }
    }

    return false;
}

PriceService::PriceService(QObject *parent) : QObject(parent) {
    // 构造函数保持空：所有资源在 start()/ensureXxx 中创建（规避启动期 0xc0000005）
    Logger::info(QStringLiteral("PriceService ctor: empty OK"));
}

void PriceService::ensureTimers() {
    if (m_timer)
        return;
    Logger::info(QStringLiteral("PriceService: create timers"));
    m_timer = new QTimer(this);
    m_timer->setSingleShot(false);
    m_timer->setTimerType(Qt::CoarseTimer);
    connect(m_timer, &QTimer::timeout, this, &PriceService::onTimeout);

    m_watchdog = new QTimer(this);
    m_watchdog->setInterval(15000);
    m_watchdog->setSingleShot(false);
    connect(m_watchdog, &QTimer::timeout, this, &PriceService::onWatchdog);

    m_chartSeedTimer = new QTimer(this);
    m_chartSeedTimer->setInterval(120000);
    m_chartSeedTimer->setSingleShot(false);
    connect(m_chartSeedTimer, &QTimer::timeout, this, &PriceService::onChartSeedTimer);
    Logger::info(QStringLiteral("PriceService: timers OK"));
}

void PriceService::ensureNetwork() {
    if (m_network)
        return;
    Logger::info(QStringLiteral("PriceService: creating QNetworkAccessManager (direct NoProxy)"));
    m_network = new QNetworkAccessManager(this);
    // 实时金价获取默认直连不走代理，避免代理客户端未开启或端口不通导致行情无法获取
    m_network->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
    Logger::info(QStringLiteral("PriceService: NAM ready (NoProxy configured)"));
}

PriceService::~PriceService() {
    stop();
    abortPending();
}

QString PriceService::currentTypeCode() const {
    // 与 jin.20021002.xyz / 油猴脚本约定一致的 type 码
    static const QStringList kKnown = {
        QStringLiteral("ms"),
        QStringLiteral("zs"),
        QStringLiteral("cib"),
        QStringLiteral("icbc"),
        QStringLiteral("cmb"),
        QStringLiteral("cgb"),
        QStringLiteral("abc"),
        QStringLiteral("ccb"),
        QStringLiteral("boc"),
        QStringLiteral("jd"),
        QStringLiteral("gj"),
        QStringLiteral("xau"),
    };
    QString source = AppSettings::instance().dataSource().trimmed().toLower();
    if (source == QStringLiteral("xau"))
        source = QStringLiteral("gj");
    if (kKnown.contains(source))
        return source;
    return QStringLiteral("zs");
}

QString PriceService::canonicalSourceName(const QString &type) {
    const QString t = type.trimmed().toLower();
    if (t == QStringLiteral("zs"))
        return QStringLiteral("浙商银行·积存金");
    if (t == QStringLiteral("ms"))
        return QStringLiteral("民生银行·积存金");
    if (t == QStringLiteral("cib"))
        return QStringLiteral("兴业银行·积存金");
    if (t == QStringLiteral("icbc"))
        return QStringLiteral("工商银行·积存金");
    if (t == QStringLiteral("cmb"))
        return QStringLiteral("招商银行·Au99.99");
    if (t == QStringLiteral("gj") || t == QStringLiteral("xau"))
        return QStringLiteral("伦敦金现·国际金");
    if (t == QStringLiteral("cgb"))
        return QStringLiteral("广发银行·积存金");
    if (t == QStringLiteral("abc"))
        return QStringLiteral("农业银行·存金通");
    if (t == QStringLiteral("ccb"))
        return QStringLiteral("建设银行·积存金");
    if (t == QStringLiteral("boc"))
        return QStringLiteral("中国银行·积存金");
    if (t == QStringLiteral("jd"))
        return QStringLiteral("京东金融·黄金");
    return QStringLiteral("黄金现价");
}

void PriceService::start() {
    // Logger::info(QStringLiteral("PriceService::start enter"));
    ensureTimers();
    // Logger::info(QStringLiteral("PriceService::start after timers"));
    if (!m_timer)
        return;
    if (m_timer->isActive())
        return;

    m_intervalMs = AppSettings::instance().refreshIntervalMs();
    if (m_intervalMs < 1000)
        m_intervalMs = 1000;

    // 先只启动定时器，网络放到下一事件循环，隔离 NAM 崩溃
    m_timer->start(m_intervalMs);
    m_watchdog->start();
    m_chartSeedTimer->start();
    Logger::info(QStringLiteral("PriceService::start timers running, schedule net"));

    QTimer::singleShot(300, this, [this]() {
        Logger::info(QStringLiteral("PriceService: delayed net begin"));
        ensureNetwork();
        Logger::info(QStringLiteral("PriceService: delayed net after NAM"));
        ExtremeDatabase::instance().purgeIntradayOlderThan(14);
        Logger::info(QStringLiteral("PriceService: after purge"));
        requestHistorySeed();
        Logger::info(QStringLiteral("PriceService: after history seed req"));
        requestChartSeed();
        Logger::info(QStringLiteral("PriceService: after chart seed req"));
        requestPrice();
        Logger::info(QStringLiteral("PriceService: after first price req"));
    });
}

void PriceService::stop() {
    if (m_timer)
        m_timer->stop();
    if (m_watchdog)
        m_watchdog->stop();
    if (m_chartSeedTimer)
        m_chartSeedTimer->stop();
    // 仅断开并清空指针；不在此 deleteLater reply（与 NAM 生命周期绑定）
    abortPending();
    if (m_pendingChart) {
        QNetworkReply *r = m_pendingChart.data();
        m_pendingChart.clear();
        if (r) {
            QObject::disconnect(r, nullptr, this, nullptr);
            r->abort();
            r->deleteLater();
        }
    }
}

void PriceService::setInterval(int intervalMs) {
    if (intervalMs < 1000)
        intervalMs = 1000;
    m_intervalMs = intervalMs;
    if (m_timer && m_timer->isActive()) {
        m_timer->stop();
        m_timer->start(m_intervalMs);
    }
}

void PriceService::forceRefresh() {
    abortPending();
    m_sourceCooldown.reset();
    requestChartSeed();
    requestPrice();
}

void PriceService::onTimeout() {
    requestPrice();
}

void PriceService::onChartSeedTimer() {
    requestChartSeed();
}

void PriceService::onWatchdog() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();

    const qint64 stallLimitMs = qMax(5000LL, static_cast<qint64>(m_activeRequestTimeoutMs) + 1500LL);
    if (m_pendingReply && m_requestStartMs > 0 && (now - m_requestStartMs) > stallLimitMs) {
        qWarning() << "PriceService: request hung >" << stallLimitMs << "ms, abort";
        m_sourceCooldown.markFailed(m_backupIndex, now, 30000);
        abortPending();
        requestPrice();
        return;
    }

    const qint64 staleMs = qMax(static_cast<qint64>(m_intervalMs) * 5, 30000LL);
    if (m_lastSuccessMs > 0 && (now - m_lastSuccessMs) > staleMs) {
        const qint64 elapsed = now - m_lastSuccessMs;
        Logger::warn(QStringLiteral("PriceService watchdog: no success for %1 ms").arg(elapsed));
        abortPending();
        if (elapsed > 60000LL && !m_pendingReply) {
            Logger::warn(QStringLiteral("PriceService watchdog: recreating network manager after 60s failure"));
            recreateNetworkManager();
            m_sourceCooldown.reset();
        }
        requestPrice();
    }
}

void PriceService::recreateNetworkManager() {
    Logger::info(QStringLiteral("PriceService: recreateNetworkManager"));
    // 崩溃根因：reply 是 NAM 的子对象。对 reply abort/deleteLater 后再
    // deleteLater NAM，会二次销毁，QPointer::clear 前后都可能踩内存。
    // 正确做法：先断开信号并清空 QPointer，再只销毁 NAM（子 reply 随父销毁）。

    Logger::warn(QStringLiteral("PriceService: recreating QNetworkAccessManager"));

    if (m_pendingReply) {
        QNetworkReply *r = m_pendingReply.data();
        m_pendingReply.clear();
        m_requestStartMs = 0;
        if (r)
            QObject::disconnect(r, nullptr, this, nullptr);
    }
    if (m_pendingChart) {
        QNetworkReply *r = m_pendingChart.data();
        m_pendingChart.clear();
        if (r)
            QObject::disconnect(r, nullptr, this, nullptr);
    }

    if (m_network) {
        QNetworkAccessManager *old = m_network;
        m_network = nullptr;
        // 不再对旧 reply 调用 deleteLater
        old->deleteLater();
    }
    m_network = new QNetworkAccessManager(this);
    m_network->setProxy(QNetworkProxy(QNetworkProxy::NoProxy));
}

void PriceService::abortPending() {
    if (!m_pendingReply)
        return;
    QNetworkReply *r = m_pendingReply.data();
    m_pendingReply.clear();
    m_requestStartMs = 0;
    if (!r)
        return;
    // 先断开，避免 abort 同步触发 finished 时重入
    QObject::disconnect(r, nullptr, this, nullptr);
    r->abort();
    r->deleteLater();
}

void PriceService::requestChartSeed() {
    ensureNetwork();
    if (!m_network)
        return;
    if (m_pendingChart)
        return;

    const QString tpl = AppSettings::instance().chartUrl();
    PriceFetchCandidate chartCand;
    chartCand.url = QUrl(tpl.arg(currentTypeCode()));
    chartCand.allowProxy = !tpl.contains(QStringLiteral("jin.20021002.xyz"), Qt::CaseInsensitive);
    configureProxyForCandidate(m_network, chartCand, false);

    // 全日分时：https://jin.20021002.xyz/api.php?action=chart&type=zs
    QNetworkRequest request(chartCand.url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GoldPriceBarLite/0.1.5"));
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    request.setTransferTimeout(15000);

    QNetworkReply *reply = m_network->get(request);
    m_pendingChart = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onChartSeedFinished(reply); });
}

void PriceService::onChartSeedFinished(QNetworkReply *reply) {
    if (m_pendingChart.data() == reply)
        m_pendingChart.clear();

    if (reply->error() != QNetworkReply::NoError) {
        if (reply->error() != QNetworkReply::OperationCanceledError)
            qWarning() << "Chart seed failed:" << reply->errorString();
        reply->deleteLater();
        return;
    }

    const QByteArray raw = reply->readAll();
    reply->deleteLater();

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isObject())
        return;

    const QJsonObject root = doc.object();
    if (root.value(QStringLiteral("code")).toInt() != 200)
        return;

    const QJsonArray arr = root.value(QStringLiteral("data")).toArray();
    QVector<QPair<qint64, double>> chartPoints;
    chartPoints.reserve(arr.size());

    const QDate today = QDate::currentDate();
    const QDateTime nowDt = QDateTime::currentDateTime().addSecs(60);
    QDate apiLatestDate;
    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const QJsonObject o = v.toObject();
        const qint64 t = static_cast<qint64>(o.value(QStringLiteral("t")).toDouble());
        const double p = o.value(QStringLiteral("p")).toDouble();
        if (t <= 0 || p <= 0.0)
            continue;
        const QDateTime rawDt = QDateTime::fromSecsSinceEpoch(t);
        if (rawDt.isValid() && (!apiLatestDate.isValid() || rawDt.date() > apiLatestDate))
            apiLatestDate = rawDt.date();
    }

    // 严格校验接口返回的分时日期是否为今日，避免周末/节假日/盘前把上一交易日走势强行写入今日日线与分时库
    if (!apiLatestDate.isValid() || apiLatestDate != today) {
        Logger::info(QStringLiteral("PriceService: chart seed date (%1) != today (%2), skipping today's bar/extreme overwrite")
                         .arg(apiLatestDate.isValid() ? apiLatestDate.toString(Qt::ISODate) : QStringLiteral("invalid"),
                              today.toString(Qt::ISODate)));
        return;
    }

    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const QJsonObject o = v.toObject();
        const qint64 t = static_cast<qint64>(o.value(QStringLiteral("t")).toDouble());
        const double p = o.value(QStringLiteral("p")).toDouble();
        if (t <= 0 || p <= 0.0)
            continue;
        const QDateTime rawDt = QDateTime::fromSecsSinceEpoch(t);
        if (!rawDt.isValid() || rawDt.date() != today)
            continue;
        // 只统计截至当前时刻的真实当日点（防止异常未来时间戳）
        if (rawDt <= nowDt)
            chartPoints.append({rawDt.toSecsSinceEpoch(), p});
    }

    if (chartPoints.isEmpty())
        return;

    HistoryCache::instance().replaceFromChart(chartPoints);
    ExtremeDatabase::instance().refreshDailyBarFromPoints(QDate::currentDate(), currentTypeCode(), chartPoints);
    ExtremeDatabase::instance().backfillIntradaySamplesFromChart(QDate::currentDate(), currentTypeCode(), chartPoints);
    HistoryCache::instance().persistExtremesToDb(currentTypeCode());

    // 若已有实时价，合并进缓存，保证最高不低于现价
    if (m_hasValidPrice && m_lastPrice > 0.0) {
        HistoryCache::instance().append(QDateTime::currentDateTime(), m_lastPrice);
        ExtremeDatabase::instance().upsertDailyBar(QDate::currentDate(), currentTypeCode(), m_lastPrice);
    }

    emit extremesUpdated();

    // 有实时价时顺便刷新词条上的「高」
    if (m_hasValidPrice)
        emit priceUpdated(m_lastPrice, m_lastChange, m_lastSourceName);
}

void PriceService::requestPrice() {
    const qint64 now = QDateTime::currentMSecsSinceEpoch();
    // 卡住的请求超过超时上限则放弃，避免永不更新
    if (m_pendingReply) {
        const qint64 stallMs = qMax(4500LL, static_cast<qint64>(m_activeRequestTimeoutMs) + 1000LL);
        if (m_requestStartMs > 0 && (now - m_requestStartMs) > stallMs) {
            m_sourceCooldown.markFailed(m_backupIndex, now, 30000);
            abortPending();
        } else {
            return;
        }
    }

    const QString type = currentTypeCode();
    if (m_lastTargetType != type) {
        m_lastTargetType = type;
        m_sourceCooldown.reset();
    }
    m_activeCandidates = buildCandidates(type);
    const int firstIdx = m_sourceCooldown.selectFirstAvailable(m_activeCandidates.size(), now);
    requestPriceFromBackup(firstIdx, false);
}

void PriceService::requestPriceFromBackup(int candidateIndex, bool forceDirectFallback) {
    ensureNetwork();
    if (!m_network) {
        emit fetchFailed(tr("网络组件未初始化"));
        return;
    }
    if (m_pendingReply)
        return;

    const QString type = currentTypeCode();
    if (m_activeCandidates.isEmpty()) {
        m_activeCandidates = buildCandidates(type);
    }

    if (candidateIndex < 0 || candidateIndex >= m_activeCandidates.size()) {
        ++m_consecutiveFail;
        emit fetchFailed(tr("刷新中..."));
        if (m_timer && m_consecutiveFail >= 3) {
            const int backoff = qMin(m_intervalMs * 2, 15000);
            m_timer->setInterval(qMax(m_intervalMs, backoff));
        }
        return;
    }

    m_backupIndex = candidateIndex;
    m_retriedDirectForCandidate = forceDirectFallback;
    const PriceFetchCandidate &cand = m_activeCandidates.at(candidateIndex);
    configureProxyForCandidate(m_network, cand, forceDirectFallback);

    QNetworkRequest request(cand.url);
    request.setHeader(QNetworkRequest::UserAgentHeader,
        QStringLiteral("Mozilla/5.0 (Windows NT 10.0; Win64; x64) AppleWebKit/537.36"));
    if (!cand.referer.isEmpty()) {
        request.setRawHeader("Referer", cand.referer.toUtf8());
    }
    request.setAttribute(QNetworkRequest::RedirectPolicyAttribute, QNetworkRequest::NoLessSafeRedirectPolicy);
    request.setAttribute(QNetworkRequest::CacheLoadControlAttribute, QNetworkRequest::AlwaysNetwork);
    m_activeRequestTimeoutMs = qMax(1500, cand.timeoutMs);
    request.setTransferTimeout(m_activeRequestTimeoutMs);
    request.setRawHeader("Accept", "*/*");

    QNetworkReply *reply = m_network->get(request);
    m_pendingReply = reply;
    m_requestStartMs = QDateTime::currentMSecsSinceEpoch();

    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onNetworkFinished(reply); });
}

bool PriceService::applyPrice(double price, double change, const QString &name, const QString &currency) {
    if (price <= 0.0)
        return false;

    // 与上次有效价相比跳变过大（>25%）则拒绝，防止异常脏数据
    if (m_hasValidPrice && m_lastPrice > 0.0) {
        const double ratio = price / m_lastPrice;
        if (ratio > 1.25 || ratio < 0.75) {
            Logger::warn(QStringLiteral("Reject price jump %1 -> %2").arg(m_lastPrice).arg(price));
            return false;
        }
    }

    const QString type = currentTypeCode();
    m_lastPrice = price;
    m_lastChange = change;
    // 关键：严格使用当前设置品种的标准中文名，绝不随返回数据中的不同字段产生变动或滚动
    m_lastSourceName = canonicalSourceName(type);
    if (!currency.isEmpty() && currency != QStringLiteral("¥") && currency != QStringLiteral("￥") &&
        (type == QStringLiteral("gj") || type == QStringLiteral("xau"))) {
        if (!m_lastSourceName.contains(currency))
            m_lastSourceName += QStringLiteral("(%1)").arg(currency);
    }
    m_hasValidPrice = true;
    m_consecutiveFail = 0;
    m_lastSuccessMs = QDateTime::currentMSecsSinceEpoch();
    m_sourceCooldown.markSucceeded(m_backupIndex);
    // 恢复用户设定刷新周期
    if (m_timer && m_intervalMs > 0 && m_timer->interval() != m_intervalMs)
        m_timer->setInterval(m_intervalMs);

    // Logger::info(QStringLiteral("PriceService: applyPrice %1 (change %2) [%3]")
    //                  .arg(price, 0, 'f', 2).arg(change, 0, 'f', 2).arg(m_lastSourceName));

    HistoryCache::instance().append(QDateTime::currentDateTime(), m_lastPrice);
    ExtremeDatabase::instance().upsertDailyBar(QDate::currentDate(), currentTypeCode(), m_lastPrice);
    ExtremeDatabase::instance().insertIntradaySample(QDateTime::currentDateTime(), currentTypeCode(), m_lastPrice);
    if ((++m_persistCounter % 12) == 0)
        HistoryCache::instance().persistExtremesToDb(currentTypeCode());
    emit priceUpdated(m_lastPrice, m_lastChange, m_lastSourceName);
    return true;
}

void PriceService::onNetworkFinished(QNetworkReply *reply) {
    if (m_pendingReply.data() != reply) {
        reply->deleteLater();
        return;
    }
    m_pendingReply.clear();
    m_requestStartMs = 0;

    const int tried = m_backupIndex;
    const QString type = currentTypeCode();
    const qint64 nowMs = QDateTime::currentMSecsSinceEpoch();

    auto tryNext = [this, tried, nowMs]() {
        m_sourceCooldown.markFailed(tried, nowMs, 30000);
        const int nextIdx = m_sourceCooldown.nextAvailableAfter(tried, m_activeCandidates.size(), nowMs);
        if (nextIdx >= 0) {
            QTimer::singleShot(100, this, [this, nextIdx]() { requestPriceFromBackup(nextIdx, false); });
            return;
        }
        ++m_consecutiveFail;
        emit fetchFailed(tr("刷新中..."));
        if (m_timer && m_consecutiveFail >= 3) {
            const int backoff = qMin(m_intervalMs * 2, 15000);
            m_timer->setInterval(qMax(m_intervalMs, backoff));
        }
    };

    if (reply->error() != QNetworkReply::NoError) {
        if (reply->error() != QNetworkReply::OperationCanceledError) {
            Logger::warn(QStringLiteral("Price fetch error (src %1): %2").arg(tried).arg(reply->errorString()));
            // 若当前候选启用了代理且连接代理失败，先直连重试当前候选一次再冷却切源
            if (m_network && m_network->proxy().type() != QNetworkProxy::NoProxy && !m_retriedDirectForCandidate) {
                Logger::warn(
                    QStringLiteral("PriceService: proxy connection failed (%1), retrying candidate %2 direct")
                        .arg(reply->errorString()).arg(tried));
                QTimer::singleShot(100, this, [this, tried]() { requestPriceFromBackup(tried, true); });
                reply->deleteLater();
                return;
            }
            tryNext();
        }
        reply->deleteLater();
        return;
    }

    const QByteArray data = reply->readAll();
    reply->deleteLater();

    double price = 0.0;
    double change = 0.0;
    QString parsedName;
    QString parsedCurrency;
    if (parseQuotePayload(data, type, price, change, parsedName, parsedCurrency)
        && applyPrice(price, change, canonicalSourceName(type), parsedCurrency)) {
        return;
    }

    tryNext();
}

void PriceService::requestHistorySeed() {
    ensureNetwork();
    if (!m_network)
        return;
    if (m_historySeeded || m_pendingHistory)
        return;

    PriceFetchCandidate histCand;
    histCand.url = QUrl(QStringLiteral("https://freegoldapi.com/data/latest.json"));
    histCand.allowProxy = true;
    configureProxyForCandidate(m_network, histCand, false);

    // freegoldapi：长期日线（含近年 Yahoo 日线），用于填充 MA5日/MA20日
    QNetworkRequest request(histCand.url);
    request.setHeader(QNetworkRequest::UserAgentHeader, QStringLiteral("GoldPriceBarLite/1.3.10"));
    request.setTransferTimeout(20000);
    QNetworkReply *reply = m_network->get(request);
    m_pendingHistory = reply;
    connect(reply, &QNetworkReply::finished, this, [this, reply]() { onHistoryFinished(reply); });
    Logger::info(QStringLiteral("History seed request started (freegoldapi)"));
}

void PriceService::onHistoryFinished(QNetworkReply *reply) {
    if (m_pendingHistory.data() == reply)
        m_pendingHistory.clear();
    if (!reply)
        return;

    if (reply->error() != QNetworkReply::NoError) {
        Logger::warn(QStringLiteral("History seed failed: %1").arg(reply->errorString()));
        reply->deleteLater();
        return;
    }

    const QByteArray raw = reply->readAll();
    reply->deleteLater();

    QJsonParseError err;
    const QJsonDocument doc = QJsonDocument::fromJson(raw, &err);
    if (err.error != QJsonParseError::NoError || !doc.isArray()) {
        Logger::warn(QStringLiteral("History seed JSON invalid"));
        return;
    }

    const QJsonArray arr = doc.array();
    const QDate today = QDate::currentDate();
    const QDate from = today.addDays(-40); // 多取一些，过滤后够 20 交易日
    int written = 0;
    // 数组可能从古到今：只取最近区间
    for (const QJsonValue &v : arr) {
        if (!v.isObject())
            continue;
        const QJsonObject o = v.toObject();
        const QDate d = QDate::fromString(o.value(QStringLiteral("date")).toString(), Qt::ISODate);
        const double price = o.value(QStringLiteral("price")).toDouble();
        if (!d.isValid() || price <= 0.0)
            continue;
        if (d < from || d > today)
            continue;
        // 写入国际金日线源，供 MA5日/MA20日；积存金无历史源时也可参考
        if (ExtremeDatabase::instance().upsertHistoricalClose(d, QStringLiteral("gj"), price))
            ++written;
        ExtremeDatabase::instance().upsertHistoricalClose(d, QStringLiteral("xau"), price);
    }

    m_historySeeded = true;
    Logger::info(QStringLiteral("History seed wrote %1 daily bars").arg(written));
    emit extremesUpdated();
}
