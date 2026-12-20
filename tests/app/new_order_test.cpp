#include "app/new_order.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <limits>
#include <string_view>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"
#include "engine/decision.hpp"

namespace {

using slipstream::app::make_new_order;
using slipstream::codec::Aggressor;
using slipstream::codec::NewOrder;
using slipstream::codec::OrderStatus;
using slipstream::codec::Side;
using slipstream::codec::Trade;
using slipstream::core::Price;
using slipstream::core::Symbol;
using slipstream::engine::Decision;
using slipstream::engine::RejectReason;
using slipstream::engine::Verdict;

Trade trade(Aggressor side) {
    return Trade{.symbol = *Symbol::from_string("SYNTH1"),
                 .ts_ns = 34'200'000'000'000,
                 .qty = 125,
                 .px = Price::from_raw(1'012'500),
                 .aggressor = side,
                 .id = 4'242};
}

TEST(MakeNewOrder, AcceptedBuy) {
    const NewOrder order =
        make_new_order(trade(Aggressor::Buy), Decision{.verdict = Verdict::Accepted}, 7, 99);
    EXPECT_EQ(order, (NewOrder{.client_order_id = 7,
                               .symbol = *Symbol::from_string("SYNTH1"),
                               .status = OrderStatus::Accepted,
                               .ts_ns = 99,
                               .trade_id = 4'242,
                               .side = Side::Buy,
                               .qty = 125,
                               .limit_px = Price::from_raw(1'012'500)}));
}

TEST(MakeNewOrder, RejectedSell) {
    const NewOrder order = make_new_order(
        trade(Aggressor::Sell), Decision{.verdict = Verdict::Rejected, .reason = RejectReason::Band},
        8, 100);
    EXPECT_EQ(order.status, OrderStatus::Rejected);
    EXPECT_EQ(order.side, Side::Sell);
    EXPECT_EQ(order.client_order_id, 8U);
    EXPECT_EQ(order.trade_id, 4'242);
}

TEST(MakeNewOrder, EveryRejectReasonIsAnR) {
    for (const RejectReason reason :
         {RejectReason::WarmUp, RejectReason::Halted, RejectReason::ThinWindow,
          RejectReason::NoBook, RejectReason::Band, RejectReason::MaxQuantity,
          RejectReason::Participation}) {
        const NewOrder order = make_new_order(
            trade(Aggressor::Buy), Decision{.verdict = Verdict::Rejected, .reason = reason}, 1, 1);
        EXPECT_EQ(order.status, OrderStatus::Rejected) << to_string(reason);
        EXPECT_FALSE(to_string(reason).empty());
    }
}

TEST(MakeNewOrder, CarriesExtremeValuesUnchanged) {
    Trade t = trade(Aggressor::Sell);
    t.id = std::numeric_limits<std::int64_t>::min();
    t.qty = std::numeric_limits<std::uint32_t>::max();
    t.px = Price::from_raw(0);  // a zero price is valid (Assumption 15)
    const NewOrder order = make_new_order(t, Decision{.verdict = Verdict::Accepted},
                                          std::numeric_limits<std::uint64_t>::max(), 0);
    EXPECT_EQ(order.trade_id, t.id);
    EXPECT_EQ(order.qty, t.qty);
    EXPECT_EQ(order.limit_px, t.px);
    EXPECT_EQ(order.client_order_id, std::numeric_limits<std::uint64_t>::max());
}

}  // namespace
