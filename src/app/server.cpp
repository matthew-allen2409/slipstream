#include "app/server.hpp"

#include <poll.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

#include "codec/codec.hpp"
#include "codec/error.hpp"
#include "codec/format.hpp"
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "codec/wire.hpp"
#include "core/format.hpp"
#include "engine/engine.hpp"
#include "net/connection.hpp"
#include "net/format.hpp"
#include "net/tcp.hpp"

namespace slipstream::app {

namespace {

/// Accepts one pending connection on @p listener into @p slot, or refuses it if @p slot is
/// already taken. Returns false on a fatal accept error (already reported).
bool accept_into(net::TcpListener& listener, std::optional<net::TcpStream>& slot,
                 std::string_view name) {
    auto stream = listener.accept();
    if (!stream) {
        if (stream.error().kind == net::NetErrorKind::WouldBlock) {
            return true;  // the client went away before we accepted it; nothing to do
        }
        std::println(stderr, "slipstream: cannot accept {} connection: {}", name, stream.error());
        return false;
    }

    if (!slot) {
        slot = std::move(*stream);
        std::println("{} client connected", name);
    } else {
        std::println("refusing extra {} connection", name);
    }
    return true;
}

/// Why serving a connection stopped. @ref clean is true only for an orderly close after a whole
/// frame: the normal end of a session.
struct Ended {
    std::string reason;
    bool clean = false;
};

/// The wire type of the messages a client may send: Quote on MD, Trade on OE.
template <typename Msg>
constexpr codec::MsgType type_of() {
    if constexpr (std::is_same_v<Msg, codec::Quote>) {
        return codec::MsgType::Quote;
    } else {
        static_assert(std::is_same_v<Msg, codec::Trade>, "clients only send Quotes or Trades");
        return codec::MsgType::Trade;
    }
}

/// Whether the engine kept a message (it is for --symbol) rather than discarding it, or why the
/// session must end (an engine error is fatal).
std::expected<bool, Ended> consumed(
    const std::expected<engine::Filter, engine::EngineError>& outcome) {
    if (!outcome) {
        return std::unexpected{Ended{.reason = std::string{engine::to_string(outcome.error())}}};
    }
    return *outcome == engine::Filter::Consumed;
}
std::expected<bool, Ended> consumed(const engine::Decision& decision) {
    return decision.verdict != engine::Verdict::Discarded;
}

/// Decodes @p frame as @p Msg and hands it to @p engine. Prints it, prefixed by @p name, if the
/// engine consumed it (it is for --symbol), with the rolling VWAP after a quote; other symbols
/// are dropped silently. An engine error ends the session.
template <typename Msg>
std::expected<void, Ended> dispatch(const codec::Frame& frame, engine::Engine& engine,
                                    std::string_view name) {
    auto msg = codec::decode<Msg>(frame.body);
    if (!msg) {
        return std::unexpected{
            Ended{.reason = std::format("bad message body: {}", codec::to_string(msg.error()))}};
    }
    const auto kept = consumed(engine.on_message(*msg));
    if (!kept) {
        return std::unexpected{kept.error()};
    }
    if (!*kept) {
        return {};
    }

    if constexpr (std::is_same_v<Msg, codec::Quote>) {
        // The window can be empty: a quote with both sides cancelled after a long gap.
        if (const auto vwap = engine.vwap()) {
            std::println("{}: {} vwap={}", name, *msg, *vwap);
        } else {
            std::println("{}: {} vwap=none", name, *msg);
        }
    } else {
        std::println("{}: {}", name, *msg);
    }
    return {};
}

/// One readiness report's worth of work: receive once, then dispatch every complete frame to
/// @p engine.
///
/// @p Expected is the only message type this connection may send (Quote from MD, Trade from OE);
/// anything else is a protocol error and ends the session.
/// @return Nothing while the connection is still open; otherwise why it ended.
template <typename Expected>
std::expected<void, Ended> serve(net::Connection& connection, engine::Engine& engine,
                                 std::string_view name) {
    if (auto received = connection.receive(); !received) {
        const auto* net_error = std::get_if<net::NetError>(&received.error());
        const bool clean = net_error != nullptr && net_error->kind == net::NetErrorKind::PeerClosed;
        return std::unexpected{
            Ended{.reason = std::format("{}", received.error()), .clean = clean}};
    }

    for (;;) {
        auto frame = connection.next_frame();
        if (!frame) {
            return std::unexpected{Ended{.reason = std::format("{}", frame.error())}};
        }
        if (!*frame) {
            return {};  // drained: wait for the next readiness report
        }

        const codec::Frame& f = **frame;
        if (f.type != type_of<Expected>()) {
            return std::unexpected{Ended{
                .reason = std::format("unexpected message type {}", std::to_underlying(f.type))}};
        }
        if (auto dispatched = dispatch<Expected>(f, engine, name); !dispatched) {
            return dispatched;
        }
    }
}

/// True if poll() reported @p fd as worth a receive(): readable, closed (POLLHUP) or broken
/// (POLLERR). receive() then returns the data, or the reason the connection ended.
bool ready(const ::pollfd& fd) {
    return (fd.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
}

}  // namespace

int run_server(const Config& config) {
    engine::Engine engine{config.engine};
    std::println("symbol {}", config.engine.symbol);

    auto oe_listener = net::TcpListener::bind(config.oe.host, config.oe.port);
    if (!oe_listener) {
        std::println(stderr, "slipstream: cannot listen for order entry on {}:{}: {}",
                     config.oe.host, config.oe.port, oe_listener.error());
        return 1;
    }
    std::println("listening for order entry on {}:{}", config.oe.host, oe_listener->port());

    auto md_listener = net::TcpListener::bind(config.md.host, config.md.port);
    if (!md_listener) {
        std::println(stderr, "slipstream: cannot listen for market data on {}:{}: {}",
                     config.md.host, config.md.port, md_listener.error());
        return 1;
    }
    std::println("listening for market data on {}:{}", config.md.host, md_listener->port());

    // Wait on both listeners at once, so the clients can connect in either order.
    std::optional<net::TcpStream> md_stream;
    std::optional<net::TcpStream> oe_stream;
    while (!md_stream || !oe_stream) {
        std::array<::pollfd, 2> fds{
            ::pollfd{.fd = md_listener->native_handle(), .events = POLLIN, .revents = 0},
            ::pollfd{.fd = oe_listener->native_handle(), .events = POLLIN, .revents = 0},
        };

        if (::poll(fds.data(), fds.size(), -1) == -1) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            std::println(stderr, "slipstream: poll failed while accepting: {}",
                         std::generic_category().message(err));
            return 1;
        }

        if ((fds[0].revents & POLLIN) != 0 &&
            !accept_into(*md_listener, md_stream, "market data")) {
            return 1;
        }
        if ((fds[1].revents & POLLIN) != 0 &&
            !accept_into(*oe_listener, oe_stream, "order entry")) {
            return 1;
        }
    }

    net::Connection md_connection{std::move(*md_stream)};
    net::Connection oe_connection{std::move(*oe_stream)};

    // Both clients are connected: start the session. Encode OPEN once, send the same bytes to both.
    const auto since_epoch = std::chrono::system_clock::now().time_since_epoch();
    const codec::SessionControl session_control_open{
        .ts_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch).count()),
        .state = codec::SessionState::Open,
    };

    if (auto sent = md_connection.send(session_control_open); !sent) {
        std::println(stderr, "slipstream: cannot send OPEN to market data: {}", sent.error());
        return 1;
    }
    if (auto sent = oe_connection.send(session_control_open); !sent) {
        std::println(stderr, "slipstream: cannot send OPEN to order entry: {}", sent.error());
        return 1;
    }
    std::println("session open");

    std::optional<Ended> md_ended;
    std::optional<Ended> oe_ended;
    while (!md_ended && !oe_ended) {
        std::array<::pollfd, 2> fds{
            ::pollfd{.fd = md_connection.native_handle(), .events = POLLIN, .revents = 0},
            ::pollfd{.fd = oe_connection.native_handle(), .events = POLLIN, .revents = 0},
        };

        if (::poll(fds.data(), fds.size(), -1) == -1) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            std::println(stderr, "slipstream: poll failed during the session: {}",
                         std::generic_category().message(err));
            return 1;
        }

        if (ready(fds[0])) {
            if (auto served = serve<codec::Quote>(md_connection, engine, "md"); !served) {
                md_ended = std::move(served.error());
            }
        }
        if (ready(fds[1])) {
            if (auto served = serve<codec::Trade>(oe_connection, engine, "oe"); !served) {
                oe_ended = std::move(served.error());
            }
        }
    }

    // Report which side ended the session. Returning closes both connections.
    bool clean = true;
    if (md_ended) {
        std::println("market data ended the session: {}", md_ended->reason);
        clean = clean && md_ended->clean;
    }
    if (oe_ended) {
        std::println("order entry ended the session: {}", oe_ended->reason);
        clean = clean && oe_ended->clean;
    }
    const auto& stats = engine.stats();
    std::println("quotes: {} consumed, {} discarded (other symbols)", stats.quotes_consumed,
                 stats.quotes_discarded);
    std::println("trades: {} consumed, {} discarded (other symbols)", stats.trades_consumed,
                 stats.trades_discarded);
    if (const auto vwap = engine.vwap()) {
        std::println("vwap: {} (quotes in the window: {})", *vwap, engine.vwap_window().count());
    } else {
        std::println("vwap: none (no quotes in the window)");
    }
    return clean ? 0 : 1;
}

}  // namespace slipstream::app
