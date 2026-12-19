#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <optional>
#include <stdexcept>
#include <vector>

namespace qbt {

// Fixed-capacity circular buffer providing O(1) push and oldest-element eviction
// without reallocating during bar-by-bar backtest loops.
template <typename T>
class RingBuffer {
public:
    explicit RingBuffer(std::size_t capacity) : data_(capacity) {
        if (capacity == 0) {
            throw std::invalid_argument("RingBuffer capacity must be > 0");
        }
    }

    // Appends value, overwriting and returning the evicted element when already full.
    std::optional<T> push(T value) {
        std::optional<T> evicted;
        if (count_ == data_.size()) {
            evicted = std::move(data_[head_]);
            data_[head_] = std::move(value);
            head_ = (head_ + 1) % data_.size();
        } else {
            const std::size_t tail = (head_ + count_) % data_.size();
            data_[tail] = std::move(value);
            ++count_;
        }
        return evicted;
    }

    // Returns the element at logical offset (0 = oldest, size()-1 = newest).
    [[nodiscard]] const T& operator[](std::size_t index) const {
        if (index >= count_) {
            throw std::out_of_range("RingBuffer index out of range");
        }
        return data_[(head_ + index) % data_.size()];
    }

    // Returns the newest pushed element; throws when empty.
    [[nodiscard]] const T& back() const {
        if (count_ == 0) {
            throw std::out_of_range("RingBuffer is empty");
        }
        return data_[(head_ + count_ - 1) % data_.size()];
    }

    // Returns the oldest retained element; throws when empty.
    [[nodiscard]] const T& front() const {
        if (count_ == 0) {
            throw std::out_of_range("RingBuffer is empty");
        }
        return data_[head_];
    }

    [[nodiscard]] std::size_t size() const noexcept { return count_; }
    [[nodiscard]] std::size_t capacity() const noexcept { return data_.size(); }
    [[nodiscard]] bool empty() const noexcept { return count_ == 0; }
    [[nodiscard]] bool full() const noexcept { return count_ == data_.size(); }

    void clear() noexcept {
        head_ = 0;
        count_ = 0;
    }

private:
    std::vector<T> data_;
    std::size_t head_ = 0;
    std::size_t count_ = 0;
};

// Simple Moving Average maintained in amortized O(1) per bar using a rolling sum over a RingBuffer,
// with periodic exact resync to prevent floating-point cancellation drift over long streams.
class SMA {
public:
    explicit SMA(std::size_t period)
        : period_(period),
          window_(period),
          resync_interval_(std::max<std::size_t>(1024, period * 64)) {
        if (period == 0) {
            throw std::invalid_argument("SMA period must be > 0");
        }
    }

    // Updates with the next observation; throws if value is NaN/Inf to protect state.
    double update(double value) {
        if (!std::isfinite(value)) {
            throw std::invalid_argument("SMA received non-finite value");
        }
        const double prev_abs_sum = std::abs(sum_);
        if (const auto evicted = window_.push(value); evicted.has_value()) {
            sum_ -= *evicted;
        }
        sum_ += value;
        ++updates_since_resync_;
        if (updates_since_resync_ >= resync_interval_ ||
            (prev_abs_sum > 0.0 && std::abs(sum_) <= 1e-8 * prev_abs_sum)) {
            recompute();
        }
        return current();
    }

    [[nodiscard]] bool ready() const noexcept { return window_.full(); }
    [[nodiscard]] std::size_t period() const noexcept { return period_; }
    [[nodiscard]] std::size_t count() const noexcept { return window_.size(); }

    // Returns the current rolling mean, or std::nullopt while still warming up.
    [[nodiscard]] std::optional<double> value() const noexcept {
        if (!ready()) {
            return std::nullopt;
        }
        return current();
    }

    void reset() noexcept {
        window_.clear();
        sum_ = 0.0;
        updates_since_resync_ = 0;
    }

private:
    void recompute() noexcept {
        double acc = 0.0;
        for (std::size_t i = 0; i < window_.size(); ++i) {
            acc += window_[i];
        }
        sum_ = acc;
        updates_since_resync_ = 0;
    }

    [[nodiscard]] double current() const noexcept {
        return sum_ / static_cast<double>(window_.size());
    }

    std::size_t period_;
    RingBuffer<double> window_;
    std::size_t resync_interval_;
    std::size_t updates_since_resync_ = 0;
    double sum_ = 0.0;
};

// Exponential Moving Average seeded with the initial period SMA for deterministic warmup.
class EMA {
public:
    explicit EMA(std::size_t period)
        : period_(period), alpha_(period > 0 ? 2.0 / (static_cast<double>(period) + 1.0) : 0.0) {
        if (period == 0) {
            throw std::invalid_argument("EMA period must be > 0");
        }
    }

    // Seeds from the first period observations' SMA, then applies O(1) exponential smoothing.
    double update(double value) {
        if (!std::isfinite(value)) {
            throw std::invalid_argument("EMA received non-finite value");
        }
        if (!initialized_) {
            seed_sum_ += value;
            ++seed_count_;
            if (seed_count_ == period_) {
                ema_ = seed_sum_ / static_cast<double>(period_);
                initialized_ = true;
            }
            return seed_sum_ / static_cast<double>(seed_count_);
        }
        ema_ = alpha_ * value + (1.0 - alpha_) * ema_;
        return ema_;
    }

    [[nodiscard]] bool ready() const noexcept { return initialized_; }
    [[nodiscard]] std::size_t period() const noexcept { return period_; }
    [[nodiscard]] std::size_t count() const noexcept { return seed_count_; }

    // Returns the current EMA, or std::nullopt until period observations have arrived.
    [[nodiscard]] std::optional<double> value() const noexcept {
        if (!initialized_) {
            return std::nullopt;
        }
        return ema_;
    }

    void reset() noexcept {
        seed_sum_ = 0.0;
        seed_count_ = 0;
        ema_ = 0.0;
        initialized_ = false;
    }

private:
    std::size_t period_;
    double alpha_;
    double seed_sum_ = 0.0;
    std::size_t seed_count_ = 0;
    double ema_ = 0.0;
    bool initialized_ = false;
};

// Sliding-window mean, variance, standard deviation, and z-score maintained in amortized O(1)
// using Welford's online update paired with exact sliding-window replacement, cancellation
// detection, and periodic two-pass resync to prevent permanent numerical drift after outliers.
class RollingStats {
public:
    explicit RollingStats(std::size_t window)
        : window_size_(window),
          buffer_(window),
          resync_interval_(std::max<std::size_t>(1024, window * 64)) {
        if (window == 0) {
            throw std::invalid_argument("RollingStats window must be > 0");
        }
    }

    // Adds a finite sample and updates mean/M2 in amortized O(1) while guarding cancellation.
    void update(double value) {
        if (!std::isfinite(value)) {
            throw std::invalid_argument("RollingStats received non-finite value");
        }
        last_ = value;

        if (const auto evicted = buffer_.push(value); evicted.has_value()) {
            const double prev_m2 = m2_;
            const double old_x = *evicted;
            const double old_mean = mean_;
            const double n = static_cast<double>(window_size_);
            const double delta = value - old_x;
            mean_ += delta / n;
            m2_ += delta * ((value - mean_) + (old_x - old_mean));
            ++updates_since_resync_;
            // Resync immediately when large cancellation could leave residual variance on flat windows.
            if (m2_ < 0.0 || updates_since_resync_ >= resync_interval_ ||
                (prev_m2 > 0.0 && m2_ <= 1e-8 * prev_m2)) {
                recompute();
            }
        } else {
            const double n = static_cast<double>(buffer_.size());
            const double delta = value - mean_;
            mean_ += delta / n;
            const double delta2 = value - mean_;
            m2_ += delta * delta2;
            if (m2_ < 0.0) {
                m2_ = 0.0;
            }
        }
    }

    [[nodiscard]] bool ready() const noexcept { return buffer_.full(); }
    [[nodiscard]] std::size_t window() const noexcept { return window_size_; }
    [[nodiscard]] std::size_t count() const noexcept { return buffer_.size(); }

    [[nodiscard]] std::optional<double> mean() const noexcept {
        if (buffer_.empty()) {
            return std::nullopt;
        }
        return mean_;
    }

    // Uses sample variance (N-1) by default; returns 0.0 when fewer than 2 samples exist.
    [[nodiscard]] std::optional<double> variance(bool sample = true) const noexcept {
        if (buffer_.empty()) {
            return std::nullopt;
        }
        const std::size_t n = buffer_.size();
        if (sample) {
            if (n < 2) {
                return 0.0;
            }
            return std::max(0.0, m2_ / static_cast<double>(n - 1));
        }
        return std::max(0.0, m2_ / static_cast<double>(n));
    }

    [[nodiscard]] std::optional<double> stddev(bool sample = true) const noexcept {
        const auto var = variance(sample);
        if (!var.has_value()) {
            return std::nullopt;
        }
        return std::sqrt(*var);
    }

    // Computes z-score of the most recent observation; returns 0.0 on flat windows to avoid 0/0.
    [[nodiscard]] std::optional<double> zscore(bool sample = true) const noexcept {
        if (!ready() || !last_.has_value()) {
            return std::nullopt;
        }
        return zscore_of(*last_, sample);
    }

    // Computes z-score of an arbitrary finite value against the current window distribution.
    // Uses a scale-relative flatness guard so constant high-priced windows yield 0.0.
    [[nodiscard]] std::optional<double> zscore_of(double value, bool sample = true) const noexcept {
        if (!ready() || !std::isfinite(value)) {
            return std::nullopt;
        }
        const auto sd = stddev(sample);
        const double scale = std::max(1.0, std::abs(mean_));
        if (!sd.has_value() || *sd <= 1e-12 * scale) {
            return 0.0;
        }
        return (value - mean_) / *sd;
    }

    void reset() noexcept {
        buffer_.clear();
        mean_ = 0.0;
        m2_ = 0.0;
        updates_since_resync_ = 0;
        last_.reset();
    }

private:
    void recompute() noexcept {
        const std::size_t n = buffer_.size();
        if (n == 0) {
            mean_ = 0.0;
            m2_ = 0.0;
            updates_since_resync_ = 0;
            return;
        }
        double mean = 0.0;
        double m2 = 0.0;
        for (std::size_t i = 0; i < n; ++i) {
            const double x = buffer_[i];
            const double delta = x - mean;
            mean += delta / static_cast<double>(i + 1);
            const double delta2 = x - mean;
            m2 += delta * delta2;
        }
        mean_ = mean;
        m2_ = std::max(0.0, m2);
        updates_since_resync_ = 0;
    }

    std::size_t window_size_;
    RingBuffer<double> buffer_;
    std::size_t resync_interval_;
    std::size_t updates_since_resync_ = 0;
    double mean_ = 0.0;
    double m2_ = 0.0;
    std::optional<double> last_;
};

}  // namespace qbt
