#include "AppSettings.h"
#include "PriceService.h"

#include <QApplication>
#include <QDir>
#include <QNetworkAccessManager>
#include <QNetworkProxy>
#include <QQmlApplicationEngine>
#include <QQmlComponent>
#include <QQmlContext>
#include <QQuickStyle>
#include <QVariantMap>
#include <cmath>
#include <iostream>
#include <memory>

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

bool approxEq(double a, double b, double eps = 1e-4) {
    return std::abs(a - b) <= eps;
}

class MockHoverBridge : public QObject {
    Q_OBJECT
    Q_PROPERTY(double price READ price CONSTANT)
    Q_PROPERTY(double priceChange READ priceChange CONSTANT)
    Q_PROPERTY(double changePct READ changePct CONSTANT)
    Q_PROPERTY(double highPrice READ highPrice CONSTANT)
    Q_PROPERTY(double lowPrice READ lowPrice CONSTANT)
    Q_PROPERTY(QString sourceName READ sourceName CONSTANT)
    Q_PROPERTY(QString statusText READ statusText CONSTANT)
    Q_PROPERTY(int statusLevel READ statusLevel CONSTANT)
    Q_PROPERTY(bool hasValidPrice READ hasValidPrice CONSTANT)
    Q_PROPERTY(QString updateTime READ updateTime CONSTANT)
    Q_PROPERTY(double windowOpacity READ windowOpacity CONSTANT)
    Q_PROPERTY(bool showSecondaryPrice READ showSecondaryPrice CONSTANT)
    Q_PROPERTY(QString secondaryPriceText READ secondaryPriceText CONSTANT)
    Q_PROPERTY(double secondaryPrice READ secondaryPrice CONSTANT)
    Q_PROPERTY(int alertKind READ alertKind CONSTANT)
    Q_PROPERTY(bool alertArmed READ alertArmed CONSTANT)
    Q_PROPERTY(QString alertTooltip READ alertTooltip CONSTANT)
    Q_PROPERTY(bool hasPosition READ hasPosition CONSTANT)
    Q_PROPERTY(QString pnlText READ pnlText CONSTANT)
    Q_PROPERTY(QString pnlColor READ pnlColor CONSTANT)
    Q_PROPERTY(QString pnlTooltip READ pnlTooltip CONSTANT)
    Q_PROPERTY(QString decisionText READ decisionText CONSTANT)
    Q_PROPERTY(QString decisionColor READ decisionColor CONSTANT)
    Q_PROPERTY(QString decisionBg READ decisionBg CONSTANT)
    Q_PROPERTY(QString decisionAdvice READ decisionAdvice CONSTANT)
    Q_PROPERTY(QString decisionRangeText READ decisionRangeText CONSTANT)
    Q_PROPERTY(QString decisionMetricsText READ decisionMetricsText CONSTANT)
    Q_PROPERTY(QString decisionSessionText READ decisionSessionText CONSTANT)
    Q_PROPERTY(QString decisionTimeWindowText READ decisionTimeWindowText CONSTANT)
    Q_PROPERTY(QString peakProbText READ peakProbText CONSTANT)
    Q_PROPERTY(QString highInProbText READ highInProbText CONSTANT)
    Q_PROPERTY(QString remainingUpsideText READ remainingUpsideText CONSTANT)
    Q_PROPERTY(QString multiDayBiasText READ multiDayBiasText CONSTANT)
    Q_PROPERTY(QString forecastConfidenceText READ forecastConfidenceText CONSTANT)
    Q_PROPERTY(QString predCatalyst READ predCatalyst CONSTANT)
    Q_PROPERTY(QString predDailyPath READ predDailyPath CONSTANT)
    Q_PROPERTY(double predHigh READ predHigh CONSTANT)
    Q_PROPERTY(double predLow READ predLow CONSTANT)
    Q_PROPERTY(bool autoSimulateTrading READ autoSimulateTrading CONSTANT)

public:
    double price() const { return 790.5; }
    double priceChange() const { return 2.5; }
    double changePct() const { return 0.32; }
    double highPrice() const { return 795.0; }
    double lowPrice() const { return 786.0; }
    QString sourceName() const { return QStringLiteral("浙商银行·积存金"); }
    QString statusText() const { return QStringLiteral("正常"); }
    int statusLevel() const { return 0; }
    bool hasValidPrice() const { return true; }
    QString updateTime() const { return QStringLiteral("11:00:00"); }
    double windowOpacity() const { return 0.95; }
    bool showSecondaryPrice() const { return true; }
    QString secondaryPriceText() const { return QStringLiteral("伦 3674.22"); }
    double secondaryPrice() const { return 3674.22; }
    int alertKind() const { return 0; }
    bool alertArmed() const { return false; }
    QString alertTooltip() const { return QString(); }
    bool hasPosition() const { return false; }
    QString pnlText() const { return QString(); }
    QString pnlColor() const { return QStringLiteral("#2ecc71"); }
    QString pnlTooltip() const { return QString(); }
    QString decisionText() const { return QStringLiteral("震荡观望"); }
    QString decisionColor() const { return QStringLiteral("#B0B0C0"); }
    QString decisionBg() const { return QStringLiteral("#22222E"); }
    QString decisionAdvice() const { return QStringLiteral("持仓观望"); }
    QString decisionRangeText() const { return QStringLiteral("786.00 ~ 796.00"); }
    QString decisionMetricsText() const { return QStringLiteral("ATR 9.2"); }
    QString decisionSessionText() const { return QStringLiteral("盘中交易"); }
    QString decisionTimeWindowText() const { return QStringLiteral("高点: 15:00 | 低点: 10:00"); }
    QString peakProbText() const { return QStringLiteral("45%"); }
    QString highInProbText() const { return QStringLiteral("20%"); }
    QString remainingUpsideText() const { return QStringLiteral("5.50"); }
    QString multiDayBiasText() const { return QStringLiteral("偏多"); }
    QString forecastConfidenceText() const { return QStringLiteral("78%"); }
    QString predCatalyst() const { return QStringLiteral("测试催化"); }
    QString predDailyPath() const { return QStringLiteral("测试路径"); }
    double predHigh() const { return 796.0; }
    double predLow() const { return 786.0; }
    bool autoSimulateTrading() const { return false; }

    void setPendingNotification(const QVariantMap &n) { m_pending = n; }

    Q_INVOKABLE QVariantMap takePendingAgentNotification() {
        QVariantMap out = m_pending;
        m_pending.clear();
        return out;
    }
    Q_INVOKABLE void refreshPrice() {}
    Q_INVOKABLE void openChartWindow() {}
    Q_INVOKABLE void openSettingsWindow() {}
    Q_INVOKABLE void openSentimentWindow() {}
    Q_INVOKABLE void toggleSentimentWindow() {}
    Q_INVOKABLE void toggleChartWindow() {}
    Q_INVOKABLE void toggleSimulatedTradesWindow() {}
    Q_INVOKABLE void toggleAgentWindow() {}
    Q_INVOKABLE void toggleSettingsWindow() {}
    Q_INVOKABLE void quitApp() {}

signals:
    void requestShowPriceBar();
    void requestTogglePriceBar();
    void agentNotificationTriggered(const QVariantMap &notificationData);

private:
    QVariantMap m_pending;
};

} // namespace

int main(int argc, char *argv[]) {
    QQuickStyle::setStyle(QStringLiteral("Basic"));
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("GoldPriceBarLiteTest"));
    QApplication::setApplicationName(QStringLiteral("GoldPriceBarPriceServiceTest"));

    auto &settings = AppSettings::instance();
    settings.setPrimaryPriceUrl(QStringLiteral("https://jin.20021002.xyz/api.php?type=%1"));
    settings.setBackupPriceUrl1(QStringLiteral("https://api.gold-api.com/price/XAU"));
    settings.setBackupPriceUrl2(QStringLiteral("https://api.goldprice.dev/v1/prices?symbol=XAU-USD-SPOT"));
    settings.setProxyEnabled(true);
    settings.setProxyHost(QStringLiteral("127.0.0.1"));
    settings.setProxyPort(7897);

    // 1. 国际金 (gj/xau) 默认源优先走直连新浪 hf_XAU 与 live gold-api，延后缓存源 jin 与延迟源 goldprice.dev
    {
        const auto cands = PriceService::buildCandidates(QStringLiteral("gj"));
        CHECK(cands.size() == 4);
        CHECK(cands.at(0).url.host() == QStringLiteral("hq.sinajs.cn"));
        CHECK(cands.at(0).allowProxy == false);
        CHECK(cands.at(0).timeoutMs <= 3000);
        CHECK(cands.at(1).url.host() == QStringLiteral("api.gold-api.com"));
        CHECK(cands.at(1).allowProxy == true);
        CHECK(cands.at(2).url.host() == QStringLiteral("jin.20021002.xyz"));
        CHECK(cands.at(2).allowProxy == false);
        CHECK(cands.at(3).url.host() == QStringLiteral("api.goldprice.dev"));
        CHECK(cands.at(3).allowProxy == true);

        const auto xauCands = PriceService::buildCandidates(QStringLiteral("xau"));
        CHECK(xauCands.size() == 4);
        CHECK(xauCands.at(0).url.host() == QStringLiteral("hq.sinajs.cn"));

        // 国内积存金保持单品种锁定
        const auto zsCands = PriceService::buildCandidates(QStringLiteral("zs"));
        CHECK(zsCands.size() == 1);
        CHECK(zsCands.at(0).url.toString().contains(QStringLiteral("type=zs")));
        CHECK(zsCands.at(0).allowProxy == false);
    }

    // 2. 自定义主源非 jin 时优先保留用户自定义 URL
    {
        settings.setPrimaryPriceUrl(QStringLiteral("https://custom.gold.example/api?type=%1"));
        const auto cands = PriceService::buildCandidates(QStringLiteral("gj"));
        CHECK(cands.size() == 4);
        CHECK(cands.at(0).url.host() == QStringLiteral("custom.gold.example"));
        CHECK(cands.at(0).allowProxy == true);
        CHECK(cands.at(1).url.host() == QStringLiteral("hq.sinajs.cn"));
        settings.setPrimaryPriceUrl(QStringLiteral("https://jin.20021002.xyz/api.php?type=%1"));
    }

    // 3. 源冷却器：失败源 30s 内直接跳过，避免每次 2s 轮询卡在失效节点
    {
        PriceSourceCooldown cd;
        const qint64 t0 = 1000000;
        CHECK(cd.selectFirstAvailable(4, t0) == 0);
        cd.markFailed(0, t0, 30000);
        CHECK(cd.isCoolingDown(0, t0 + 5000));
        CHECK(cd.selectFirstAvailable(4, t0 + 5000) == 1);
        CHECK(cd.nextAvailableAfter(1, 4, t0 + 5000) == 2);
        cd.markFailed(1, t0 + 5000, 30000);
        CHECK(cd.selectFirstAvailable(4, t0 + 6000) == 2);
        // 30s 后自动恢复探测
        CHECK(!cd.isCoolingDown(0, t0 + 30001));
        CHECK(cd.selectFirstAvailable(4, t0 + 30001) == 0);
    }

    // 4. 代理按候选源特性自动切换：国内直连、海外走配置代理且支持直连降级
    {
        QNetworkAccessManager nam;
        const auto cands = PriceService::buildCandidates(QStringLiteral("gj"));
        PriceService::configureProxyForCandidate(&nam, cands.at(0), false);
        CHECK(nam.proxy().type() == QNetworkProxy::NoProxy);
        PriceService::configureProxyForCandidate(&nam, cands.at(1), false);
        CHECK(nam.proxy().type() == QNetworkProxy::HttpProxy);
        CHECK(nam.proxy().port() == 7897);
        PriceService::configureProxyForCandidate(&nam, cands.at(1), true);
        CHECK(nam.proxy().type() == QNetworkProxy::NoProxy);
    }

    // 5. 行情载荷统一解析（Sina hf_XAU / jin JSON / gold-api / goldprice.dev / 招行 / 非法输入）
    {
        double price = 0.0, change = 0.0;
        QString name, currency;

        const QByteArray sinaRaw =
            "var hq_str_hf_XAU=\"3674.75,3658.000,3674.75,3675.10,3684.64,3652.91,11:07:00,3658.00,3659.00,0,0,0,2026-12-17,XAU\";";
        CHECK(PriceService::parseQuotePayload(sinaRaw, QStringLiteral("gj"), price, change, name, currency));
        CHECK(approxEq(price, 3674.75));
        CHECK(approxEq(change, 16.75));
        CHECK(currency == QStringLiteral("USD"));

        const QByteArray jinRaw =
            "{\"code\":200,\"data\":{\"name\":\"国际伦敦金\",\"price\":3674.22,\"change\":16.22,\"currency\":\"$\"}}";
        CHECK(PriceService::parseQuotePayload(jinRaw, QStringLiteral("gj"), price, change, name, currency));
        CHECK(approxEq(price, 3674.22));
        CHECK(approxEq(change, 16.22));
        CHECK(name == QStringLiteral("国际伦敦金"));

        const QByteArray goldApiRaw =
            "{\"currency\":\"USD\",\"name\":\"Gold\",\"price\":3673.37,\"symbol\":\"XAU\"}";
        CHECK(PriceService::parseQuotePayload(goldApiRaw, QStringLiteral("gj"), price, change, name, currency));
        CHECK(approxEq(price, 3673.37));
        CHECK(currency == QStringLiteral("USD"));

        const QByteArray goldDevRaw =
            "{\"symbols\":[{\"symbol\":\"XAU\",\"price\":\"3673.95\"}],\"delayed_minutes\":15}";
        CHECK(PriceService::parseQuotePayload(goldDevRaw, QStringLiteral("gj"), price, change, name, currency));
        CHECK(approxEq(price, 3673.95));

        const QByteArray cmbRaw =
            "{\"body\":{\"data\":[{\"variety\":\"Au99.99\",\"curPrice\":\"791.20\",\"upDown\":\"3.10\"}]}}";
        CHECK(PriceService::parseQuotePayload(cmbRaw, QStringLiteral("cmb"), price, change, name, currency));
        CHECK(approxEq(price, 791.20));
        CHECK(approxEq(change, 3.10));

        CHECK(!PriceService::parseQuotePayload("not-json", QStringLiteral("gj"), price, change, name, currency));
        CHECK(!PriceService::parseQuotePayload("{\"code\":500}", QStringLiteral("gj"), price, change, name, currency));
    }

    // 6. QML 懒加载验证：PriceBar 默认仅存在主窗（4 个悬停卡片 Loader active==false）与 AgentNotificationCard 首帧待推送消费
    {
        QQmlApplicationEngine engine;
        MockHoverBridge bridge;
        QVariantMap pending;
        pending[QStringLiteral("agentId")] = QStringLiteral("cpp_beginner");
        pending[QStringLiteral("title")] = QStringLiteral("LazyCard_Day1");
        pending[QStringLiteral("day")] = 1;
        pending[QStringLiteral("totalDays")] = 30;
        bridge.setPendingNotification(pending);
        engine.rootContext()->setContextProperty(QStringLiteral("bridge"), &bridge);

        const QString qmlDir = QDir(QStringLiteral(GOLDBAR_SOURCE_DIR)).filePath(QStringLiteral("qml"));
        QQmlComponent barComp(&engine, QUrl::fromLocalFile(QDir(qmlDir).filePath(QStringLiteral("PriceBar.qml"))));
        CHECK(barComp.status() == QQmlComponent::Ready);
        std::unique_ptr<QObject> barObj(barComp.create());
        CHECK(barObj != nullptr);
        QObject *decLoader = barObj->findChild<QObject *>(QStringLiteral("decisionCardLoader"));
        QObject *alertLoader = barObj->findChild<QObject *>(QStringLiteral("alertCardLoader"));
        QObject *statusLoader = barObj->findChild<QObject *>(QStringLiteral("statusCardLoader"));
        QObject *secLoader = barObj->findChild<QObject *>(QStringLiteral("secCardLoader"));
        CHECK(decLoader && !decLoader->property("active").toBool());
        CHECK(alertLoader && !alertLoader->property("active").toBool());
        CHECK(statusLoader && !statusLoader->property("active").toBool());
        CHECK(secLoader && !secLoader->property("active").toBool());
        decLoader->setProperty("active", true);
        CHECK(decLoader->property("item").value<QObject *>() != nullptr);

        QQmlComponent cardComp(&engine, QUrl::fromLocalFile(QDir(qmlDir).filePath(QStringLiteral("AgentNotificationCard.qml"))));
        CHECK(cardComp.status() == QQmlComponent::Ready);
        std::unique_ptr<QObject> cardObj(cardComp.create());
        CHECK(cardObj != nullptr);
        CHECK(cardObj->property("cardTitle").toString() == QStringLiteral("LazyCard_Day1"));
        cardObj->setProperty("visible", false);
        barObj->setProperty("visible", false);
    }

    std::cout << "ALL PRICE SERVICE & LAZY QML TESTS PASSED (" << g_passed << " assertions)" << std::endl;
    return 0;
}

#include "test_price_service.moc"
