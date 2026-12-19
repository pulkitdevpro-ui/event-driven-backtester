#include "qbt/metrics.hpp"

#include <algorithm>
#include <cmath>
#include <limits>
#include <stdexcept>

namespace qbt {

Metrics compute_metrics(const std::vector<EquityPoint>& equity_curve,
                        const std::vector<ClosedTrade>& closed_trades, double initial_capital,
                        const MetricsOptions& opts) {
    if (!is_finite_positive(initial_capital)) {
        throw std::invalid_argument("Metrics initial_capital must be finite and > 0");
    }
    if (!is_finite_positive(opts.periods_per_year)) {
        throw std::invalid_argument("Metrics periods_per_year must be finite and > 0");
    }
    if (!std::isfinite(opts.risk_free_rate)) {
        throw std::invalid_argument("Metrics risk_free_rate must be finite");
    }

    Metrics m;
    m.initial_capital = initial_capital;
    m.final_equity = equity_curve.empty() ? initial_capital : equity_curve.back().equity;
    if (!equity_curve.empty()) {
        m.total_commission = equity_curve.back().total_commission;
    } else {
        double comm_sum = 0.0;
        for (const ClosedTrade& trade : closed_trades) {
            comm_sum += trade.commission;
        }
        m.total_commission = comm_sum;
    }
    m.total_return = (m.final_equity / initial_capital) - 1.0;

    // Trade-level statistics use net P&L (after allocated entry + exit commissions).
    m.trade_count = closed_trades.size();
    if (!closed_trades.empty()) {
        double gross_profit = 0.0;
        double gross_loss = 0.0;
        double sum_net = 0.0;
        for (const ClosedTrade& trade : closed_trades) {
            sum_net += trade.net_pnl;
            if (trade.net_pnl > 0.0) {
                ++m.winning_trades;
                gross_profit += trade.net_pnl;
            } else if (trade.net_pnl < 0.0) {
                ++m.losing_trades;
                gross_loss += -trade.net_pnl;
            }
        }
        m.win_rate = static_cast<double>(m.winning_trades) / static_cast<double>(m.trade_count);
        m.average_trade_pnl = sum_net / static_cast<double>(m.trade_count);
        if (gross_loss > 0.0) {
            m.profit_factor = gross_profit / gross_loss;
        } else if (gross_profit > 0.0) {
            m.profit_factor = std::numeric_limits<double>::infinity();
        } else {
            m.profit_factor = 0.0;
        }
    }

    if (equity_curve.empty()) {
        return m;
    }

    // Drawdown and underwater duration across consecutive equity snapshots.
    double peak = std::max(initial_capital, equity_curve.front().equity);
    std::size_t current_duration = 0;
    for (const EquityPoint& pt : equity_curve) {
        if (pt.equity >= peak) {
            peak = pt.equity;
            current_duration = 0;
        } else {
            ++current_duration;
            if (current_duration > m.max_drawdown_duration) {
                m.max_drawdown_duration = current_duration;
            }
            if (peak > 0.0) {
                const double dd = (peak - pt.equity) / peak;
                if (dd > m.max_drawdown) {
                    m.max_drawdown = dd;
                }
            }
        }
    }

    if (equity_curve.size() < 2) {
        return m;
    }

    // Simple periodic returns across consecutive equity points.
    std::vector<double> returns;
    returns.reserve(equity_curve.size() - 1);
    for (std::size_t i = 1; i < equity_curve.size(); ++i) {
        const double prev_eq = equity_curve[i - 1].equity;
        const double cur_eq = equity_curve[i].equity;
        if (!std::isfinite(prev_eq) || !std::isfinite(cur_eq)) {
            returns.push_back(0.0);
        } else if (prev_eq <= 0.0) {
            returns.push_back(0.0);
        } else if (cur_eq <= 0.0) {
            returns.push_back(-1.0);
        } else {
            returns.push_back((cur_eq / prev_eq) - 1.0);
        }
    }

    const std::size_t n = returns.size();
    const double n_d = static_cast<double>(n);
    const double years = n_d / opts.periods_per_year;
    const double start_eq = equity_curve.front().equity;
    if (years > 0.0) {
        if (start_eq <= 0.0 || m.final_equity <= 0.0) {
            m.cagr = (m.final_equity <= 0.0) ? -1.0 : 0.0;
        } else {
            m.cagr = std::pow(m.final_equity / start_eq, 1.0 / years) - 1.0;
        }
    }

    double sum_r = 0.0;
    for (double r : returns) {
        sum_r += r;
    }
    const double mean_r = sum_r / n_d;
    const double rf_per_period = opts.risk_free_rate / opts.periods_per_year;
    const double mean_excess = mean_r - rf_per_period;
    const double ann_factor = std::sqrt(opts.periods_per_year);

    if (n >= 2) {
        double ss = 0.0;
        for (double r : returns) {
            const double d = r - mean_r;
            ss += d * d;
        }
        const double sd = std::sqrt(ss / static_cast<double>(n - 1));
        m.annualized_volatility = sd * ann_factor;
        if (sd > 1e-12) {
            m.sharpe_ratio = (mean_excess / sd) * ann_factor;
        }
    }

    // Target downside deviation uses all N periods so sparse negative returns remain well-scaled.
    double downside_ss = 0.0;
    for (double r : returns) {
        const double excess = r - rf_per_period;
        if (excess < 0.0) {
            downside_ss += excess * excess;
        }
    }
    const double downside_dev = std::sqrt(downside_ss / n_d);
    if (downside_dev > 1e-12) {
        m.sortino_ratio = (mean_excess / downside_dev) * ann_factor;
    }

    if (m.max_drawdown > 1e-12) {
        m.calmar_ratio = m.cagr / m.max_drawdown;
    }
    return m;
}

Metrics compute_metrics(const BacktestResult& result, const MetricsOptions& opts) {
    Metrics m =
        compute_metrics(result.equity_curve, result.closed_trades, result.initial_capital, opts);
    m.total_commission = result.total_commission;
    m.total_slippage = result.total_slippage;
    return m;
}

}  // namespace qbt
