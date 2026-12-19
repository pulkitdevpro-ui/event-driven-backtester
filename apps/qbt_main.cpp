#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <future>
#include <iomanip>
#include <iostream>
#include <limits>
#include <locale>
#include <memory>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

#include "qbt/data_feed.hpp"
#include "qbt/engine.hpp"
#include "qbt/metrics.hpp"
#include "qbt/strategies.hpp"

namespace {

constexpr std::size_t kMaxSweepCombos = 10000;

struct RangeSpec {
    std::size_t start = 0;
    std::size_t end = 0;
    std::size_t step = 0;
};

struct CommonOptions {
    std::vector<std::filesystem::path> data_paths;
    double capital = 100000.0;
    double weight = 1.0;
    bool weight_explicit = false;
    bool allow_short = false;
    qbt::CostModel cost{};
    qbt::MetricsOptions metrics_opts{};
    std::filesystem::path out_dir;
};

struct RunOptions {
    CommonOptions common{};
    std::string strategy = "sma";
    std::size_t fast = 20;
    std::size_t slow = 50;
    std::size_t window = 20;
    double entry_z = 2.0;
    double exit_z = 0.5;
};

struct SweepOptions {
    CommonOptions common{};
    RangeSpec fast_range{5, 50, 5};
    RangeSpec slow_range{20, 200, 10};
    std::size_t top_k = 10;
};

struct SweepEntry {
    std::size_t fast = 0;
    std::size_t slow = 0;
    qbt::Metrics metrics{};
};

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

bool is_strict_decimal(std::string_view s) noexcept {
    if (s.empty()) {
        return false;
    }
    std::size_t i = 0;
    if (s[i] == '+' || s[i] == '-') {
        ++i;
        if (i >= s.size()) {
            return false;
        }
    }
    bool has_digits = false;
    while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
        has_digits = true;
        ++i;
    }
    if (i < s.size() && s[i] == '.') {
        ++i;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            has_digits = true;
            ++i;
        }
    }
    if (!has_digits) {
        return false;
    }
    if (i < s.size() && (s[i] == 'e' || s[i] == 'E')) {
        ++i;
        if (i < s.size() && (s[i] == '+' || s[i] == '-')) {
            ++i;
        }
        bool has_exp_digits = false;
        while (i < s.size() && s[i] >= '0' && s[i] <= '9') {
            has_exp_digits = true;
            ++i;
        }
        if (!has_exp_digits) {
            return false;
        }
    }
    return i == s.size();
}

double parse_double_strict(std::string_view text, const char* flag) {
    if (text.empty()) {
        throw std::invalid_argument(std::string("Empty numeric value for ") + flag);
    }
    if (!is_strict_decimal(text)) {
        throw std::invalid_argument(std::string("Invalid finite decimal number for ") + flag +
                                    ": '" + std::string(text) + "'");
    }
    std::istringstream iss{std::string(text)};
    iss.imbue(std::locale::classic());
    double val = 0.0;
    iss >> val;
    if (iss.fail() || !iss.eof() || !std::isfinite(val)) {
        throw std::invalid_argument(std::string("Invalid finite decimal number for ") + flag +
                                    ": '" + std::string(text) + "'");
    }
    return val;
}

std::size_t parse_positive_size(std::string_view text, const char* flag) {
    if (text.empty()) {
        throw std::invalid_argument(std::string("Expected positive integer for ") + flag);
    }
    for (char ch : text) {
        if (ch < '0' || ch > '9') {
            throw std::invalid_argument(std::string("Expected positive integer for ") + flag);
        }
    }
    const std::string s(text);
    std::size_t idx = 0;
    std::uint64_t val = 0;
    try {
        val = std::stoull(s, &idx);
    } catch (const std::exception&) {
        throw std::invalid_argument(std::string("Invalid integer for ") + flag + ": '" + s + "'");
    }
    if (idx != s.size() || val == 0 || val > std::numeric_limits<std::size_t>::max()) {
        throw std::invalid_argument(std::string("Expected positive integer for ") + flag);
    }
    return static_cast<std::size_t>(val);
}

RangeSpec parse_range(std::string_view text, const char* flag) {
    const auto p1 = text.find(':');
    if (p1 == std::string_view::npos) {
        throw std::invalid_argument(std::string("Expected start:end:step for ") + flag);
    }
    const auto p2 = text.find(':', p1 + 1);
    if (p2 == std::string_view::npos || text.find(':', p2 + 1) != std::string_view::npos) {
        throw std::invalid_argument(std::string("Expected start:end:step for ") + flag);
    }
    RangeSpec spec;
    spec.start = parse_positive_size(text.substr(0, p1), flag);
    spec.end = parse_positive_size(text.substr(p1 + 1, p2 - p1 - 1), flag);
    spec.step = parse_positive_size(text.substr(p2 + 1), flag);
    if (spec.start > spec.end) {
        throw std::invalid_argument(std::string("Range start exceeds end for ") + flag);
    }
    return spec;
}

void split_data_arg(std::string_view text, std::vector<std::filesystem::path>& out) {
    std::size_t pos = 0;
    while (pos <= text.size()) {
        const auto comma = text.find(',', pos);
        const std::string_view item =
            (comma == std::string_view::npos) ? text.substr(pos) : text.substr(pos, comma - pos);
        if (item.empty()) {
            throw std::invalid_argument("Empty path entry in --data");
        }
        out.emplace_back(item);
        if (comma == std::string_view::npos) {
            break;
        }
        pos = comma + 1;
    }
}

bool has_parent_traversal(const std::filesystem::path& p) {
    for (const auto& part : p) {
        if (part == "..") {
            return true;
        }
    }
    return false;
}

bool path_part_equal(const std::filesystem::path& a, const std::filesystem::path& b) {
#ifdef _WIN32
    return to_lower_ascii(a.string()) == to_lower_ascii(b.string());
#else
    return a == b;
#endif
}

bool is_within_base(const std::filesystem::path& candidate, const std::filesystem::path& base) {
    auto c_it = candidate.begin();
    auto b_it = base.begin();
    for (; b_it != base.end(); ++b_it, ++c_it) {
        if (b_it->empty()) {
            break;
        }
        if (c_it == candidate.end() || !path_part_equal(*c_it, *b_it)) {
            return false;
        }
    }
    return true;
}

// Validates output directory against '..' traversal and symlink escapes out of cwd (for relative paths).
std::filesystem::path prepare_output_dir(const std::filesystem::path& raw_out) {
    if (raw_out.empty()) {
        return {};
    }
    if (has_parent_traversal(raw_out)) {
        throw std::invalid_argument("Output path must not contain '..' traversal segments");
    }
    const std::filesystem::path normalized = raw_out.lexically_normal();
    const std::filesystem::path cwd_canon =
        std::filesystem::weakly_canonical(std::filesystem::current_path());
    if (normalized.is_relative()) {
        const std::filesystem::path resolved =
            std::filesystem::weakly_canonical(cwd_canon / normalized);
        if (!is_within_base(resolved, cwd_canon)) {
            throw std::invalid_argument("Relative output path escapes current working directory");
        }
        std::filesystem::create_directories(resolved);
        return resolved;
    }
    const std::filesystem::path resolved = std::filesystem::weakly_canonical(normalized);
    std::filesystem::create_directories(resolved);
    return resolved;
}

std::filesystem::path safe_output_file(const std::filesystem::path& base_dir,
                                       const std::string& filename) {
    if (filename.empty() || filename.find('/') != std::string::npos ||
        filename.find('\\') != std::string::npos || filename == "." || filename == "..") {
        throw std::invalid_argument("Invalid output filename: " + filename);
    }
    const std::filesystem::path target = std::filesystem::weakly_canonical(base_dir / filename);
    if (!is_within_base(target, base_dir)) {
        throw std::invalid_argument("Output file escapes output directory: " + filename);
    }
    return target;
}

std::string_view require_value(int& i, int argc, char* argv[], const char* flag) {
    if (i + 1 >= argc) {
        throw std::invalid_argument(std::string("Missing value for ") + flag);
    }
    return std::string_view(argv[++i]);
}

bool parse_common_flag(int& i, int argc, char* argv[], std::string_view arg, CommonOptions& c) {
    if (arg == "--data") {
        split_data_arg(require_value(i, argc, argv, "--data"), c.data_paths);
    } else if (arg == "--capital") {
        c.capital = parse_double_strict(require_value(i, argc, argv, "--capital"), "--capital");
    } else if (arg == "--weight") {
        c.weight = parse_double_strict(require_value(i, argc, argv, "--weight"), "--weight");
        c.weight_explicit = true;
    } else if (arg == "--allow-short") {
        c.allow_short = true;
    } else if (arg == "--commission-bps") {
        c.cost.commission_bps =
            parse_double_strict(require_value(i, argc, argv, "--commission-bps"), "--commission-bps");
    } else if (arg == "--commission-per-share") {
        c.cost.commission_per_share = parse_double_strict(
            require_value(i, argc, argv, "--commission-per-share"), "--commission-per-share");
    } else if (arg == "--min-commission") {
        c.cost.min_commission =
            parse_double_strict(require_value(i, argc, argv, "--min-commission"), "--min-commission");
    } else if (arg == "--slippage-bps") {
        c.cost.slippage_bps =
            parse_double_strict(require_value(i, argc, argv, "--slippage-bps"), "--slippage-bps");
    } else if (arg == "--periods-per-year") {
        c.metrics_opts.periods_per_year = parse_double_strict(
            require_value(i, argc, argv, "--periods-per-year"), "--periods-per-year");
    } else if (arg == "--risk-free-rate") {
        c.metrics_opts.risk_free_rate =
            parse_double_strict(require_value(i, argc, argv, "--risk-free-rate"), "--risk-free-rate");
    } else if (arg == "--out") {
        c.out_dir = require_value(i, argc, argv, "--out");
    } else {
        return false;
    }
    return true;
}

void validate_common(const CommonOptions& c) {
    if (c.data_paths.empty()) {
        throw std::invalid_argument("At least one --data CSV path is required");
    }
    if (!qbt::is_finite_positive(c.capital)) {
        throw std::invalid_argument("--capital must be finite and > 0");
    }
    if (!qbt::is_finite_positive(c.weight)) {
        throw std::invalid_argument("--weight must be finite and > 0");
    }
    c.cost.validate();
    if (!qbt::is_finite_positive(c.metrics_opts.periods_per_year)) {
        throw std::invalid_argument("--periods-per-year must be finite and > 0");
    }
    if (!std::isfinite(c.metrics_opts.risk_free_rate)) {
        throw std::invalid_argument("--risk-free-rate must be finite");
    }
}

qbt::HistoricalFeed load_feed(const std::vector<std::filesystem::path>& paths, bool verbose) {
    qbt::HistoricalFeed feed;
    std::set<std::string> seen_symbols;
    for (const auto& p : paths) {
        const std::string sym = qbt::infer_symbol_from_path(p);
        if (!seen_symbols.insert(sym).second) {
            throw std::invalid_argument("Duplicate symbol '" + sym +
                                        "' inferred from multiple --data files (including '" +
                                        p.string() + "')");
        }
        const qbt::LoadStats stats = feed.load_csv(p, sym);
        if (verbose) {
            std::cout << "[data] " << sym << " (" << p.string() << "): accepted="
                      << stats.accepted_rows << ", skipped_bad=" << stats.skipped_bad_rows
                      << ", duplicates=" << stats.duplicate_rows << '\n';
            const std::size_t show = std::min<std::size_t>(5, stats.warnings.size());
            for (std::size_t w = 0; w < show; ++w) {
                std::cout << "  warn: " << stats.warnings[w] << '\n';
            }
            if (stats.warnings.size() > show) {
                std::cout << "  ... (" << (stats.warnings.size() - show)
                          << " more warnings omitted)\n";
            }
        }
    }
    feed.reset();
    if (verbose && feed.dropped_duplicates() > 0) {
        std::cout << "[data] warning: dropped " << feed.dropped_duplicates()
                  << " duplicate (timestamp, symbol) bar(s) during merge\n";
    }
    if (feed.empty()) {
        throw std::runtime_error("No valid OHLCV bars loaded from the provided --data file(s)");
    }
    return feed;
}

void write_equity_csv(const std::filesystem::path& path, const std::vector<qbt::EquityPoint>& curve) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open equity output file: " + path.string());
    }
    out << "Date,Cash,MarketValue,RealisedPnL,UnrealisedPnL,Commission,Equity\n";
    out << std::fixed << std::setprecision(4);
    for (const auto& pt : curve) {
        out << qbt::format_timestamp(pt.ts) << ',' << pt.cash << ',' << pt.market_value << ','
            << pt.realised_pnl << ',' << pt.unrealised_pnl << ',' << pt.total_commission << ','
            << pt.equity << '\n';
    }
    if (!out.good()) {
        throw std::runtime_error("I/O error writing equity CSV: " + path.string());
    }
}

void write_trades_csv(const std::filesystem::path& path,
                      const std::vector<qbt::ClosedTrade>& trades) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open trades output file: " + path.string());
    }
    out << "Symbol,Side,Quantity,EntryDate,ExitDate,EntryPrice,ExitPrice,GrossPnL,Commission,"
           "NetPnL\n";
    out << std::fixed << std::setprecision(4);
    for (const auto& t : trades) {
        out << t.symbol << ',' << qbt::to_string(t.entry_side) << ',' << t.quantity << ','
            << qbt::format_timestamp(t.entry_ts) << ',' << qbt::format_timestamp(t.exit_ts) << ','
            << t.entry_price << ',' << t.exit_price << ',' << t.gross_pnl << ',' << t.commission
            << ',' << t.net_pnl << '\n';
    }
    if (!out.good()) {
        throw std::runtime_error("I/O error writing trades CSV: " + path.string());
    }
}

void write_sweep_csv(const std::filesystem::path& path, const std::vector<SweepEntry>& rows) {
    std::ofstream out(path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open sweep output file: " + path.string());
    }
    auto write_num = [&out](double v) {
        if (std::isnan(v)) {
            out << "nan";
        } else if (std::isinf(v)) {
            out << (v > 0.0 ? "inf" : "-inf");
        } else {
            out << v;
        }
    };
    out << "Fast,Slow,TotalReturnPct,CAGRPct,VolatilityPct,Sharpe,Sortino,MaxDrawdownPct,"
           "MaxDDDurationBars,Calmar,Trades,WinRatePct,ProfitFactor\n";
    out << std::fixed << std::setprecision(4);
    for (const auto& e : rows) {
        const auto& m = e.metrics;
        out << e.fast << ',' << e.slow << ',';
        write_num(m.total_return * 100.0);
        out << ',';
        write_num(m.cagr * 100.0);
        out << ',';
        write_num(m.annualized_volatility * 100.0);
        out << ',';
        write_num(m.sharpe_ratio);
        out << ',';
        write_num(m.sortino_ratio);
        out << ',';
        write_num(m.max_drawdown * 100.0);
        out << ',' << m.max_drawdown_duration << ',';
        write_num(m.calmar_ratio);
        out << ',' << m.trade_count << ',';
        write_num(m.win_rate * 100.0);
        out << ',';
        write_num(m.profit_factor);
        out << '\n';
    }
    if (!out.good()) {
        throw std::runtime_error("I/O error writing sweep CSV: " + path.string());
    }
}

void print_metrics_table(const qbt::Metrics& m, const qbt::BacktestResult& res) {
    auto print_row = [](std::string_view label, const std::string& val) {
        std::cout << "  " << std::left << std::setw(26) << label << std::right << std::setw(16)
                  << val << '\n';
    };
    auto fmt_num = [](double v, int prec = 2, std::string_view suffix = "") {
        std::ostringstream oss;
        if (std::isnan(v)) {
            oss << "nan";
        } else if (std::isinf(v)) {
            oss << (v > 0.0 ? "inf" : "-inf");
        } else {
            oss << std::fixed << std::setprecision(prec) << v << suffix;
        }
        return oss.str();
    };

    std::cout << "\nBacktest Performance Summary\n"
              << "  ------------------------------------------\n";
    print_row("Bars processed", std::to_string(res.bars_processed));
    print_row("Fills executed", std::to_string(res.fills_count));
    print_row("Closed trades", std::to_string(m.trade_count));
    print_row("Initial capital", fmt_num(m.initial_capital, 2));
    print_row("Final equity", fmt_num(m.final_equity, 2));
    print_row("Total return", fmt_num(m.total_return * 100.0, 2, "%"));
    print_row("CAGR", fmt_num(m.cagr * 100.0, 2, "%"));
    print_row("Annualized volatility", fmt_num(m.annualized_volatility * 100.0, 2, "%"));
    print_row("Sharpe ratio", fmt_num(m.sharpe_ratio, 3));
    print_row("Sortino ratio", fmt_num(m.sortino_ratio, 3));
    print_row("Max drawdown", fmt_num(m.max_drawdown * 100.0, 2, "%"));
    print_row("Max DD duration (bars)", std::to_string(m.max_drawdown_duration));
    print_row("Calmar ratio", fmt_num(m.calmar_ratio, 3));
    print_row("Win rate (closed)", m.trade_count == 0 ? "N/A" : fmt_num(m.win_rate * 100.0, 2, "%"));
    print_row("Profit factor (closed)", m.trade_count == 0 ? "N/A" : fmt_num(m.profit_factor, 3));
    print_row("Avg trade P&L (closed)", m.trade_count == 0 ? "N/A" : fmt_num(m.average_trade_pnl, 2));
    print_row("Total commission", fmt_num(m.total_commission, 2));
    print_row("Total slippage", fmt_num(m.total_slippage, 2));
    std::cout << "  ------------------------------------------\n";
}

void print_usage() {
    std::cout
        << "Usage:\n"
        << "  qbt run --data FILE[,FILE...] --strategy <buyhold|sma|zscore> [options]\n"
        << "  qbt sweep --data FILE[,FILE...] --fast A:B:S --slow C:D:T [options]\n\n"
        << "Common options:\n"
        << "  --capital X              Initial capital (default: 100000)\n"
        << "  --weight X               Target weight per symbol (default: 1.0)\n"
        << "  --allow-short            Enable short selling\n"
        << "  --commission-bps X       Commission in bps of notional (default: 0)\n"
        << "  --commission-per-share X Fixed commission per share (default: 0)\n"
        << "  --min-commission X       Minimum commission per fill (default: 0)\n"
        << "  --slippage-bps X         Market-order slippage in bps (default: 0)\n"
        << "  --periods-per-year X     Annualization factor (default: 252)\n"
        << "  --risk-free-rate X       Annualized risk-free rate decimal (default: 0)\n"
        << "  --out DIR                Directory for CSV reports (no '..' traversal)\n\n"
        << "Strategy options (run):\n"
        << "  --fast N --slow N                SMA crossover windows (default: 20, 50)\n"
        << "  --window N --entry-z X --exit-z X Z-score mean reversion (default: 20, 2.0, 0.5)\n\n"
        << "Sweep options:\n"
        << "  --fast start:end:step    Fast SMA grid (default: 5:50:5)\n"
        << "  --slow start:end:step    Slow SMA grid (default: 20:200:10)\n"
        << "  --top N                  Number of rows to print (default: 10)\n";
}

int cmd_run(int argc, char* argv[]) {
    RunOptions opts;
    bool saw_fast = false;
    bool saw_slow = false;
    bool saw_window = false;
    bool saw_entry_z = false;
    bool saw_exit_z = false;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        }
        if (parse_common_flag(i, argc, argv, arg, opts.common)) {
            continue;
        }
        if (arg == "--strategy") {
            opts.strategy = to_lower_ascii(require_value(i, argc, argv, "--strategy"));
        } else if (arg == "--fast") {
            opts.fast = parse_positive_size(require_value(i, argc, argv, "--fast"), "--fast");
            saw_fast = true;
        } else if (arg == "--slow") {
            opts.slow = parse_positive_size(require_value(i, argc, argv, "--slow"), "--slow");
            saw_slow = true;
        } else if (arg == "--window") {
            opts.window = parse_positive_size(require_value(i, argc, argv, "--window"), "--window");
            saw_window = true;
        } else if (arg == "--entry-z") {
            opts.entry_z =
                parse_double_strict(require_value(i, argc, argv, "--entry-z"), "--entry-z");
            saw_entry_z = true;
        } else if (arg == "--exit-z") {
            opts.exit_z = parse_double_strict(require_value(i, argc, argv, "--exit-z"), "--exit-z");
            saw_exit_z = true;
        } else {
            throw std::invalid_argument("Unknown option for 'run': " + std::string(arg));
        }
    }

    validate_common(opts.common);
    if (!opts.common.weight_explicit && opts.common.data_paths.size() > 1) {
        // Avoid accidental N x 100% leverage when running multiple symbols without --weight.
        opts.common.weight = 1.0 / static_cast<double>(opts.common.data_paths.size());
    }

    std::unique_ptr<qbt::Strategy> strat;
    if (opts.strategy == "buyhold" || opts.strategy == "buy_and_hold") {
        if (saw_fast || saw_slow || saw_window || saw_entry_z || saw_exit_z) {
            throw std::invalid_argument(
                "Flags --fast/--slow/--window/--entry-z/--exit-z do not apply to 'buyhold'");
        }
        strat = std::make_unique<qbt::BuyAndHold>(opts.common.weight);
    } else if (opts.strategy == "sma") {
        if (saw_window || saw_entry_z || saw_exit_z) {
            throw std::invalid_argument(
                "Flags --window/--entry-z/--exit-z do not apply to 'sma'");
        }
        strat = std::make_unique<qbt::SmaCrossover>(opts.fast, opts.slow, opts.common.weight,
                                                    opts.common.allow_short);
    } else if (opts.strategy == "zscore") {
        if (saw_fast || saw_slow) {
            throw std::invalid_argument("Flags --fast/--slow do not apply to 'zscore'");
        }
        strat = std::make_unique<qbt::ZScoreMeanReversion>(
            opts.window, opts.entry_z, opts.exit_z, opts.common.allow_short, opts.common.weight);
    } else {
        throw std::invalid_argument("Unknown strategy '" + opts.strategy +
                                    "'. Expected buyhold, sma, or zscore");
    }

    if (!opts.common.weight_explicit && opts.common.data_paths.size() > 1) {
        std::cout << "[config] defaulting per-symbol --weight to " << std::fixed
                  << std::setprecision(4) << opts.common.weight << " (equal weight across "
                  << opts.common.data_paths.size() << " symbols)\n";
    }

    std::filesystem::path safe_out;
    if (!opts.common.out_dir.empty()) {
        safe_out = prepare_output_dir(opts.common.out_dir);
    }

    qbt::HistoricalFeed feed = load_feed(opts.common.data_paths, true);
    qbt::Engine engine(qbt::EngineConfig{opts.common.capital, opts.common.cost});
    const qbt::BacktestResult res = engine.run(feed, *strat);
    const qbt::Metrics metrics = qbt::compute_metrics(res, opts.common.metrics_opts);
    print_metrics_table(metrics, res);

    if (!safe_out.empty()) {
        const auto eq_path = safe_output_file(safe_out, "equity.csv");
        const auto tr_path = safe_output_file(safe_out, "trades.csv");
        write_equity_csv(eq_path, res.equity_curve);
        write_trades_csv(tr_path, res.closed_trades);
        std::cout << "Wrote " << eq_path.string() << " and " << tr_path.string() << '\n';
    }
    return 0;
}

int cmd_sweep(int argc, char* argv[]) {
    SweepOptions opts;
    for (int i = 2; i < argc; ++i) {
        const std::string_view arg(argv[i]);
        if (arg == "--help" || arg == "-h") {
            print_usage();
            return 0;
        }
        if (parse_common_flag(i, argc, argv, arg, opts.common)) {
            continue;
        }
        if (arg == "--fast") {
            opts.fast_range = parse_range(require_value(i, argc, argv, "--fast"), "--fast");
        } else if (arg == "--slow") {
            opts.slow_range = parse_range(require_value(i, argc, argv, "--slow"), "--slow");
        } else if (arg == "--top") {
            opts.top_k = parse_positive_size(require_value(i, argc, argv, "--top"), "--top");
        } else {
            throw std::invalid_argument("Unknown option for 'sweep': " + std::string(arg));
        }
    }

    validate_common(opts.common);
    if (!opts.common.weight_explicit && opts.common.data_paths.size() > 1) {
        opts.common.weight = 1.0 / static_cast<double>(opts.common.data_paths.size());
        std::cout << "[config] defaulting per-symbol --weight to " << std::fixed
                  << std::setprecision(4) << opts.common.weight << " (equal weight across "
                  << opts.common.data_paths.size() << " symbols)\n";
    }

    std::vector<std::pair<std::size_t, std::size_t>> grid;
    for (std::size_t f = opts.fast_range.start; f <= opts.fast_range.end;
         f += opts.fast_range.step) {
        for (std::size_t s = opts.slow_range.start; s <= opts.slow_range.end;
             s += opts.slow_range.step) {
            if (f < s) {
                grid.emplace_back(f, s);
                if (grid.size() > kMaxSweepCombos) {
                    throw std::invalid_argument("Parameter sweep grid exceeds limit of " +
                                                std::to_string(kMaxSweepCombos) + " combinations");
                }
            }
            if (s > std::numeric_limits<std::size_t>::max() - opts.slow_range.step) {
                break;
            }
        }
        if (f > std::numeric_limits<std::size_t>::max() - opts.fast_range.step) {
            break;
        }
    }
    if (grid.empty()) {
        throw std::invalid_argument("No valid (fast, slow) combinations with fast < slow");
    }

    std::filesystem::path safe_out;
    if (!opts.common.out_dir.empty()) {
        safe_out = prepare_output_dir(opts.common.out_dir);
    }

    const qbt::HistoricalFeed base_feed = load_feed(opts.common.data_paths, true);

    const unsigned hw = std::thread::hardware_concurrency();
    const std::size_t worker_count =
        std::min<std::size_t>(grid.size(), hw == 0 ? 2u : static_cast<std::size_t>(hw));

    std::vector<std::future<std::vector<SweepEntry>>> futures;
    futures.reserve(worker_count);
    const std::size_t chunk_size = (grid.size() + worker_count - 1) / worker_count;

    for (std::size_t w = 0; w < worker_count; ++w) {
        const std::size_t begin = w * chunk_size;
        if (begin >= grid.size()) {
            break;
        }
        const std::size_t end = std::min(grid.size(), begin + chunk_size);
        futures.push_back(std::async(std::launch::async, [&, begin, end]() {
            std::vector<SweepEntry> local_results;
            local_results.reserve(end - begin);
            // Copy already-finalized feed directly instead of re-validating and re-sorting per thread.
            qbt::HistoricalFeed local_feed = base_feed;
            qbt::Engine engine(qbt::EngineConfig{opts.common.capital, opts.common.cost});
            for (std::size_t idx = begin; idx < end; ++idx) {
                const auto [fast, slow] = grid[idx];
                qbt::SmaCrossover strat(fast, slow, opts.common.weight, opts.common.allow_short);
                const qbt::BacktestResult res = engine.run(local_feed, strat);
                local_results.push_back(
                    SweepEntry{fast, slow, qbt::compute_metrics(res, opts.common.metrics_opts)});
            }
            return local_results;
        }));
    }

    std::vector<SweepEntry> results;
    results.reserve(grid.size());
    for (auto& fut : futures) {
        auto part = fut.get();
        results.insert(results.end(), part.begin(), part.end());
    }

    std::sort(results.begin(), results.end(), [](const SweepEntry& a, const SweepEntry& b) {
        const bool a_ok = std::isfinite(a.metrics.sharpe_ratio);
        const bool b_ok = std::isfinite(b.metrics.sharpe_ratio);
        if (a_ok != b_ok) {
            return a_ok;
        }
        if (a_ok && a.metrics.sharpe_ratio != b.metrics.sharpe_ratio) {
            return a.metrics.sharpe_ratio > b.metrics.sharpe_ratio;
        }
        if (a.metrics.total_return != b.metrics.total_return) {
            return a.metrics.total_return > b.metrics.total_return;
        }
        if (a.fast != b.fast) {
            return a.fast < b.fast;
        }
        return a.slow < b.slow;
    });

    const std::size_t show = std::min(opts.top_k, results.size());
    std::cout << "\nSMA Crossover Sweep: evaluated " << results.size() << " combinations across "
              << futures.size() << " worker(s). Top " << show << " by Sharpe:\n"
              << std::left << std::setw(6) << "Fast" << std::setw(6) << "Slow" << std::right
              << std::setw(10) << "Sharpe" << std::setw(12) << "Return%" << std::setw(10)
              << "CAGR%" << std::setw(11) << "MaxDD%" << std::setw(9) << "Trades" << '\n'
              << std::string(64, '-') << '\n'
              << std::fixed;
    for (std::size_t i = 0; i < show; ++i) {
        const auto& e = results[i];
        std::cout << std::left << std::setw(6) << e.fast << std::setw(6) << e.slow << std::right
                  << std::setw(10) << std::setprecision(3) << e.metrics.sharpe_ratio
                  << std::setw(12) << std::setprecision(2) << (e.metrics.total_return * 100.0)
                  << std::setw(10) << std::setprecision(2) << (e.metrics.cagr * 100.0)
                  << std::setw(11) << std::setprecision(2) << (e.metrics.max_drawdown * 100.0)
                  << std::setw(9) << e.metrics.trade_count << '\n';
    }
    std::cout << std::string(64, '-') << '\n'
              << "WARNING: Selecting the top in-sample parameters from " << results.size()
              << " trials carries high\n"
              << "         overfitting (multiple-testing) risk. Always validate out-of-sample.\n";

    if (!safe_out.empty()) {
        const auto sweep_path = safe_output_file(safe_out, "sweep.csv");
        write_sweep_csv(sweep_path, results);
        std::cout << "Wrote " << sweep_path.string() << '\n';
    }
    return 0;
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        if (argc < 2) {
            print_usage();
            return 1;
        }
        const std::string_view cmd(argv[1]);
        if (cmd == "--help" || cmd == "-h") {
            print_usage();
            return 0;
        }
        if (cmd == "run") {
            return cmd_run(argc, argv);
        }
        if (cmd == "sweep") {
            return cmd_sweep(argc, argv);
        }
        throw std::invalid_argument("Unknown command: '" + std::string(cmd) +
                                    "'. Expected 'run' or 'sweep'");
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << '\n';
        return 1;
    }
}
