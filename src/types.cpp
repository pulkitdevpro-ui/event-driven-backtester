#include "qbt/types.hpp"

#include <cmath>
#include <cstdio>
#include <limits>
#include <stdexcept>

namespace qbt {
namespace {

constexpr int kMinYear = 1900;
constexpr int kMaxYear = 9999;

bool is_ascii_digit(char ch) noexcept {
    return ch >= '0' && ch <= '9';
}

bool is_ascii_space(char ch) noexcept {
    return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n';
}

std::string_view trim_ascii(std::string_view sv) noexcept {
    while (!sv.empty() && is_ascii_space(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ascii_space(sv.back())) {
        sv.remove_suffix(1);
    }
    return sv;
}

bool parse_fixed_digits(std::string_view sv, std::size_t pos, std::size_t len, int& out) noexcept {
    if (pos + len > sv.size()) {
        return false;
    }
    int acc = 0;
    for (std::size_t i = 0; i < len; ++i) {
        const char ch = sv[pos + i];
        if (!is_ascii_digit(ch)) {
            return false;
        }
        acc = (acc * 10) + (ch - '0');
    }
    out = acc;
    return true;
}

bool is_valid_parts(const DateTimeParts& p) noexcept {
    if (p.year < kMinYear || p.year > kMaxYear) {
        return false;
    }
    const int dim = days_in_month(p.year, p.month);
    if (dim == 0 || p.day < 1 || p.day > dim) {
        return false;
    }
    if (p.hour < 0 || p.hour > 23) {
        return false;
    }
    if (p.minute < 0 || p.minute > 59) {
        return false;
    }
    if (p.second < 0 || p.second > 59) {
        return false;
    }
    return true;
}

Timestamp pack_parts_unchecked(const DateTimeParts& p) noexcept {
    return static_cast<Timestamp>(p.year) * 10000000000LL +
           static_cast<Timestamp>(p.month) * 100000000LL +
           static_cast<Timestamp>(p.day) * 1000000LL + static_cast<Timestamp>(p.hour) * 10000LL +
           static_cast<Timestamp>(p.minute) * 100LL + static_cast<Timestamp>(p.second);
}

void set_reason(std::string* reason, std::string msg) {
    if (reason != nullptr) {
        *reason = std::move(msg);
    }
}

}  // namespace

bool is_leap_year(int year) noexcept {
    return (year % 4 == 0 && year % 100 != 0) || (year % 400 == 0);
}

int days_in_month(int year, int month) noexcept {
    switch (month) {
        case 1:
        case 3:
        case 5:
        case 7:
        case 8:
        case 10:
        case 12:
            return 31;
        case 4:
        case 6:
        case 9:
        case 11:
            return 30;
        case 2:
            return is_leap_year(year) ? 29 : 28;
        default:
            return 0;
    }
}

Timestamp make_timestamp(int year, int month, int day, int hour, int minute, int second) {
    const DateTimeParts parts{year, month, day, hour, minute, second};
    if (!is_valid_parts(parts)) {
        char buf[96];
        std::snprintf(buf, sizeof(buf), "Invalid date/time: %04d-%02d-%02d %02d:%02d:%02d", year,
                      month, day, hour, minute, second);
        throw std::invalid_argument(buf);
    }
    return pack_parts_unchecked(parts);
}

bool is_valid_timestamp(Timestamp ts) noexcept {
    if (ts < 19000101000000LL || ts > 99991231235959LL) {
        return false;
    }
    const DateTimeParts parts{
        static_cast<int>(ts / 10000000000LL),
        static_cast<int>((ts / 100000000LL) % 100LL),
        static_cast<int>((ts / 1000000LL) % 100LL),
        static_cast<int>((ts / 10000LL) % 100LL),
        static_cast<int>((ts / 100LL) % 100LL),
        static_cast<int>(ts % 100LL),
    };
    return is_valid_parts(parts);
}

DateTimeParts unpack_timestamp(Timestamp ts) {
    if (!is_valid_timestamp(ts)) {
        throw std::invalid_argument("Invalid packed timestamp: " + std::to_string(ts));
    }
    return DateTimeParts{
        static_cast<int>(ts / 10000000000LL),
        static_cast<int>((ts / 100000000LL) % 100LL),
        static_cast<int>((ts / 1000000LL) % 100LL),
        static_cast<int>((ts / 10000LL) % 100LL),
        static_cast<int>((ts / 100LL) % 100LL),
        static_cast<int>(ts % 100LL),
    };
}

std::optional<Timestamp> try_parse_timestamp(std::string_view text) noexcept {
    const std::string_view s = trim_ascii(text);
    DateTimeParts p{};

    if (s.size() == 10) {
        // YYYY-MM-DD
        if (s[4] != '-' || s[7] != '-') {
            return std::nullopt;
        }
        if (!parse_fixed_digits(s, 0, 4, p.year) || !parse_fixed_digits(s, 5, 2, p.month) ||
            !parse_fixed_digits(s, 8, 2, p.day)) {
            return std::nullopt;
        }
    } else if (s.size() == 19) {
        // YYYY-MM-DD HH:MM:SS or YYYY-MM-DDTHH:MM:SS
        if (s[4] != '-' || s[7] != '-' || (s[10] != ' ' && s[10] != 'T') || s[13] != ':' ||
            s[16] != ':') {
            return std::nullopt;
        }
        if (!parse_fixed_digits(s, 0, 4, p.year) || !parse_fixed_digits(s, 5, 2, p.month) ||
            !parse_fixed_digits(s, 8, 2, p.day) || !parse_fixed_digits(s, 11, 2, p.hour) ||
            !parse_fixed_digits(s, 14, 2, p.minute) || !parse_fixed_digits(s, 17, 2, p.second)) {
            return std::nullopt;
        }
    } else if (s.size() == 8) {
        // YYYYMMDD
        if (!parse_fixed_digits(s, 0, 4, p.year) || !parse_fixed_digits(s, 4, 2, p.month) ||
            !parse_fixed_digits(s, 6, 2, p.day)) {
            return std::nullopt;
        }
    } else if (s.size() == 14) {
        // YYYYMMDDhhmmss
        if (!parse_fixed_digits(s, 0, 4, p.year) || !parse_fixed_digits(s, 4, 2, p.month) ||
            !parse_fixed_digits(s, 6, 2, p.day) || !parse_fixed_digits(s, 8, 2, p.hour) ||
            !parse_fixed_digits(s, 10, 2, p.minute) || !parse_fixed_digits(s, 12, 2, p.second)) {
            return std::nullopt;
        }
    } else {
        return std::nullopt;
    }

    if (!is_valid_parts(p)) {
        return std::nullopt;
    }
    return pack_parts_unchecked(p);
}

Timestamp parse_timestamp(std::string_view text) {
    const auto ts = try_parse_timestamp(text);
    if (!ts.has_value()) {
        throw std::invalid_argument("Invalid timestamp string: '" + std::string(text) + "'");
    }
    return *ts;
}

std::string format_timestamp(Timestamp ts, bool include_time) {
    const DateTimeParts p = unpack_timestamp(ts);
    char buf[32];
    int written = 0;
    if (include_time) {
        written = std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d %02d:%02d:%02d", p.year, p.month,
                                p.day, p.hour, p.minute, p.second);
    } else {
        written = std::snprintf(buf, sizeof(buf), "%04d-%02d-%02d", p.year, p.month, p.day);
    }
    if (written < 0 || static_cast<std::size_t>(written) >= sizeof(buf)) {
        throw std::runtime_error("Failed to format timestamp");
    }
    return std::string(buf, static_cast<std::size_t>(written));
}

bool is_finite_positive(double value) noexcept {
    return std::isfinite(value) && value > 0.0;
}

bool is_valid_bar(const Bar& bar, std::string* reason) {
    if (!is_valid_timestamp(bar.ts)) {
        set_reason(reason, "invalid timestamp");
        return false;
    }
    if (bar.symbol.empty()) {
        set_reason(reason, "empty symbol");
        return false;
    }
    if (!is_finite_positive(bar.open) || !is_finite_positive(bar.high) ||
        !is_finite_positive(bar.low) || !is_finite_positive(bar.close)) {
        set_reason(reason, "OHLC prices must be finite and > 0");
        return false;
    }
    if (!std::isfinite(bar.volume) || bar.volume < 0.0) {
        set_reason(reason, "volume must be finite and >= 0");
        return false;
    }
    if (bar.low > bar.high) {
        set_reason(reason, "low exceeds high");
        return false;
    }
    if (bar.open < bar.low || bar.open > bar.high) {
        set_reason(reason, "open outside [low, high]");
        return false;
    }
    if (bar.close < bar.low || bar.close > bar.high) {
        set_reason(reason, "close outside [low, high]");
        return false;
    }
    return true;
}

std::optional<std::int64_t> checked_add_i64(std::int64_t a, std::int64_t b) noexcept {
    constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    if (b > 0 && a > kMax - b) {
        return std::nullopt;
    }
    if (b < 0 && a < kMin - b) {
        return std::nullopt;
    }
    return a + b;
}

std::optional<std::int64_t> checked_sub_i64(std::int64_t a, std::int64_t b) noexcept {
    constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    if (b < 0 && a > kMax + b) {
        return std::nullopt;
    }
    if (b > 0 && a < kMin + b) {
        return std::nullopt;
    }
    return a - b;
}

std::optional<std::int64_t> checked_mul_i64(std::int64_t a, std::int64_t b) noexcept {
    constexpr auto kMin = std::numeric_limits<std::int64_t>::min();
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    if (a == 0 || b == 0) {
        return 0;
    }
    if (a > 0) {
        if (b > 0) {
            if (a > kMax / b) {
                return std::nullopt;
            }
        } else {
            if (b < kMin / a) {
                return std::nullopt;
            }
        }
    } else {
        if (b > 0) {
            if (a < kMin / b) {
                return std::nullopt;
            }
        } else {
            if (a < kMax / b) {
                return std::nullopt;
            }
        }
    }
    return a * b;
}

std::string_view to_string(Side side) noexcept {
    return side == Side::Buy ? "BUY" : "SELL";
}

std::string_view to_string(OrderType type) noexcept {
    return type == OrderType::Market ? "MARKET" : "LIMIT";
}

}  // namespace qbt

