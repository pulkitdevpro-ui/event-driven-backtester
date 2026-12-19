#include <gtest/gtest.h>

#include <cstdint>
#include <string>
#include <vector>

#include "qbt/engine.hpp"

namespace {

qbt::Bar make_bar(const char* date, const std::string& symbol, double open, double high, double low,
                  double close) {
    return qbt::Bar{qbt::parse_timestamp(date), symbol, open, high, low, close, 10000.0};
}

// Proof strategy that tries to capture the huge intra-bar jump on the exact decision bar.
class SameBarCheatAttemptStrategy final : public qbt::Strategy {
public:
    void on_bar(const qbt::Bar& bar, qbt::Context& ctx) override {
        if (!submitted_ && bar.close > bar.open * 1.5) {
            submitted_ = true;
            decision_ts_ = bar.ts;
            ctx.submit_market(bar.symbol, qbt::Side::Buy, 10);
            ctx.submit_limit(bar.symbol, qbt::Side::Buy, 5, bar.open);
        }
    }

    void on_fill(const qbt::Fill& fill, qbt::Context&) override { fill_timestamps.push_back(fill.ts); }

    qbt::Timestamp decision_ts() const noexcept { return decision_ts_; }
    std::vector<qbt::Timestamp> fill_timestamps;

private:
    bool submitted_ = false;
    qbt::Timestamp decision_ts_ = 0;
};

// Strategy whose decisions depend only on historical closes to verify future-bar invariance.
class SimpleThresholdStrategy final : public qbt::Strategy {
public:
    void on_bar(const qbt::Bar& bar, qbt::Context& ctx) override {
        if (bar.close >= 105.0 && ctx.position(bar.symbol) == 0 &&
            ctx.open_order_quantity(bar.symbol) == 0) {
            ctx.order_target_percent(bar.symbol, 0.5);
            // Repeated call on the same bar must NOT emit a duplicate order.
            ctx.order_target_percent(bar.symbol, 0.5);
        } else if (bar.close < 100.0 && ctx.position(bar.symbol) > 0 &&
                   ctx.open_order_quantity(bar.symbol) == 0) {
            ctx.order_target_percent(bar.symbol, 0.0);
        }
    }
};

class CancelTestStrategy final : public qbt::Strategy {
public:
    void on_bar(const qbt::Bar& bar, qbt::Context& ctx) override {
        ++bars_seen_;
        if (bars_seen_ == 1) {
            // Cancelled immediately before leaving the bar.
            const auto immediate_id = ctx.submit_limit(bar.symbol, qbt::Side::Buy, 10, 50.0);
            EXPECT_TRUE(ctx.cancel(immediate_id));
            EXPECT_EQ(ctx.open_order_quantity(bar.symbol), 0);

            // Left working for bar 2, then cancelled on bar 2.
            deferred_id_ = ctx.submit_limit(bar.symbol, qbt::Side::Buy, 10, 80.0);
            EXPECT_EQ(ctx.open_order_quantity(bar.symbol), 10);
        } else if (bars_seen_ == 2) {
            EXPECT_TRUE(ctx.cancel(deferred_id_));
            EXPECT_EQ(ctx.open_order_quantity(bar.symbol), 0);
        }
    }

private:
    int bars_seen_ = 0;
    qbt::OrderId deferred_id_ = 0;
};

class CrossSymbolOrderStrategy final : public qbt::Strategy {
public:
    void on_bar(const qbt::Bar& bar, qbt::Context& ctx) override {
        if (!ordered_ && bar.symbol == "AAA") {
            ordered_ = true;
            ctx.submit_market("BBB", qbt::Side::Buy, 5);
        }
    }

private:
    bool ordered_ = false;
};

TEST(EngineTest, ProofStrategyCannotFillAtDecisionBarPrice) {
    qbt::HistoricalFeed feed;
    feed.add_bars({
        make_bar("2023-01-02", "AAA", 100.0, 205.0, 99.0, 200.0),  // huge jump; strategy decides here
        make_bar("2023-01-03", "AAA", 210.0, 215.0, 205.0, 212.0), // market fills at 210 + slippage
        make_bar("2023-01-04", "AAA", 105.0, 108.0, 98.0, 102.0),  // limit buy @ 100 fills at 100
    });

    qbt::EngineConfig cfg;
    cfg.initial_capital = 100000.0;
    cfg.cost_model.slippage_bps = 10.0;  // 10 bps
    qbt::Engine engine(cfg);

    SameBarCheatAttemptStrategy strat;
    const auto res = engine.run(feed, strat);

    ASSERT_EQ(res.fills_count, 2u);
    ASSERT_EQ(strat.fill_timestamps.size(), 2u);
    for (const auto fill_ts : strat.fill_timestamps) {
        EXPECT_GT(fill_ts, strat.decision_ts());
    }

    // First fill: market buy of 10 on 2023-01-03 open (210) + 10 bps slippage, NOT 100 or 200.
    EXPECT_EQ(res.fills[0].ts, qbt::parse_timestamp("2023-01-03"));
    EXPECT_NEAR(res.fills[0].price, 210.0 * 1.001, 1e-10);

    // Second fill: limit buy @ 100 triggered on 2023-01-04 (low=98), NOT on decision bar (low=99).
    EXPECT_EQ(res.fills[1].ts, qbt::parse_timestamp("2023-01-04"));
    EXPECT_DOUBLE_EQ(res.fills[1].price, 100.0);
    EXPECT_EQ(res.equity_curve.size(), 3u);
}

TEST(EngineTest, FutureBarsDoNotAffectPastFillsOrEquity) {
    const std::vector<qbt::Bar> prefix = {
        make_bar("2023-01-02", "AAA", 100.0, 102.0, 99.0, 101.0),
        make_bar("2023-01-03", "AAA", 101.0, 107.0, 100.0, 106.0),
        make_bar("2023-01-04", "AAA", 106.0, 108.0, 104.0, 107.0),
        make_bar("2023-01-05", "AAA", 107.0, 107.0, 98.0, 99.0),
        make_bar("2023-01-06", "AAA", 99.0, 101.0, 97.0, 100.0),
    };

    qbt::HistoricalFeed feed_up;
    feed_up.add_bars(prefix);
    feed_up.add_bars({make_bar("2023-01-09", "AAA", 5000.0, 10000.0, 4900.0, 9999.0)});

    qbt::HistoricalFeed feed_down;
    feed_down.add_bars(prefix);
    feed_down.add_bars({make_bar("2023-01-09", "AAA", 2.0, 2.5, 1.0, 1.2)});

    qbt::Engine engine(qbt::EngineConfig{100000.0, {0.0, 1.0, 1.0, 2.0}});
    SimpleThresholdStrategy s_up;
    SimpleThresholdStrategy s_down;
    const auto r_up = engine.run(feed_up, s_up);
    const auto r_down = engine.run(feed_down, s_down);

    ASSERT_EQ(r_up.equity_curve.size(), 6u);
    ASSERT_EQ(r_down.equity_curve.size(), 6u);
    for (std::size_t i = 0; i < prefix.size(); ++i) {
        EXPECT_EQ(r_up.equity_curve[i].ts, r_down.equity_curve[i].ts);
        EXPECT_DOUBLE_EQ(r_up.equity_curve[i].equity, r_down.equity_curve[i].equity);
        EXPECT_DOUBLE_EQ(r_up.equity_curve[i].cash, r_down.equity_curve[i].cash);
    }

    // Also confirm duplicate target call on bar 2 submitted only one buy order (and one sell).
    ASSERT_EQ(r_up.fills.size(), 2u);
    EXPECT_EQ(r_up.fills[0].ts, qbt::parse_timestamp("2023-01-04"));
    EXPECT_EQ(r_up.fills[1].ts, qbt::parse_timestamp("2023-01-06"));
}

TEST(EngineTest, CrossSymbolSameTimestampCannotFillImmediately) {
    qbt::HistoricalFeed feed;
    feed.add_bars({
        make_bar("2023-01-02", "AAA", 10.0, 11.0, 9.0, 10.5),
        make_bar("2023-01-02", "BBB", 20.0, 22.0, 19.0, 21.0),
        make_bar("2023-01-03", "BBB", 25.0, 26.0, 24.0, 25.5),
    });

    qbt::Engine engine;
    CrossSymbolOrderStrategy strat;
    const auto res = engine.run(feed, strat);

    ASSERT_EQ(res.fills.size(), 1u);
    EXPECT_EQ(res.fills[0].symbol, "BBB");
    EXPECT_EQ(res.fills[0].ts, qbt::parse_timestamp("2023-01-03"));
    EXPECT_DOUBLE_EQ(res.fills[0].price, 25.0);
    // Two unique timestamps -> two equity snapshots (not three bars).
    EXPECT_EQ(res.equity_curve.size(), 2u);
}

TEST(EngineTest, SupportsImmediateAndDeferredOrderCancellation) {
    qbt::HistoricalFeed feed;
    feed.add_bars({
        make_bar("2023-01-02", "AAA", 100.0, 101.0, 99.0, 100.0),
        make_bar("2023-01-03", "AAA", 100.0, 101.0, 95.0, 99.0),
        make_bar("2023-01-04", "AAA", 70.0, 75.0, 65.0, 72.0),  // would fill limit @ 80 if active
    });

    qbt::Engine engine;
    CancelTestStrategy strat;
    const auto res = engine.run(feed, strat);
    EXPECT_EQ(res.fills_count, 0u);
    EXPECT_DOUBLE_EQ(res.final_equity, 100000.0);
}

class BankruptAndOnEndOrderStrategy final : public qbt::Strategy {
public:
    explicit BankruptAndOnEndOrderStrategy(bool submit_in_end) : submit_in_end_(submit_in_end) {}

    void on_bar(const qbt::Bar& bar, qbt::Context& ctx) override {
        if (submit_in_end_) {
            return;
        }
        if (bar.ts == qbt::parse_timestamp("2023-01-02")) {
            // Submits short 100 @ day-2 open (100.0); day-3 jump to 1500 drives equity to -130,000.
            ctx.submit_market(bar.symbol, qbt::Side::Sell, 100);
        } else if (bar.ts == qbt::parse_timestamp("2023-01-04")) {
            EXPECT_LT(ctx.equity(), 0.0);
            // Requesting +100% long when equity < 0 must NOT open a flipped short position.
            EXPECT_FALSE(ctx.order_target_percent(bar.symbol, 1.0).has_value());
        }
    }

    void on_end(qbt::Context& ctx) override {
        if (submit_in_end_) {
            EXPECT_THROW((void)ctx.submit_market("AAA", qbt::Side::Buy, 1), std::logic_error);
        }
    }

private:
    bool submit_in_end_;
};

TEST(EngineTest, RefusesPositiveTargetSizingWhenEquityNonPositiveAndBlocksOnEndOrders) {
    qbt::HistoricalFeed feed;
    feed.add_bars({
        make_bar("2023-01-02", "AAA", 100.0, 101.0, 99.0, 100.0),
        make_bar("2023-01-03", "AAA", 100.0, 101.0, 99.0, 100.0),
        make_bar("2023-01-04", "AAA", 1500.0, 1510.0, 1490.0, 1500.0),
        make_bar("2023-01-05", "AAA", 1500.0, 1510.0, 1490.0, 1500.0),
    });

    qbt::Engine engine(qbt::EngineConfig{10000.0, {}});
    BankruptAndOnEndOrderStrategy bankrupt(false);
    const auto res = engine.run(feed, bankrupt);
    EXPECT_EQ(res.fills_count, 1u);

    BankruptAndOnEndOrderStrategy end_order(true);
    (void)engine.run(feed, end_order);
}

}  // namespace
