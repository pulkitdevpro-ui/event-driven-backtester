#include "qbt/portfolio.hpp"

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <stdexcept>

namespace qbt {

Portfolio::Portfolio(double initial_capital)
    : initial_capital_(initial_capital), cash_(initial_capital) {
    if (!is_finite_positive(initial_capital)) {
        throw std::invalid_argument("Portfolio initial_capital must be finite and > 0");
    }
}

void Portfolio::apply_fill(const Fill& fill) {
    if (fill.symbol.empty()) {
        throw std::invalid_argument("Fill symbol must not be empty");
    }
    if (fill.quantity <= 0) {
        throw std::invalid_argument("Fill quantity must be > 0");
    }
    if (!is_finite_positive(fill.price)) {
        throw std::invalid_argument("Fill price must be finite and > 0");
    }
    if (!std::isfinite(fill.commission) || fill.commission < 0.0) {
        throw std::invalid_argument("Fill commission must be finite and >= 0");
    }
    if (!std::isfinite(fill.slippage_cost) || fill.slippage_cost < 0.0) {
        throw std::invalid_argument("Fill slippage_cost must be finite and >= 0");
    }
    if (!is_valid_timestamp(fill.ts)) {
        throw std::invalid_argument("Fill timestamp is invalid");
    }

    const double fill_qty_d = static_cast<double>(fill.quantity);
    const double notional = fill_qty_d * fill.price;
    if (!std::isfinite(notional)) {
        throw std::overflow_error("Fill notional overflow for symbol " + fill.symbol);
    }
    const double next_cash =
        (fill.side == Side::Buy) ? cash_ - (notional + fill.commission)
                                 : cash_ + (notional - fill.commission);
    if (!std::isfinite(next_cash)) {
        throw std::overflow_error("Portfolio cash overflow for symbol " + fill.symbol);
    }

    const std::int64_t signed_qty = (fill.side == Side::Buy) ? fill.quantity : -fill.quantity;
    Position& pos = positions_[fill.symbol];
    if (pos.symbol.empty()) {
        pos.symbol = fill.symbol;
    }

    // Check signed share count before mutating cash or accounting state.
    const auto new_qty_opt = checked_add_i64(pos.quantity, signed_qty);
    if (!new_qty_opt.has_value()) {
        throw std::overflow_error("Position quantity overflow for symbol " + fill.symbol);
    }
    const std::int64_t old_qty = pos.quantity;
    const std::int64_t new_qty = *new_qty_opt;

    cash_ = next_cash;
    total_commission_ += fill.commission;
    pos.total_commission += fill.commission;
    last_prices_[fill.symbol] = fill.price;

    const bool same_direction =
        old_qty == 0 || (old_qty > 0 && signed_qty > 0) || (old_qty < 0 && signed_qty < 0);

    if (same_direction) {
        const double old_abs = std::abs(static_cast<double>(old_qty));
        const double new_abs = old_abs + fill_qty_d;
        pos.avg_price = (old_abs * pos.avg_price + fill_qty_d * fill.price) / new_abs;
        if (old_qty == 0) {
            pos.entry_ts = fill.ts;
        }
        pos.open_entry_commission += fill.commission;
        pos.quantity = new_qty;
        return;
    }

    // Compute magnitude in uint64_t so old_qty == INT64_MIN never triggers signed overflow UB.
    const std::uint64_t old_abs_u64 = (old_qty > 0)
                                          ? static_cast<std::uint64_t>(old_qty)
                                          : (0ULL - static_cast<std::uint64_t>(old_qty));
    const std::uint64_t fill_qty_u64 = static_cast<std::uint64_t>(fill.quantity);
    const std::int64_t close_qty = static_cast<std::int64_t>(std::min(old_abs_u64, fill_qty_u64));
    const double close_qty_d = static_cast<double>(close_qty);
    const double old_abs_d = static_cast<double>(old_abs_u64);

    const double gross_pnl = (old_qty > 0) ? (fill.price - pos.avg_price) * close_qty_d
                                           : (pos.avg_price - fill.price) * close_qty_d;
    const double entry_comm_share = pos.open_entry_commission * (close_qty_d / old_abs_d);
    const double exit_comm_share = fill.commission * (close_qty_d / fill_qty_d);
    const double round_trip_comm = entry_comm_share + exit_comm_share;

    ClosedTrade trade;
    trade.symbol = fill.symbol;
    trade.entry_side = (old_qty > 0) ? Side::Buy : Side::Sell;
    trade.quantity = close_qty;
    trade.entry_price = pos.avg_price;
    trade.exit_price = fill.price;
    trade.gross_pnl = gross_pnl;
    trade.commission = round_trip_comm;
    trade.net_pnl = gross_pnl - round_trip_comm;
    trade.entry_ts = pos.entry_ts;
    trade.exit_ts = fill.ts;
    closed_trades_.push_back(std::move(trade));

    realised_pnl_ += gross_pnl;
    pos.realised_pnl += gross_pnl;
    pos.open_entry_commission = std::max(0.0, pos.open_entry_commission - entry_comm_share);
    pos.quantity = new_qty;

    if (new_qty == 0) {
        pos.avg_price = 0.0;
        pos.entry_ts = 0;
        pos.open_entry_commission = 0.0;
    } else if ((old_qty > 0 && new_qty < 0) || (old_qty < 0 && new_qty > 0)) {
        // Flip across zero: leftover shares start a fresh position at the fill price.
        pos.avg_price = fill.price;
        pos.entry_ts = fill.ts;
        pos.open_entry_commission = std::max(0.0, fill.commission - exit_comm_share);
    }
}

void Portfolio::mark_to_market(const Bar& bar) {
    if (bar.symbol.empty() || !is_finite_positive(bar.close)) {
        throw std::invalid_argument("Invalid bar supplied to Portfolio::mark_to_market");
    }
    last_prices_[bar.symbol] = bar.close;
}

void Portfolio::record_equity(Timestamp ts) {
    if (!is_valid_timestamp(ts)) {
        throw std::invalid_argument("Invalid timestamp supplied to Portfolio::record_equity");
    }
    const double mv = market_value();
    const double unrealised = unrealised_pnl();
    const EquityPoint point{
        ts,
        cash_,
        mv,
        realised_pnl_,
        unrealised,
        total_commission_,
        cash_ + mv,
    };
    if (!equity_curve_.empty() && equity_curve_.back().ts == ts) {
        equity_curve_.back() = point;
    } else {
        equity_curve_.push_back(point);
    }
}

void Portfolio::reset() {
    cash_ = initial_capital_;
    realised_pnl_ = 0.0;
    total_commission_ = 0.0;
    positions_.clear();
    last_prices_.clear();
    closed_trades_.clear();
    equity_curve_.clear();
}

double Portfolio::initial_capital() const noexcept {
    return initial_capital_;
}

double Portfolio::cash() const noexcept {
    return cash_;
}

double Portfolio::market_value() const noexcept {
    double total = 0.0;
    for (const auto& [symbol, pos] : positions_) {
        if (pos.quantity == 0) {
            continue;
        }
        const auto price_it = last_prices_.find(symbol);
        const double mark = (price_it != last_prices_.end()) ? price_it->second : pos.avg_price;
        total += static_cast<double>(pos.quantity) * mark;
    }
    return total;
}

double Portfolio::realised_pnl() const noexcept {
    return realised_pnl_;
}

double Portfolio::unrealised_pnl() const noexcept {
    double total = 0.0;
    for (const auto& [symbol, pos] : positions_) {
        if (pos.quantity == 0) {
            continue;
        }
        const auto price_it = last_prices_.find(symbol);
        const double mark = (price_it != last_prices_.end()) ? price_it->second : pos.avg_price;
        total += static_cast<double>(pos.quantity) * (mark - pos.avg_price);
    }
    return total;
}

double Portfolio::total_commission() const noexcept {
    return total_commission_;
}

double Portfolio::equity() const noexcept {
    return cash_ + market_value();
}

std::int64_t Portfolio::position_quantity(const std::string& symbol) const {
    const auto it = positions_.find(symbol);
    return (it == positions_.end()) ? 0 : it->second.quantity;
}

const Position* Portfolio::position(const std::string& symbol) const {
    const auto it = positions_.find(symbol);
    return (it == positions_.end()) ? nullptr : &it->second;
}

std::optional<double> Portfolio::last_price(const std::string& symbol) const {
    const auto it = last_prices_.find(symbol);
    if (it == last_prices_.end()) {
        return std::nullopt;
    }
    return it->second;
}

const std::map<std::string, Position>& Portfolio::positions() const noexcept {
    return positions_;
}

const std::vector<ClosedTrade>& Portfolio::closed_trades() const noexcept {
    return closed_trades_;
}

const std::vector<EquityPoint>& Portfolio::equity_curve() const noexcept {
    return equity_curve_;
}

}  // namespace qbt
