#pragma once

#include "qbt/indicators.hpp"
#include "qbt/strategy.hpp"

#include <cstddef>
#include <map>
#include <set>
#include <string>

namespace qbt {

// Benchmark strategy that enters each seen symbol once at target weight and holds.
class BuyAndHold final : public Strategy {
public:
    explicit BuyAndHold(double weight = 1.0);

    void on_start(Context& ctx) override;
    void on_bar(const Bar& bar, Context& ctx) override;

private:
    double weight_;
    std::set<std::string> entered_;
};

// Dual-SMA trend-following strategy trading strictly on fast/slow regime changes per symbol.
class SmaCrossover final : public Strategy {
public:
    SmaCrossover(std::size_t fast_period, std::size_t slow_period, double weight = 1.0,
                 bool allow_short = false);

    void on_start(Context& ctx) override;
    void on_bar(const Bar& bar, Context& ctx) override;

    [[nodiscard]] std::size_t fast_period() const noexcept { return fast_period_; }
    [[nodiscard]] std::size_t slow_period() const noexcept { return slow_period_; }

private:
    struct SymbolState {
        SMA fast;
        SMA slow;
        int regime = 0;  // -1 short, 0 flat, +1 long

        SymbolState(std::size_t fast_p, std::size_t slow_p) : fast(fast_p), slow(slow_p) {}
    };

    std::size_t fast_period_;
    std::size_t slow_period_;
    double weight_;
    bool allow_short_;
    std::map<std::string, SymbolState> states_;
};

// Rolling z-score mean-reversion strategy: buys when z <= -entry_z (and optionally shorts
// when z >= entry_z), exiting when z reverts within exit_z of zero.
class ZScoreMeanReversion final : public Strategy {
public:
    ZScoreMeanReversion(std::size_t window, double entry_z = 2.0, double exit_z = 0.5,
                        bool allow_short = false, double weight = 1.0);

    void on_start(Context& ctx) override;
    void on_bar(const Bar& bar, Context& ctx) override;

private:
    struct SymbolState {
        RollingStats stats;
        int regime = 0;  // -1 short, 0 flat, +1 long

        explicit SymbolState(std::size_t win) : stats(win) {}
    };

    std::size_t window_;
    double entry_z_;
    double exit_z_;
    bool allow_short_;
    double weight_;
    std::map<std::string, SymbolState> states_;
};

}  // namespace qbt
