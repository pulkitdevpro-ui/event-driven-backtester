#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <filesystem>
#include <fstream>
#include <iomanip>
#include <iostream>
#include <random>
#include <stdexcept>
#include <string>
#include <string_view>
#include <vector>

#include "qbt/types.hpp"

namespace {

constexpr double kPi = 3.14159265358979323846;

enum class Regime { Bull = 0, Bear = 1, Sideways = 2 };

struct RegimeParams {
    double annual_drift;
    double annual_vol;
    double volume_mult;
    std::array<double, 3> transition;  // cumulative probs -> Bull, Bear, Sideways
};

// Markov regime parameters calibrated to create realistic trending, drawdown, and range periods.
constexpr std::array<RegimeParams, 3> kRegimes = {{
    {0.16, 0.14, 1.0, {0.992, 0.996, 1.0}},   // Bull
    {-0.22, 0.30, 1.8, {0.008, 0.988, 1.0}},  // Bear
    {0.02, 0.12, 0.85, {0.006, 0.012, 1.0}},  // Sideways
}};

struct SymbolSpec {
    const char* ticker;
    double initial_price;
    double base_volume;
    double drift_offset;
    double vol_scale;
    std::uint64_t seed_salt;
};

// Cross-platform uniform [0, 1) draw using exactly 53 random bits.
double next_uniform(std::mt19937_64& rng) {
    constexpr double kInv53 = 1.0 / 9007199254740992.0;  // 2^-53
    return static_cast<double>(rng() >> 11) * kInv53;
}

// Explicit Box-Muller transform avoids stdlib-dependent std::normal_distribution differences.
double next_normal(std::mt19937_64& rng) {
    double u1 = next_uniform(rng);
    const double u2 = next_uniform(rng);
    if (u1 < 1e-12) {
        u1 = 1e-12;
    }
    return std::sqrt(-2.0 * std::log(u1)) * std::cos(2.0 * kPi * u2);
}

// Sakamoto's algorithm: returns 0=Sunday .. 6=Saturday without relying on locale or time_t.
int day_of_week(int year, int month, int day) {
    static constexpr std::array<int, 12> kOffsets = {0, 3, 2, 5, 0, 3, 5, 1, 4, 6, 2, 4};
    int y = year;
    if (month < 3) {
        y -= 1;
    }
    return (y + y / 4 - y / 100 + y / 400 + kOffsets[static_cast<std::size_t>(month - 1)] + day) %
           7;
}

std::vector<qbt::Timestamp> generate_business_days(int start_year, int years) {
    std::vector<qbt::Timestamp> dates;
    dates.reserve(static_cast<std::size_t>(years) * 262);
    for (int y = start_year; y < start_year + years; ++y) {
        for (int m = 1; m <= 12; ++m) {
            const int dim = qbt::days_in_month(y, m);
            for (int d = 1; d <= dim; ++d) {
                const int dow = day_of_week(y, m, d);
                if (dow == 0 || dow == 6) {
                    continue;
                }
                dates.push_back(qbt::make_timestamp(y, m, d));
            }
        }
    }
    return dates;
}

bool has_parent_traversal(const std::filesystem::path& p) {
    for (const auto& part : p) {
        if (part == "..") {
            return true;
        }
    }
    return false;
}

std::filesystem::path validate_output_dir(const std::filesystem::path& raw_out) {
    if (raw_out.empty()) {
        throw std::invalid_argument("Output directory must not be empty");
    }
    if (has_parent_traversal(raw_out)) {
        throw std::invalid_argument("Output directory must not contain '..' path traversal");
    }
    return raw_out.lexically_normal();
}

std::uint64_t parse_u64_arg(std::string_view text, const char* name) {
    if (text.empty()) {
        throw std::invalid_argument(std::string("Invalid non-negative integer for ") + name);
    }
    for (char ch : text) {
        if (ch < '0' || ch > '9') {
            throw std::invalid_argument(std::string("Expected ASCII digits for ") + name);
        }
    }
    const std::string s(text);
    std::size_t idx = 0;
    const std::uint64_t val = std::stoull(s, &idx);
    if (idx != s.size()) {
        throw std::invalid_argument(std::string("Trailing characters in ") + name);
    }
    return val;
}

int parse_int_arg(std::string_view text, const char* name) {
    if (text.empty()) {
        throw std::invalid_argument(std::string("Empty integer for ") + name);
    }
    std::size_t start = (text.front() == '-') ? 1 : 0;
    if (start >= text.size()) {
        throw std::invalid_argument(std::string("Invalid integer for ") + name);
    }
    for (std::size_t i = start; i < text.size(); ++i) {
        if (text[i] < '0' || text[i] > '9') {
            throw std::invalid_argument(std::string("Expected ASCII integer for ") + name);
        }
    }
    const std::string s(text);
    std::size_t idx = 0;
    const int val = std::stoi(s, &idx);
    if (idx != s.size()) {
        throw std::invalid_argument(std::string("Trailing characters in ") + name);
    }
    return val;
}

Regime step_regime(Regime current, std::mt19937_64& rng) {
    const double u = next_uniform(rng);
    const auto& tr = kRegimes[static_cast<std::size_t>(current)].transition;
    if (u < tr[0]) {
        return Regime::Bull;
    }
    if (u < tr[1]) {
        return Regime::Bear;
    }
    return Regime::Sideways;
}

void write_symbol_csv(const std::filesystem::path& out_dir, const SymbolSpec& spec,
                      const std::vector<qbt::Timestamp>& dates, std::uint64_t base_seed) {
    const std::filesystem::path file_path = out_dir / (std::string(spec.ticker) + ".csv");
    std::ofstream out(file_path, std::ios::binary);
    if (!out.is_open()) {
        throw std::runtime_error("Failed to open output file: " + file_path.string());
    }

    std::mt19937_64 rng(base_seed ^ spec.seed_salt);
    Regime regime = Regime::Bull;
    double prev_close = spec.initial_price;
    constexpr double kDt = 1.0 / 252.0;
    const double sqrt_dt = std::sqrt(kDt);

    out << "Date,Open,High,Low,Close,Adj Close,Volume\n";
    out << std::fixed << std::setprecision(4);

    for (const qbt::Timestamp ts : dates) {
        regime = step_regime(regime, rng);
        const RegimeParams& rp = kRegimes[static_cast<std::size_t>(regime)];
        const double mu = rp.annual_drift + spec.drift_offset;
        const double sigma = std::max(0.05, rp.annual_vol * spec.vol_scale);

        // Model small overnight gap so next-open market fills differ realistically from prior close.
        const double gap = 0.25 * sigma * sqrt_dt * next_normal(rng);
        double open = std::max(0.01, prev_close * std::exp(gap));

        const double z = next_normal(rng);
        const double ret = (mu - 0.5 * sigma * sigma) * kDt + sigma * sqrt_dt * z;
        double close = std::max(0.01, open * std::exp(ret));

        const double high_ext = 1.0 + std::abs(next_normal(rng)) * 0.45 * sigma * sqrt_dt;
        const double low_ext =
            std::max(0.50, 1.0 - std::abs(next_normal(rng)) * 0.45 * sigma * sqrt_dt);
        const double high = std::max(open, close) * high_ext;
        const double low = std::max(0.01, std::min(open, close) * low_ext);

        const double vol_noise = 0.7 + 0.6 * next_uniform(rng) + 0.35 * std::abs(z);
        const std::int64_t volume = std::max<std::int64_t>(
            1000, static_cast<std::int64_t>(std::llround(spec.base_volume * rp.volume_mult *
                                                         vol_noise)));

        out << qbt::format_timestamp(ts) << ',' << open << ',' << high << ',' << low << ',' << close
            << ',' << close << ',' << volume << '\n';
        prev_close = close;
    }

    if (!out.good()) {
        throw std::runtime_error("I/O error while writing: " + file_path.string());
    }
}

void print_usage() {
    std::cout << "Usage: gen_data [--out DIR] [--years N] [--start-year YYYY] [--seed SEED]\n"
              << "Defaults: --out data --years 10 --start-year 2016 --seed 20260101\n";
}

}  // namespace

int main(int argc, char* argv[]) {
    try {
        std::filesystem::path out_dir = "data";
        int years = 10;
        int start_year = 2016;
        std::uint64_t seed = 20260101ULL;

        for (int i = 1; i < argc; ++i) {
            const std::string_view arg(argv[i]);
            if (arg == "--help" || arg == "-h") {
                print_usage();
                return 0;
            }
            if (i + 1 >= argc) {
                throw std::invalid_argument("Missing value for argument: " + std::string(arg));
            }
            const std::string_view val(argv[++i]);
            if (arg == "--out") {
                out_dir = val;
            } else if (arg == "--years") {
                years = parse_int_arg(val, "--years");
            } else if (arg == "--start-year") {
                start_year = parse_int_arg(val, "--start-year");
            } else if (arg == "--seed") {
                seed = parse_u64_arg(val, "--seed");
            } else {
                throw std::invalid_argument("Unknown argument: " + std::string(arg));
            }
        }

        if (years < 1 || years > 50) {
            throw std::invalid_argument("--years must be between 1 and 50");
        }
        if (start_year < 1900 || start_year + years > 9999) {
            throw std::invalid_argument("--start-year out of valid range");
        }
        const std::filesystem::path safe_dir = validate_output_dir(out_dir);
        std::filesystem::create_directories(safe_dir);

        const std::vector<qbt::Timestamp> dates = generate_business_days(start_year, years);
        constexpr std::array<SymbolSpec, 3> kSymbols = {{
            {"AAA", 100.0, 1200000.0, 0.01, 1.00, 0xA11CE0001ULL},
            {"BBB", 250.0, 850000.0, -0.02, 1.20, 0xB22CF0002ULL},
            {"CCC", 50.0, 2400000.0, 0.03, 0.85, 0xC33DA0003ULL},
        }};

        for (const SymbolSpec& spec : kSymbols) {
            write_symbol_csv(safe_dir, spec, dates, seed);
        }

        std::cout << "Generated " << kSymbols.size() << " symbols x " << dates.size()
                  << " business days (seed=" << seed << ") in " << safe_dir.string() << '\n';
        return 0;
    } catch (const std::exception& ex) {
        std::cerr << "Error: " << ex.what() << '\n';
        return 1;
    }
}
