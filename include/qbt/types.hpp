#pragma once

#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace qbt {

// Packed calendar timestamp stored as YYYYMMDDhhmmss in int64_t so ordering
// matches chronological order without floating-point rounding or timezone drift.
using Timestamp = std::int64_t;

// Monotonically assigned identifier distinguishing live and historical orders.
using OrderId = std::uint64_t;

// Calendar breakdown used when validating or formatting packed timestamps.
struct DateTimeParts {
    int year = 0;
    int month = 0;
    int day = 0;
    int hour = 0;
    int minute = 0;
    int second = 0;
};

// Trade direction for orders and fills; keeps buy/sell handling explicit and type-safe.
enum class Side {
    Buy,
    Sell,
};

// Execution rule evaluated by SimulatedBroker on bars strictly after submission.
enum class OrderType {
    Market,
    Limit,
};

// Single OHLCV market bar; forms the atomic event passed through the engine.
struct Bar {
    Timestamp ts = 0;
    std::string symbol;
    double open = 0.0;
    double high = 0.0;
    double low = 0.0;
    double close = 0.0;
    double volume = 0.0;
};

// Order request submitted by a strategy during bar t to be evaluated from bar t+1 onward.
struct Order {
    OrderId id = 0;
    std::string symbol;
    Side side = Side::Buy;
    OrderType type = OrderType::Market;
    std::int64_t quantity = 0;
    double limit_price = 0.0;
    Timestamp submitted_ts = 0;
    std::size_t submitted_bar_index = 0;
};

// Executed trade returned by the broker after applying cost and slippage rules.
struct Fill {
    OrderId order_id = 0;
    std::string symbol;
    Side side = Side::Buy;
    std::int64_t quantity = 0;
    double price = 0.0;
    double commission = 0.0;
    double slippage_cost = 0.0;
    Timestamp ts = 0;
};

// Returns true when year is a Gregorian leap year (prevents invalid Feb 29 dates).
[[nodiscard]] bool is_leap_year(int year) noexcept;

// Returns the valid day count for (year, month), or 0 if month is outside [1, 12].
[[nodiscard]] int days_in_month(int year, int month) noexcept;

// Constructs a validated YYYYMMDDhhmmss timestamp; throws std::invalid_argument if out of range.
[[nodiscard]] Timestamp make_timestamp(
    int year, int month, int day, int hour = 0, int minute = 0, int second = 0);

// Checks that ts represents a real calendar date/time in [1900, 9999].
[[nodiscard]] bool is_valid_timestamp(Timestamp ts) noexcept;

// Unpacks a validated timestamp into calendar components; throws std::invalid_argument if invalid.
[[nodiscard]] DateTimeParts unpack_timestamp(Timestamp ts);

// Parses YYYY-MM-DD, YYYY-MM-DD[ T]HH:MM:SS, YYYYMMDD, or YYYYMMDDhhmmss without throwing.
[[nodiscard]] std::optional<Timestamp> try_parse_timestamp(std::string_view text) noexcept;

// Throwing wrapper around try_parse_timestamp for contexts that treat bad dates as errors.
[[nodiscard]] Timestamp parse_timestamp(std::string_view text);

// Formats a valid timestamp as YYYY-MM-DD or YYYY-MM-DD HH:MM:SS for reports and logs.
[[nodiscard]] std::string format_timestamp(Timestamp ts, bool include_time = false);

// Checks finiteness and strict positivity so NaN/Inf/zero prices never enter accounting.
[[nodiscard]] bool is_finite_positive(double value) noexcept;

// Validates timestamp, symbol, and OHLCV consistency so corrupt bars are never silently used.
[[nodiscard]] bool is_valid_bar(const Bar& bar, std::string* reason = nullptr);

// Overflow-checked signed 64-bit arithmetic for share quantities and position math.
[[nodiscard]] std::optional<std::int64_t> checked_add_i64(std::int64_t a, std::int64_t b) noexcept;
[[nodiscard]] std::optional<std::int64_t> checked_sub_i64(std::int64_t a, std::int64_t b) noexcept;
[[nodiscard]] std::optional<std::int64_t> checked_mul_i64(std::int64_t a, std::int64_t b) noexcept;

// Human-readable names used in CSV reports, diagnostics, and test output.
[[nodiscard]] std::string_view to_string(Side side) noexcept;
[[nodiscard]] std::string_view to_string(OrderType type) noexcept;

}  // namespace qbt

