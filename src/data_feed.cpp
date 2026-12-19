#include "qbt/data_feed.hpp"

#include <algorithm>
#include <cctype>
#include <cmath>
#include <fstream>
#include <locale>
#include <optional>
#include <set>
#include <sstream>
#include <stdexcept>
#include <string_view>

namespace qbt {
namespace {

std::string to_lower_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::tolower(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::string to_upper_ascii(std::string_view sv) {
    std::string out;
    out.reserve(sv.size());
    for (char ch : sv) {
        out.push_back(static_cast<char>(std::toupper(static_cast<unsigned char>(ch))));
    }
    return out;
}

std::string trim_ascii(std::string_view sv) {
    auto is_ws = [](char ch) { return ch == ' ' || ch == '\t' || ch == '\r' || ch == '\n'; };
    while (!sv.empty() && is_ws(sv.front())) {
        sv.remove_prefix(1);
    }
    while (!sv.empty() && is_ws(sv.back())) {
        sv.remove_suffix(1);
    }
    return std::string(sv);
}

void record_warning(LoadStats& stats, std::size_t max_warnings, std::string msg) {
    if (stats.warnings.size() < max_warnings) {
        stats.warnings.push_back(std::move(msg));
    }
}

bool read_line_bounded(std::ifstream& in, std::string& line, std::size_t max_bytes,
                       std::uint64_t& bytes_read, std::uint64_t max_file_bytes,
                       bool& exceeded_limit, bool& file_exceeded) {
    line.clear();
    exceeded_limit = false;
    file_exceeded = false;

    char ch = '\0';
    bool got_any = false;
    while (in.get(ch)) {
        ++bytes_read;
        if (bytes_read > max_file_bytes) {
            file_exceeded = true;
            return false;
        }
        got_any = true;
        if (ch == '\n') {
            break;
        }
        if (ch == '\r') {
            // Treat CRLF line endings cleanly without counting '\r' toward line payload length.
            if (in.peek() == '\n') {
                in.get(ch);
                ++bytes_read;
                if (bytes_read > max_file_bytes) {
                    file_exceeded = true;
                    return false;
                }
            }
            break;
        }
        if (line.size() >= max_bytes) {
            exceeded_limit = true;
            // Drain rest of oversized line while still bounding total bytes read.
            while (in.get(ch)) {
                ++bytes_read;
                if (bytes_read > max_file_bytes) {
                    file_exceeded = true;
                    return false;
                }
                if (ch == '\n') {
                    break;
                }
            }
            break;
        }
        line.push_back(ch);
    }
    return got_any;
}

bool split_csv_line(std::string_view line, std::vector<std::string>& fields,
                    std::string& error_msg) {
    fields.clear();
    std::string current;
    bool in_quotes = false;
    bool field_started_quoted = false;
    bool saw_closing_quote = false;

    for (std::size_t i = 0; i < line.size(); ++i) {
        const char ch = line[i];
        if (in_quotes) {
            if (ch == '"') {
                if (i + 1 < line.size() && line[i + 1] == '"') {
                    current.push_back('"');
                    ++i;
                } else {
                    in_quotes = false;
                    saw_closing_quote = true;
                }
            } else {
                current.push_back(ch);
            }
            continue;
        }

        if (ch == ',') {
            fields.push_back(std::move(current));
            current.clear();
            field_started_quoted = false;
            saw_closing_quote = false;
            continue;
        }
        if (ch == '"') {
            if (!current.empty() || saw_closing_quote) {
                error_msg = "unexpected quote inside CSV field";
                return false;
            }
            in_quotes = true;
            field_started_quoted = true;
            continue;
        }
        if (field_started_quoted && saw_closing_quote && ch != ' ' && ch != '\t') {
            error_msg = "trailing characters after closing quote";
            return false;
        }
        if (!(field_started_quoted && saw_closing_quote)) {
            current.push_back(ch);
        }
    }

    if (in_quotes) {
        error_msg = "unterminated quoted CSV field";
        return false;
    }
    fields.push_back(std::move(current));
    return true;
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

std::optional<double> parse_strict_double(std::string_view raw) {
    const std::string trimmed = trim_ascii(raw);
    // Strict decimal grammar rejects empty, null, NaN, Inf, hex floats, and trailing garbage
    // before parsing under the classic C locale so host LC_NUMERIC cannot break commas/dots.
    if (!is_strict_decimal(trimmed)) {
        return std::nullopt;
    }
    std::istringstream iss(trimmed);
    iss.imbue(std::locale::classic());
    double val = 0.0;
    iss >> val;
    if (iss.fail() || !iss.eof() || !std::isfinite(val)) {
        return std::nullopt;
    }
    return val;
}

struct HeaderIndices {
    std::size_t column_count = 0;
    std::optional<std::size_t> date;
    std::optional<std::size_t> open;
    std::optional<std::size_t> high;
    std::optional<std::size_t> low;
    std::optional<std::size_t> close;
    std::optional<std::size_t> volume;
};

HeaderIndices parse_header(const std::vector<std::string>& cols) {
    HeaderIndices idx;
    idx.column_count = cols.size();

    auto assign_once = [](std::optional<std::size_t>& slot, std::size_t pos,
                          std::string_view name) {
        if (slot.has_value()) {
            throw std::runtime_error("Duplicate required CSV header column: " + std::string(name));
        }
        slot = pos;
    };

    for (std::size_t i = 0; i < cols.size(); ++i) {
        std::string_view raw_col = cols[i];
        // Strip UTF-8 BOM before trimming so "\xEF\xBB\xBF Date" matches "date".
        if (i == 0 && raw_col.size() >= 3 && static_cast<unsigned char>(raw_col[0]) == 0xEF &&
            static_cast<unsigned char>(raw_col[1]) == 0xBB &&
            static_cast<unsigned char>(raw_col[2]) == 0xBF) {
            raw_col.remove_prefix(3);
        }
        const std::string name = to_lower_ascii(trim_ascii(raw_col));
        if (name == "date" || name == "timestamp") {
            assign_once(idx.date, i, "date/timestamp");
        } else if (name == "open") {
            assign_once(idx.open, i, "open");
        } else if (name == "high") {
            assign_once(idx.high, i, "high");
        } else if (name == "low") {
            assign_once(idx.low, i, "low");
        } else if (name == "close") {
            assign_once(idx.close, i, "close");
        } else if (name == "volume") {
            assign_once(idx.volume, i, "volume");
        }
        // "adj close" and any auxiliary columns are intentionally ignored.
    }

    if (!idx.date || !idx.open || !idx.high || !idx.low || !idx.close || !idx.volume) {
        throw std::runtime_error(
            "CSV header must include Date (or Timestamp), Open, High, Low, Close, Volume");
    }
    return idx;
}

bool is_blank_line(std::string_view line) noexcept {
    for (char ch : line) {
        if (ch != ' ' && ch != '\t' && ch != '\r' && ch != '\n') {
            return false;
        }
    }
    return true;
}

}  // namespace

std::string infer_symbol_from_path(const std::filesystem::path& path) {
    const std::string stem = trim_ascii(path.stem().string());
    if (stem.empty()) {
        throw std::invalid_argument("Cannot infer symbol from empty filename: " + path.string());
    }
    return to_upper_ascii(stem);
}

LoadResult load_csv_bars(const std::filesystem::path& path, const std::string& symbol,
                         const LoadOptions& opts) {
    if (symbol.empty()) {
        throw std::invalid_argument("Symbol must not be empty when loading CSV: " + path.string());
    }
    std::error_code ec;
    if (!std::filesystem::exists(path, ec) || ec) {
        throw std::runtime_error("CSV file does not exist or cannot be accessed: " + path.string());
    }
    if (!std::filesystem::is_regular_file(path, ec) || ec) {
        throw std::runtime_error("CSV path is not a regular file: " + path.string());
    }
    const std::uintmax_t file_size = std::filesystem::file_size(path, ec);
    if (ec) {
        throw std::runtime_error("Failed to inspect CSV file size: " + path.string());
    }
    if (file_size > opts.max_file_bytes) {
        throw std::runtime_error("CSV file exceeds maximum allowed size of " +
                                 std::to_string(opts.max_file_bytes) + " bytes: " + path.string());
    }

    std::ifstream in(path, std::ios::binary);
    if (!in.is_open()) {
        throw std::runtime_error("Failed to open CSV file: " + path.string());
    }

    LoadResult result;
    std::string line;
    bool line_too_long = false;
    bool file_exceeded = false;
    std::uint64_t bytes_read = 0;
    std::size_t line_no = 0;

    // Skip any leading blank lines before the header.
    bool got_header = false;
    while (read_line_bounded(in, line, opts.max_line_bytes, bytes_read, opts.max_file_bytes,
                             line_too_long, file_exceeded)) {
        ++line_no;
        if (line_too_long) {
            throw std::runtime_error("CSV header line exceeds maximum allowed length");
        }
        if (!is_blank_line(line)) {
            got_header = true;
            break;
        }
    }
    if (file_exceeded) {
        throw std::runtime_error("CSV file exceeds maximum allowed size of " +
                                 std::to_string(opts.max_file_bytes) + " bytes: " + path.string());
    }
    if (!got_header) {
        throw std::runtime_error("CSV file is empty: " + path.string());
    }

    std::vector<std::string> fields;
    std::string csv_err;
    if (!split_csv_line(line, fields, csv_err)) {
        throw std::runtime_error("Malformed CSV header on line " + std::to_string(line_no) + ": " +
                                 csv_err);
    }
    const HeaderIndices hdr = parse_header(fields);

    std::vector<Bar> parsed;
    while (read_line_bounded(in, line, opts.max_line_bytes, bytes_read, opts.max_file_bytes,
                             line_too_long, file_exceeded)) {
        ++line_no;
        if (line_too_long) {
            ++result.stats.total_rows;
            ++result.stats.skipped_bad_rows;
            record_warning(result.stats, opts.max_warnings,
                           "line " + std::to_string(line_no) + ": line exceeds max_line_bytes");
            continue;
        }
        if (is_blank_line(line)) {
            continue;
        }
        ++result.stats.total_rows;

        if (!split_csv_line(line, fields, csv_err)) {
            ++result.stats.skipped_bad_rows;
            record_warning(result.stats, opts.max_warnings,
                           "line " + std::to_string(line_no) + ": " + csv_err);
            continue;
        }
        if (fields.size() != hdr.column_count) {
            ++result.stats.skipped_bad_rows;
            record_warning(result.stats, opts.max_warnings,
                           "line " + std::to_string(line_no) + ": expected " +
                               std::to_string(hdr.column_count) + " columns, got " +
                               std::to_string(fields.size()));
            continue;
        }

        const auto ts = try_parse_timestamp(fields[*hdr.date]);
        if (!ts.has_value()) {
            ++result.stats.skipped_bad_rows;
            record_warning(result.stats, opts.max_warnings,
                           "line " + std::to_string(line_no) + ": invalid timestamp '" +
                               fields[*hdr.date] + "'");
            continue;
        }

        const auto open = parse_strict_double(fields[*hdr.open]);
        const auto high = parse_strict_double(fields[*hdr.high]);
        const auto low = parse_strict_double(fields[*hdr.low]);
        const auto close = parse_strict_double(fields[*hdr.close]);
        const auto volume = parse_strict_double(fields[*hdr.volume]);
        if (!open || !high || !low || !close || !volume) {
            ++result.stats.skipped_bad_rows;
            record_warning(result.stats, opts.max_warnings,
                           "line " + std::to_string(line_no) + ": invalid numeric OHLCV value");
            continue;
        }

        Bar bar{*ts, symbol, *open, *high, *low, *close, *volume};
        std::string reason;
        if (!is_valid_bar(bar, &reason)) {
            ++result.stats.skipped_bad_rows;
            record_warning(result.stats, opts.max_warnings,
                           "line " + std::to_string(line_no) + ": " + reason);
            continue;
        }
        parsed.push_back(std::move(bar));
    }
    if (file_exceeded) {
        throw std::runtime_error("CSV file exceeds maximum allowed size of " +
                                 std::to_string(opts.max_file_bytes) + " bytes: " + path.string());
    }
    if (in.bad()) {
        throw std::runtime_error("I/O error while reading CSV file: " + path.string());
    }

    // Stable sort keeps the first occurrence of duplicate timestamps deterministic.
    std::stable_sort(parsed.begin(), parsed.end(),
                     [](const Bar& lhs, const Bar& rhs) { return lhs.ts < rhs.ts; });

    result.bars.reserve(parsed.size());
    for (Bar& bar : parsed) {
        if (!result.bars.empty() && result.bars.back().ts == bar.ts) {
            ++result.stats.duplicate_rows;
            record_warning(result.stats, opts.max_warnings,
                           "duplicate timestamp skipped for " + symbol + ": " +
                               format_timestamp(bar.ts));
            continue;
        }
        result.bars.push_back(std::move(bar));
    }
    result.stats.accepted_rows = result.bars.size();
    return result;
}

LoadStats HistoricalFeed::load_csv(const std::filesystem::path& path, const std::string& symbol,
                                   const LoadOptions& opts) {
    LoadResult loaded = load_csv_bars(path, symbol, opts);
    add_bars(std::move(loaded.bars));
    return loaded.stats;
}

void HistoricalFeed::add_bars(std::vector<Bar> bars) {
    for (const Bar& bar : bars) {
        std::string reason;
        if (!is_valid_bar(bar, &reason)) {
            throw std::invalid_argument("Cannot add invalid bar to HistoricalFeed: " + reason);
        }
    }
    bars_.reserve(bars_.size() + bars.size());
    for (Bar& bar : bars) {
        bars_.push_back(std::move(bar));
    }
    // Reset cursor so mid-iteration additions can never leave cursor_ past a shrunk vector.
    cursor_ = 0;
    finalized_ = false;
}

void HistoricalFeed::finalize() {
    if (finalized_) {
        return;
    }
    std::stable_sort(bars_.begin(), bars_.end(), [](const Bar& lhs, const Bar& rhs) {
        if (lhs.ts != rhs.ts) {
            return lhs.ts < rhs.ts;
        }
        return lhs.symbol < rhs.symbol;
    });

    std::size_t write_idx = 0;
    for (std::size_t read_idx = 0; read_idx < bars_.size(); ++read_idx) {
        if (write_idx > 0 && bars_[write_idx - 1].ts == bars_[read_idx].ts &&
            bars_[write_idx - 1].symbol == bars_[read_idx].symbol) {
            ++dropped_duplicates_;
            continue;
        }
        if (write_idx != read_idx) {
            bars_[write_idx] = std::move(bars_[read_idx]);
        }
        ++write_idx;
    }
    bars_.resize(write_idx);
    finalized_ = true;
}

void HistoricalFeed::reset() {
    finalize();
    cursor_ = 0;
}

bool HistoricalFeed::has_next() const noexcept {
    return cursor_ < bars_.size();
}

const Bar& HistoricalFeed::next() {
    if (!finalized_) {
        finalize();
    }
    if (cursor_ >= bars_.size()) {
        throw std::out_of_range("HistoricalFeed::next() called past end of feed");
    }
    return bars_[cursor_++];
}

std::size_t HistoricalFeed::size() const noexcept {
    return bars_.size();
}

bool HistoricalFeed::empty() const noexcept {
    return bars_.empty();
}

const std::vector<Bar>& HistoricalFeed::bars() const noexcept {
    return bars_;
}

std::vector<std::string> HistoricalFeed::symbols() const {
    std::set<std::string> unique;
    for (const Bar& bar : bars_) {
        unique.insert(bar.symbol);
    }
    return std::vector<std::string>(unique.begin(), unique.end());
}

std::size_t HistoricalFeed::dropped_duplicates() const noexcept {
    return dropped_duplicates_;
}

}  // namespace qbt
