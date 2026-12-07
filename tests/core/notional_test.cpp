#include "core/notional.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>

#include "core/fixed_point.hpp"
#include "core/int128.hpp"

namespace {

using slipstream::core::divide;
using slipstream::core::i128;
using slipstream::core::Notional;
using slipstream::core::Price;
using slipstream::core::Qty;

constexpr Price px(std::int64_t raw) {
    return Price::from_raw(raw);
}

constexpr Notional notional(i128 raw) {
    return Notional{raw};
}

// --- multiply ----------------------------------------------------------------------------------

TEST(Notional, PriceTimesQty) {
    // 101.2500 × 200 = 20,250.0000
    EXPECT_EQ(px(1'012'500) * Qty{200}, notional(202'500'000));
    EXPECT_EQ(Qty{200} * px(1'012'500), notional(202'500'000)) << "either operand order";
}

TEST(Notional, NegativeAndZeroPrices) {
    EXPECT_EQ(px(-5'000) * Qty{3}, notional(-15'000));
    EXPECT_EQ(px(0) * Qty{1'000}, notional(0)) << "a zero price is valid";
    EXPECT_EQ(px(1'012'500) * Qty{0}, notional(0));
}

TEST(Notional, LargestProductDoesNotOverflow) {
    // Would overflow int64 by a factor of ~4e9; the widening must happen before the multiply.
    constexpr Qty kMaxQty = std::numeric_limits<Qty>::max();
    constexpr Price kMaxPx = px(std::numeric_limits<std::int64_t>::max());
    constexpr Notional n = kMaxPx * kMaxQty;

    static_assert(n.raw > 0);
    EXPECT_EQ(divide(n, kMaxQty), kMaxPx) << "dividing back recovers the price exactly";

    constexpr Price kMinPx = px(std::numeric_limits<std::int64_t>::min());
    EXPECT_EQ(divide(kMinPx * kMaxQty, kMaxQty), kMinPx);
}

// --- add / subtract ----------------------------------------------------------------------------

TEST(Notional, SumsAndDifferences) {
    Notional sum = Notional::from_price(px(206'000));
    sum += Notional::from_price(px(238'462));
    EXPECT_EQ(sum, notional(444'462));

    sum -= Notional::from_price(px(206'000));
    EXPECT_EQ(sum, notional(238'462)) << "evicting the oldest undoes its add";

    EXPECT_EQ(notional(5) + notional(-7), notional(-2));
    EXPECT_EQ(notional(5) - notional(7), notional(-2));
}

TEST(Notional, Ordering) {
    EXPECT_LT(notional(-1), notional(0));
    EXPECT_GT(notional(i128{std::numeric_limits<std::int64_t>::max()} * 4),
              notional(std::numeric_limits<std::int64_t>::max()));
}

// --- divide: rounding --------------------------------------------------------------------------

TEST(NotionalDivide, ExactDivisionIsExact) {
    EXPECT_EQ(divide(notional(202'500'000), 200), px(1'012'500));
    EXPECT_EQ(divide(notional(0), 7), px(0));
}

TEST(NotionalDivide, RoundsToNearest) {
    EXPECT_EQ(divide(notional(4), 3), px(1)) << "1.33 rounds down";
    EXPECT_EQ(divide(notional(5), 3), px(2)) << "1.67 rounds up";
    EXPECT_EQ(divide(notional(-4), 3), px(-1));
    EXPECT_EQ(divide(notional(-5), 3), px(-2));
}

TEST(NotionalDivide, HalfwayRoundsAwayFromZero) {
    EXPECT_EQ(divide(notional(5), 2), px(3));
    EXPECT_EQ(divide(notional(-5), 2), px(-3));
    EXPECT_EQ(divide(notional(1), 2), px(1));
    EXPECT_EQ(divide(notional(-1), 2), px(-1));
}

TEST(NotionalDivide, HugeDivisor) {
    // The divisor can be a u64 (a sum of two u32 quantities, or a count). 2 × remainder must
    // not overflow even when the divisor is near 2^64.
    constexpr std::uint64_t kBig = std::numeric_limits<std::uint64_t>::max();
    EXPECT_EQ(divide(notional(kBig / 2), kBig), px(0)) << "just under half";
    EXPECT_EQ(divide(notional(kBig / 2 + 1), kBig), px(1)) << "just over half";
}

TEST(NotionalDivide, IsConstexpr) {
    static_assert(divide(notional(5), 2) == px(3));
    SUCCEED();
}

#ifndef NDEBUG
TEST(NotionalDivideDeathTest, DivideByZeroAsserts) {
    EXPECT_DEATH((void)divide(notional(1), 0), "divide by zero");
}

TEST(NotionalDivideDeathTest, ResultTooBigForAPriceAsserts) {
    EXPECT_DEATH((void)divide(notional(i128{std::numeric_limits<std::int64_t>::max()} * 4), 1),
                 "does not fit a Price");
}
#endif

// --- the spec's worked example -----------------------------------------------------------------

TEST(NotionalDivide, SpecWorkedExample) {
    // Quote 1: buy 200 @ 20, sell 300 @ 21.  Quote 2: buy 250 @ 22, sell 400 @ 25.
    // VWAP = (per-quote VWAP 1 + per-quote VWAP 2) / 2 = $22.22 (spec §1).
    const Notional n1 = px(200'000) * Qty{200} + px(210'000) * Qty{300};
    const Price q1 = divide(n1, 200 + 300);
    EXPECT_EQ(q1, px(206'000)) << "20.6 exactly";

    const Notional n2 = px(220'000) * Qty{250} + px(250'000) * Qty{400};
    const Price q2 = divide(n2, 250 + 400);
    EXPECT_EQ(q2, px(238'462)) << "23.846153... rounds to 23.8462";

    const Price vwap = divide(Notional::from_price(q1) + Notional::from_price(q2), 2);
    EXPECT_EQ(vwap, px(222'231)) << "22.2231; the exact value is 22.22307...";
}

}  // namespace
