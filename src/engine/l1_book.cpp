#include "engine/l1_book.hpp"

namespace slipstream::engine {

void L1Book::update(const codec::Quote& quote) noexcept {
    if (quote.bid_qty == 0) {
        m_bid = std::nullopt;
    } else {
        m_bid = Level{.px = quote.bid_px, .qty = quote.bid_qty};
    }

    if (quote.ask_qty == 0) {
        m_ask = std::nullopt;
    } else {
        m_ask = Level{.px = quote.ask_px, .qty = quote.ask_qty};
    }
}

}  // namespace slipstream::engine
