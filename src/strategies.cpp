#include "qbt/strategies.hpp"

#include <cmath>
#include <stdexcept>

namespace qbt {

BuyAndHold::BuyAndHold(double weight) : weight_(weight) {
    if (!is_finite_positive(weight_)) {
        throw std::invalid_argument("BuyAndHold weight must be finite and > 0");
    }
}

void BuyAndHold::on_start(Context&) {
    entered_.clear();
}

void BuyAndHold::on_bar(const Bar& bar, Context& ctx) {
    if (entered_.contains(bar.symbol)) {
        return;
    }
    entered_.insert(bar.symbol);
    ctx.emit_signal(bar.symbol, weight_);
    (void)ctx.order_target_percent(bar.symbol, weight_);
}

SmaCrossover::SmaCrossover(std::size_t fast_period, std::size_t slow_period, double weight,
                           bool allow_short)
    : fast_period_(fast_period),
      slow_period_(slow_period),
      weight_(weight),
      allow_short_(allow_short) {
    if (fast_period_ == 0 || slow_period_ == 0) {
        throw std::invalid_argument("SmaCrossover periods must be > 0");
    }
    if (fast_period_ >= slow_period_) {
        throw std::invalid_argument("SmaCrossover fast period must be < slow period");
    }
    if (!is_finite_positive(weight_)) {
        throw std::invalid_argument("SmaCrossover weight must be finite and > 0");
    }
}

void SmaCrossover::on_start(Context&) {
    states_.clear();
}

void SmaCrossover::on_bar(const Bar& bar, Context& ctx) {
    auto [it, inserted] = states_.try_emplace(bar.symbol, fast_period_, slow_period_);
    (void)inserted;
    SymbolState& state = it->second;

    state.fast.update(bar.close);
    state.slow.update(bar.close);
    if (!state.fast.ready() || !state.slow.ready()) {
        return;
    }

    const double fast_val = *state.fast.value();
    const double slow_val = *state.slow.value();
    int target_regime = state.regime;
    if (fast_val > slow_val) {
        target_regime = 1;
    } else if (fast_val < slow_val) {
        target_regime = allow_short_ ? -1 : 0;
    }

    if (target_regime == state.regime) {
        return;
    }
    if (target_regime != 0 && ctx.equity() <= 0.0) {
        return;
    }
    state.regime = target_regime;
    const double target_weight = static_cast<double>(target_regime) * weight_;
    ctx.emit_signal(bar.symbol, target_weight);
    (void)ctx.order_target_percent(bar.symbol, target_weight);
}

ZScoreMeanReversion::ZScoreMeanReversion(std::size_t window, double entry_z, double exit_z,
                                         bool allow_short, double weight)
    : window_(window),
      entry_z_(entry_z),
      exit_z_(exit_z),
      allow_short_(allow_short),
      weight_(weight) {
    if (window_ < 2) {
        throw std::invalid_argument("ZScoreMeanReversion window must be >= 2");
    }
    if (!std::isfinite(entry_z_) || entry_z_ <= 0.0) {
        throw std::invalid_argument("ZScoreMeanReversion entry_z must be finite and > 0");
    }
    // By Samuelson's inequality, sample |z| over window N cannot exceed (N-1)/sqrt(N).
    const double n_d = static_cast<double>(window_);
    const double max_sample_z = (n_d - 1.0) / std::sqrt(n_d);
    if (entry_z_ >= max_sample_z) {
        throw std::invalid_argument(
            "ZScoreMeanReversion entry_z is unreachable: must be < (window - 1) / sqrt(window) = " +
            std::to_string(max_sample_z));
    }
    if (!std::isfinite(exit_z_) || exit_z_ < 0.0 || exit_z_ >= entry_z_) {
        throw std::invalid_argument(
            "ZScoreMeanReversion exit_z must be finite, >= 0, and < entry_z");
    }
    if (!is_finite_positive(weight_)) {
        throw std::invalid_argument("ZScoreMeanReversion weight must be finite and > 0");
    }
}

void ZScoreMeanReversion::on_start(Context&) {
    states_.clear();
}

void ZScoreMeanReversion::on_bar(const Bar& bar, Context& ctx) {
    auto [it, inserted] = states_.try_emplace(bar.symbol, window_);
    (void)inserted;
    SymbolState& state = it->second;

    state.stats.update(bar.close);
    if (!state.stats.ready()) {
        return;
    }
    const auto z_opt = state.stats.zscore();
    if (!z_opt.has_value()) {
        return;
    }
    const double z = *z_opt;

    int target_regime = state.regime;
    if (state.regime == 0) {
        if (z <= -entry_z_) {
            target_regime = 1;
        } else if (allow_short_ && z >= entry_z_) {
            target_regime = -1;
        }
    } else if (state.regime == 1) {
        if (z >= -exit_z_) {
            target_regime = 0;
        }
    } else if (state.regime == -1) {
        if (z <= exit_z_) {
            target_regime = 0;
        }
    }

    if (target_regime == state.regime) {
        return;
    }
    if (target_regime != 0 && ctx.equity() <= 0.0) {
        return;
    }
    state.regime = target_regime;
    const double target_weight = static_cast<double>(target_regime) * weight_;
    ctx.emit_signal(bar.symbol, target_weight);
    (void)ctx.order_target_percent(bar.symbol, target_weight);
}

}  // namespace qbt
