#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <stdexcept>

#include "qbt/broker.hpp"
#include "qbt/portfolio.hpp"

namespace {

qbt::Bar make_bar(const char* date, const std::string& symbol, double open, double high, double low,
                  double close) {
    return qbt::Bar{qbt::parse_timestamp(date), symbol, open, high, low, close, 10000.0};
}

void expect_accounting_identity(const qbt::Portfolio& p) {
    const double expected =
        p.initial_capital() + p.realised_pnl() + p.unrealised_pnl() - p.total_commission();
    EXPECT_NEAR(p.equity(), expected, 1e-8);
}

TEST(CostModelTest, ValidatesAndComputesCommissionAndSlippage) {
    qbt::CostModel bad;
    bad.slippage_bps = -1.0;
    EXPECT_THROW(bad.validate(), std::invalid_argument);
    bad.slippage_bps = 10000.0;
    EXPECT_THROW(bad.validate(), std::invalid_argument);

    qbt::CostModel cost{0.01, 5.0, 2.0, 10.0};
    cost.validate();
    // 100 shares @ 100 = 10,000 notional -> per_share=1.0, bps=5.0 -> total 6.0 > min 2.0.
    EXPECT_NEAR(cost.compute_commission(100, 100.0), 6.0, 1e-10);
    // 10 shares @ 10 = 100 notional -> per_share=0.10, bps=0.05 -> min 2.0 applies.
    EXPECT_NEAR(cost.compute_commission(10, 10.0), 2.0, 1e-10);

    // Slippage must always hurt the trader.
    EXPECT_NEAR(cost.apply_slippage(100.0, qbt::Side::Buy), 100.10, 1e-10);
    EXPECT_NEAR(cost.apply_slippage(100.0, qbt::Side::Sell), 99.90, 1e-10);
}

TEST(BrokerTest, NeverFillsOnSubmissionBarAndAppliesSlippageDirection) {
    qbt::CostModel cost{0.0, 10.0, 1.0, 20.0};  // 10 bps comm, $1 min, 20 bps slippage
    qbt::SimulatedBroker broker(cost);

    const auto day1 = make_bar("2023-01-02", "AAA", 100.0, 105.0, 99.0, 102.0);
    const auto day2 = make_bar("2023-01-03", "AAA", 104.0, 106.0, 101.0, 105.0);

    broker.submit_order("AAA", qbt::Side::Buy, qbt::OrderType::Market, 100, day1.ts);
    // Same bar / same timestamp must NOT fill.
    EXPECT_TRUE(broker.process_bar(day1).empty());
    EXPECT_EQ(broker.open_orders().size(), 1u);

    // Next bar fills at open * (1 + 0.0020) = 104.208.
    const auto fills = broker.process_bar(day2);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_NEAR(fills[0].price, 104.0 * 1.002, 1e-10);
    EXPECT_NEAR(fills[0].slippage_cost, 104.0 * 0.002 * 100.0, 1e-10);
    EXPECT_NEAR(fills[0].commission, 100.0 * fills[0].price * 0.001, 1e-10);
    EXPECT_TRUE(broker.open_orders().empty());
}

TEST(BrokerTest, HandlesGtcLimitFillRulesAndCancel) {
    qbt::SimulatedBroker broker;
    const auto t0 = qbt::parse_timestamp("2023-01-02");

    const auto buy_id = broker.submit_order("AAA", qbt::Side::Buy, qbt::OrderType::Limit, 50, t0, 95.0);
    const auto sell_id = broker.submit_order("AAA", qbt::Side::Sell, qbt::OrderType::Limit, 25, t0, 110.0);
    EXPECT_EQ(broker.open_order_quantity("AAA"), 25);

    // Neither limit touched -> both stay working (GTC).
    const auto d1 = make_bar("2023-01-03", "AAA", 100.0, 105.0, 96.0, 102.0);
    EXPECT_TRUE(broker.process_bar(d1).empty());
    EXPECT_EQ(broker.open_orders().size(), 2u);

    // Gap down below buy limit -> fills at min(open, limit) = 92.0.
    const auto d2 = make_bar("2023-01-04", "AAA", 92.0, 96.0, 90.0, 94.0);
    const auto buy_fills = broker.process_bar(d2);
    ASSERT_EQ(buy_fills.size(), 1u);
    EXPECT_EQ(buy_fills[0].order_id, buy_id);
    EXPECT_DOUBLE_EQ(buy_fills[0].price, 92.0);
    EXPECT_DOUBLE_EQ(buy_fills[0].slippage_cost, 0.0);
    EXPECT_EQ(broker.open_orders().size(), 1u);

    // Gap up above sell limit -> fills at max(open, limit) = 115.0.
    const auto d3 = make_bar("2023-01-05", "AAA", 115.0, 118.0, 112.0, 116.0);
    const auto sell_fills = broker.process_bar(d3);
    ASSERT_EQ(sell_fills.size(), 1u);
    EXPECT_EQ(sell_fills[0].order_id, sell_id);
    EXPECT_DOUBLE_EQ(sell_fills[0].price, 115.0);
    EXPECT_TRUE(broker.open_orders().empty());

    // Cancel support.
    const auto c_id = broker.submit_order("AAA", qbt::Side::Buy, qbt::OrderType::Limit, 10, t0, 80.0);
    EXPECT_TRUE(broker.cancel_order(c_id));
    EXPECT_FALSE(broker.cancel_order(c_id));
    EXPECT_TRUE(broker.open_orders().empty());
}

TEST(PortfolioTest, ReconcilesPartialCloseFlipAndShortPnl) {
    qbt::Portfolio pf(100000.0);
    expect_accounting_identity(pf);

    // Buy 100 @ 100, comm 10.
    pf.apply_fill({1, "AAA", qbt::Side::Buy, 100, 100.0, 10.0, 0.0, qbt::parse_timestamp("2023-01-02")});
    pf.mark_to_market(make_bar("2023-01-02", "AAA", 100.0, 106.0, 99.0, 105.0));
    EXPECT_EQ(pf.position_quantity("AAA"), 100);
    EXPECT_NEAR(pf.unrealised_pnl(), 500.0, 1e-10);
    expect_accounting_identity(pf);

    // Partial sell 40 @ 110, comm 4 -> realised = +400, remaining +60 @ 100.
    pf.apply_fill({2, "AAA", qbt::Side::Sell, 40, 110.0, 4.0, 0.0, qbt::parse_timestamp("2023-01-03")});
    pf.mark_to_market(make_bar("2023-01-03", "AAA", 110.0, 112.0, 107.0, 108.0));
    EXPECT_EQ(pf.position_quantity("AAA"), 60);
    EXPECT_NEAR(pf.realised_pnl(), 400.0, 1e-10);
    EXPECT_NEAR(pf.unrealised_pnl(), 480.0, 1e-10);
    expect_accounting_identity(pf);

    ASSERT_EQ(pf.closed_trades().size(), 1u);
    EXPECT_EQ(pf.closed_trades()[0].entry_side, qbt::Side::Buy);
    EXPECT_EQ(pf.closed_trades()[0].quantity, 40);
    EXPECT_NEAR(pf.closed_trades()[0].gross_pnl, 400.0, 1e-10);
    EXPECT_NEAR(pf.closed_trades()[0].commission, 8.0, 1e-10);  // 4.0 entry share + 4.0 exit
    EXPECT_NEAR(pf.closed_trades()[0].net_pnl, 392.0, 1e-10);

    // Flip from +60 long to -40 short by selling 100 @ 120, comm 10.
    pf.apply_fill({3, "AAA", qbt::Side::Sell, 100, 120.0, 10.0, 0.0, qbt::parse_timestamp("2023-01-04")});
    pf.mark_to_market(make_bar("2023-01-04", "AAA", 120.0, 121.0, 114.0, 115.0));
    EXPECT_EQ(pf.position_quantity("AAA"), -40);
    // Closed 60 @ 120 vs 100 = +1200 -> total realised = 1600.
    EXPECT_NEAR(pf.realised_pnl(), 1600.0, 1e-10);
    // Short 40 @ 120 marked at 115 -> +200 unrealised.
    EXPECT_NEAR(pf.unrealised_pnl(), 200.0, 1e-10);
    expect_accounting_identity(pf);

    // Cover short -40 @ 110, comm 5 -> +400 more realised -> total realised = 2000.
    pf.apply_fill({4, "AAA", qbt::Side::Buy, 40, 110.0, 5.0, 0.0, qbt::parse_timestamp("2023-01-05")});
    EXPECT_EQ(pf.position_quantity("AAA"), 0);
    EXPECT_NEAR(pf.realised_pnl(), 2000.0, 1e-10);
    EXPECT_NEAR(pf.unrealised_pnl(), 0.0, 1e-10);
    EXPECT_NEAR(pf.total_commission(), 29.0, 1e-10);
    expect_accounting_identity(pf);

    // Sum of all closed trade net P&Ls equals realised - total_commission when flat.
    double sum_net = 0.0;
    for (const auto& t : pf.closed_trades()) {
        sum_net += t.net_pnl;
    }
    EXPECT_NEAR(sum_net, pf.realised_pnl() - pf.total_commission(), 1e-10);
}

TEST(PortfolioTest, RejectsInvalidInitialCapitalAndFills) {
    EXPECT_THROW(qbt::Portfolio(0.0), std::invalid_argument);
    EXPECT_THROW(qbt::Portfolio(-100.0), std::invalid_argument);

    qbt::Portfolio pf(1000.0);
    EXPECT_THROW(pf.apply_fill({1, "", qbt::Side::Buy, 10, 10.0, 0.0, 0.0,
                                qbt::parse_timestamp("2023-01-02")}),
                 std::invalid_argument);
    EXPECT_THROW(pf.apply_fill({1, "AAA", qbt::Side::Buy, 0, 10.0, 0.0, 0.0,
                                qbt::parse_timestamp("2023-01-02")}),
                 std::invalid_argument);
    EXPECT_THROW(pf.apply_fill({1, "AAA", qbt::Side::Buy, 10, 10.0, 0.0, -1.0,
                                qbt::parse_timestamp("2023-01-02")}),
                 std::invalid_argument);
}

TEST(BrokerTest, SkipsZeroVolumeBarsAndSupportsCancelAllAndCommissionOverflow) {
    qbt::SimulatedBroker broker;
    const auto d1 = make_bar("2023-01-02", "AAA", 100.0, 105.0, 99.0, 102.0);
    qbt::Bar halted{qbt::parse_timestamp("2023-01-03"), "AAA", 103.0, 104.0, 100.0, 102.0, 0.0};
    const auto d3 = make_bar("2023-01-04", "AAA", 104.0, 106.0, 101.0, 105.0);

    broker.submit_order("AAA", qbt::Side::Buy, qbt::OrderType::Market, 10, d1.ts);
    EXPECT_TRUE(broker.process_bar(halted).empty());
    ASSERT_EQ(broker.open_orders().size(), 1u);

    const auto fills = broker.process_bar(d3);
    ASSERT_EQ(fills.size(), 1u);
    EXPECT_EQ(fills[0].ts, d3.ts);
    EXPECT_DOUBLE_EQ(fills[0].price, 104.0);

    broker.submit_order("AAA", qbt::Side::Buy, qbt::OrderType::Limit, 5, d1.ts, 90.0);
    broker.submit_order("BBB", qbt::Side::Buy, qbt::OrderType::Limit, 5, d1.ts, 90.0);
    EXPECT_EQ(broker.cancel_all("AAA"), 1u);
    EXPECT_EQ(broker.open_orders().size(), 1u);
    EXPECT_EQ(broker.cancel_all(), 1u);
    EXPECT_TRUE(broker.open_orders().empty());

    qbt::CostModel cm{0.0, 10.0, 0.0, 0.0};
    EXPECT_THROW((void)cm.compute_commission(1000000000LL, 1e305), std::overflow_error);
}

TEST(PortfolioTest, HandlesInt64MinPositionAndResetSafely) {
    qbt::Portfolio pf(1e18);
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    const auto t1 = qbt::parse_timestamp("2023-01-02");
    const auto t2 = qbt::parse_timestamp("2023-01-03");
    const auto t3 = qbt::parse_timestamp("2023-01-04");

    // Drive position to INT64_MIN using tiny positive price so notional remains finite.
    pf.apply_fill({1, "PENNY", qbt::Side::Sell, kMax, 1e-10, 0.0, 0.0, t1});
    pf.apply_fill({2, "PENNY", qbt::Side::Sell, 1, 1e-10, 0.0, 0.0, t2});
    EXPECT_EQ(pf.position_quantity("PENNY"), std::numeric_limits<std::int64_t>::min());

    // Opposite-side buy must compute |INT64_MIN| cleanly without signed overflow UB.
    pf.apply_fill({3, "PENNY", qbt::Side::Buy, 10, 1e-10, 0.0, 0.0, t3});
    EXPECT_EQ(pf.position_quantity("PENNY"), std::numeric_limits<std::int64_t>::min() + 10);

    pf.reset();
    EXPECT_EQ(pf.position_quantity("PENNY"), 0);
    EXPECT_DOUBLE_EQ(pf.cash(), 1e18);
    EXPECT_TRUE(pf.closed_trades().empty());
}

}  // namespace
