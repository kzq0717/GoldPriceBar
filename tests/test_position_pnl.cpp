#include "AppSettings.h"

#include <QApplication>
#include <cmath>
#include <iostream>
#include <limits>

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

bool approxEq(double a, double b, double eps = 1e-6) {
    return std::abs(a - b) <= eps;
}

} // namespace

int main(int argc, char *argv[]) {
    QApplication app(argc, argv);
    QApplication::setOrganizationName(QStringLiteral("GoldPriceBarLiteTest"));
    QApplication::setApplicationName(QStringLiteral("GoldPriceBarLitePnlTest"));

    auto &settings = AppSettings::instance();
    settings.setFeeRate(0.004);

    // 1. 品种费率判断：国内银行品种生效费率，伦敦金 (gj/xau/london) 免手续费
    {
        settings.setDataSource(QStringLiteral("zs"));
        CHECK(approxEq(settings.effectiveSellFeeRate(), 0.004));
        CHECK(approxEq(settings.effectiveSellFeeRate(QStringLiteral("ms")), 0.004));
        CHECK(approxEq(settings.effectiveSellFeeRate(QStringLiteral("icbc")), 0.004));
        CHECK(approxEq(settings.effectiveSellFeeRate(QStringLiteral("gj")), 0.0));
        CHECK(approxEq(settings.effectiveSellFeeRate(QStringLiteral(" XAU ")), 0.0));
        CHECK(approxEq(settings.effectiveSellFeeRate(QStringLiteral("London")), 0.0));
    }

    // 2. 毛盈但扣费后净亏场景（现价高于成本，但未覆盖 0.4% 卖出手续费）
    {
        settings.setDataSource(QStringLiteral("zs"));
        settings.setPositionGrams(10.0);
        settings.setPositionCost(700.0);
        const PositionPnL pnl = settings.calculateCurrentPositionPnL(701.0);
        CHECK(pnl.valid);
        CHECK(approxEq(pnl.totalCost, 7000.0));
        CHECK(approxEq(pnl.grossValue, 7010.0));
        CHECK(approxEq(pnl.grossPnl, 10.0));
        CHECK(approxEq(pnl.sellFee, 28.04));
        CHECK(approxEq(pnl.netValue, 6981.96));
        CHECK(approxEq(pnl.netPnl, -18.04));
        CHECK(pnl.netPnl < 0.0);
        CHECK(approxEq(pnl.netPct, -18.04 / 7000.0 * 100.0));
        CHECK(pnl.netPct < 0.0);
    }

    // 3. 恰好达到保本线：cost / (1 - feeRate) 时净盈亏应归零（不出现 -0.0 漂移）
    {
        const double breakEvenPrice = 700.0 / (1.0 - 0.004);
        const PositionPnL pnl = AppSettings::calculatePositionPnL(breakEvenPrice, 10.0, 700.0, 0.004);
        CHECK(pnl.valid);
        CHECK(pnl.netPnl == 0.0);
        CHECK(pnl.netPct == 0.0);
    }

    // 4. 覆盖手续费后的真实净盈利场景
    {
        settings.setDataSource(QStringLiteral("zs"));
        settings.setPositionGrams(10.0);
        settings.setPositionCost(700.0);
        const PositionPnL pnl = settings.calculateCurrentPositionPnL(710.0);
        CHECK(pnl.valid);
        CHECK(approxEq(pnl.sellFee, 28.40));
        CHECK(approxEq(pnl.grossPnl, 100.0));
        CHECK(approxEq(pnl.netPnl, 71.60));
        CHECK(approxEq(pnl.netPct, 71.60 / 7000.0 * 100.0));
    }

    // 5. 亏损场景叠加卖出手续费
    {
        const PositionPnL pnl = AppSettings::calculatePositionPnL(690.0, 10.0, 700.0, 0.004);
        CHECK(pnl.valid);
        CHECK(approxEq(pnl.sellFee, 27.60));
        CHECK(approxEq(pnl.grossPnl, -100.0));
        CHECK(approxEq(pnl.netPnl, -127.60));
        CHECK(approxEq(pnl.netPct, -127.60 / 7000.0 * 100.0));
    }

    // 6. 伦敦金免手续费：净盈亏等于毛盈亏
    {
        settings.setDataSource(QStringLiteral("gj"));
        settings.setPositionGrams(10.0);
        settings.setPositionCost(700.0);
        const PositionPnL pnl = settings.calculateCurrentPositionPnL(701.0);
        CHECK(pnl.valid);
        CHECK(approxEq(pnl.sellFee, 0.0));
        CHECK(approxEq(pnl.netPnl, 10.0));
        CHECK(approxEq(pnl.grossPnl, 10.0));
        CHECK(approxEq(pnl.netPct, 10.0 / 7000.0 * 100.0));
    }

    // 7. 自定义手续费率生效与非法参数保护
    {
        settings.setDataSource(QStringLiteral("zs"));
        settings.setFeeRate(0.005);
        const PositionPnL pnl = settings.calculateCurrentPositionPnL(800.0);
        CHECK(pnl.valid);
        CHECK(approxEq(pnl.feeRate, 0.005));
        CHECK(approxEq(pnl.sellFee, 40.0));
        CHECK(approxEq(pnl.netPnl, (800.0 - 700.0) * 10.0 - 40.0));

        CHECK(!AppSettings::calculatePositionPnL(0.0, 10.0, 700.0, 0.004).valid);
        CHECK(!AppSettings::calculatePositionPnL(700.0, 0.0, 700.0, 0.004).valid);
        CHECK(!AppSettings::calculatePositionPnL(700.0, 10.0, 0.0, 0.004).valid);
        CHECK(!AppSettings::calculatePositionPnL(std::numeric_limits<double>::quiet_NaN(), 10.0, 700.0, 0.004).valid);
    }

    std::cout << "test_position_pnl passed (" << g_passed << " checks)" << std::endl;
    return 0;
}
