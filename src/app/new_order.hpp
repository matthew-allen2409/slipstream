#pragma once

/// @file
/// @brief Building the NewOrder that answers a trade (README Assumption 25).

#include <cassert>
#include <cstdint>

#include "codec/messages.hpp"
#include "engine/decision.hpp"

namespace slipstream::app {

/// @brief The NewOrder answering @p trade, carrying the engine's @p decision.
///
/// Fields per README Assumption 25: status `A` if accepted, otherwise `R`; side, qty and
/// trade_id echo the trade; limit_px is the trade price. The caller supplies the order ID (it
/// belongs to the session, not the engine) and the send time, so this stays a pure function.
///
/// @param client_order_id Strictly increasing per process run, starting at 1.
/// @param ts_ns Send time: absolute, nanoseconds since the Unix epoch.
/// @pre @p decision is Accepted or Rejected: trades for other symbols get no reply (Assumption 9).
[[nodiscard]] constexpr codec::NewOrder make_new_order(const codec::Trade& trade,
                                                       const engine::Decision& decision,
                                                       std::uint64_t client_order_id,
                                                       std::uint64_t ts_ns) noexcept {
    assert(decision.verdict != engine::Verdict::Discarded && "other symbols are never answered");
    return codec::NewOrder{
        .client_order_id = client_order_id,
        .symbol = trade.symbol,
        .status = decision.accepted() ? codec::OrderStatus::Accepted : codec::OrderStatus::Rejected,
        .ts_ns = ts_ns,
        .trade_id = trade.id,
        .side = trade.aggressor == codec::Aggressor::Buy ? codec::Side::Buy : codec::Side::Sell,
        .qty = trade.qty,
        .limit_px = trade.px,
    };
}

}  // namespace slipstream::app
