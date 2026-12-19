#include <gtest/gtest.h>

#include <cmath>
#include <limits>
#include <stdexcept>
#include <vector>

#include "qbt/metrics.hpp"

namespace {

qbt::EquityPoint make_point(int day, double equity, double comm = 0.0) {
    return qbt::EquityPoint{qbt::make_timestamp(2023, 1, day), equity, 0.0, 0.0, 0.0, comm, equity};
}

TEST(MetricsTest, MatchesHandCalculatedValues) {
    // Equity: 100 -> 110 (+10%) -> 99 (-10%) -> 96.03 (-3%) -> 121 (+26.0022909507%)
    const std::vector<qbt::EquityPoint> curve = {
        make_point(1, 100.0),
        make_point(2, 110.0),
        make_point(3, 99.0),
        make_point(4, 96.03),
        make_point(5, 121.0),
    };
    const std::vector<qbt::ClosedTrade> trades = {
        {"AAA", qbt::Side::Buy, 10, 10.0, 12.0, 20.0, 2.0, 18.0, 20230101000000LL, 20230102000000LL},
        {"AAA", qbt::Side::Buy, 10, 12.0, 11.0, -10.0, 2.0, -12.0, 20230102000000LL, 20230103000000LL},
        {"AAA", qbt::Side::Buy, 10, 11.0, 14.0, 30.0, 2.0, 28.0, 20230103000000LL, 20230104000000LL},
    };

    // Use periods_per_year = 4 so 4 returns span exactly 1.0 year.
    qbt::MetricsOptions opts{4.0, 0.04};
    const qbt::Metrics m = qbt::compute_metrics(curve, trades, 100.0, opts);

    EXPECT_NEAR(m.total_return, 0.21, 1e-12);
    EXPECT_NEAR(m.cagr, 0.21, 1e-12);  // exactly 1 year

    // Peak 110 -> trough 96.03 -> dd = (110 - 96.03)/110 = 13.97/110 = 0.127.
    EXPECT_NEAR(m.max_drawdown, 13.97 / 110.0, 1e-12);
    EXPECT_EQ(m.max_drawdown_duration, 2u);  // days 3 and 4 strictly below peak 110
    EXPECT_NEAR(m.calmar_ratio, 0.21 / (13.97 / 110.0), 1e-12);

    // Manually verify return mean, sample std, Sharpe, and Sortino.
    const std::vector<double> rets = {0.10, -0.10, -0.03, (121.0 / 96.03) - 1.0};
    double mean_r = 0.0;
    for (double r : rets) mean_r += r;
    mean_r /= 4.0;
    double ss = 0.0;
    double down_ss = 0.0;
    const double rf_p = 0.04 / 4.0;
    for (double r : rets) {
        ss += (r - mean_r) * (r - mean_r);
        const double ex = r - rf_p;
        if (ex < 0.0) down_ss += ex * ex;
    }
    const double sd = std::sqrt(ss / 3.0);
    const double dd_dev = std::sqrt(down_ss / 4.0);
    EXPECT_NEAR(m.annualized_volatility, sd * 2.0, 1e-12);
    EXPECT_NEAR(m.sharpe_ratio, ((mean_r - rf_p) / sd) * 2.0, 1e-12);
    EXPECT_NEAR(m.sortino_ratio, ((mean_r - rf_p) / dd_dev) * 2.0, 1e-12);

    // Trade stats: +18, -12, +28 -> 2/3 win rate, PF = 46/12, avg = 34/3.
    EXPECT_EQ(m.trade_count, 3u);
    EXPECT_EQ(m.winning_trades, 2u);
    EXPECT_EQ(m.losing_trades, 1u);
    EXPECT_NEAR(m.win_rate, 2.0 / 3.0, 1e-12);
    EXPECT_NEAR(m.profit_factor, 46.0 / 12.0, 1e-12);
    EXPECT_NEAR(m.average_trade_pnl, 34.0 / 3.0, 1e-12);
}

TEST(MetricsTest, FlatSeriesProducesZeroRatiosWithoutNaN) {
    const std::vector<qbt::EquityPoint> flat = {
        make_point(1, 100000.0),
        make_point(2, 100000.0),
        make_point(3, 100000.0),
        make_point(4, 100000.0),
    };
    const qbt::Metrics m = qbt::compute_metrics(flat, {}, 100000.0);

    EXPECT_DOUBLE_EQ(m.total_return, 0.0);
    EXPECT_DOUBLE_EQ(m.cagr, 0.0);
    EXPECT_DOUBLE_EQ(m.annualized_volatility, 0.0);
    EXPECT_DOUBLE_EQ(m.sharpe_ratio, 0.0);
    EXPECT_DOUBLE_EQ(m.sortino_ratio, 0.0);
    EXPECT_DOUBLE_EQ(m.max_drawdown, 0.0);
    EXPECT_EQ(m.max_drawdown_duration, 0u);
    EXPECT_DOUBLE_EQ(m.calmar_ratio, 0.0);
    EXPECT_EQ(m.trade_count, 0u);
    EXPECT_DOUBLE_EQ(m.win_rate, 0.0);
    EXPECT_DOUBLE_EQ(m.profit_factor, 0.0);
    EXPECT_TRUE(std::isfinite(m.sharpe_ratio));
}

TEST(MetricsTest, HandlesEdgeCasesAndValidatesOptions) {
    const std::vector<qbt::ClosedTrade> wins = {
        {"AAA", qbt::Side::Buy, 1, 10.0, 15.0, 5.0, 0.0, 5.0, 20230101000000LL, 20230102000000LL},
    };
    const qbt::Metrics m_win = qbt::compute_metrics({}, wins, 1000.0);
    EXPECT_TRUE(std::isinf(m_win.profit_factor));
    EXPECT_DOUBLE_EQ(m_win.win_rate, 1.0);

    EXPECT_THROW((void)qbt::compute_metrics({}, {}, 0.0), std::invalid_argument);
    EXPECT_THROW((void)qbt::compute_metrics({}, {}, 1000.0, {0.0, 0.0}), std::invalid_argument);
    EXPECT_THROW((void)qbt::compute_metrics({}, {}, 1000.0, {252.0, std::numeric_limits<double>::quiet_NaN()}),
                 std::invalid_argument);
}

TEST(MetricsTest, CagrUsesCurveStartEquityAndHandlesEmptyCurveCommissionAndBankruptcy) {
    // Curve starts at 110 (already +10% above initial_capital=100) and ends at 121 (+10% over 1 year).
    const std::vector<qbt::EquityPoint> shifted = {
        make_point(1, 110.0),
        make_point(2, 121.0),
    };
    const qbt::Metrics m_shifted = qbt::compute_metrics(shifted, {}, 100.0, {1.0, 0.0});
    EXPECT_NEAR(m_shifted.total_return, 0.21, 1e-12);
    EXPECT_NEAR(m_shifted.cagr, 0.10, 1e-12);

    // Empty equity curve with closed trades should still report total commissions from trades.
    const std::vector<qbt::ClosedTrade> trades = {
        {"AAA", qbt::Side::Buy, 10, 10.0, 12.0, 20.0, 3.5, 16.5, 20230101000000LL, 20230102000000LL},
    };
    const qbt::Metrics m_comm = qbt::compute_metrics({}, trades, 1000.0);
    EXPECT_NEAR(m_comm.total_commission, 3.5, 1e-12);

    // Crossing from positive to negative equity emits -1.0 return on the blow-up bar.
    const std::vector<qbt::EquityPoint> wipeout = {
        make_point(1, 100.0),
        make_point(2, -50.0),
        make_point(3, -50.0),
    };
    const qbt::Metrics m_wipe = qbt::compute_metrics(wipeout, {}, 100.0, {2.0, 0.0});
    EXPECT_DOUBLE_EQ(m_wipe.cagr, -1.0);
    EXPECT_LT(m_wipe.sharpe_ratio, 0.0);
}

}  // namespace
