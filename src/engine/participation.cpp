#include "engine/participation.hpp"

#include "core/int128.hpp"

namespace slipstream::engine {

Participation::Participation(std::uint64_t window_ns, std::uint32_t cap_ppm) noexcept
    : m_window_ns(window_ns), m_cap_ppm(cap_ppm) {}

bool Participation::on_quote(const codec::Quote& quote) noexcept {
    advance(quote.ts_ns);

    // Widen before adding: two u32 quantities can overflow a u32.
    const std::uint64_t volume = std::uint64_t{quote.bid_qty} + quote.ask_qty;

    // An empty quote adds nothing, and a quote already a full window old by "now" (a trade on
    // the other stream moved time past it) has expired. Neither needs a slot.
    if (volume == 0 || quote.ts_ns + m_window_ns <= m_now_ns) {
        return true;
    }

    if (!m_quotes.push(QuoteVolume{.ts_ns = quote.ts_ns, .volume = volume})) {
        return false;
    }
    m_market_volume += volume;
    return true;
}

void Participation::advance(std::uint64_t now_ns) noexcept {
    if (now_ns > m_now_ns) {
        m_now_ns = now_ns;
    }
    evict();
}

bool Participation::allows(core::Qty qty) const noexcept {
    // (executed + qty) / market ≤ cap_ppm / 10^6, multiplied out. Bounds: market is at most
    // 4,096 quotes × 2 × (2^32 − 1) < 2^46 and cap_ppm ≤ 10^6 < 2^20, so the right side is
    // < 2^66; executed is at most 2,048 × (2^32 − 1) < 2^43, so the left side is < 2^63. Both
    // overflow-safe in 128 bits; the right side would not be in 64.
    constexpr core::u128 kPpm = 1'000'000;
    const core::u128 ours = (core::u128{m_executed_volume} + qty) * kPpm;
    const core::u128 allowed = core::u128{m_cap_ppm} * m_market_volume;
    return ours <= allowed;
}

bool Participation::record(std::uint64_t now_ns, core::Qty qty) noexcept {
    advance(now_ns);
    if (!m_executions.push(Execution{.ts_ns = m_now_ns, .qty = qty})) {
        return false;
    }
    m_executed_volume += qty;
    return true;
}

void Participation::evict() noexcept {
    // Expired means ts_ns + window <= now (Assumption 14), written as an addition so it can't
    // wrap early in the session when now < window.
    while (!m_quotes.empty() && m_quotes.front().ts_ns + m_window_ns <= m_now_ns) {
        m_market_volume -= m_quotes.front().volume;
        m_quotes.pop_front();
    }
    while (!m_executions.empty() && m_executions.front().ts_ns + m_window_ns <= m_now_ns) {
        m_executed_volume -= m_executions.front().qty;
        m_executions.pop_front();
    }
}

}  // namespace slipstream::engine
