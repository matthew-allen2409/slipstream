#include "codec/format.hpp"

#include <gtest/gtest.h>

#include <format>

namespace {

using slipstream::codec::Aggressor;
using slipstream::codec::Price;
using slipstream::codec::Quote;
using slipstream::codec::Symbol;
using slipstream::codec::Trade;

TEST(MessageFormat, Quote) {
    const Quote q{.symbol = *Symbol::from_string("AAPL"),
                  .ts_ns = 1'700'000'000,
                  .bid_qty = 100,
                  .bid_px = Price::from_raw(1'012'500),
                  .ask_qty = 200,
                  .ask_px = Price::from_raw(1'012'600)};

    EXPECT_EQ(std::format("{}", q), "Quote{AAPL ts=1700000000 bid=100@101.2500 ask=200@101.2600}");
}

TEST(MessageFormat, Trade) {
    const Trade t{.symbol = *Symbol::from_string("MSFT"),
                  .ts_ns = 42,
                  .qty = 7,
                  .px = Price::from_raw(-5'000),
                  .aggressor = Aggressor::Sell,
                  .id = 99};

    EXPECT_EQ(std::format("{}", t), "Trade{MSFT ts=42 7@-0.5000 aggr=S id=99}");
}

TEST(MessageFormat, AggressorIsWireChar) {
    EXPECT_EQ(std::format("{}{}{}", Aggressor::Buy, Aggressor::Sell, Aggressor::Unknown), "BS?");
}

}  // namespace
