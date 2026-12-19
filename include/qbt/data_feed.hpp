#pragma once

#include "qbt/types.hpp"

#include <cstddef>
#include <cstdint>
#include <filesystem>
#include <string>
#include <vector>

namespace qbt {

// Summary of data-quality checks so corrupt or duplicate rows are never silently ignored.
struct LoadStats {
    std::size_t total_rows = 0;
    std::size_t accepted_rows = 0;
    std::size_t skipped_bad_rows = 0;
    std::size_t duplicate_rows = 0;
    std::vector<std::string> warnings;
};

// Defensive limits applied when treating CSV files as untrusted input.
struct LoadOptions {
    std::uint64_t max_file_bytes = 500ULL * 1024ULL * 1024ULL;
    std::size_t max_line_bytes = 64ULL * 1024ULL;
    std::size_t max_warnings = 50;
};

// Bars plus load diagnostics returned from CSV ingestion.
struct LoadResult {
    std::vector<Bar> bars;
    LoadStats stats;
};

// Derives an uppercase ticker symbol from a CSV filename (e.g. data/aaa.csv -> AAA).
[[nodiscard]] std::string infer_symbol_from_path(const std::filesystem::path& path);

// Loads, validates, sorts, and deduplicates Yahoo-style OHLCV CSV bars (Adj Close ignored).
// Throws std::runtime_error on unreadable/oversized files or invalid headers.
[[nodiscard]] LoadResult load_csv_bars(const std::filesystem::path& path,
                                       const std::string& symbol, const LoadOptions& opts = {});

// Replays historical bars across one or more symbols merged deterministically by (ts, symbol).
class HistoricalFeed {
public:
    // Loads a CSV file into the feed and returns its validation statistics.
    LoadStats load_csv(const std::filesystem::path& path, const std::string& symbol,
                       const LoadOptions& opts = {});

    // Appends validated bars; invalid bars throw std::invalid_argument to preserve invariants.
    void add_bars(std::vector<Bar> bars);

    // Sorts by (ts, symbol) and removes duplicate (ts, symbol) entries, keeping the first seen.
    void finalize();

    // Resets iteration to the beginning (finalizing first if new bars were added).
    void reset();

    // Returns true if at least one bar remains to be consumed.
    [[nodiscard]] bool has_next() const noexcept;

    // Returns the next bar in (ts, symbol) order; throws std::out_of_range when exhausted.
    [[nodiscard]] const Bar& next();

    // Total number of finalized bars currently stored in the feed.
    [[nodiscard]] std::size_t size() const noexcept;

    // True when the feed holds zero bars.
    [[nodiscard]] bool empty() const noexcept;

    // Read-only access to the underlying bar sequence (finalized if needed by const callers
    // only after finalize()/reset()).
    [[nodiscard]] const std::vector<Bar>& bars() const noexcept;

    // Sorted unique list of symbols present in the feed.
    [[nodiscard]] std::vector<std::string> symbols() const;

    // Number of duplicate (ts, symbol) bars dropped during merge finalization.
    [[nodiscard]] std::size_t dropped_duplicates() const noexcept;

private:
    std::vector<Bar> bars_;
    std::size_t cursor_ = 0;
    std::size_t dropped_duplicates_ = 0;
    bool finalized_ = true;
};

}  // namespace qbt

