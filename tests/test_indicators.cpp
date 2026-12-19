#include <gtest/gtest.h>

#include <cmath>
#include <cstddef>
#include <limits>
#include <random>
#include <stdexcept>
#include <vector>

#include "qbt/indicators.hpp"

namespace {

double naive_mean(const std::vector<double>& data, std::size_t end_inclusive, std::size_t window) {
    double sum = 0.0;
    for (std::size_t i = end_inclusive + 1 - window; i <= end_inclusive; ++i) {
        sum += data[i];
    }
    return sum / static_cast<double>(window);
}

double naive_variance(const std::vector<double>& data, std::size_t end_inclusive,
                      std::size_t window, bool sample) {
    const double mu = naive_mean(data, end_inclusive, window);
    double ss = 0.0;
    for (std::size_t i = end_inclusive + 1 - window; i <= end_inclusive; ++i) {
        const double d = data[i] - mu;
        ss += d * d;
    }
    const std::size_t denom = sample ? (window - 1) : window;
    return ss / static_cast<double>(denom);
}

TEST(RingBufferTest, OverwritesOldestInOrder) {
    qbt::RingBuffer<int> rb(3);
    EXPECT_TRUE(rb.empty());
    EXPECT_FALSE(rb.full());
    EXPECT_THROW((void)rb.front(), std::out_of_range);

    EXPECT_FALSE(rb.push(1).has_value());
    EXPECT_FALSE(rb.push(2).has_value());
    EXPECT_FALSE(rb.push(3).has_value());
    EXPECT_TRUE(rb.full());
    EXPECT_EQ(rb.front(), 1);
    EXPECT_EQ(rb.back(), 3);

    EXPECT_EQ(rb.push(4), 1);
    EXPECT_EQ(rb.size(), 3u);
    EXPECT_EQ(rb[0], 2);
    EXPECT_EQ(rb[1], 3);
    EXPECT_EQ(rb[2], 4);
    EXPECT_THROW((void)rb[3], std::out_of_range);

    rb.clear();
    EXPECT_TRUE(rb.empty());
    EXPECT_THROW((void)qbt::RingBuffer<int>(0), std::invalid_argument);
}

TEST(IndicatorsTest, MatchesNaiveRecomputationOn1000RandomValues) {
    constexpr std::size_t kCount = 1000;
    constexpr std::size_t kWindow = 20;

    std::mt19937_64 rng(42);
    std::normal_distribution<double> dist(100.0, 15.0);
    std::vector<double> series;
    series.reserve(kCount);
    for (std::size_t i = 0; i < kCount; ++i) {
        series.push_back(dist(rng));
    }

    qbt::SMA sma(kWindow);
    qbt::EMA ema(kWindow);
    qbt::RollingStats stats(kWindow);

    const double alpha = 2.0 / (static_cast<double>(kWindow) + 1.0);
    double ref_ema = 0.0;

    for (std::size_t i = 0; i < kCount; ++i) {
        sma.update(series[i]);
        ema.update(series[i]);
        stats.update(series[i]);

        if (i + 1 < kWindow) {
            EXPECT_FALSE(sma.ready());
            EXPECT_FALSE(ema.ready());
            EXPECT_FALSE(stats.ready());
            EXPECT_FALSE(sma.value().has_value());
            EXPECT_FALSE(ema.value().has_value());
            EXPECT_FALSE(stats.zscore().has_value());
            continue;
        }

        const double ref_mean = naive_mean(series, i, kWindow);
        const double ref_sample_var = naive_variance(series, i, kWindow, true);
        const double ref_pop_var = naive_variance(series, i, kWindow, false);
        const double ref_sample_sd = std::sqrt(ref_sample_var);
        const double ref_z = (series[i] - ref_mean) / ref_sample_sd;

        if (i + 1 == kWindow) {
            ref_ema = ref_mean;
        } else {
            ref_ema = alpha * series[i] + (1.0 - alpha) * ref_ema;
        }

        ASSERT_TRUE(sma.value().has_value());
        ASSERT_TRUE(ema.value().has_value());
        ASSERT_TRUE(stats.mean().has_value());
        ASSERT_TRUE(stats.variance(true).has_value());
        ASSERT_TRUE(stats.variance(false).has_value());
        ASSERT_TRUE(stats.stddev(true).has_value());
        ASSERT_TRUE(stats.zscore(true).has_value());

        EXPECT_NEAR(*sma.value(), ref_mean, 1e-10);
        EXPECT_NEAR(*ema.value(), ref_ema, 1e-10);
        EXPECT_NEAR(*stats.mean(), ref_mean, 1e-10);
        EXPECT_NEAR(*stats.variance(true), ref_sample_var, 1e-8);
        EXPECT_NEAR(*stats.variance(false), ref_pop_var, 1e-8);
        EXPECT_NEAR(*stats.stddev(true), ref_sample_sd, 1e-9);
        EXPECT_NEAR(*stats.zscore(true), ref_z, 1e-9);
    }
}

TEST(IndicatorsTest, ConstantSeriesAndInvalidInputsHandledSafely) {
    qbt::RollingStats stats(5);
    for (int i = 0; i < 10; ++i) {
        stats.update(42.0);
    }
    ASSERT_TRUE(stats.ready());
    EXPECT_NEAR(*stats.mean(), 42.0, 1e-12);
    EXPECT_NEAR(*stats.variance(), 0.0, 1e-12);
    EXPECT_NEAR(*stats.stddev(), 0.0, 1e-12);
    EXPECT_DOUBLE_EQ(*stats.zscore(), 0.0);

    qbt::SMA sma(3);
    qbt::EMA ema(3);
    EXPECT_THROW((void)sma.update(std::numeric_limits<double>::quiet_NaN()), std::invalid_argument);
    EXPECT_THROW((void)ema.update(std::numeric_limits<double>::infinity()), std::invalid_argument);
    EXPECT_THROW(stats.update(-std::numeric_limits<double>::infinity()), std::invalid_argument);
    EXPECT_THROW(qbt::SMA(0), std::invalid_argument);
    EXPECT_THROW(qbt::EMA(0), std::invalid_argument);
    EXPECT_THROW(qbt::RollingStats(0), std::invalid_argument);

    sma.update(1.0);
    sma.update(2.0);
    sma.update(3.0);
    ASSERT_TRUE(sma.ready());
    sma.reset();
    EXPECT_FALSE(sma.ready());
    EXPECT_EQ(sma.count(), 0u);
}

TEST(IndicatorsTest, RecoversExactZeroVarianceAfterExtremeSpikeAndHandlesHighScale) {
    qbt::RollingStats stats(5);
    qbt::SMA sma(5);

    // Massive outlier entering then leaving a constant window must not leave residual drift.
    stats.update(1e8);
    sma.update(1e8);
    for (int i = 0; i < 6; ++i) {
        stats.update(100.0);
        sma.update(100.0);
    }
    EXPECT_NEAR(*sma.value(), 100.0, 1e-12);
    EXPECT_NEAR(*stats.mean(), 100.0, 1e-12);
    EXPECT_DOUBLE_EQ(*stats.variance(), 0.0);
    EXPECT_DOUBLE_EQ(*stats.zscore(), 0.0);

    // Flat high-priced series must also yield zscore == 0.0 under scale-relative guard.
    qbt::RollingStats high_stats(5);
    for (int i = 0; i < 10; ++i) {
        high_stats.update(1e6 + 0.0);
    }
    EXPECT_DOUBLE_EQ(*high_stats.zscore(), 0.0);
}

}  // namespace
