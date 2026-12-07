#pragma once

/// @file
/// @brief std::formatter for NetError and ConnectionError, so every program reports socket
///        failures the same way.
///
/// @code
/// if (!listener) {
///     std::println(stderr, "slipstream: cannot listen on {}: {}", port, listener.error());
///     return 1;
/// }
/// // slipstream: cannot listen on 14200: socket error: Address already in use
///
/// if (auto r = md.receive(); !r) {
///     std::println("market data ended: {}", r.error());  // e.g. "peer closed the connection"
/// }
/// @endcode

#include <netdb.h>

#include <format>
#include <system_error>
#include <type_traits>
#include <variant>

#include "codec/error.hpp"
#include "net/connection.hpp"
#include "net/net_error.hpp"

/// @brief Formats a NetError as its kind plus the OS's description of the error code.
///
/// - PeerClosed: "peer closed the connection" (there is no error code to describe);
/// - Resolve: "address resolution failed: <gai_strerror text>";
/// - anything else: "<kind>: <strerror text>", or just "<kind>" when errno_value is 0.
template <>
struct std::formatter<slipstream::net::NetError> {
    constexpr auto parse(std::format_parse_context& ctx) {
        const auto* it = ctx.begin();
        if (it != ctx.end() && *it != '}') {
            throw std::format_error("NetError takes no format spec");
        }
        return it;
    }

    auto format(const slipstream::net::NetError& err, std::format_context& ctx) const {
        using slipstream::net::NetErrorKind;
        const auto kind = slipstream::net::to_string(err.kind);
        if (err.kind == NetErrorKind::PeerClosed) {
            return std::format_to(ctx.out(), "peer closed the connection");
        }
        if (err.kind == NetErrorKind::Resolve) {
            // errno_value holds an EAI_* code here, which strerror would misdescribe.
            return std::format_to(ctx.out(), "{}: {}", kind, ::gai_strerror(err.errno_value));
        }
        if (err.errno_value == 0) {
            return std::format_to(ctx.out(), "{}", kind);
        }
        return std::format_to(ctx.out(), "{}: {}", kind,
                              std::generic_category().message(err.errno_value));
    }
};

/// @brief Formats why a Connection finished, e.g. for "market data ended: {}".
///
/// - NetError: as above ("peer closed the connection", "connection reset: ...");
/// - codec::DecodeError: "bad frame: <reason>";
/// - ClosedMidFrame: "peer closed mid-frame (N bytes of a partial frame)".
template <>
struct std::formatter<slipstream::net::ConnectionError> {
    constexpr auto parse(std::format_parse_context& ctx) {
        const auto* it = ctx.begin();
        if (it != ctx.end() && *it != '}') {
            throw std::format_error("ConnectionError takes no format spec");
        }
        return it;
    }

    auto format(const slipstream::net::ConnectionError& err, std::format_context& ctx) const {
        return std::visit(
            [&ctx](const auto& e) {
                using E = std::decay_t<decltype(e)>;
                if constexpr (std::is_same_v<E, slipstream::net::NetError>) {
                    return std::format_to(ctx.out(), "{}", e);
                } else if constexpr (std::is_same_v<E, slipstream::codec::DecodeError>) {
                    return std::format_to(ctx.out(), "bad frame: {}",
                                          slipstream::codec::to_string(e));
                } else {
                    static_assert(std::is_same_v<E, slipstream::net::ClosedMidFrame>);
                    return std::format_to(ctx.out(),
                                          "peer closed mid-frame ({} bytes of a partial frame)",
                                          e.buffered);
                }
            },
            err);
    }
};
