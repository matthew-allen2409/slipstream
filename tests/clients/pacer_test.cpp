#include "pacer.hpp"

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <chrono>
#include <cstddef>
#include <vector>

#include "support/fake_clock.hpp"

namespace {

using namespace std::chrono_literals;
using slipstream::replay::Pacer;
using slipstream::replay::ReplayClock;
using slipstream::replay::SteadyClock;
using slipstream::test::FakeClock;
using std::chrono::nanoseconds;

/// @brief Same as FakeClock but declares itself not steady, like std::chrono::system_clock.
struct NotSteadyClock {
    using time_point = std::chrono::system_clock::time_point;
    static constexpr bool is_steady = false;

    [[nodiscard]] time_point now() const noexcept { return {}; }
    void sleep_until(time_point /*deadline*/) {}
};

/// @brief Has now() and sleep_until() but no is_steady at all.
struct NoSteadyFlagClock {
    using time_point = std::chrono::steady_clock::time_point;

    [[nodiscard]] time_point now() const noexcept { return {}; }
    void sleep_until(time_point /*deadline*/) {}
};

static_assert(ReplayClock<FakeClock>);
static_assert(ReplayClock<SteadyClock>);
static_assert(!ReplayClock<NotSteadyClock>, "a clock that can jump must be rejected");
static_assert(!ReplayClock<NoSteadyFlagClock>, "is_steady is required, not optional");

/// File time 09:30:00.000, the anchor used by most tests.
constexpr nanoseconds kNineThirty{9h + 30min};

/// Where the fake clock sits when start() is called. Non-zero, so a pacer that ignored m_start
/// (or measured from the clock's epoch) would produce visibly wrong deadlines.
constexpr nanoseconds kStartAt{100s};

/// @brief A FakeClock already advanced to kStartAt.
[[nodiscard]] FakeClock clock_at_start() {
    FakeClock clock;
    clock.advance(kStartAt);
    return clock;
}

/// @brief The fake clock's reading for "kStartAt + offset".
[[nodiscard]] FakeClock::time_point at(nanoseconds offset) {
    return FakeClock::time_point{} + kStartAt + offset;
}

// --- Deadlines ---------------------------------------------------------------------------------

TEST(Pacer, RowAtAnchorIsDueAtStart) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    EXPECT_EQ(pacer.wait_until_due(kNineThirty), 0ns);
    ASSERT_EQ(clock.sleeps.size(), 1U);
    EXPECT_EQ(clock.sleeps[0], at(0ms));
}

TEST(Pacer, DeadlineIsStartPlusOffsetFromAnchor) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    // First row of data/QandT.csv: 09:30:00.003.
    EXPECT_EQ(pacer.wait_until_due(kNineThirty + 3ms), 0ns);
    ASSERT_EQ(clock.sleeps.size(), 1U);
    EXPECT_EQ(clock.sleeps[0], at(3ms));
    EXPECT_EQ(clock.now(), at(3ms));
}

TEST(Pacer, SpecExampleSynth4RowsAre300msApart) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    // The two SYNTH4 rows the spec calls out: 09:30:01.540 and 09:30:01.840.
    (void)pacer.wait_until_due(kNineThirty + 1540ms);
    (void)pacer.wait_until_due(kNineThirty + 1840ms);

    ASSERT_EQ(clock.sleeps.size(), 2U);
    EXPECT_EQ(clock.sleeps[0], at(1540ms));
    EXPECT_EQ(clock.sleeps[1], at(1840ms));
    EXPECT_EQ(clock.sleeps[1] - clock.sleeps[0], 300ms);
}

TEST(Pacer, ScheduleIsMeasuredFromStartNotConstruction) {
    FakeClock clock;  // at the epoch
    Pacer pacer{clock, kNineThirty};

    clock.advance(30s);  // e.g. waiting for SessionControl{OPEN}
    pacer.start();

    // Due 3 ms after start(), not 3 ms after construction (which would be 30 s overdue).
    EXPECT_EQ(pacer.wait_until_due(kNineThirty + 3ms), 0ns);
    EXPECT_EQ(clock.sleeps.at(0), FakeClock::time_point{} + 30s + 3ms);
}

TEST(Pacer, AnchorNeedNotBeNineThirty) {
    // A file stamped in plain nanoseconds starting at 5,000 ns, anchored to its first row.
    auto clock = clock_at_start();
    Pacer pacer{clock, 5'000ns};
    pacer.start();

    (void)pacer.wait_until_due(5'000ns);
    (void)pacer.wait_until_due(5'000ns + 250ms);

    ASSERT_EQ(clock.sleeps.size(), 2U);
    EXPECT_EQ(clock.sleeps[0], at(0ms));
    EXPECT_EQ(clock.sleeps[1], at(250ms));
}

// --- Same-millisecond and overdue rows ---------------------------------------------------------

TEST(Pacer, SameTimestampRowsGoOutBackToBack) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    for (int i = 0; i < 3; ++i) {
        EXPECT_EQ(pacer.wait_until_due(kNineThirty + 160ms), 0ns) << "row " << i;
    }

    // One deadline for all three, and time did not move after the first.
    for (const auto deadline : clock.sleeps) {
        EXPECT_EQ(deadline, at(160ms));
    }
    EXPECT_EQ(clock.now(), at(160ms));
}

TEST(Pacer, OverdueRowReturnsImmediatelyWithLateness) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    clock.advance(200ms);  // something slow happened; the 150 ms row is now 50 ms overdue

    EXPECT_EQ(pacer.wait_until_due(kNineThirty + 150ms), 50ms);
    EXPECT_EQ(clock.now(), at(200ms)) << "an overdue row must not wait";
}

TEST(Pacer, LatenessDoesNotShiftLaterDeadlines) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    (void)pacer.wait_until_due(kNineThirty + 100ms);
    clock.advance(80ms);  // slow send: now at 180 ms

    // Next row is still due at start + 300 ms, not "180 ms + the 200 ms gap".
    EXPECT_EQ(pacer.wait_until_due(kNineThirty + 300ms), 0ns);
    EXPECT_EQ(clock.now(), at(300ms));
}

TEST(Pacer, RowBeforeAnchorIsAlreadyDue) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    // 09:29:59.990 with a 09:30 anchor: the deadline is 10 ms before start().
    EXPECT_EQ(pacer.wait_until_due(kNineThirty - 10ms), 10ms);
    EXPECT_EQ(clock.now(), at(0ms)) << "time must not move backwards";
}

// --- deadline() / lateness() / sleep_until() ---------------------------------------------------

TEST(Pacer, DeadlineOnlyComputes) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty, 2};
    pacer.start();

    EXPECT_EQ(pacer.deadline(kNineThirty + 1540ms), at(770ms));
    EXPECT_TRUE(clock.sleeps.empty()) << "deadline() must not wait";
    EXPECT_EQ(clock.now(), at(0ms));
}

TEST(Pacer, DeadlineAgreesWithWaitUntilDue) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty, 3};
    pacer.start();

    const auto due = pacer.deadline(kNineThirty + 1s);
    (void)pacer.wait_until_due(kNineThirty + 1s);
    ASSERT_EQ(clock.sleeps.size(), 1U);
    EXPECT_EQ(clock.sleeps[0], due);
}

TEST(Pacer, LatenessIsNowMinusDeadline) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();
    const auto due = pacer.deadline(kNineThirty + 10ms);

    EXPECT_EQ(pacer.lateness(due), -10ms) << "still 10 ms early";
    clock.advance(10ms);
    EXPECT_EQ(pacer.lateness(due), 0ns);
    clock.advance(250us);
    EXPECT_EQ(pacer.lateness(due), 250us);
}

TEST(Pacer, SleepUntilSleepsOnTheClock) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty};
    pacer.start();

    pacer.sleep_until(at(5ms));
    ASSERT_EQ(clock.sleeps.size(), 1U);
    EXPECT_EQ(clock.sleeps[0], at(5ms));
    EXPECT_EQ(clock.now(), at(5ms));
}

// --- Speed -------------------------------------------------------------------------------------

TEST(Pacer, SpeedDividesTheOffset) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty, 2};
    pacer.start();

    (void)pacer.wait_until_due(kNineThirty + 1540ms);
    (void)pacer.wait_until_due(kNineThirty + 1840ms);

    ASSERT_EQ(clock.sleeps.size(), 2U);
    EXPECT_EQ(clock.sleeps[0], at(770ms));
    EXPECT_EQ(clock.sleeps[1], at(920ms));
    EXPECT_EQ(clock.sleeps[1] - clock.sleeps[0], 150ms);
}

TEST(Pacer, SpeedDivisionTruncatesToWholeNanoseconds) {
    auto clock = clock_at_start();
    Pacer pacer{clock, kNineThirty, 3};
    pacer.start();

    // 1 s / 3 = 333,333,333.33 ns; integer division drops the fraction.
    (void)pacer.wait_until_due(kNineThirty + 1s);
    EXPECT_EQ(clock.sleeps.at(0), at(333'333'333ns));
}

// --- Real clock --------------------------------------------------------------------------------

// Tolerance for real sleeps: a wakeup may land after its deadline by timer slack (~50-100 us on
// an idle Linux box) plus scheduling delay. 5 ms leaves room for a loaded CI runner or a
// sanitizer build while still catching a pacer that ignores the schedule (gaps here are >= 50 ms).
constexpr nanoseconds kRealTimeTolerance{5ms};

TEST(PacerRealTime, FiveRowsOver300msStayOnSchedule) {
    SteadyClock clock;
    Pacer pacer{clock, kNineThirty};

    constexpr std::array<nanoseconds, 5> kOffsets{0ms, 50ms, 100ms, 200ms, 300ms};

    // Read before start(), so started <= the pacer's own start and "went out early" can't
    // false-positive by the few ns between the two readings.
    const auto started = clock.now();
    pacer.start();

    for (std::size_t i = 0; i < kOffsets.size(); ++i) {
        const auto lateness = pacer.wait_until_due(kNineThirty + kOffsets[i]);
        const auto elapsed = clock.now() - started;

        EXPECT_GE(lateness, 0ns) << "row " << i;
        EXPECT_LT(lateness, kRealTimeTolerance) << "row " << i;
        EXPECT_GE(elapsed, kOffsets[i]) << "row " << i << " went out early";
        EXPECT_LT(elapsed, kOffsets[i] + kRealTimeTolerance) << "row " << i;
    }
}

}  // namespace
