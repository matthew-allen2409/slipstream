#pragma once

/// @file
/// @brief A deterministic synthetic feed for benchmarks: quotes and the trades against them.

#include <cstdint>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"

namespace slipstream::bench {

/// @brief Quotes on a synthetic feed clock, and trades that cross the latest quote.
///
/// The mid traces a triangle wave of +/-0.64 (about 63 bps) around 101.25 every 256 quotes. A
/// VWAP window of a few thousand quotes averages that out to about 101.25, so near the troughs
/// the ask is more than the default 25.5 bp band below VWAP (buys pass) and near the peaks the
/// bid is above it (sells pass); in between both fail the band. Trades alternate sides and
/// always cross the touch, so the engine runs every gate and accepts some trades, as it would
/// in a real session, instead of taking the same early-reject branch every time.
class SyntheticFeed {
public:
    /// @param step_ns Feed time between consecutive quotes.
    SyntheticFeed(core::Symbol symbol, std::uint64_t step_ns) noexcept
        : m_symbol(symbol), m_step_ns(step_ns) {}

    /// @brief The next quote; advances the feed clock by one step.
    codec::Quote next_quote() noexcept {
        const std::uint64_t i = m_quotes++;
        const auto phase = static_cast<std::int64_t>(i % 256);
        const std::int64_t offset = ((phase < 128 ? phase : 256 - phase) - 64) * 100;  // +/-0.64
        m_now_ns = i * m_step_ns;
        m_bid = core::Price::from_raw(1'012'400 + offset);
        m_ask = core::Price::from_raw(1'012'600 + offset);
        return codec::Quote{.symbol = m_symbol,
                            .ts_ns = m_now_ns,
                            .bid_qty = static_cast<core::Qty>(200 + (i % 7) * 10),
                            .bid_px = m_bid,
                            .ask_qty = static_cast<core::Qty>(300 - (i % 5) * 10),
                            .ask_px = m_ask};
    }

    /// @brief Trade @p id at the latest quote's feed time: a buy lifting the ask for even ids,
    ///   a sell hitting the bid for odd ones.
    [[nodiscard]] codec::Trade trade(std::uint64_t id) const noexcept {
        const bool buy = (id % 2) == 0;
        return codec::Trade{.symbol = m_symbol,
                            .ts_ns = m_now_ns,
                            .qty = static_cast<core::Qty>(10 + (id % 3) * 10),
                            .px = buy ? m_ask : m_bid,
                            .aggressor = buy ? codec::Aggressor::Buy : codec::Aggressor::Sell,
                            .id = static_cast<std::int64_t>(id)};
    }

    /// @brief Feed time of the latest quote.
    [[nodiscard]] std::uint64_t now_ns() const noexcept { return m_now_ns; }

private:
    core::Symbol m_symbol;
    std::uint64_t m_step_ns;
    std::uint64_t m_quotes = 0;
    std::uint64_t m_now_ns = 0;
    core::Price m_bid;
    core::Price m_ask;
};

}  // namespace slipstream::bench
