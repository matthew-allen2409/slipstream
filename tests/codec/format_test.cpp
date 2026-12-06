#include "codec/format.hpp"

#include <gtest/gtest.h>

#include <format>

namespace {

using slipstream::codec::Aggressor;
using slipstream::codec::Heartbeat;
using slipstream::codec::NewOrder;
using slipstream::codec::OrderStatus;
using slipstream::codec::Price;
using slipstream::codec::Quote;
using slipstream::codec::SessionControl;
using slipstream::codec::SessionState;
using slipstream::codec::Side;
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

TEST(MessageFormat, NewOrder) {
    const NewOrder o{.client_order_id = 7,
                     .symbol = *Symbol::from_string("SYNTH2"),
                     .status = OrderStatus::Accepted,
                     .ts_ns = 34'200'190'500'000,
                     .trade_id = 5,
                     .side = Side::Sell,
                     .qty = 65,
                     .limit_px = Price::from_raw(2'485'000)};

    EXPECT_EQ(std::format("{}", o),
              "NewOrder{id=7 SYNTH2 status=A side=S 65@248.5000 trade_id=5 ts=34200190500000}");
}

TEST(MessageFormat, Heartbeat) {
    EXPECT_EQ(std::format("{}", Heartbeat{.ts_ns = 123}), "Heartbeat{ts=123}");
}

TEST(MessageFormat, SessionControl) {
    EXPECT_EQ(std::format("{}", SessionControl{.ts_ns = 9, .state = SessionState::Close}),
              "SessionControl{ts=9 CLOSE}");
}

TEST(MessageFormat, SideAndOrderStatusAreWireChars) {
    EXPECT_EQ(std::format("{}{}{}{}", Side::Buy, Side::Sell, OrderStatus::Accepted,
                          OrderStatus::Rejected),
              "BSAR");
}

TEST(MessageFormat, SessionStateByName) {
    EXPECT_EQ(std::format("{} {} {}", SessionState::Open, SessionState::Halt, SessionState::Close),
              "OPEN HALT CLOSE");
    EXPECT_EQ(std::format("{}", static_cast<SessionState>(7)), "?") << "invalid value";
}

}  // namespace
