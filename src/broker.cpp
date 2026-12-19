#include "qbt/broker.hpp"

#include <algorithm>
#include <cmath>
#include <stdexcept>

namespace qbt {

void CostModel::validate() const {
    auto check_non_neg = [](double v, const char* name) {
        if (!std::isfinite(v) || v < 0.0) {
            throw std::invalid_argument(std::string("CostModel ") + name +
                                        " must be finite and >= 0");
        }
    };
    check_non_neg(commission_per_share, "commission_per_share");
    check_non_neg(commission_bps, "commission_bps");
    check_non_neg(min_commission, "min_commission");
    check_non_neg(slippage_bps, "slippage_bps");
    if (slippage_bps >= 10000.0) {
        throw std::invalid_argument("CostModel slippage_bps must be < 10000");
    }
}

double CostModel::compute_commission(std::int64_t quantity, double exec_price) const {
    if (quantity <= 0 || !is_finite_positive(exec_price)) {
        throw std::invalid_argument("Invalid fill arguments for commission calculation");
    }
    const double qty = static_cast<double>(quantity);
    const double notional = qty * exec_price;
    if (!std::isfinite(notional)) {
        throw std::overflow_error("Order notional overflow during commission calculation");
    }
    const double computed = qty * commission_per_share + notional * (commission_bps / 10000.0);
    if (!std::isfinite(computed)) {
        throw std::overflow_error("Commission calculation overflow");
    }
    if (computed <= 0.0 && min_commission <= 0.0) {
        return 0.0;
    }
    return std::max(min_commission, computed);
}

double CostModel::apply_slippage(double reference_price, Side side) const {
    if (!is_finite_positive(reference_price)) {
        throw std::invalid_argument("Reference price must be finite and > 0");
    }
    const double frac = slippage_bps / 10000.0;
    const double adjusted =
        (side == Side::Buy) ? reference_price * (1.0 + frac) : reference_price * (1.0 - frac);
    if (!is_finite_positive(adjusted)) {
        throw std::runtime_error("Slippage produced a non-positive execution price");
    }
    return adjusted;
}

SimulatedBroker::SimulatedBroker(CostModel cost_model) : cost_model_(cost_model) {
    cost_model_.validate();
}

OrderId SimulatedBroker::allocate_order_id() noexcept {
    return next_order_id_++;
}

void SimulatedBroker::enqueue_order(Order order) {
    if (order.id == 0) {
        throw std::invalid_argument("Order id must be > 0");
    }
    if (order.symbol.empty()) {
        throw std::invalid_argument("Order symbol must not be empty");
    }
    if (order.quantity <= 0) {
        throw std::invalid_argument("Order quantity must be > 0");
    }
    if (!is_valid_timestamp(order.submitted_ts)) {
        throw std::invalid_argument("Order submitted_ts is not a valid timestamp");
    }
    if (order.type == OrderType::Limit && !is_finite_positive(order.limit_price)) {
        throw std::invalid_argument("Limit order price must be finite and > 0");
    }
    const auto dup = std::find_if(open_orders_.begin(), open_orders_.end(),
                                  [id = order.id](const Order& o) { return o.id == id; });
    if (dup != open_orders_.end()) {
        throw std::invalid_argument("Duplicate open order id: " + std::to_string(order.id));
    }
    if (order.type == OrderType::Market) {
        order.limit_price = 0.0;
    }
    open_orders_.push_back(std::move(order));
}

OrderId SimulatedBroker::submit_order(const std::string& symbol, Side side, OrderType type,
                                      std::int64_t quantity, Timestamp submitted_ts,
                                      double limit_price) {
    const OrderId id = allocate_order_id();
    Order order;
    order.id = id;
    order.symbol = symbol;
    order.side = side;
    order.type = type;
    order.quantity = quantity;
    order.limit_price = (type == OrderType::Limit) ? limit_price : 0.0;
    order.submitted_ts = submitted_ts;
    enqueue_order(std::move(order));
    return id;
}

bool SimulatedBroker::cancel_order(OrderId order_id) {
    const auto it = std::find_if(open_orders_.begin(), open_orders_.end(),
                                 [order_id](const Order& o) { return o.id == order_id; });
    if (it == open_orders_.end()) {
        return false;
    }
    open_orders_.erase(it);
    return true;
}

std::size_t SimulatedBroker::cancel_all(const std::string& symbol) {
    if (symbol.empty()) {
        const std::size_t removed = open_orders_.size();
        open_orders_.clear();
        return removed;
    }
    const auto old_size = open_orders_.size();
    open_orders_.erase(
        std::remove_if(open_orders_.begin(), open_orders_.end(),
                       [&symbol](const Order& o) { return o.symbol == symbol; }),
        open_orders_.end());
    return old_size - open_orders_.size();
}

std::vector<Fill> SimulatedBroker::process_bar(const Bar& bar) {
    std::string reason;
    if (!is_valid_bar(bar, &reason)) {
        throw std::invalid_argument("Broker received invalid bar: " + reason);
    }

    std::vector<Fill> fills;
    std::vector<Order> remaining;
    remaining.reserve(open_orders_.size());

    for (Order& order : open_orders_) {
        // Strict inequality guarantees an order decided on bar t can never fill on bar t
        // (nor on another symbol's bar sharing the same timestamp). Zero-volume bars are
        // treated as non-tradable/halted so orders wait for the next active bar.
        if (order.symbol != bar.symbol || bar.ts <= order.submitted_ts || bar.volume <= 0.0) {
            remaining.push_back(std::move(order));
            continue;
        }

        bool should_fill = false;
        double exec_price = 0.0;
        double slippage_cost = 0.0;

        if (order.type == OrderType::Market) {
            should_fill = true;
            exec_price = cost_model_.apply_slippage(bar.open, order.side);
            slippage_cost = std::abs(exec_price - bar.open) * static_cast<double>(order.quantity);
        } else {
            // Limit orders protect against adverse fills past limit_price; no extra slippage
            // is applied beyond the limit fill rule.
            if (order.side == Side::Buy && bar.low <= order.limit_price) {
                should_fill = true;
                exec_price = std::min(bar.open, order.limit_price);
            } else if (order.side == Side::Sell && bar.high >= order.limit_price) {
                should_fill = true;
                exec_price = std::max(bar.open, order.limit_price);
            }
        }

        if (!should_fill) {
            remaining.push_back(std::move(order));
            continue;
        }

        const double commission = cost_model_.compute_commission(order.quantity, exec_price);
        Fill fill;
        fill.order_id = order.id;
        fill.symbol = order.symbol;
        fill.side = order.side;
        fill.quantity = order.quantity;
        fill.price = exec_price;
        fill.commission = commission;
        fill.slippage_cost = slippage_cost;
        fill.ts = bar.ts;
        fills.push_back(std::move(fill));
    }

    open_orders_ = std::move(remaining);
    return fills;
}

const std::vector<Order>& SimulatedBroker::open_orders() const noexcept {
    return open_orders_;
}

std::int64_t SimulatedBroker::open_order_quantity(const std::string& symbol) const {
    std::int64_t net = 0;
    for (const Order& order : open_orders_) {
        if (order.symbol != symbol) {
            continue;
        }
        const std::int64_t signed_qty = (order.side == Side::Buy) ? order.quantity : -order.quantity;
        const auto updated = checked_add_i64(net, signed_qty);
        if (!updated.has_value()) {
            throw std::overflow_error("Open order quantity overflow for symbol " + symbol);
        }
        net = *updated;
    }
    return net;
}

const CostModel& SimulatedBroker::cost_model() const noexcept {
    return cost_model_;
}

void SimulatedBroker::reset() noexcept {
    open_orders_.clear();
    next_order_id_ = 1;
}

}  // namespace qbt
