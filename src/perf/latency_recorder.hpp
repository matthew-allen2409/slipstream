#pragma once

/// @file
/// @brief Pre-allocated latency sample store, and its percentile summary.

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <span>
#include <vector>

namespace slipstream::perf {

/// @brief Records tick-to-order samples, in nanoseconds.
///
/// All storage is reserved at construction; record() never allocates and drops samples (counting
/// them) once full. Percentiles are computed once, at exit, by summarize(): sorting on the hot
/// path, or keeping a histogram there, would cost more than the measurement it serves.
class LatencyRecorder {
public:
    /// @brief Reserves room for @p capacity samples.
    explicit LatencyRecorder(std::size_t capacity) { samples_.reserve(capacity); }

    /// @brief Stores one sample, or counts it as dropped if full.
    void record(std::uint64_t ns) noexcept {
        if (samples_.size() < samples_.capacity()) [[likely]] {
            samples_.push_back(ns);
        } else {
            ++dropped_;
        }
    }

    /// @brief The samples stored, in the order they were recorded.
    [[nodiscard]] std::span<const std::uint64_t> samples() const noexcept { return samples_; }
    /// @brief Number of samples stored.
    [[nodiscard]] std::size_t size() const noexcept { return samples_.size(); }
    /// @brief Number of samples discarded because the recorder was full.
    [[nodiscard]] std::size_t dropped() const noexcept { return dropped_; }

private:
    std::vector<std::uint64_t> samples_;
    std::size_t dropped_ = 0;
};

/// @brief Percentiles of a set of latency samples, in nanoseconds.
///
/// Nearest-rank: pN is the smallest sample with at least N% of samples at or below it, so every
/// value reported is one that was actually measured (no interpolation).
struct LatencySummary {
    std::size_t count = 0;    ///< Samples summarised. All other fields are 0 when this is.
    std::size_t dropped = 0;  ///< Samples the recorder had no room for (not summarised).
    std::uint64_t min = 0;
    std::uint64_t p50 = 0;
    std::uint64_t p99 = 0;
    std::uint64_t p999 = 0;  ///< p99.9
    std::uint64_t max = 0;

    bool operator==(const LatencySummary&) const noexcept = default;
};

/// @brief The nearest-rank percentile @p per_mille / 1000 of @p sorted.
/// @pre @p sorted is non-empty and ascending; 0 < @p per_mille <= 1000.
[[nodiscard]] constexpr std::uint64_t percentile(std::span<const std::uint64_t> sorted,
                                                 std::size_t per_mille) noexcept {
    // rank = ceil(n * p), 1-based; integer arithmetic so p99.9 of 1000 samples is exactly #999.
    const std::size_t rank = (sorted.size() * per_mille + 999) / 1000;
    return sorted[std::max<std::size_t>(rank, 1) - 1];
}

/// @brief Summarises @p samples (any order). Copies and sorts them: call off the hot path.
[[nodiscard]] inline LatencySummary summarize(std::span<const std::uint64_t> samples,
                                              std::size_t dropped = 0) {
    LatencySummary summary{.count = samples.size(), .dropped = dropped};
    if (samples.empty()) {
        return summary;
    }
    std::vector<std::uint64_t> sorted(samples.begin(), samples.end());
    std::ranges::sort(sorted);
    summary.min = sorted.front();
    summary.p50 = percentile(sorted, 500);
    summary.p99 = percentile(sorted, 990);
    summary.p999 = percentile(sorted, 999);
    summary.max = sorted.back();
    return summary;
}

/// @brief Summarises everything @p recorder holds.
[[nodiscard]] inline LatencySummary summarize(const LatencyRecorder& recorder) {
    return summarize(recorder.samples(), recorder.dropped());
}

}  // namespace slipstream::perf
