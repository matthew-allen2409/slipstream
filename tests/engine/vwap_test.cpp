#include "engine/vwap.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <optional>
#include <random>
#include <type_traits>
#include <utility>
#include <vector>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/notional.hpp"
#include "core/symbol.hpp"
#include "support/alloc_guard.hpp"

namespace {

using slipstream::codec::Quote;
using slipstream::core::divide;
using slipstream::core::Notional;
using slipstream::core::Price;
using slipstream::core::Qty;
using slipstream::core::Symbol;
using slipstream::engine::AddResult;
using slipstream::engine::quote_vwap;
using slipstream::engine::VwapWindow;
using slipstream::test::AllocGuard;

constexpr std::uint64_t kMs = 1'000'000;
constexpr std::uint64_t kSec = 1'000 * kMs;

Price px(std::int64_t raw) {
    return Price::from_raw(raw);
}

Quote quote(std::uint64_t ts_ns, Qty bid_qty, std::int64_t bid_px, Qty ask_qty,
            std::int64_t ask_px) {
    return Quote{.symbol = *Symbol::from_string("SYNTH1"),
                 .ts_ns = ts_ns,
                 .bid_qty = bid_qty,
                 .bid_px = px(bid_px),
                 .ask_qty = ask_qty,
                 .ask_px = px(ask_px)};
}

// A quote whose per-quote VWAP is exactly @p price (both sides at that price).
Quote flat(std::uint64_t ts_ns, std::int64_t price) {
    return quote(ts_ns, 100, price, 100, price);
}

// The spec's worked example (§1): per-quote VWAPs 20.6 and 23.8462, mean 22.2231.
Quote spec_quote_1(std::uint64_t ts_ns) {
    return quote(ts_ns, 200, 200'000, 300, 210'000);
}
Quote spec_quote_2(std::uint64_t ts_ns) {
    return quote(ts_ns, 250, 220'000, 400, 250'000);
}

static_assert(noexcept(quote_vwap(std::declval<const Quote&>())));
static_assert(noexcept(std::declval<VwapWindow<>&>().add(std::declval<const Quote&>())));
static_assert(noexcept(std::declval<const VwapWindow<>&>().vwap()));
static_assert(std::is_trivially_copyable_v<VwapWindow<>>);

// --- quote_vwap --------------------------------------------------------------------------------

TEST(QuoteVwap, SpecWorkedExample) {
    EXPECT_EQ(quote_vwap(spec_quote_1(0)), px(206'000)) << "20.6 exactly";
    EXPECT_EQ(quote_vwap(spec_quote_2(0)), px(238'462)) << "23.846153... rounds to 23.8462";
}

TEST(QuoteVwap, BothSidesEmptyHasNoVwap) {
    EXPECT_EQ(quote_vwap(quote(0, 0, 200'000, 0, 210'000)), std::nullopt);
}

TEST(QuoteVwap, EmptyBidIsTheAskPrice) {
    // The bid's price is ignored: a cancelled side contributes nothing (Assumption 15).
    EXPECT_EQ(quote_vwap(quote(0, 0, 999'999, 300, 210'000)), px(210'000));
}

TEST(QuoteVwap, EmptyAskIsTheBidPrice) {
    EXPECT_EQ(quote_vwap(quote(0, 200, 200'000, 0, 999'999)), px(200'000));
}

TEST(QuoteVwap, ZeroPriceIsAValidPrice) {
    // 100 @ 0 and 100 @ 10: the zero price pulls the VWAP down, it isn't ignored.
    EXPECT_EQ(quote_vwap(quote(0, 100, 0, 100, 100'000)), px(50'000));
}

TEST(QuoteVwap, RoundsHalfAwayFromZero) {
    EXPECT_EQ(quote_vwap(quote(0, 1, 1, 1, 2)), px(2)) << "1.5 raw -> 2";
    EXPECT_EQ(quote_vwap(quote(0, 1, -1, 1, -2)), px(-2)) << "-1.5 raw -> -2";
}

TEST(QuoteVwap, LargestInputsDoNotOverflow) {
    // qty·px needs 95 bits, and bid_qty + ask_qty overflows a u32: both must be widened.
    constexpr Qty kMaxQty = std::numeric_limits<Qty>::max();
    constexpr std::int64_t kMaxPx = std::numeric_limits<std::int64_t>::max();
    EXPECT_EQ(quote_vwap(quote(0, kMaxQty, kMaxPx, kMaxQty, kMaxPx)), px(kMaxPx));
    EXPECT_EQ(quote_vwap(quote(0, kMaxQty, -kMaxPx, kMaxQty, -kMaxPx)), px(-kMaxPx));
}

TEST(QuoteVwap, IsConstexpr) {
    static_assert(quote_vwap(Quote{.symbol = {},
                                   .ts_ns = 0,
                                   .bid_qty = 1,
                                   .bid_px = Price::from_raw(10),
                                   .ask_qty = 1,
                                   .ask_px = Price::from_raw(20)}) == Price::from_raw(15));
    SUCCEED();
}

// --- the window: basics ------------------------------------------------------------------------

TEST(VwapWindow, StartsEmpty) {
    const VwapWindow<> window{30 * kSec};
    EXPECT_EQ(window.count(), 0U);
    EXPECT_EQ(window.vwap(), std::nullopt);
    EXPECT_EQ(window.window_ns(), 30 * kSec);
}

TEST(VwapWindow, OneQuoteIsItsOwnVwap) {
    VwapWindow<> window{30 * kSec};
    EXPECT_EQ(window.add(spec_quote_2(1 * kSec)), AddResult::Added);
    EXPECT_EQ(window.count(), 1U);
    EXPECT_EQ(window.vwap(), px(238'462));
}

TEST(VwapWindow, SpecWorkedExample) {
    // 5-minute window, two quotes: (20.6 + 23.8462) / 2 = 22.2231 (the spec rounds to $22.22).
    VwapWindow<> window{300 * kSec};
    ASSERT_EQ(window.add(spec_quote_1(0)), AddResult::Added);
    ASSERT_EQ(window.add(spec_quote_2(1 * kSec)), AddResult::Added);
    EXPECT_EQ(window.count(), 2U);
    EXPECT_EQ(window.vwap(), px(222'231));
}

TEST(VwapWindow, IsTheMeanOfPerQuoteVwapsNotTextbookVwap) {
    // Assumption 2. A tiny quote at 10 and a huge one at 20 weigh the same: mean 15.
    // Textbook Σ(px·qty)/Σqty would give about 19.99.
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(quote(1, 1, 100'000, 1, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(quote(2, 1'000'000, 200'000, 1'000'000, 200'000)), AddResult::Added);
    EXPECT_EQ(window.vwap(), px(150'000));
}

TEST(VwapWindow, MeanRoundsHalfAwayFromZero) {
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(1, 1)), AddResult::Added);
    ASSERT_EQ(window.add(flat(2, 2)), AddResult::Added);
    EXPECT_EQ(window.vwap(), px(2)) << "(1 + 2) / 2 = 1.5 raw -> 2";
}

TEST(VwapWindow, EqualTimestampsAreAllKept) {
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(5 * kSec, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(5 * kSec, 200'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(5 * kSec, 300'000)), AddResult::Added);
    EXPECT_EQ(window.count(), 3U);
    EXPECT_EQ(window.vwap(), px(200'000));
}

TEST(VwapWindow, OneSidedQuoteIsAdded) {
    VwapWindow<> window{30 * kSec};
    EXPECT_EQ(window.add(quote(1, 0, 0, 300, 210'000)), AddResult::Added);
    EXPECT_EQ(window.vwap(), px(210'000));
}

// --- eviction ----------------------------------------------------------------------------------

TEST(VwapWindow, QuoteJustInsideTheWindowStays) {
    const std::uint64_t window_ns = 30 * kSec;
    VwapWindow<> window{window_ns};
    ASSERT_EQ(window.add(flat(10 * kSec, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(10 * kSec + window_ns - 1, 200'000)), AddResult::Added);

    EXPECT_EQ(window.count(), 2U) << "1 ns younger than a full window: still in";
    EXPECT_EQ(window.vwap(), px(150'000));
}

TEST(VwapWindow, QuoteExactlyOneWindowOldIsEvicted) {
    // Assumption 14: the window holds ts > now - window, so ts == now - window has expired.
    const std::uint64_t window_ns = 30 * kSec;
    VwapWindow<> window{window_ns};
    ASSERT_EQ(window.add(flat(10 * kSec, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(10 * kSec + window_ns, 200'000)), AddResult::Added);

    EXPECT_EQ(window.count(), 1U);
    EXPECT_EQ(window.vwap(), px(200'000)) << "the old quote must leave the sum too";
}

TEST(VwapWindow, EvictsOnlyWhatExpired) {
    VwapWindow<> window{10 * kSec};
    ASSERT_EQ(window.add(flat(1 * kSec, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(4 * kSec, 200'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(8 * kSec, 300'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(12 * kSec, 400'000)), AddResult::Added);  // 1 s expires

    EXPECT_EQ(window.count(), 3U);
    EXPECT_EQ(window.vwap(), px(300'000)) << "(20 + 30 + 40) / 3";
}

TEST(VwapWindow, EarlyQuotesDoNotUnderflowTheBoundary) {
    // Feed time starts near 0 (Assumption 6), so now < window for the first window's worth of
    // quotes. `now - window` would wrap to a huge value and evict everything.
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(5, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(10, 200'000)), AddResult::Added);
    EXPECT_EQ(window.count(), 2U);
    EXPECT_EQ(window.vwap(), px(150'000));
}

TEST(VwapWindow, FirstQuoteAtTimeZero) {
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(0, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(0, 300'000)), AddResult::Added);
    EXPECT_EQ(window.vwap(), px(200'000));
}

TEST(VwapWindow, LongGapReplacesTheWholeWindow) {
    VwapWindow<> window{30 * kSec};
    for (std::uint64_t i = 0; i < 10; ++i) {
        ASSERT_EQ(window.add(flat(i * kSec, 100'000)), AddResult::Added);
    }
    ASSERT_EQ(window.add(flat(3'600 * kSec, 500'000)), AddResult::Added);

    EXPECT_EQ(window.count(), 1U);
    EXPECT_EQ(window.vwap(), px(500'000));
}

// --- quotes with no VWAP -----------------------------------------------------------------------

TEST(VwapWindow, BothSidesEmptyIsNotAdded) {
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(1 * kSec, 100'000)), AddResult::Added);

    EXPECT_EQ(window.add(quote(2 * kSec, 0, 0, 0, 0)), AddResult::NoVwap);
    EXPECT_EQ(window.count(), 1U);
    EXPECT_EQ(window.vwap(), px(100'000));
}

TEST(VwapWindow, BothSidesEmptyStillMovesTimeAndEvicts) {
    // Time moved even though nothing was added: the window can empty out.
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(1 * kSec, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(flat(2 * kSec, 200'000)), AddResult::Added);

    EXPECT_EQ(window.add(quote(60 * kSec, 0, 0, 0, 0)), AddResult::NoVwap);
    EXPECT_EQ(window.count(), 0U);
    EXPECT_EQ(window.vwap(), std::nullopt);
}

TEST(VwapWindow, RefillsAfterEmptying) {
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(1 * kSec, 100'000)), AddResult::Added);
    ASSERT_EQ(window.add(quote(60 * kSec, 0, 0, 0, 0)), AddResult::NoVwap);
    ASSERT_EQ(window.vwap(), std::nullopt);

    ASSERT_EQ(window.add(flat(61 * kSec, 700'000)), AddResult::Added);
    EXPECT_EQ(window.count(), 1U);
    EXPECT_EQ(window.vwap(), px(700'000)) << "nothing of the old sum may be left over";
}

// --- overflow: fail closed ---------------------------------------------------------------------

TEST(VwapWindowOverflow, FullWindowRefusesAndIsUnchanged) {
    VwapWindow<4> window{30 * kSec};
    for (std::uint64_t i = 1; i <= 4; ++i) {
        ASSERT_EQ(window.add(flat(i, static_cast<std::int64_t>(i) * 100'000)), AddResult::Added);
    }
    const auto before = window.vwap();

    EXPECT_EQ(window.add(flat(5, 900'000)), AddResult::Overflow);
    EXPECT_EQ(window.count(), 4U);
    EXPECT_EQ(window.vwap(), before) << "a refused quote must not reach the sum";
    EXPECT_EQ(before, px(250'000));
}

TEST(VwapWindowOverflow, EvictionMakesRoomBeforeThePush) {
    // Full, but the oldest entry has expired by the new quote's time: evict first, then push.
    VwapWindow<4> window{10 * kSec};
    for (std::uint64_t i = 0; i < 4; ++i) {
        ASSERT_EQ(window.add(flat(i * kSec, 100'000)), AddResult::Added);
    }

    EXPECT_EQ(window.add(flat(10 * kSec, 500'000)), AddResult::Added) << "0 s has expired";
    EXPECT_EQ(window.count(), 4U);
    EXPECT_EQ(window.vwap(), px(200'000)) << "(10 + 10 + 10 + 50) / 4";
}

TEST(VwapWindowOverflow, RecoversOnceTimeMovesOn) {
    VwapWindow<4> window{10 * kSec};
    for (std::uint64_t i = 1; i <= 4; ++i) {
        ASSERT_EQ(window.add(flat(i, 100'000)), AddResult::Added);
    }
    ASSERT_EQ(window.add(flat(5, 100'000)), AddResult::Overflow);

    EXPECT_EQ(window.add(flat(20 * kSec, 300'000)), AddResult::Added);
    EXPECT_EQ(window.count(), 1U);
    EXPECT_EQ(window.vwap(), px(300'000));
}

// --- against a brute-force recompute -----------------------------------------------------------

// The ticket's randomised check: after every add, the window must equal a from-scratch mean over
// every quote so far with ts in (now - window, now] and a VWAP.
TEST(VwapWindow, MatchesBruteForceOverRandomQuotes) {
    const std::uint64_t window_ns = 50'000;
    VwapWindow<> window{window_ns};
    std::vector<Quote> history;

    std::mt19937_64 rng{20261213};  // NOLINT(bugprone-random-generator-seed): reproducible
    std::uniform_int_distribution<std::uint64_t> gap{0, 2'000};  // 0: equal timestamps
    std::uniform_int_distribution<std::uint32_t> qty{1, 1'000};
    std::uniform_int_distribution<std::int64_t> price{-1'000'000, 100'000'000};
    std::bernoulli_distribution empty_side{0.1};

    std::uint64_t now = 0;
    for (int i = 0; i < 3'000; ++i) {
        now += gap(rng);
        const Quote q = quote(now, empty_side(rng) ? 0 : qty(rng), price(rng),
                              empty_side(rng) ? 0 : qty(rng), price(rng));
        history.push_back(q);
        const AddResult result = window.add(q);
        ASSERT_NE(result, AddResult::Overflow) << "test sized to fit; quote " << i;

        Notional sum;
        std::uint64_t n = 0;
        for (const Quote& old : history) {
            const auto v = quote_vwap(old);
            if (v && old.ts_ns + window_ns > now) {
                sum += Notional::from_price(*v);
                ++n;
            }
        }
        const std::optional<Price> expected =
            n == 0 ? std::nullopt : std::optional<Price>{divide(sum, n)};

        ASSERT_EQ(window.count(), n) << "quote " << i;
        ASSERT_EQ(window.vwap(), expected) << "quote " << i;
    }
}

// --- preconditions, value semantics, allocation ------------------------------------------------

#ifndef NDEBUG
TEST(VwapWindowDeathTest, TimeGoingBackwardsAsserts) {
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(10 * kSec, 100'000)), AddResult::Added);
    EXPECT_DEATH((void)window.add(flat(9 * kSec, 100'000)), "");
}
#endif

TEST(VwapWindow, CopyIsIndependent) {
    VwapWindow<> window{30 * kSec};
    ASSERT_EQ(window.add(flat(1, 100'000)), AddResult::Added);
    const VwapWindow<> snapshot = window;
    ASSERT_EQ(window.add(flat(2, 300'000)), AddResult::Added);

    EXPECT_EQ(snapshot.vwap(), px(100'000));
    EXPECT_EQ(window.vwap(), px(200'000));
}

TEST(VwapWindow, AddDoesNotAllocate) {
    VwapWindow<> window{1 * kMs};
    const AllocGuard guard;
    for (std::uint64_t i = 0; i < 10'000; ++i) {
        (void)window.add(flat(i * 1'000, static_cast<std::int64_t>(i)));
        (void)window.vwap();
    }
    const auto allocations = guard.allocations();
    EXPECT_EQ(allocations, 0U);
}

}  // namespace
