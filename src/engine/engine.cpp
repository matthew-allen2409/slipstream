#include "engine/engine.hpp"

namespace slipstream::engine {

Engine::Engine(const EngineConfig& config) noexcept
    : m_config(config), m_vwap(config.vwap_window_ns) {}

std::expected<Filter, EngineError> Engine::on_message(const codec::Quote& quote) noexcept {
    if (quote.symbol != m_config.symbol) {
        ++m_stats.quotes_discarded;
        return Filter::Discarded;
    }
    ++m_stats.quotes_consumed;

    m_book.update(quote);
    if (m_vwap.add(quote) == AddResult::Overflow) {
        return std::unexpected{EngineError::VwapWindowOverflow};
    }
    return Filter::Consumed;
}

Decision Engine::on_message(const codec::Trade& trade) noexcept {
    if (trade.symbol != m_config.symbol) {
        ++m_stats.trades_discarded;
        return Decision{.verdict = Verdict::Discarded};
    }
    ++m_stats.trades_consumed;
    return Decision{.verdict = Verdict::Undecided};  // TODO(M3): the gates
}

}  // namespace slipstream::engine
