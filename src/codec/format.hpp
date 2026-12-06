#pragma once

/// @file
/// @brief std::formatter specializations for decoded messages, for logging and debug output.
///
/// Kept out of messages.hpp so the codec doesn't pull in <format>. Usage:
/// @code
/// std::print("{}\n", quote);  // Quote{AAPL ts=1700000000 bid=100@101.2500 ask=200@101.2600}
/// @endcode

#include <format>
#include <string_view>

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

/// @brief Formats a Side as its wire character ('B', 'S').
template <>
struct std::formatter<slipstream::codec::Side> : std::formatter<char> {
    auto format(slipstream::codec::Side s, std::format_context& ctx) const {
        return std::formatter<char>::format(static_cast<char>(s), ctx);
    }
};

/// @brief Formats an OrderStatus as its wire character ('A', 'R').
template <>
struct std::formatter<slipstream::codec::OrderStatus> : std::formatter<char> {
    auto format(slipstream::codec::OrderStatus s, std::format_context& ctx) const {
        return std::formatter<char>::format(static_cast<char>(s), ctx);
    }
};

/// @brief Formats a SessionState by name: "OPEN", "HALT", "CLOSE" ("?" for an invalid value).
template <>
struct std::formatter<slipstream::codec::SessionState> : std::formatter<std::string_view> {
    auto format(slipstream::codec::SessionState s, std::format_context& ctx) const {
        using enum slipstream::codec::SessionState;
        std::string_view name = "?";
        switch (s) {
            case Open:
                name = "OPEN";
                break;
            case Halt:
                name = "HALT";
                break;
            case Close:
                name = "CLOSE";
                break;
        }
        return std::formatter<std::string_view>::format(name, ctx);
    }
};

/// @brief Formats a Heartbeat as "Heartbeat{ts=N}".
template <>
struct std::formatter<slipstream::codec::Heartbeat> : slipstream::codec::detail::NoSpecFormatter {
    auto format(const slipstream::codec::Heartbeat& h, std::format_context& ctx) const {
        return std::format_to(ctx.out(), "Heartbeat{{ts={}}}", h.ts_ns);
    }
};

/// @brief Formats a SessionControl as "SessionControl{ts=N STATE}".
template <>
struct std::formatter<slipstream::codec::SessionControl>
    : slipstream::codec::detail::NoSpecFormatter {
    auto format(const slipstream::codec::SessionControl& s, std::format_context& ctx) const {
        return std::format_to(ctx.out(), "SessionControl{{ts={} {}}}", s.ts_ns, s.state);
    }
};

/// @brief Formats a NewOrder as
/// "NewOrder{id=N SYM status=C side=C QTY@PX trade_id=N ts=N}".
template <>
struct std::formatter<slipstream::codec::NewOrder> : slipstream::codec::detail::NoSpecFormatter {
    auto format(const slipstream::codec::NewOrder& o, std::format_context& ctx) const {
        return std::format_to(
            ctx.out(), "NewOrder{{id={} {} status={} side={} {}@{} trade_id={} ts={}}}",
            o.client_order_id, o.symbol, o.status, o.side, o.qty, o.limit_px, o.trade_id, o.ts_ns);
    }
};
