#pragma once

/// @file
/// @brief std::formatter specializations for decoded messages, for logging and debug output.
///
/// Kept out of messages.hpp so the codec doesn't pull in <format>. Usage:
/// @code
/// std::print("{}\n", quote);  // Quote{AAPL ts=1700000000 bid=100@101.2500 ask=200@101.2600}
/// @endcode

#include <format>

#include "codec/messages.hpp"
#include "core/format.hpp"

namespace slipstream::codec::detail {

/// @brief Base for message formatters: accepts only an empty spec ("{}").
struct NoSpecFormatter {
    constexpr auto parse(std::format_parse_context& ctx) {
        const auto* it = ctx.begin();
        if (it != ctx.end() && *it != '}') {
            throw std::format_error("message formatters take no format spec");
        }
        return it;
    }
};

}  // namespace slipstream::codec::detail

/// @brief Formats an Aggressor as its wire character ('B', 'S', '?').
template <>
struct std::formatter<slipstream::codec::Aggressor> : std::formatter<char> {
    auto format(slipstream::codec::Aggressor a, std::format_context& ctx) const {
        return std::formatter<char>::format(static_cast<char>(a), ctx);
    }
};

/// @brief Formats a Quote as "Quote{SYM ts=N bid=QTY@PX ask=QTY@PX}".
template <>
struct std::formatter<slipstream::codec::Quote> : slipstream::codec::detail::NoSpecFormatter {
    auto format(const slipstream::codec::Quote& q, std::format_context& ctx) const {
        return std::format_to(ctx.out(), "Quote{{{} ts={} bid={}@{} ask={}@{}}}", q.symbol, q.ts_ns,
                              q.bid_qty, q.bid_px, q.ask_qty, q.ask_px);
    }
};

/// @brief Formats a Trade as "Trade{SYM ts=N QTY@PX aggr=C id=N}".
template <>
struct std::formatter<slipstream::codec::Trade> : slipstream::codec::detail::NoSpecFormatter {
    auto format(const slipstream::codec::Trade& t, std::format_context& ctx) const {
        return std::format_to(ctx.out(), "Trade{{{} ts={} {}@{} aggr={} id={}}}", t.symbol, t.ts_ns,
                              t.qty, t.px, t.aggressor, t.id);
    }
};
