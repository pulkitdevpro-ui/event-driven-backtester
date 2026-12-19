#include <gtest/gtest.h>

#include <atomic>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <limits>
#include <stdexcept>
#include <string>
#include <vector>

#include "qbt/data_feed.hpp"
#include "qbt/types.hpp"

namespace {

class TempDir {
public:
    TempDir() {
        static std::atomic<int> counter{0};
        path_ = std::filesystem::temp_directory_path() /
                ("qbt_feed_test_" + std::to_string(counter.fetch_add(1)));
        std::filesystem::remove_all(path_);
        std::filesystem::create_directories(path_);
    }

    ~TempDir() {
        std::error_code ec;
        std::filesystem::remove_all(path_, ec);
    }

    std::filesystem::path write(const std::string& filename, const std::string& contents) const {
        const auto p = path_ / filename;
        std::ofstream out(p, std::ios::binary);
        out << contents;
        out.close();
        return p;
    }

private:
    std::filesystem::path path_;
};

TEST(TimestampTest, ParsesAndFormatsValidDates) {
    const auto d = qbt::parse_timestamp("2024-02-29");
    EXPECT_EQ(d, 20240229000000LL);
    EXPECT_EQ(qbt::format_timestamp(d), "2024-02-29");
    EXPECT_EQ(qbt::format_timestamp(d, true), "2024-02-29 00:00:00");

    const auto dt_space = qbt::parse_timestamp("2023-11-05 14:30:45");
    EXPECT_EQ(dt_space, 20231105143045LL);
    EXPECT_EQ(qbt::format_timestamp(dt_space, true), "2023-11-05 14:30:45");

    EXPECT_EQ(qbt::parse_timestamp("2023-11-05T09:15:00"), 20231105091500LL);
    EXPECT_EQ(qbt::parse_timestamp("20230131"), 20230131000000LL);
    EXPECT_EQ(qbt::parse_timestamp("20230131093000"), 20230131093000LL);
    EXPECT_EQ(qbt::parse_timestamp("  2000-02-29  "), 20000229000000LL);
}

TEST(TimestampTest, RejectsInvalidCalendarDatesAndGarbage) {
    EXPECT_FALSE(qbt::try_parse_timestamp("2023-02-29").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("1900-02-29").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("2023-13-01").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("2023-04-31").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("2023-01-01 24:00:00").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("2023-01-01 12:60:00").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("2023-01-01 12:00:60").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("2023-01-01abc").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("1899-12-31").has_value());
    EXPECT_FALSE(qbt::try_parse_timestamp("").has_value());
    EXPECT_THROW((void)qbt::parse_timestamp("2023-02-29"), std::invalid_argument);
    EXPECT_THROW((void)qbt::make_timestamp(2023, 2, 29), std::invalid_argument);
    EXPECT_FALSE(qbt::is_valid_timestamp(20230229000000LL));
}

TEST(CheckedMathTest, DetectsSigned64BitOverflow) {
    constexpr auto kMax = std::numeric_limits<std::int64_t>::max();
    constexpr auto kMin = std::numeric_limits<std::int64_t>::min();

    EXPECT_EQ(qbt::checked_add_i64(10, 20), 30);
    EXPECT_FALSE(qbt::checked_add_i64(kMax, 1).has_value());
    EXPECT_FALSE(qbt::checked_add_i64(kMin, -1).has_value());

    EXPECT_EQ(qbt::checked_sub_i64(5, 8), -3);
    EXPECT_FALSE(qbt::checked_sub_i64(kMin, 1).has_value());
    EXPECT_FALSE(qbt::checked_sub_i64(kMax, -1).has_value());

    EXPECT_EQ(qbt::checked_mul_i64(-3, 7), -21);
    EXPECT_FALSE(qbt::checked_mul_i64(kMax, 2).has_value());
    EXPECT_FALSE(qbt::checked_mul_i64(kMin, -1).has_value());
}

TEST(CsvLoaderTest, LoadsYahooFormatIgnoresAdjCloseSortsAndDedupes) {
    TempDir tmp;
    const auto file = tmp.write(
        "aaa.csv",
        "\xEF\xBB\xBF" "Date,Open,High,Low,Close,Adj Close,Volume\r\n"
        "2023-01-04,102,105,101,104,999,1500\r\n"
        "2023-01-02,100,103,99,102,888,1000\r\n"
        "2023-01-02,110,111,109,110,777,2000\r\n"  // duplicate timestamp (keep first)
        "2023-01-03,null,104,99,101,888,1200\r\n"   // null price
        "2023-01-05,100,98,97,99,888,1200\r\n"      // open > high
        "2023-01-06,100,102,103,101,888,1200\r\n"   // low > high
        "2023-01-09,100,105,99,NaN,888,1200\r\n"    // NaN close
        "2023-01-10,100,105,99,inf,888,1200\r\n"    // Inf close
        "2023-01-11,100,105,99,102,888,-10\r\n"     // negative volume
        "2023-01-12,100,105,99,102,888\r\n"         // wrong column count
        "2023-02-29,100,105,99,102,888,100\r\n"     // invalid leap date
        "2023-01-13,100,105,99,102abc,888,100\r\n"  // trailing junk
        "2023-01-03,102,106,100,103,555,1100\r\n");

    const auto res = qbt::load_csv_bars(file, qbt::infer_symbol_from_path(file));
    ASSERT_EQ(res.bars.size(), 3u);
    EXPECT_EQ(res.bars[0].symbol, "AAA");
    EXPECT_EQ(res.bars[0].ts, 20230102000000LL);
    EXPECT_DOUBLE_EQ(res.bars[0].close, 102.0);
    EXPECT_EQ(res.bars[1].ts, 20230103000000LL);
    EXPECT_DOUBLE_EQ(res.bars[1].close, 103.0);
    EXPECT_EQ(res.bars[2].ts, 20230104000000LL);
    EXPECT_DOUBLE_EQ(res.bars[2].close, 104.0);

    EXPECT_EQ(res.stats.total_rows, 13u);
    EXPECT_EQ(res.stats.accepted_rows, 3u);
    EXPECT_EQ(res.stats.duplicate_rows, 1u);
    EXPECT_EQ(res.stats.skipped_bad_rows, 9u);
    EXPECT_FALSE(res.stats.warnings.empty());
}

TEST(CsvLoaderTest, RejectsMissingFileOversizedFileAndBadHeader) {
    TempDir tmp;
    EXPECT_THROW((void)qbt::load_csv_bars(tmp.write("empty.csv", ""), "AAA"), std::runtime_error);
    EXPECT_THROW((void)qbt::load_csv_bars(tmp.write("badhdr.csv", "Date,Open,High,Low\n"), "AAA"),
                 std::runtime_error);
    EXPECT_THROW((void)qbt::load_csv_bars(std::filesystem::path("does_not_exist_qbt.csv"), "AAA"),
                 std::runtime_error);

    const auto small = tmp.write("small.csv",
                                 "Date,Open,High,Low,Close,Volume\n"
                                 "2023-01-02,10,11,9,10,100\n");
    qbt::LoadOptions opts;
    opts.max_file_bytes = 10;
    EXPECT_THROW((void)qbt::load_csv_bars(small, "AAA", opts), std::runtime_error);
}

TEST(HistoricalFeedTest, MergesMultipleSymbolsByTimestampThenSymbol) {
    TempDir tmp;
    const auto bbb = tmp.write("BBB.csv",
                               "Date,Open,High,Low,Close,Volume\n"
                               "2023-01-03,20,22,19,21,500\n"
                               "2023-01-02,19,21,18,20,400\n");
    const auto aaa = tmp.write("AAA.csv",
                               "Date,Open,High,Low,Close,Volume\n"
                               "2023-01-02,10,12,9,11,300\n"
                               "2023-01-04,11,13,10,12,350\n");

    qbt::HistoricalFeed feed;
    feed.load_csv(bbb, "BBB");
    feed.load_csv(aaa, "AAA");
    // Adding an overlapping duplicate (ts, symbol) must be dropped on finalize.
    feed.add_bars({qbt::Bar{20230102000000LL, "AAA", 99.0, 100.0, 98.0, 99.0, 10.0}});
    feed.reset();

    ASSERT_EQ(feed.size(), 4u);
    EXPECT_EQ(feed.dropped_duplicates(), 1u);
    EXPECT_EQ(feed.symbols(), (std::vector<std::string>{"AAA", "BBB"}));

    const auto& b0 = feed.next();
    EXPECT_EQ(b0.ts, 20230102000000LL);
    EXPECT_EQ(b0.symbol, "AAA");
    EXPECT_DOUBLE_EQ(b0.close, 11.0);

    const auto& b1 = feed.next();
    EXPECT_EQ(b1.ts, 20230102000000LL);
    EXPECT_EQ(b1.symbol, "BBB");

    const auto& b2 = feed.next();
    EXPECT_EQ(b2.ts, 20230103000000LL);
    EXPECT_EQ(b2.symbol, "BBB");

    const auto& b3 = feed.next();
    EXPECT_EQ(b3.ts, 20230104000000LL);
    EXPECT_EQ(b3.symbol, "AAA");

    EXPECT_FALSE(feed.has_next());
    EXPECT_THROW((void)feed.next(), std::out_of_range);
}

TEST(HistoricalFeedTest, RejectsInvalidManualBars) {
    qbt::HistoricalFeed feed;
    EXPECT_THROW(feed.add_bars({qbt::Bar{20230102000000LL, "AAA", 10.0, 9.0, 8.0, 9.5, 100.0}}),
                 std::invalid_argument);
}

TEST(CsvLoaderTest, HandlesBomWithWhitespaceQuotedFieldsAndCrlfBoundary) {
    TempDir tmp;
    const auto bom_file = tmp.write(
        "bom.csv",
        "\xEF\xBB\xBF Date,Open,High,Low,Close,\"Notes, Extra\",Volume\r\n"
        "\"2023-01-02\",10,12,9,11,\"a, \"\"quoted\"\" note\",500\r\n"
        "2023-01-03,0x1p4,18,15,17,\"hex reject\",500\r\n");
    const auto res = qbt::load_csv_bars(bom_file, "AAA");
    ASSERT_EQ(res.bars.size(), 1u);
    EXPECT_EQ(res.bars[0].ts, 20230102000000LL);
    EXPECT_EQ(res.stats.skipped_bad_rows, 1u);

    // Valid CRLF line whose payload length equals max_line_bytes must not be rejected.
    const std::string header = "Date,Open,High,Low,Close,Volume";
    const std::string row = "2023-01-02,10,12,9,11,500";
    qbt::LoadOptions opts;
    opts.max_line_bytes = header.size();
    const auto exact_file = tmp.write("exact.csv", header + "\r\n" + row + "\r\n");
    const auto exact_res = qbt::load_csv_bars(exact_file, "AAA", opts);
    ASSERT_EQ(exact_res.bars.size(), 1u);
    EXPECT_EQ(exact_res.stats.skipped_bad_rows, 0u);
}

TEST(CsvLoaderTest, CapsWarningsAndResetsCursorOnMidIterationAdd) {
    TempDir tmp;
    std::string content = "Date,Open,High,Low,Close,Volume\n";
    for (int i = 0; i < 10; ++i) {
        content += "bad,bad,bad,bad,bad,bad\n";
    }
    qbt::LoadOptions opts;
    opts.max_warnings = 3;
    const auto res = qbt::load_csv_bars(tmp.write("manybad.csv", content), "AAA", opts);
    EXPECT_EQ(res.stats.skipped_bad_rows, 10u);
    EXPECT_EQ(res.stats.warnings.size(), 3u);

    qbt::HistoricalFeed feed;
    feed.add_bars({
        qbt::Bar{20230102000000LL, "AAA", 10.0, 11.0, 9.0, 10.5, 100.0},
        qbt::Bar{20230103000000LL, "AAA", 10.5, 12.0, 10.0, 11.0, 100.0},
    });
    feed.reset();
    EXPECT_EQ(feed.next().ts, 20230102000000LL);
    // Mid-iteration add with a duplicate resets cursor safely instead of throwing out_of_range.
    feed.add_bars({
        qbt::Bar{20230102000000LL, "AAA", 10.0, 11.0, 9.0, 10.5, 100.0},
        qbt::Bar{20230101000000LL, "AAA", 9.0, 10.0, 8.5, 9.5, 100.0},
    });
    ASSERT_TRUE(feed.has_next());
    EXPECT_EQ(feed.next().ts, 20230101000000LL);
    EXPECT_EQ(feed.size(), 3u);
}

}  // namespace

