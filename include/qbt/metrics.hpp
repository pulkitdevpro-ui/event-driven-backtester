#pragma once

#include "qbt/engine.hpp"
#include "qbt/portfolio.hpp"

#include <cstddef>
#include <vector>

namespace qbt {

// Annualization and benchmark settings used when computing risk-adjusted metrics.
struct MetricsOptions {
    double periods_per_year = 252.0;
    double risk_free_rate = 0.0;  // annualized decimal (e.g. 0.04 for 4%)
};

// Summary performance, drawdown, and trade-level statistics for a backtest run.
struct Metrics {
    double initial_capital = 0.0;
    double final_equity = 0.0;
    double total_return = 0.0;
    double cagr = 0.0;
    double annualized_volatility = 0.0;
    double sharpe_ratio = 0.0;
    double sortino_ratio = 0.0;
    double max_drawdown = 0.0;           // positive fraction, e.g. 0.20 = -20% peak-to-trough
    std::size_t max_drawdown_duration = 0;  // maximum consecutive bars spent strictly below peak
    double calmar_ratio = 0.0;

    std::size_t trade_count = 0;
    std::size_t winning_trades = 0;
    std::size_t losing_trades = 0;
    double win_rate = 0.0;
    double profit_factor = 0.0;
    double average_trade_pnl = 0.0;
    double total_commission = 0.0;
    double total_slippage = 0.0;
};

// Computes metrics directly from an equity curve and closed-trade list.
// Flat/degenerate series yield 0.0 for ratio metrics instead of NaN or division by zero.
[[nodiscard]] Metrics compute_metrics(const std::vector<EquityPoint>& equity_curve,
                                      const std::vector<ClosedTrade>& closed_trades,
                                      double initial_capital, const MetricsOptions& opts = {});

// Convenience overload computing metrics from a BacktestResult.
[[nodiscard]] Metrics compute_metrics(const BacktestResult& result,
                                      const MetricsOptions& opts = {});

}  // namespace qbt
