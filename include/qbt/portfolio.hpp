#pragma once

#include "qbt/types.hpp"

#include <cstdint>
#include <map>
#include <optional>
#include <string>
#include <vector>

namespace qbt {

// Open or flat per-symbol inventory tracked with signed share counts (+long, -short).
struct Position {
    std::string symbol;
    std::int64_t quantity = 0;
    double avg_price = 0.0;
    double realised_pnl = 0.0;
    double total_commission = 0.0;
    Timestamp entry_ts = 0;
    double open_entry_commission = 0.0;
};

// Completed round-trip leg produced whenever a position is partially or fully closed.
struct ClosedTrade {
    std::string symbol;
    Side entry_side = Side::Buy;
    std::int64_t quantity = 0;
    double entry_price = 0.0;
    double exit_price = 0.0;
    double gross_pnl = 0.0;
    double commission = 0.0;
    double net_pnl = 0.0;
    Timestamp entry_ts = 0;
    Timestamp exit_ts = 0;
};

// Point-in-time account valuation recorded at the end of each unique bar timestamp.
struct EquityPoint {
    Timestamp ts = 0;
    double cash = 0.0;
    double market_value = 0.0;
    double realised_pnl = 0.0;
    double unrealised_pnl = 0.0;
    double total_commission = 0.0;
    double equity = 0.0;
};

// Maintains cash, positions, P&L, closed trades, and equity snapshots while preserving
// the invariant: equity == initial_capital + realised_pnl + unrealised_pnl - total_commission.
class Portfolio {
public:
    explicit Portfolio(double initial_capital);

    // Updates cash, average entry cost, realised P&L, and closed trades from an executed fill.
    void apply_fill(const Fill& fill);

    // Updates the mark-to-market price for bar.symbol using bar.close.
    void mark_to_market(const Bar& bar);

    // Records or refreshes the end-of-timestamp equity snapshot.
    void record_equity(Timestamp ts);

    // Restores the portfolio to its starting cash with no positions, trades, or history.
    void reset();

    [[nodiscard]] double initial_capital() const noexcept;
    [[nodiscard]] double cash() const noexcept;
    [[nodiscard]] double market_value() const noexcept;
    [[nodiscard]] double realised_pnl() const noexcept;
    [[nodiscard]] double unrealised_pnl() const noexcept;
    [[nodiscard]] double total_commission() const noexcept;
    [[nodiscard]] double equity() const noexcept;

    // Signed share count currently held for symbol (0 if never traded or flat).
    [[nodiscard]] std::int64_t position_quantity(const std::string& symbol) const;

    // Full position record if symbol has ever been traded.
    [[nodiscard]] const Position* position(const std::string& symbol) const;

    // Most recent mark price seen for symbol, if any.
    [[nodiscard]] std::optional<double> last_price(const std::string& symbol) const;

    [[nodiscard]] const std::map<std::string, Position>& positions() const noexcept;
    [[nodiscard]] const std::vector<ClosedTrade>& closed_trades() const noexcept;
    [[nodiscard]] const std::vector<EquityPoint>& equity_curve() const noexcept;

private:
    double initial_capital_;
    double cash_;
    double realised_pnl_ = 0.0;
    double total_commission_ = 0.0;
    std::map<std::string, Position> positions_;
    std::map<std::string, double> last_prices_;
    std::vector<ClosedTrade> closed_trades_;
    std::vector<EquityPoint> equity_curve_;
};

}  // namespace qbt
