#include "core/format.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <format>
#include <limits>

namespace {

using slipstream::core::Price;
using slipstream::core::Symbol;

TEST(PriceFormat, PositiveWithFraction) {
    EXPECT_EQ(std::format("{}", Price::from_raw(1'012'500)), "101.2500");
}

TEST(PriceFormat, ZeroFractionKeepsAllDecimals) {
    EXPECT_EQ(std::format("{}", Price::from_raw(1'000'000)), "100.0000");
}

TEST(PriceFormat, Zero) {
    EXPECT_EQ(std::format("{}", Price{}), "0.0000");
}

TEST(PriceFormat, SubUnitPadsFractionWithLeadingZeros) {
    EXPECT_EQ(std::format("{}", Price::from_raw(5)), "0.0005");
}

// The sign must survive when the integer part is zero.
TEST(PriceFormat, NegativeBelowOne) {
    EXPECT_EQ(std::format("{}", Price::from_raw(-5'000)), "-0.5000");
}

TEST(PriceFormat, Negative) {
    EXPECT_EQ(std::format("{}", Price::from_raw(-1'012'500)), "-101.2500");
}

TEST(PriceFormat, Int64Extremes) {
    EXPECT_EQ(std::format("{}", Price::from_raw(std::numeric_limits<std::int64_t>::max())),
              "922337203685477.5807");
    EXPECT_EQ(std::format("{}", Price::from_raw(std::numeric_limits<std::int64_t>::min())),
              "-922337203685477.5808");
}

TEST(PriceFormat, HonoursWidthAndAlignment) {
    EXPECT_EQ(std::format("[{:>10}]", Price::from_raw(12'500)), "[    1.2500]");
    EXPECT_EQ(std::format("[{:<10}]", Price::from_raw(12'500)), "[1.2500    ]");
}

TEST(SymbolFormat, StripsPadding) {
    EXPECT_EQ(std::format("[{}]", *Symbol::from_string("AAPL")), "[AAPL]");
}

TEST(SymbolFormat, FullTwelveBytes) {
    EXPECT_EQ(std::format("{}", *Symbol::from_string("ABCDEFGHIJKL")), "ABCDEFGHIJKL");
}

TEST(SymbolFormat, HonoursWidth) {
    EXPECT_EQ(std::format("[{:<6}]", *Symbol::from_string("AB")), "[AB    ]");
}

}  // namespace
