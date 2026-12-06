#include "timespec.hpp"

#include <gtest/gtest.h>

#include <chrono>

namespace {

using namespace std::chrono_literals;
using slipstream::replay::to_timespec;
using std::chrono::nanoseconds;

TEST(ToTimespec, SplitsSecondsAndNanoseconds) {
    const auto ts = to_timespec(2s + 345ms + 6ns);
    EXPECT_EQ(ts.tv_sec, 2);
    EXPECT_EQ(ts.tv_nsec, 345'000'006);
}

TEST(ToTimespec, SubSecondHasZeroSeconds) {
    const auto ts = to_timespec(750us);
    EXPECT_EQ(ts.tv_sec, 0);
    EXPECT_EQ(ts.tv_nsec, 750'000);
}

TEST(ToTimespec, ExactSecondHasZeroNanoseconds) {
    // tv_nsec must stay below 1e9, or ppoll() fails with EINVAL.
    const auto ts = to_timespec(1s);
    EXPECT_EQ(ts.tv_sec, 1);
    EXPECT_EQ(ts.tv_nsec, 0);
}

TEST(ToTimespec, ZeroIsZero) {
    const auto ts = to_timespec(0ns);
    EXPECT_EQ(ts.tv_sec, 0);
    EXPECT_EQ(ts.tv_nsec, 0);
}

TEST(ToTimespec, NegativeClampsToZero) {
    // An overdue deadline: poll without waiting, rather than pass ppoll() a negative timeout.
    for (const nanoseconds timeout : {nanoseconds{-1ns}, nanoseconds{-999ms}, nanoseconds{-3s}}) {
        const auto ts = to_timespec(timeout);
        EXPECT_EQ(ts.tv_sec, 0) << timeout.count();
        EXPECT_EQ(ts.tv_nsec, 0) << timeout.count();
    }
}

}  // namespace
