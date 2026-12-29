#include "perf/latency_recorder.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <cstddef>
#include <cstdint>
#include <numeric>
#include <random>
#include <vector>

#include "perf/clock.hpp"
#include "support/alloc_guard.hpp"

namespace {

using slipstream::perf::LatencyRecorder;
using slipstream::perf::LatencySummary;
using slipstream::perf::now_ns;
using slipstream::perf::percentile;
using slipstream::perf::summarize;

/// 1, 2, ..., n.
std::vector<std::uint64_t> one_to(std::size_t n) {
    std::vector<std::uint64_t> v(n);
    std::ranges::iota(v, std::uint64_t{1});
    return v;
}

TEST(LatencyRecorder, StoresUpToCapacityThenCountsDrops) {
    LatencyRecorder recorder{3};
    for (const std::uint64_t ns : {10UL, 20UL, 30UL, 40UL, 50UL}) {
        recorder.record(ns);
    }
    EXPECT_EQ(recorder.size(), 3U);
    EXPECT_EQ(recorder.dropped(), 2U);
    EXPECT_EQ(std::vector<std::uint64_t>(recorder.samples().begin(), recorder.samples().end()),
              (std::vector<std::uint64_t>{10, 20, 30}));
}

TEST(LatencyRecorder, RecordNeverAllocates) {
    LatencyRecorder recorder{1'000};
    slipstream::test::AllocGuard guard;
    for (std::uint64_t i = 0; i < 2'000; ++i) {  // past capacity too: drops must not allocate
        recorder.record(i);
    }
    const auto allocations = guard.allocations();
    EXPECT_EQ(allocations, 0U);
    EXPECT_EQ(recorder.dropped(), 1'000U);
}

TEST(Percentile, NearestRankOnOneToThousand) {
    const auto sorted = one_to(1'000);
    EXPECT_EQ(percentile(sorted, 500), 500U);
    EXPECT_EQ(percentile(sorted, 990), 990U);
    EXPECT_EQ(percentile(sorted, 999), 999U);
    EXPECT_EQ(percentile(sorted, 1'000), 1'000U);
}

TEST(Percentile, RoundsRankUp) {
    // ceil(0.5 * 3) = 2nd; ceil(0.99 * 3) = 3rd. Never interpolates between samples.
    const std::vector<std::uint64_t> sorted{100, 200, 300};
    EXPECT_EQ(percentile(sorted, 500), 200U);
    EXPECT_EQ(percentile(sorted, 990), 300U);
}

TEST(Percentile, TailOfFewSamplesIsTheMax) {
    // p99.9 of 100 samples is the max: there are not enough samples to see past it.
    const auto sorted = one_to(100);
    EXPECT_EQ(percentile(sorted, 999), 100U);
}

TEST(Summarize, EmptyIsAllZero) {
    EXPECT_EQ(summarize(std::vector<std::uint64_t>{}, 7), (LatencySummary{.dropped = 7}));
}

TEST(Summarize, SingleSample) {
    const std::vector<std::uint64_t> one{42};
    EXPECT_EQ(summarize(one),
              (LatencySummary{.count = 1, .min = 42, .p50 = 42, .p99 = 42, .p999 = 42, .max = 42}));
}

TEST(Summarize, OrderOfSamplesDoesNotMatter) {
    auto samples = one_to(10'000);
    std::ranges::shuffle(
        samples, std::mt19937_64{42});  // NOLINT(bugprone-random-generator-seed): reproducible
    EXPECT_EQ(
        summarize(samples),
        (LatencySummary{
            .count = 10'000, .min = 1, .p50 = 5'000, .p99 = 9'900, .p999 = 9'990, .max = 10'000}));
}

TEST(Summarize, FromRecorderCarriesDrops) {
    LatencyRecorder recorder{2};
    recorder.record(5);
    recorder.record(1);
    recorder.record(9);
    const auto summary = summarize(recorder);
    EXPECT_EQ(summary.count, 2U);
    EXPECT_EQ(summary.dropped, 1U);
    EXPECT_EQ(summary.min, 1U);
    EXPECT_EQ(summary.max, 5U);
}

TEST(Clock, IsMonotonic) {
    std::uint64_t prev = now_ns();
    for (int i = 0; i < 1'000; ++i) {
        const std::uint64_t now = now_ns();
        ASSERT_GE(now, prev);
        prev = now;
    }
}

}  // namespace
