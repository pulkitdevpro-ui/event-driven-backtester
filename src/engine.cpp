#include "qbt/engine.hpp"

#include <cmath>
#include <limits>
#include <map>
#include <set>
#include <stdexcept>
#include <variant>

namespace qbt {
namespace {

class EngineContext final : public Context {
public:
    EngineContext(SimulatedBroker& broker, Portfolio& portfolio, EventQueue& queue)
        : broker_(broker), portfolio_(portfolio), queue_(queue) {}

    void set_now(Timestamp ts) noexcept { current_ts_ = ts; }

    void set_post_run(bool post_run) noexcept { post_run_ = post_run; }

    void note_order_routed(const Order& order) {
        pending_ids_.erase(order.id);
        const std::int64_t signed_qty = (order.side == Side::Buy) ? order.quantity : -order.quantity;
        auto it = pending_qty_.find(order.symbol);
        if (it == pending_qty_.end()) {
            return;
        }
        const auto updated = checked_sub_i64(it->second, signed_qty);
        if (!updated.has_value() || *updated == 0) {
            pending_qty_.erase(it);
        } else {
            it->second = *updated;
        }
    }

    [[nodiscard]] bool is_cancelled_before_routing(OrderId id) {
        const auto it = cancelled_pending_ids_.find(id);
        if (it == cancelled_pending_ids_.end()) {
            return false;
        }
        cancelled_pending_ids_.erase(it);
        return true;
    }

    [[nodiscard]] Timestamp now() const noexcept override { return current_ts_; }

    [[nodiscard]] std::int64_t position(const std::string& symbol) const override {
        return portfolio_.position_quantity(symbol);
    }

    [[nodiscard]] double cash() const noexcept override { return portfolio_.cash(); }

    [[nodiscard]] double equity() const noexcept override { return portfolio_.equity(); }

    [[nodiscard]] std::optional<double> last_price(const std::string& symbol) const override {
        return portfolio_.last_price(symbol);
    }

    [[nodiscard]] std::int64_t open_order_quantity(const std::string& symbol) const override {
        const std::int64_t working = broker_.open_order_quantity(symbol);
        const auto it = pending_qty_.find(symbol);
        const std::int64_t queued = (it == pending_qty_.end()) ? 0 : it->second;
        const auto total = checked_add_i64(working, queued);
        if (!total.has_value()) {
            throw std::overflow_error("Open order quantity overflow for symbol " + symbol);
        }
        return *total;
    }

    OrderId submit_market(const std::string& symbol, Side side, std::int64_t quantity) override {
        return enqueue_order_event(symbol, side, OrderType::Market, quantity, 0.0);
    }

    OrderId submit_limit(const std::string& symbol, Side side, std::int64_t quantity,
                         double limit_price) override {
        return enqueue_order_event(symbol, side, OrderType::Limit, quantity, limit_price);
    }

    bool cancel(OrderId order_id) override {
        if (broker_.cancel_order(order_id)) {
            return true;
        }
        const auto it = pending_ids_.find(order_id);
        if (it == pending_ids_.end()) {
            return false;
        }
        const std::string sym = it->second.first;
        const std::int64_t signed_qty = it->second.second;
        pending_ids_.erase(it);
        cancelled_pending_ids_.insert(order_id);
        auto qit = pending_qty_.find(sym);
        if (qit != pending_qty_.end()) {
            const auto updated = checked_sub_i64(qit->second, signed_qty);
            if (!updated.has_value() || *updated == 0) {
                pending_qty_.erase(qit);
            } else {
                qit->second = *updated;
            }
        }
        return true;
    }

    void emit_signal(const std::string& symbol, double target_weight) override {
        if (symbol.empty()) {
            throw std::invalid_argument("Signal symbol must not be empty");
        }
        if (!std::isfinite(target_weight)) {
            throw std::invalid_argument("Signal target_weight must be finite");
        }
        queue_.push(SignalEvent{current_ts_, symbol, target_weight});
    }

    std::optional<OrderId> order_target_percent(const std::string& symbol,
                                                double target_percent) override {
        if (symbol.empty()) {
            throw std::invalid_argument("Target order symbol must not be empty");
        }
        if (!std::isfinite(target_percent)) {
            throw std::invalid_argument("Target percent must be finite");
        }
        const auto price = last_price(symbol);
        if (!price.has_value() || !is_finite_positive(*price)) {
            return std::nullopt;
        }
        const double eq = equity();
        // Never multiply non-positive equity by a non-zero target weight (would flip long->short).
        if (target_percent != 0.0 && (!std::isfinite(eq) || eq <= 0.0)) {
            return std::nullopt;
        }
        const double target_notional = (target_percent == 0.0) ? 0.0 : (eq * target_percent);
        const double raw_shares = std::trunc(target_notional / *price);
        constexpr double kMaxSafeShares = 9.0e15;  // keeps double->int64_t conversion exact
        if (!std::isfinite(raw_shares) || std::abs(raw_shares) > kMaxSafeShares) {
            throw std::overflow_error("Computed target share count exceeds safe range");
        }
        const std::int64_t target_qty = static_cast<std::int64_t>(raw_shares);
        const auto current_effective = checked_add_i64(position(symbol), open_order_quantity(symbol));
        if (!current_effective.has_value()) {
            throw std::overflow_error("Effective position overflow for symbol " + symbol);
        }
        const auto delta = checked_sub_i64(target_qty, *current_effective);
        if (!delta.has_value()) {
            throw std::overflow_error("Order delta overflow for symbol " + symbol);
        }
        if (*delta == 0) {
            return std::nullopt;
        }
        if (*delta > 0) {
            return submit_market(symbol, Side::Buy, *delta);
        }
        if (*delta == std::numeric_limits<std::int64_t>::min()) {
            throw std::overflow_error("Order delta magnitude overflow for symbol " + symbol);
        }
        return submit_market(symbol, Side::Sell, -(*delta));
    }

private:
    OrderId enqueue_order_event(const std::string& symbol, Side side, OrderType type,
                                std::int64_t quantity, double limit_price) {
        if (post_run_) {
            throw std::logic_error("Cannot submit orders inside on_end()");
        }
        if (symbol.empty()) {
            throw std::invalid_argument("Order symbol must not be empty");
        }
        if (quantity <= 0) {
            throw std::invalid_argument("Order quantity must be > 0");
        }
        if (!is_valid_timestamp(current_ts_)) {
            throw std::logic_error("Cannot submit orders without an active bar timestamp");
        }
        if (type == OrderType::Limit && !is_finite_positive(limit_price)) {
            throw std::invalid_argument("Limit order price must be finite and > 0");
        }

        const std::int64_t signed_qty = (side == Side::Buy) ? quantity : -quantity;
        const auto updated = checked_add_i64(pending_qty_[symbol], signed_qty);
        if (!updated.has_value()) {
            throw std::overflow_error("Pending order quantity overflow for symbol " + symbol);
        }
        pending_qty_[symbol] = *updated;

        const OrderId id = broker_.allocate_order_id();
        Order order;
        order.id = id;
        order.symbol = symbol;
        order.side = side;
        order.type = type;
        order.quantity = quantity;
        order.limit_price = (type == OrderType::Limit) ? limit_price : 0.0;
        order.submitted_ts = current_ts_;

        pending_ids_[id] = {symbol, signed_qty};
        queue_.push(OrderEvent{std::move(order)});
        return id;
    }

    SimulatedBroker& broker_;
    Portfolio& portfolio_;
    EventQueue& queue_;
    Timestamp current_ts_ = 0;
    bool post_run_ = false;
    std::map<std::string, std::int64_t> pending_qty_;
    std::map<OrderId, std::pair<std::string, std::int64_t>> pending_ids_;
    std::set<OrderId> cancelled_pending_ids_;
};

}  // namespace

Engine::Engine(EngineConfig config) : config_(config) {
    if (!is_finite_positive(config_.initial_capital)) {
        throw std::invalid_argument("Engine initial_capital must be finite and > 0");
    }
    config_.cost_model.validate();
}

BacktestResult Engine::run(HistoricalFeed& feed, Strategy& strategy) {
    feed.reset();

    SimulatedBroker broker(config_.cost_model);
    Portfolio portfolio(config_.initial_capital);
    EventQueue queue;
    EngineContext ctx(broker, portfolio, queue);

    BacktestResult result;
    result.initial_capital = config_.initial_capital;

    strategy.on_start(ctx);

    bool has_prev_ts = false;
    Timestamp prev_ts = 0;

    auto dispatch_event = [&](Event& event) {
        ++result.events_processed;
        std::visit(
            [&](auto&& ev) {
                using T = std::decay_t<decltype(ev)>;
                if constexpr (std::is_same_v<T, MarketEvent>) {
                    ctx.set_now(ev.bar.ts);
                    // 1. Evaluate working orders submitted strictly before this timestamp.
                    std::vector<Fill> fills = broker.process_bar(ev.bar);
                    // 2. Apply fills immediately so position/cash reflect executions before on_bar.
                    for (Fill& fill : fills) {
                        portfolio.apply_fill(fill);
                        result.total_slippage += fill.slippage_cost;
                        ++result.fills_count;
                        result.fills.push_back(fill);
                        queue.push(FillEvent{std::move(fill)});
                    }
                    // Drain FillEvents and any resulting OrderEvents before marking & calling on_bar.
                    while (!queue.empty()) {
                        Event inner = queue.pop();
                        if (std::holds_alternative<FillEvent>(inner)) {
                            ++result.events_processed;
                            strategy.on_fill(std::get<FillEvent>(inner).fill, ctx);
                        } else if (std::holds_alternative<OrderEvent>(inner)) {
                            ++result.events_processed;
                            Order& ord = std::get<OrderEvent>(inner).order;
                            if (!ctx.is_cancelled_before_routing(ord.id)) {
                                ctx.note_order_routed(ord);
                                broker.enqueue_order(std::move(ord));
                            }
                        } else {
                            ++result.events_processed;
                            ++result.signals_count;
                        }
                    }
                    // 3. Mark the bar's close and invoke strategy logic.
                    portfolio.mark_to_market(ev.bar);
                    strategy.on_bar(ev.bar, ctx);
                    ++result.bars_processed;
                } else if constexpr (std::is_same_v<T, SignalEvent>) {
                    ++result.signals_count;
                } else if constexpr (std::is_same_v<T, OrderEvent>) {
                    // 4. Route orders generated by on_bar into the broker for future bars only.
                    if (!ctx.is_cancelled_before_routing(ev.order.id)) {
                        ctx.note_order_routed(ev.order);
                        broker.enqueue_order(std::move(ev.order));
                    }
                } else if constexpr (std::is_same_v<T, FillEvent>) {
                    strategy.on_fill(ev.fill, ctx);
                }
            },
            event);
    };

    while (feed.has_next()) {
        const Bar& bar = feed.next();
        if (has_prev_ts && bar.ts != prev_ts) {
            portfolio.record_equity(prev_ts);
        }
        has_prev_ts = true;
        prev_ts = bar.ts;

        queue.push(MarketEvent{bar});
        while (!queue.empty()) {
            Event ev = queue.pop();
            dispatch_event(ev);
        }
    }

    if (has_prev_ts) {
        portfolio.record_equity(prev_ts);
    }

    ctx.set_post_run(true);
    strategy.on_end(ctx);

    result.final_equity = portfolio.equity();
    result.total_commission = portfolio.total_commission();
    result.closed_trades = portfolio.closed_trades();
    result.equity_curve = portfolio.equity_curve();
    return result;
}

const EngineConfig& Engine::config() const noexcept {
    return config_;
}

}  // namespace qbt
