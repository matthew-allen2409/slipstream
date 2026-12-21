#include "app/staleness_timer.hpp"

#include <gtest/gtest.h>

#include <chrono>

namespace {

using slipstream::app::StalenessTimer;
using Clock = StalenessTimer::Clock;
using std::chrono::milliseconds;
using std::chrono::microseconds;
using std::chrono::seconds;

constexpr Clock::time_point kOpen{seconds{1000}};  // any fixed point: the timer never reads the clock
constexpr auto kInterval = seconds{5};

TEST(StalenessTimer, ArmedFromOpen) {
    const StalenessTimer t{kInterval, kOpen};
    EXPECT_FALSE(t.expired(kOpen));
    EXPECT_FALSE(t.expired(kOpen + kInterval - microseconds{1}));
    EXPECT_TRUE(t.expired(kOpen + kInterval)) << "silent for at least 5 s: inclusive";
    EXPECT_EQ(t.silence(kOpen + seconds{2}), seconds{2}) << "silence counts from OPEN";
}

TEST(StalenessTimer, OeMessagePushesTheDeadlineBack) {
    StalenessTimer t{kInterval, kOpen};
    t.on_message(kOpen + seconds{4});
    EXPECT_FALSE(t.expired(kOpen + seconds{6}));
    EXPECT_TRUE(t.expired(kOpen + seconds{9}));
    EXPECT_EQ(t.silence(kOpen + seconds{6}), seconds{2});
}

TEST(StalenessTimer, OneHeartbeatPerIntervalOfSilence) {
    StalenessTimer t{kInterval, kOpen};
    int heartbeats = 0;
    // Simulate a loop woken every 100 ms by market data for 21 s, with no OE messages.
    for (auto now = kOpen; now <= kOpen + seconds{21}; now += milliseconds{100}) {
        if (t.expired(now)) {
            ++heartbeats;
            t.on_heartbeat(now);
        }
    }
    EXPECT_EQ(heartbeats, 4) << "at 5, 10, 15 and 20 s; frequent wakeups don't add more";
}

TEST(StalenessTimer, HeartbeatDoesNotResetSilence) {
    StalenessTimer t{kInterval, kOpen};
    t.on_heartbeat(kOpen + seconds{5});
    EXPECT_EQ(t.silence(kOpen + seconds{10}), seconds{10}) << "only an OE message ends silence";
    EXPECT_TRUE(t.expired(kOpen + seconds{10}));
}

TEST(StalenessTimer, NoBurstAfterAStall) {
    StalenessTimer t{kInterval, kOpen};
    const auto late = kOpen + seconds{23};  // the loop was stuck for several intervals
    ASSERT_TRUE(t.expired(late));
    t.on_heartbeat(late);
    EXPECT_FALSE(t.expired(late)) << "rearmed from now, not from the missed deadline";
    EXPECT_FALSE(t.expired(late + seconds{4}));
    EXPECT_TRUE(t.expired(late + kInterval));
}

TEST(StalenessTimer, PollTimeoutRoundsUp) {
    const StalenessTimer t{kInterval, kOpen};
    EXPECT_EQ(t.poll_timeout_ms(kOpen), 5000);
    EXPECT_EQ(t.poll_timeout_ms(kOpen + microseconds{400}), 5000)
        << "4999.6 ms rounds up: truncating would wake early and spin";
    EXPECT_EQ(t.poll_timeout_ms(kOpen + milliseconds{4999}), 1);
    EXPECT_EQ(t.poll_timeout_ms(kOpen + kInterval - microseconds{1}), 1);
}

TEST(StalenessTimer, PollTimeoutIsZeroOncePassed) {
    const StalenessTimer t{kInterval, kOpen};
    EXPECT_EQ(t.poll_timeout_ms(kOpen + kInterval), 0);
    EXPECT_EQ(t.poll_timeout_ms(kOpen + seconds{60}), 0) << "never negative: -1 means forever";
}

TEST(StalenessTimer, LongestIntervalFitsPollsInt) {
    const StalenessTimer t{std::chrono::hours{1}, kOpen};
    EXPECT_EQ(t.poll_timeout_ms(kOpen), 3'600'000);
}

}  // namespace
