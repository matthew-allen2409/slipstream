#include "app/server.hpp"

#include <poll.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <expected>
#include <format>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "app/report.hpp"
#include "app/session.hpp"
#include "app/session_end.hpp"
#include "codec/messages.hpp"
#include "core/format.hpp"
#include "engine/engine.hpp"
#include "net/connection.hpp"
#include "net/format.hpp"
#include "net/tcp.hpp"
#include "perf/latency_recorder.hpp"

namespace slipstream::app {

namespace {

/// Room for this many tick-to-order samples (8 MiB), reserved before the session starts so
/// recording never allocates. Orders beyond it are counted as dropped in the report.
constexpr std::size_t kMaxLatencySamples = std::size_t{1} << 20;

/// Accepts one pending connection on @p listener into @p slot, or refuses it if @p slot is
/// already taken. Returns false on a fatal accept error (already reported).
bool accept_into(net::TcpListener& listener, std::optional<net::TcpStream>& slot,
                 std::string_view name) {
    auto stream = listener.accept();
    if (!stream) {
        if (stream.error().kind == net::NetErrorKind::WouldBlock) {
            return true;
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

/// Sends OPEN to both clients, then runs the session until either ends it. The connections
/// close when this returns, before the caller prints the report.
std::expected<SessionEnd, std::string> serve_session(engine::Engine& engine, net::Connection md,
                                                     net::Connection oe, const Config& config,
                                                     perf::LatencyRecorder& latency) {
    Session session{engine, std::move(md), std::move(oe), config.verbose, config.heartbeat_interval,
                    latency};

    const auto since_epoch = std::chrono::system_clock::now().time_since_epoch();
    const codec::SessionControl open{
        .ts_ns = static_cast<std::uint64_t>(
            std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch).count()),
        .state = codec::SessionState::Open,
    };
    if (auto sent = session.broadcast(open); !sent) {
        return std::unexpected{std::format("cannot start the session: {}", sent.error())};
    }
    std::println("session open");

    return session.run();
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
    std::fflush(stdout);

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

    perf::LatencyRecorder latency{kMaxLatencySamples};
    const auto end = serve_session(engine, net::Connection{std::move(*md_stream)},
                                   net::Connection{std::move(*oe_stream)}, config, latency);
    if (!end) {
        std::println(stderr, "slipstream: {}", end.error());
        return 1;
    }

    std::print("{}", format_report(engine, *end, perf::summarize(latency)));
    return end->clean() ? 0 : 1;
}

}  // namespace slipstream::app
