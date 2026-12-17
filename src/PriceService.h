#ifndef PRICESERVICE_H
#define PRICESERVICE_H

#include <QObject>
#include <QTimer>
#include <QNetworkAccessManager>
#include <QNetworkReply>
#include <QPointer>
#include <QStringList>
#include <QUrl>
#include <QVector>
#include <array>

struct PriceFetchCandidate {
    QUrl url;
    QString referer;
    bool allowProxy = false;
    int timeoutMs = 3500;
    int slot = 0;
};

class PriceSourceCooldown {
public:
    static constexpr int kMaxSlots = 8;

    void reset() { m_cooldownUntilMs.fill(0); }

    void markFailed(int slot, qint64 nowMs, qint64 cooldownMs = 30000) {
        if (slot >= 0 && slot < kMaxSlots) {
            m_cooldownUntilMs[static_cast<size_t>(slot)] = nowMs + qMax<qint64>(1000, cooldownMs);
        }
    }

    void markSucceeded(int slot) {
        if (slot >= 0 && slot < kMaxSlots) {
            m_cooldownUntilMs[static_cast<size_t>(slot)] = 0;
        }
    }

    bool isCoolingDown(int slot, qint64 nowMs) const {
        if (slot < 0 || slot >= kMaxSlots)
            return false;
        return m_cooldownUntilMs[static_cast<size_t>(slot)] > nowMs;
    }

    int selectFirstAvailable(int count, qint64 nowMs) const {
        const int n = qMin(count, kMaxSlots);
        if (n <= 0)
            return 0;
        int earliestSlot = 0;
        qint64 earliestUntil = m_cooldownUntilMs[0];
        for (int i = 0; i < n; ++i) {
            const qint64 until = m_cooldownUntilMs[static_cast<size_t>(i)];
            if (until <= nowMs)
                return i;
            if (until < earliestUntil) {
                earliestUntil = until;
                earliestSlot = i;
            }
        }
        return earliestSlot;
    }

    int nextAvailableAfter(int currentSlot, int count, qint64 nowMs) const {
        const int n = qMin(count, kMaxSlots);
        for (int i = currentSlot + 1; i < n; ++i) {
            if (!isCoolingDown(i, nowMs))
                return i;
        }
        return -1;
    }

private:
    std::array<qint64, kMaxSlots> m_cooldownUntilMs{};
};

class PriceService : public QObject
{
    Q_OBJECT

public:
    explicit PriceService(QObject* parent = nullptr);
    ~PriceService() override;

    void start();
    void stop();
    void setInterval(int intervalMs);
    void forceRefresh();
    static QString canonicalSourceName(const QString &type);
    static QVector<PriceFetchCandidate> buildCandidates(const QString &type);
    static bool parseQuotePayload(const QByteArray &data,
                                  const QString &type,
                                  double &outPrice,
                                  double &outChange,
                                  QString &outName,
                                  QString &outCurrency);
    static void configureProxyForCandidate(QNetworkAccessManager *nam,
                                           const PriceFetchCandidate &cand,
                                           bool forceDirectFallback = false);

    double lastPrice() const { return m_lastPrice; }
    double lastChange() const { return m_lastChange; }
    QString lastSourceName() const { return m_lastSourceName; }
    bool hasValidPrice() const { return m_hasValidPrice; }
    int consecutiveFail() const { return m_consecutiveFail; }
    qint64 lastSuccessMs() const { return m_lastSuccessMs; }
    int configuredIntervalMs() const { return m_intervalMs; }
    int currentIntervalMs() const { return m_timer ? m_timer->interval() : m_intervalMs; }

signals:
    void priceUpdated(double price, double change, const QString& sourceName);
    void fetchFailed(const QString& error);
    void extremesUpdated();

private slots:
    void onTimeout();
    void onNetworkFinished(QNetworkReply* reply);
    void onWatchdog();
    void onChartSeedFinished(QNetworkReply* reply);
    void onChartSeedTimer();
    void onHistoryFinished(QNetworkReply* reply);

private:
    void ensureTimers();
    void ensureNetwork();
    void requestPrice();
    void requestPriceFromBackup(int candidateIndex, bool forceDirectFallback = false);
    void abortPending();
    void recreateNetworkManager();
    void requestChartSeed();
    void requestHistorySeed();
    bool applyPrice(double price, double change, const QString& name, const QString& currency);
    QString currentTypeCode() const;

    QTimer* m_timer = nullptr;
    QTimer* m_watchdog = nullptr;
    QTimer* m_chartSeedTimer = nullptr;
    QNetworkAccessManager* m_network = nullptr;
    QPointer<QNetworkReply> m_pendingReply;
    QPointer<QNetworkReply> m_pendingChart;
    QPointer<QNetworkReply> m_pendingHistory;

    double m_lastPrice = 0.0;
    double m_lastChange = 0.0;
    QString m_lastSourceName;
    bool m_hasValidPrice = false;

    int m_intervalMs = 5000;
    int m_consecutiveFail = 0;
    qint64 m_lastSuccessMs = 0;
    qint64 m_requestStartMs = 0;
    int m_persistCounter = 0;
    int m_backupIndex = 0;
    int m_activeRequestTimeoutMs = 3500;
    bool m_retriedDirectForCandidate = false;
    QString m_lastTargetType;
    QVector<PriceFetchCandidate> m_activeCandidates;
    PriceSourceCooldown m_sourceCooldown;
    bool m_historySeeded = false;
};

#endif // PRICESERVICE_H
