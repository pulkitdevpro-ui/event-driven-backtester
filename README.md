# Event-Driven Backtester (`qbt`)

[![CI](https://github.com/pulkitdevpro-ui/event-driven-backtester/actions/workflows/ci.yml/badge.svg)](https://github.com/pulkitdevpro-ui/event-driven-backtester/actions/workflows/ci.yml)

A deterministic **C++20 event-driven backtesting engine** built with only the standard library and GoogleTest. It simulates historical trading strategies bar-by-bar while enforcing strict execution timing, explicit transaction costs, and defensive CSV validation.

## 1. Why This Exists

Naive vectorized backtesters commonly produce inflated Sharpe ratios due to three preventable bugs:

1. **Look-ahead bias**: evaluating a trading signal using bar `t`'s close and filling the order at bar `t`'s close or open.
2. **Zero-friction assumptions**: ignoring commissions and adverse bid/ask slippage across turnover-heavy strategies.
3. **Dirty market data**: silently ingesting `null`, `NaN`, `Inf`, duplicate timestamps, or inverted OHLC rows (`low > high`, `open` outside `[low, high]`).

`qbt` prevents all three by design and proves zero look-ahead with dedicated automated tests.

## 2. Architecture

```mermaid
flowchart LR
    CSV["CSV Files (Yahoo OHLCV)"] --> Feed["HistoricalFeed<br/>(validate, sort, dedupe)"]
    Feed -->|"MarketEvent (ts, symbol)"| Queue["EventQueue (std::variant)"]
    Queue --> Broker["SimulatedBroker<br/>(fill orders with ts &lt; bar.ts)"]
    Broker -->|"FillEvent"| Portfolio["Portfolio<br/>(cash, positions, P&amp;L)"]
    Portfolio -->|"on_fill / mark-to-market"| Strategy["Strategy<br/>(via restricted Context)"]
    Strategy -->|"SignalEvent / OrderEvent"| Queue
    Queue -->|"enqueue working orders"| Broker
    Portfolio -->|"end-of-timestamp snapshot"| Metrics["Metrics &amp; CSV Reports"]
```

Per incoming bar `(ts, symbol)`, `Engine::run` strictly enforces:
1. Evaluate working orders submitted at timestamps **strictly earlier** than `bar.ts`.
2. Apply fills to `Portfolio`, emit `FillEvent`, and invoke `Strategy::on_fill`.
3. Mark `bar.close` to market in `Portfolio`.
4. Call `Strategy::on_bar(bar, ctx)`; orders emitted go into `EventQueue` tagged with `submitted_ts = bar.ts`.
5. Route queued `OrderEvent`s into `SimulatedBroker` for future bars only.
6. Record one `EquityPoint` snapshot at the end of each unique timestamp.

## 3. Design Decisions

- **Look-ahead protection**: `SimulatedBroker::process_bar` checks `bar.ts > order.submitted_ts` and skips halted/zero-volume bars (`bar.volume <= 0`). Orders decided on bar `t` can never fill on bar `t`, nor on another symbol's bar sharing the same timestamp. Strategies only see a restricted `Context` interface, and `on_end()` disallows new orders.
- **Cost & execution model**:
  - Market orders fill at the next tradable bar's `open` adjusted adversely by `slippage_bps`: `open * (1 + bps/10000)` for buys, `open * (1 - bps/10000)` for sells.
  - Limit orders are good-til-cancelled (GTC) and support cancellation. Limit buys fill at `min(open, limit)` when `low <= limit`; limit sells fill at `max(open, limit)` when `high >= limit`. No extra adverse slippage is applied past the limit price because a limit guarantees fill at or better than the limit.
  - Commissions apply to every fill: `max(min_commission, qty * per_share + notional * comm_bps / 10000)` (with finite-overflow checks).
- **Portfolio accounting identity**: `realised_pnl` tracks gross closed-leg P&L and `total_commission` tracks cumulative fees, maintaining:
  `equity == initial_capital + realised_pnl + unrealised_pnl - total_commission`
  across partial closes, short positions, and long-to-short flips. Entry commissions are allocated proportionally to closed shares in `ClosedTrade::net_pnl`.
- **CSV validation & safety**: Files are treated as untrusted input with a 500 MB file-size limit (enforced both pre-open and cumulatively while streaming to guard against TOCTOU), 64 KB line payload limit (CRLF-safe), strict C-locale decimal grammar (rejecting `null`, `NaN`, `Inf`, hex floats, and trailing garbage), UTF-8 BOM stripping prior to header trimming, Gregorian leap-year validation (rejects `2023-02-29`), OHLC consistency checks, bounded warning capture, and deterministic `(ts, symbol)` sorting with keep-first deduplication. `Adj Close` is ignored.
- **Timestamps**: Stored as `int64_t` packed `YYYYMMDDhhmmss` so numeric comparisons match chronological order without timezone or floating-point drift.
- **Indicators**: Header-only amortized O(1) `RingBuffer`, `SMA`, `EMA` (seeded by the first period SMA), and `RollingStats` using Welford's online update with sliding-window replacement, cancellation detection, periodic exact resync, and scale-relative flatness tolerance (`1e-12 * max(1, |mean|)`).
- **Strategies**:
  - `BuyAndHold`: enters each symbol once on its first bar.
  - `SmaCrossover`: trades only when `fast` vs `slow` regime changes (`fast == slow` holds prior state).
  - `ZScoreMeanReversion`: enters long when `z <= -entry_z` (and short when `allow_short && z >= entry_z`), exiting long when `z >= -exit_z` and short when `z <= exit_z`. Enforces Samuelson's sample z-score bound `entry_z < (window - 1) / sqrt(window)`.
- **Metrics definitions**: Periodic simple returns are computed across consecutive equity points (`E_i / E_{i-1} - 1`, emitting `-1.0` when crossing from positive to `<= 0` equity). `CAGR` uses `final_equity / equity_curve.front().equity` over `(equity_curve.size() - 1) / periods_per_year` years so it stays consistent with the return series. Annualization uses configurable `periods_per_year` (default `252`) and `risk_free_rate` (default `0`). Sharpe uses sample stddev (`N - 1`); Sortino uses target downside deviation across all `N` return periods. Max drawdown duration counts consecutive bars spent strictly below the prior equity peak. Flat/degenerate series yield `0.0` for ratio metrics rather than `NaN`. Closed-trade ratios display `N/A` in the CLI when `trade_count == 0`.
- **CLI safety**: Uses strict decimal/ASCII-digit argument parsing (rejects `NaN`/`Inf`, hex floats, leading whitespace/`+`, negative periods, `capital <= 0`, `fast >= slow`, `exit_z >= entry_z`, unreachable `entry_z`, `slippage_bps >= 10000`, oversized sweep grids > 10,000 combos, duplicate inferred symbols, and flags incompatible with the chosen strategy). Multi-symbol runs default `--weight` to `1 / N` unless specified explicitly. Output paths reject `..` traversal; relative `--out` paths are additionally restricted within the current working directory (absolute `--out` paths are permitted as long as they contain no `..` traversal).
- **Determinism**: `tools/gen_data.cpp` uses explicit Box-Muller sampling from a 53-bit `std::mt19937_64` uniform draw (avoiding stdlib-dependent `std::normal_distribution` differences).
- **Pinned fallback dependency**: CMake looks for an installed GoogleTest first; if absent, `FetchContent` pulls `googletest` pinned to tag `v1.14.0`.
- **Error-free warnings**: Built with `-Wall -Wextra -Wpedantic -Wshadow` (or `/W4 /permissive-` on MSVC).

## 4. Build and Test

Requirements: C++20 compiler (`g++` or `clang++`), CMake `>= 3.20`, and GoogleTest (auto-fetched at `v1.14.0` if not installed).

```bash
cmake -B build && cmake --build build && ctest --test-dir build --output-on-failure
```

Optional sanitizer build (Linux/macOS with GCC or Clang):

```bash
cmake -B build-san -DCMAKE_BUILD_TYPE=Debug -DQBT_ENABLE_SANITIZERS=ON
cmake --build build-san
ctest --test-dir build-san --output-on-failure
```

> Note: The unit tests were also run locally on Windows with MSYS2 MinGW64 GCC 16.1.0, Ninja 1.13.2, CMake 4.4.0, and GoogleTest 1.17.0. Local MinGW64 GCC does not ship `libasan`/`libubsan`, so AddressSanitizer and UndefinedBehaviorSanitizer run in the Ubuntu CI job (`.github/workflows/ci.yml`).

## 5. Usage Examples

Generate deterministic synthetic datasets (3 symbols × 10 years, business days only):

```bash
./build/gen_data --out data --years 10 --start-year 2016 --seed 20260101
```

Run a single-symbol backtest and export `equity.csv` and `trades.csv`:

```bash
./build/qbt run --data data/AAA.csv --strategy sma --fast 20 --slow 50 \
  --capital 100000 --commission-bps 1 --slippage-bps 2 --out results/
```

Run a multi-symbol equal-weight portfolio backtest:

```bash
./build/qbt run --data data/AAA.csv,data/BBB.csv,data/CCC.csv \
  --strategy sma --fast 20 --slow 50 --weight 0.3333 \
  --capital 100000 --commission-bps 1 --slippage-bps 2
```

Run a parallel SMA parameter sweep (uses `std::async` across hardware threads):

```bash
./build/qbt sweep --data data/AAA.csv --fast 5:50:5 --slow 20:200:10 \
  --capital 100000 --commission-bps 1 --slippage-bps 2 --out results/
```

## 6. Actual Backtest Results (Synthetic Data)

All numbers below were produced directly by running `./build/qbt` on the committed datasets generated with:
`gen_data --out data --years 10 --start-year 2016 --seed 20260101` (2,609 business days per symbol, 0 skipped rows, 0 duplicates).
Simulation settings: `capital = 100000`, `commission-bps = 1`, `slippage-bps = 2`, `periods-per-year = 252`, `risk-free-rate = 0`.

| Strategy | Data | Weight | Final Equity | Total Return | CAGR | Volatility | Sharpe | Sortino | Max DD | DD Dur (bars) | Trades | Win Rate | Profit Factor | Comm | Slippage |
|---|---|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|---:|
| Buy & Hold | AAA | 1.0000 | 55,427.75 | -44.57% | -5.54% | 18.94% | -0.206 | -0.285 | 68.08% | 2364 | 0 | 0.00% | 0.000 | 10.05 | 20.09 |
| Buy & Hold | BBB | 1.0000 | 30,690.98 | -69.31% | -10.79% | 21.30% | -0.429 | -0.581 | 86.05% | 2101 | 0 | 0.00% | 0.000 | 9.99 | 19.98 |
| Buy & Hold | CCC | 1.0000 | 609,668.36 | 509.67% | 19.09% | 14.86% | 1.250 | 1.848 | 25.33% | 319 | 0 | 0.00% | 0.000 | 9.98 | 19.95 |
| SMA(20, 50) | AAA | 1.0000 | 115,265.67 | 15.27% | 1.38% | 13.61% | 0.169 | 0.238 | 21.89% | 1295 | 23 | 43.48% | 1.435 | 507.55 | 1,015.09 |
| SMA(20, 50) | BBB | 1.0000 | 60,732.59 | -39.27% | -4.70% | 12.14% | -0.336 | -0.452 | 53.38% | 2139 | 30 | 23.33% | 0.498 | 468.05 | 936.09 |
| SMA(20, 50) | CCC | 1.0000 | 341,912.74 | 241.91% | 12.61% | 12.04% | 1.047 | 1.535 | 19.82% | 545 | 27 | 48.15% | 3.676 | 1,135.06 | 2,270.12 |
| SMA(20, 50) | AAA,BBB,CCC | 0.3333 | 144,143.71 | 44.14% | 3.60% | 7.62% | 0.502 | 0.720 | 13.43% | 456 | 80 | 37.50% | 1.570 | 652.22 | 1,304.44 |
| ZScore(20, 2.0, 0.5) | AAA | 1.0000 | 54,261.71 | -45.74% | -5.74% | 9.35% | -0.585 | -0.774 | 49.75% | 2536 | 46 | 63.04% | 0.487 | 776.17 | 1,552.34 |

Top 5 from `qbt sweep --data data/AAA.csv --fast 5:50:5 --slow 20:200:10 --capital 100000 --commission-bps 1 --slippage-bps 2` (174 combinations evaluated):

| Fast | Slow | Sharpe | Return | CAGR | Max DD | Trades |
|---:|---:|---:|---:|---:|---:|---:|
| 5 | 20 | 0.235 | 25.15% | 2.19% | 50.18% | 67 |
| 20 | 40 | 0.227 | 24.85% | 2.17% | 25.70% | 31 |
| 20 | 60 | 0.196 | 19.95% | 1.77% | 23.02% | 25 |
| 5 | 30 | 0.190 | 18.01% | 1.61% | 49.88% | 59 |
| 20 | 50 | 0.169 | 15.27% | 1.38% | 21.89% | 23 |

> In-sample parameter sweeps carry significant overfitting (multiple-testing) risk. Always validate candidate parameters out-of-sample or via walk-forward testing.

## 7. Writing a Custom Strategy

Implement `qbt::Strategy` and trade only through `qbt::Context`:

```cpp
#include <map>

#include "qbt/engine.hpp"
#include "qbt/indicators.hpp"
#include "qbt/strategy.hpp"

class MomentumBreakout final : public qbt::Strategy {
public:
    explicit MomentumBreakout(std::size_t window) : window_(window) {}

    void on_bar(const qbt::Bar& bar, qbt::Context& ctx) override {
        auto& stats = stats_.try_emplace(bar.symbol, window_).first->second;
        stats.update(bar.close);
        if (!stats.ready()) return;

        const double target = (bar.close > *stats.mean()) ? 1.0 : 0.0;
        if ((target > 0.0 && ctx.position(bar.symbol) == 0) ||
            (target == 0.0 && ctx.position(bar.symbol) > 0)) {
            ctx.emit_signal(bar.symbol, target);
            ctx.order_target_percent(bar.symbol, target);
        }
    }

private:
    std::size_t window_;
    std::map<std::string, qbt::RollingStats> stats_;
};
```

## 8. How I Built This

This project was built with an AI coding agent, and I want to be clear about the split of work.

- **I wrote the plan first:** the goal (stop look-ahead bias, ignored costs and dirty data), the folder layout, the module order, and rules for the agent: one module at a time, tests with every module, never skip or weaken a test to get green, never invent results, no extra dependencies, and treat CSV files and CLI arguments as untrusted input.
- **The agent wrote most of the code** from that plan, module by module: data feed, indicators, broker and portfolio, engine, strategies, metrics, data generator, then the CLI.
- **I did not take the output on trust.** Correctness rests on checks that do not depend on the agent being right: GoogleTest suites that prove orders never fill on the bar that produced them, an accounting identity checked across partial closes, shorts and flips, rejection tests for bad CSV rows, CI smoke checks that bad CLI flags exit with an error, and the full suite under AddressSanitizer + UBSan in CI on both GCC and Clang.
- **An audit pass after the first version found real bugs** (numerical drift in rolling statistics, gaps in CLI validation, negative-equity edge cases). Each was fixed together with regression tests.
- **Results are from real runs** of `./build/qbt` on the committed synthetic data, and anyone can reproduce them with the commands above.

What I learned most: a precise written spec plus tests that check behaviour, not just code that compiles, is what makes AI-generated code safe to rely on.

## 9. Limitations & Future Work

**Current limitations:**
- **Daily bars**: the engine supports timestamped bars down to seconds, but bundled sample data and default annualization (`252`) target daily equity bars.
- **No partial fills, queue priority, or trade-through requirement**: orders fill completely once trigger conditions are met (limit orders fill on exact touch `low == limit` or `high == limit` as long as `volume > 0`).
- **No market impact or liquidity constraints**: execution price does not degrade with order size relative to bar volume.
- **No margin, leverage checks, or borrow costs**: short positions do not pay borrow fees and cash can dip slightly negative on gap-up market opens after close-based sizing (though `order_target_percent` refuses to open new positions when `equity <= 0`).
- **No corporate-action modeling**: Yahoo `Adj Close` is ignored; splits and dividends must be pre-adjusted if testing real equities.
- **Synthetic sample data**: bundled CSVs are generated via a Markov-switching GBM model whose stationary bear-regime weight is ~22%, which explains why 2 of the 3 sample tickers declined over the 10-year window.

**Possible future work:**
- Volume-participation limits and partial fills
- Walk-forward cross-validation and out-of-sample tear-sheets
- Stop-loss / take-profit bracket orders
- Borrow/financing costs and margin checks

## 10. Disclaimer

This software is strictly an **educational and research tool**. Nothing in this repository constitutes financial, investment, or trading advice. Backtested results — especially on synthetic data — do not guarantee future performance.
