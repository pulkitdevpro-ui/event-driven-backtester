#include <gtest/gtest.h>

#include <stdexcept>
#include <vector>

#include "qbt/engine.hpp"
#include "qbt/strategies.hpp"

namespace {

std::vector<qbt::Bar> make_series(const std::string& symbol, const std::vector<double>& closes) {
    std::vector<qbt::Bar> bars;
    bars.reserve(closes.size());
    int day = 1;
    for (double c : closes) {
        const auto ts = qbt::make_timestamp(2023, 1, day++);
        bars.push_back(qbt::Bar{ts, symbol, c, c + 1.0, c - 1.0, c, 1000.0});
    }
    return bars;
}

TEST(StrategiesTest, BuyAndHoldEntersOnceAndHolds) {
    qbt::HistoricalFeed feed;
    feed.add_bars(make_series("AAA", {100.0, 105.0, 110.0, 120.0}));

    qbt::Engine engine(qbt::EngineConfig{10000.0, {}});
    qbt::BuyAndHold strat(1.0);
    const auto res = engine.run(feed, strat);

    ASSERT_EQ(res.fills_count, 1u);
    EXPECT_EQ(res.signals_count, 1u);
    EXPECT_EQ(res.fills[0].side, qbt::Side::Buy);
    EXPECT_EQ(res.fills[0].quantity, 100);
    EXPECT_EQ(res.fills[0].ts, qbt::make_timestamp(2023, 1, 2));
    EXPECT_DOUBLE_EQ(res.fills[0].price, 105.0);
    // Cash = 10000 - 10500 = -500 (because decision used day 1 close=100, filled at day 2 open=105),
    // final position 100 * 120 = 12000 -> equity = 11500.
    EXPECT_NEAR(res.final_equity, 11500.0, 1e-9);
}

TEST(StrategiesTest, SmaCrossoverTradesOnlyOnRegimeChanges) {
    // Days 1-4: 10,10,10,10 -> fast(2)=10, slow(4)=10 (no trade)
    // Day 5: 20 -> fast=15, slow=12.5 -> BUY signal (fills day 6 @ 30)
    // Day 6: 30 -> fast=25, slow=17.5 -> stays long (no duplicate)
    // Day 7: 10 -> fast=20, slow=17.5 -> stays long
    // Day 8: 5  -> fast=7.5, slow=16.25 -> SELL signal (fills day 9 @ 5)
    // Day 9: 5  -> stays flat (or short if allow_short)
    const std::vector<double> prices = {10, 10, 10, 10, 20, 30, 10, 5, 5, 5};
    qbt::HistoricalFeed feed;
    feed.add_bars(make_series("AAA", prices));

    qbt::Engine engine(qbt::EngineConfig{10000.0, {}});
    qbt::SmaCrossover long_only(2, 4, 1.0, false);
    const auto r_long = engine.run(feed, long_only);

    ASSERT_EQ(r_long.fills.size(), 2u);
    EXPECT_EQ(r_long.fills[0].side, qbt::Side::Buy);
    EXPECT_EQ(r_long.fills[0].ts, qbt::make_timestamp(2023, 1, 6));
    EXPECT_EQ(r_long.fills[1].side, qbt::Side::Sell);
    EXPECT_EQ(r_long.fills[1].ts, qbt::make_timestamp(2023, 1, 9));
    EXPECT_EQ(r_long.signals_count, 2u);

    // With allow_short=true, day 8 flips directly from +500 long to short (1 sell order).
    qbt::SmaCrossover long_short(2, 4, 0.5, true);
    const auto r_short = engine.run(feed, long_short);
    ASSERT_EQ(r_short.fills.size(), 2u);
    EXPECT_EQ(r_short.fills[0].side, qbt::Side::Buy);
    EXPECT_EQ(r_short.fills[1].side, qbt::Side::Sell);
    EXPECT_GT(r_short.fills[1].quantity, r_short.fills[0].quantity);
}

TEST(StrategiesTest, SmaCrossoverKeepsIndependentPerSymbolState) {
    qbt::HistoricalFeed feed;
    feed.add_bars(make_series("AAA", {10, 10, 10, 10, 20, 25}));
    feed.add_bars(make_series("BBB", {20, 20, 20, 20, 10, 5}));

    qbt::Engine engine(qbt::EngineConfig{100000.0, {}});
    qbt::SmaCrossover strat(2, 4, 0.5, false);
    const auto res = engine.run(feed, strat);

    // Only AAA crosses upward; BBB stays below slow SMA and never triggers a long entry.
    ASSERT_EQ(res.fills.size(), 1u);
    EXPECT_EQ(res.fills[0].symbol, "AAA");
    EXPECT_EQ(res.fills[0].ts, qbt::make_timestamp(2023, 1, 6));
}

TEST(StrategiesTest, ZScoreMeanReversionEntersAndExitsOnHandCraftedSeries) {
    // 5-day window: [100,101,99,100,100] has mean=100, small sd.
    // Day 6 drops to 80 -> z = -1.78 <= -1.5 -> BUY signal (fills day 7 @ 99).
    // Day 7 bounces to 99 -> z > -0.5 -> EXIT signal (fills day 8 @ 100).
    // Days 8-11 stay at 100 -> 80 rolls out of window, stays flat.
    // Day 12 spikes to 120 -> [100,100,100,100,120], z = +1.79 >= 1.5 -> SHORT (only if allow_short).
    const std::vector<double> prices = {100, 101, 99, 100, 100, 80, 99, 100, 100, 100, 100, 120, 100};
    qbt::HistoricalFeed feed;
    feed.add_bars(make_series("AAA", prices));

    qbt::Engine engine(qbt::EngineConfig{100000.0, {}});
    qbt::ZScoreMeanReversion mr_long(5, 1.5, 0.5, false, 1.0);
    const auto r_long = engine.run(feed, mr_long);

    ASSERT_EQ(r_long.fills.size(), 2u);
    EXPECT_EQ(r_long.fills[0].side, qbt::Side::Buy);
    EXPECT_EQ(r_long.fills[0].ts, qbt::make_timestamp(2023, 1, 7));
    EXPECT_EQ(r_long.fills[1].side, qbt::Side::Sell);
    EXPECT_EQ(r_long.fills[1].ts, qbt::make_timestamp(2023, 1, 8));

    qbt::ZScoreMeanReversion mr_ls(5, 1.5, 0.5, true, 1.0);
    const auto r_ls = engine.run(feed, mr_ls);
    ASSERT_EQ(r_ls.fills.size(), 3u);
    EXPECT_EQ(r_ls.fills[2].side, qbt::Side::Sell);
    EXPECT_EQ(r_ls.fills[2].ts, qbt::make_timestamp(2023, 1, 13));
}

TEST(StrategiesTest, ValidatesConstructorArguments) {
    EXPECT_THROW(qbt::BuyAndHold(0.0), std::invalid_argument);
    EXPECT_THROW(qbt::SmaCrossover(20, 20), std::invalid_argument);
    EXPECT_THROW(qbt::SmaCrossover(50, 20), std::invalid_argument);
    EXPECT_THROW(qbt::SmaCrossover(0, 20), std::invalid_argument);
    EXPECT_THROW(qbt::ZScoreMeanReversion(1, 2.0, 0.5), std::invalid_argument);
    EXPECT_THROW(qbt::ZScoreMeanReversion(10, 1.0, 1.0), std::invalid_argument);
    EXPECT_THROW(qbt::ZScoreMeanReversion(10, -2.0, 0.5), std::invalid_argument);
    // Samuelson bound for window=5 is 4/sqrt(5) ~= 1.78885; entry_z=2.0 is unreachable.
    EXPECT_THROW(qbt::ZScoreMeanReversion(5, 2.0, 0.5), std::invalid_argument);
}

}  // namespace
