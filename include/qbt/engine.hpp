#pragma once

#include "qbt/broker.hpp"
#include "qbt/data_feed.hpp"
#include "qbt/events.hpp"
#include "qbt/portfolio.hpp"
#include "qbt/strategy.hpp"

#include <cstddef>
#include <vector>

namespace qbt {

// Configuration parameters controlling a single backtest simulation run.
struct EngineConfig {
    double initial_capital = 100000.0;
    CostModel cost_model{};
};

// Snapshot of simulation outputs and event counts returned by Engine::run.
struct BacktestResult {
    double initial_capital = 0.0;
    double final_equity = 0.0;
    double total_commission = 0.0;
    double total_slippage = 0.0;
    std::size_t bars_processed = 0;
    std::size_t fills_count = 0;
    std::size_t signals_count = 0;
    std::size_t events_processed = 0;
    std::vector<Fill> fills;
    std::vector<ClosedTrade> closed_trades;
    std::vector<EquityPoint> equity_curve;
};

// Event-driven simulation kernel enforcing strict bar order:
//   broker fills -> portfolio update & on_fill -> mark-to-market -> strategy on_bar
//   -> order events routed to broker -> end-of-timestamp equity snapshot.
class Engine {
public:
    explicit Engine(EngineConfig config = {});

    // Executes strategy over feed from the beginning and returns full accounting outputs.
    [[nodiscard]] BacktestResult run(HistoricalFeed& feed, Strategy& strategy);

    [[nodiscard]] const EngineConfig& config() const noexcept;

private:
    EngineConfig config_;
};

}  // namespace qbt
