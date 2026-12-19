#include "engine/engine.hpp"

#include <algorithm>

#include "codec/messages.hpp"
#include "core/int128.hpp"
#include "engine/decision.hpp"

namespace slipstream::engine {

namespace {

constexpr Decision reject(RejectReason reason) noexcept {
    return Decision{.verdict = Verdict::Rejected, .reason = reason};
}

/// Basis-point scale with one decimal: band_tenth_bps is in units of 1 / 100'000.
constexpr core::i128 kBandScale = 100'000;

/// Buy: the ask is cheap enough (`ask · 100000 ≤ V · (100000 − b)`) and the trade paid at least
/// the ask. 128-bit products: a price can be any int64 (Assumption 20).
constexpr bool buy_in_band(core::Price ask, core::Price vwap, core::Price tpx,
                           std::uint32_t band_tenth_bps) noexcept {
    return core::i128{ask.raw} * kBandScale <= core::i128{vwap.raw} * (kBandScale - band_tenth_bps) &&
           tpx >= ask;
}

/// Sell: the bid is rich enough (`bid · 100000 ≥ V · (100000 + b)`) and the trade accepted at
/// most the bid.
constexpr bool sell_in_band(core::Price bid, core::Price vwap, core::Price tpx,
                            std::uint32_t band_tenth_bps) noexcept {
    return core::i128{bid.raw} * kBandScale >= core::i128{vwap.raw} * (kBandScale + band_tenth_bps) &&
           tpx <= bid;
}

}  // namespace

Engine::Engine(const EngineConfig& config) noexcept
    : m_config(config),
      m_vwap(config.vwap_window_ns),
      m_participation(config.vwap_window_ns, config.participation_cap_ppm) {}

std::expected<Filter, EngineError> Engine::on_message(const codec::Quote& quote) noexcept {
    if (quote.symbol != m_config.symbol) {
        ++m_stats.quotes_discarded;
        return Filter::Discarded;
    }
    ++m_stats.quotes_consumed;

    // Any --symbol quote starts warm-up, even an empty one: the feed is running (Assumption 18).
    if (!m_open_ns) [[unlikely]] {
        m_open_ns = quote.ts_ns;
    }
    m_now_ns = std::max(m_now_ns, quote.ts_ns);

    m_book.update(quote);
    if (m_vwap.add(quote) == AddResult::Overflow) {
        return std::unexpected{EngineError::VwapWindowOverflow};
    }
    if (!m_participation.on_quote(quote)) {
        return std::unexpected{EngineError::ParticipationWindowOverflow};
    }
    return Filter::Consumed;
}

Decision Engine::on_message(const codec::Trade& trade) noexcept {
    if (trade.symbol != m_config.symbol) {
        ++m_stats.trades_discarded;
        return Decision{.verdict = Verdict::Discarded};
    }
    ++m_stats.trades_consumed;

    // Move "now" first, and both windows with it, so every gate below sees the same window and
    // none reads a stale VWAP (Assumption 19).
    m_now_ns = std::max(m_now_ns, trade.ts_ns);
    m_vwap.advance(m_now_ns);
    m_participation.advance(m_now_ns);

    // Gates in the order of Assumption 23: the first failure is the reason.
    if (!m_open_ns || m_now_ns - *m_open_ns < m_config.vwap_window_ns) [[unlikely]] {
        return reject(RejectReason::WarmUp);
    }

    if (halted()) {
        return reject(RejectReason::Halted);
    }

    if (trade.aggressor == codec::Aggressor::Unknown) {
        return reject(RejectReason::BadSide);
    }

    if (trade.qty > m_config.max_quantity) {
        return reject(RejectReason::MaxQuantity);
    }

    const std::optional<core::Price> vwap = m_vwap.vwap();
    if (!vwap || m_vwap.count() < m_config.warmup_min_quotes) [[unlikely]] {
        return reject(RejectReason::ThinWindow);
    }

    switch (trade.aggressor) {
        case codec::Aggressor::Buy: {
            const auto ask = m_book.ask();
            if (!ask) {
                return reject(RejectReason::NoBook);
            }
            if (!buy_in_band(ask->px, *vwap, trade.px, m_config.band_tenth_bps)) {
                return reject(RejectReason::Band);
            }
            break;
        }
        case codec::Aggressor::Sell: {
            const auto bid = m_book.bid();
            if (!bid) {
                return reject(RejectReason::NoBook);
            }
            if (!sell_in_band(bid->px, *vwap, trade.px, m_config.band_tenth_bps)) {
                return reject(RejectReason::Band);
            }
            break;
        }
        case codec::Aggressor::Unknown:
            return reject(RejectReason::BadSide);  // unreachable: rejected above
    }

    if (!m_participation.allows(trade.qty) || !m_participation.record(m_now_ns, trade.qty)) {
        return reject(RejectReason::Participation);
    }

    return Decision{.verdict = Verdict::Accepted};
}

}  // namespace slipstream::engine
