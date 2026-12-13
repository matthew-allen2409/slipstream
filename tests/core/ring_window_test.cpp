#include "core/ring_window.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <deque>
#include <initializer_list>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>

#include "support/alloc_guard.hpp"

namespace {

using slipstream::core::OverflowPolicy;
using slipstream::core::RingWindow;
using slipstream::test::AllocGuard;

template <std::size_t Capacity, OverflowPolicy Policy = OverflowPolicy::Reject>
using IntWindow = RingWindow<int, Capacity, Policy>;

// Pops everything, oldest first, so a test can compare the whole contents in one EXPECT.
template <class Window>
std::vector<int> drain(Window& window) {
    std::vector<int> out;
    while (!window.empty()) {
        out.push_back(window.front());
        window.pop_front();
    }
    return out;
}

// Pushes each value, failing the test if any push is refused.
template <class Window>
void push_all(Window& window, std::initializer_list<int> values) {
    for (const int v : values) {
        ASSERT_TRUE(window.push(v)) << "push(" << v << ") refused";
    }
}

static_assert(IntWindow<8>::kCapacity == 8);
static_assert(IntWindow<8>::kPolicy == OverflowPolicy::Reject);
static_assert(std::is_trivially_copyable_v<IntWindow<8>>);
static_assert(noexcept(std::declval<IntWindow<8>&>().push(1)));
static_assert(noexcept(std::declval<IntWindow<8>&>().pop_front()));
static_assert(noexcept(std::declval<const IntWindow<8>&>().front()));

// --- basics ------------------------------------------------------------------------------------

TEST(RingWindow, StartsEmpty) {
    const IntWindow<4> window;
    EXPECT_TRUE(window.empty());
    EXPECT_FALSE(window.full());
    EXPECT_EQ(window.size(), 0U);
}

TEST(RingWindow, PushedElementIsTheFront) {
    IntWindow<4> window;
    EXPECT_TRUE(window.push(42));
    EXPECT_FALSE(window.empty());
    EXPECT_EQ(window.size(), 1U);
    EXPECT_EQ(window.front(), 42);
}

TEST(RingWindow, FrontIsTheOldest) {
    IntWindow<4> window;
    push_all(window, {1, 2, 3});
    EXPECT_EQ(window.front(), 1) << "FIFO: the newest is at the back";
}

TEST(RingWindow, PopsInPushOrder) {
    IntWindow<4> window;
    push_all(window, {1, 2, 3});
    EXPECT_EQ(drain(window), (std::vector{1, 2, 3}));
    EXPECT_TRUE(window.empty());
}

TEST(RingWindow, PopToEmptyThenReuse) {
    IntWindow<4> window;
    push_all(window, {1});
    window.pop_front();
    EXPECT_TRUE(window.empty());

    push_all(window, {2});
    EXPECT_EQ(window.front(), 2);
    EXPECT_EQ(window.size(), 1U);
}

TEST(RingWindow, CapacityOne) {
    IntWindow<1> window;
    push_all(window, {7});
    EXPECT_TRUE(window.full());
    EXPECT_FALSE(window.push(8));
    window.pop_front();
    push_all(window, {9});
    EXPECT_EQ(window.front(), 9);
}

// --- wrapping ----------------------------------------------------------------------------------

TEST(RingWindow, FillsToCapacity) {
    IntWindow<4> window;
    push_all(window, {1, 2, 3, 4});
    EXPECT_TRUE(window.full());
    EXPECT_EQ(window.size(), 4U);
    EXPECT_EQ(drain(window), (std::vector{1, 2, 3, 4}));
}

TEST(RingWindow, WrapsPastTheEndOfStorage) {
    // Slots 0..3. After popping two, the head is at slot 2 and the next pushes land in 0 and 1.
    IntWindow<4> window;
    push_all(window, {1, 2, 3, 4});
    window.pop_front();
    window.pop_front();
    push_all(window, {5, 6});

    EXPECT_TRUE(window.full());
    EXPECT_EQ(window.front(), 3);
    EXPECT_EQ(drain(window), (std::vector{3, 4, 5, 6}));
}

TEST(RingWindow, HeadWrapsToo) {
    // Walk the head all the way round the storage several times, one element at a time.
    IntWindow<4> window;
    for (int i = 0; i < 20; ++i) {
        ASSERT_TRUE(window.push(i));
        ASSERT_EQ(window.front(), i);
        window.pop_front();
        ASSERT_TRUE(window.empty());
    }
}

TEST(RingWindow, MatchesADequeUnderRandomPushesAndPops) {
    // Model check: the same random operations on a std::deque must give the same contents.
    IntWindow<8> window;
    std::deque<int> model;
    std::mt19937 rng{12345};  // NOLINT(bugprone-random-generator-seed): fixed seed, reproducible
    std::bernoulli_distribution push_coin{0.55};

    for (int i = 0; i < 10'000; ++i) {
        if (push_coin(rng)) {
            const bool stored = window.push(i);
            ASSERT_EQ(stored, model.size() < 8) << "op " << i;
            if (stored) {
                model.push_back(i);
            }
        } else if (!model.empty()) {
            ASSERT_EQ(window.front(), model.front()) << "op " << i;
            window.pop_front();
            model.pop_front();
        }
        ASSERT_EQ(window.size(), model.size()) << "op " << i;
        if (!model.empty()) {
            ASSERT_EQ(window.front(), model.front()) << "op " << i;
        }
    }
}

// --- overflow policies -------------------------------------------------------------------------

TEST(RingWindowReject, PushWhenFullReturnsFalseAndChangesNothing) {
    IntWindow<4, OverflowPolicy::Reject> window;
    push_all(window, {1, 2, 3, 4});

    EXPECT_FALSE(window.push(5));
    EXPECT_TRUE(window.full());
    EXPECT_EQ(drain(window), (std::vector{1, 2, 3, 4}));
}

TEST(RingWindowReject, PushWorksAgainAfterAPop) {
    IntWindow<4, OverflowPolicy::Reject> window;
    push_all(window, {1, 2, 3, 4});
    ASSERT_FALSE(window.push(5));

    window.pop_front();
    EXPECT_TRUE(window.push(6));
    EXPECT_EQ(drain(window), (std::vector{2, 3, 4, 6}));
}

TEST(RingWindowEvictOldest, PushWhenFullDropsTheOldest) {
    IntWindow<4, OverflowPolicy::EvictOldest> window;
    push_all(window, {1, 2, 3, 4});

    EXPECT_TRUE(window.push(5));
    EXPECT_TRUE(window.full());
    EXPECT_EQ(window.front(), 2);
    EXPECT_EQ(drain(window), (std::vector{2, 3, 4, 5}));
}

TEST(RingWindowEvictOldest, KeepsTheNewestCapacityElements) {
    IntWindow<4, OverflowPolicy::EvictOldest> window;
    for (int i = 1; i <= 11; ++i) {
        ASSERT_TRUE(window.push(i));
    }
    EXPECT_EQ(drain(window), (std::vector{8, 9, 10, 11}));
}

TEST(RingWindowAbortDeathTest, PushWhenFullAborts) {
    // Not gated on NDEBUG: Abort must stop the process in release builds too.
    IntWindow<4, OverflowPolicy::Abort> window;
    push_all(window, {1, 2, 3, 4});
    EXPECT_DEATH((void)window.push(5), "");
}

TEST(RingWindowAbort, PushBelowCapacityIsNormal) {
    IntWindow<4, OverflowPolicy::Abort> window;
    push_all(window, {1, 2, 3, 4});
    window.pop_front();
    EXPECT_TRUE(window.push(5));
    EXPECT_EQ(drain(window), (std::vector{2, 3, 4, 5}));
}

// --- preconditions -----------------------------------------------------------------------------

#ifndef NDEBUG
TEST(RingWindowDeathTest, FrontOnEmptyAsserts) {
    const IntWindow<4> window;
    EXPECT_DEATH((void)window.front(), "");
}

TEST(RingWindowDeathTest, PopOnEmptyAsserts) {
    IntWindow<4> window;
    EXPECT_DEATH(window.pop_front(), "");
}
#endif

// --- value semantics and allocation -------------------------------------------------------------

TEST(RingWindow, CopyIsIndependent) {
    IntWindow<4> window;
    push_all(window, {1, 2, 3});
    IntWindow<4> copy = window;

    window.pop_front();
    ASSERT_TRUE(window.push(4));

    EXPECT_EQ(drain(copy), (std::vector{1, 2, 3}));
    EXPECT_EQ(drain(window), (std::vector{2, 3, 4}));
}

TEST(RingWindow, HoldsStructs) {
    struct Entry {
        std::uint64_t ts_ns = 0;
        std::int64_t value = 0;
    };
    RingWindow<Entry, 4, OverflowPolicy::Reject> window;
    ASSERT_TRUE(window.push(Entry{.ts_ns = 10, .value = -5}));
    ASSERT_TRUE(window.push(Entry{.ts_ns = 20, .value = 7}));

    EXPECT_EQ(window.front().ts_ns, 10U);
    EXPECT_EQ(window.front().value, -5);
    window.pop_front();
    EXPECT_EQ(window.front().ts_ns, 20U);
}

TEST(RingWindow, PushAndPopDoNotAllocate) {
    IntWindow<4096> window;  // the VWAP window's capacity
    const AllocGuard guard;
    for (int i = 0; i < 10'000; ++i) {
        if (window.full()) {
            window.pop_front();
        }
        (void)window.push(i);
    }
    const auto allocations = guard.allocations();
    EXPECT_EQ(allocations, 0U);
}

}  // namespace
