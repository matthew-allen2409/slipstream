#include "app/session.hpp"

#include <poll.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstdint>
#include <expected>
#include <format>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <system_error>
#include <type_traits>
#include <utility>
#include <variant>

#include "app/new_order.hpp"
#include "codec/codec.hpp"
#include "codec/error.hpp"
#include "codec/format.hpp"
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "codec/wire.hpp"
#include "core/format.hpp"
#include "engine/engine.hpp"
#include "engine/l1_book.hpp"
#include "net/connection.hpp"
#include "net/format.hpp"
#include "perf/clock.hpp"
#include "perf/latency_recorder.hpp"

namespace slipstream::app {

namespace {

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

/// Now, as nanoseconds since the Unix epoch: a NewOrder's send time (Assumption 25).
std::uint64_t wall_clock_ns() {
    const auto since_epoch = std::chrono::system_clock::now().time_since_epoch();
    return static_cast<std::uint64_t>(
        std::chrono::duration_cast<std::chrono::nanoseconds>(since_epoch).count());
}

/// True if poll() reported @p fd as worth a receive(): readable, closed (POLLHUP) or broken
/// (POLLERR). receive() then returns the data, or the reason the connection ended.
bool ready(const ::pollfd& fd) {
    return (fd.revents & (POLLIN | POLLHUP | POLLERR)) != 0;
}

/// One side of the book for the verbose trace: "QTY@PX", or "none" for an empty side.
std::string format_side(const std::optional<engine::Level>& level) {
    return level ? std::format("{}@{}", level->qty, level->px) : std::string{"none"};
}

}  // namespace

Session::Session(engine::Engine& engine, net::Connection md, net::Connection oe, bool verbose,
                 std::chrono::milliseconds heartbeat_interval,
                 perf::LatencyRecorder& latency) noexcept
    : m_engine(engine),
      m_md(std::move(md)),
      m_oe(std::move(oe)),
      m_verbose(verbose),
      m_staleness(heartbeat_interval, StalenessTimer::Clock::now()),
      m_latency(latency) {}

std::expected<void, std::string> Session::broadcast(const codec::SessionControl& msg) {
    if (auto sent = m_md.send(msg); !sent) {
        return std::unexpected{std::format("cannot send to market data: {}", sent.error())};
    }
    if (auto sent = m_oe.send(msg); !sent) {
        return std::unexpected{std::format("cannot send to order entry: {}", sent.error())};
    }
    return {};
}

std::expected<SessionEnd, std::string> Session::run() {
    // The session lasts as long as order entry: trades are what we judge. If market data finishes
    // first, stop watching it and keep answering trades until order entry finishes too (README
    // Assumption 13). Those later trades are judged on feed time, so once the last quotes age
    // out of the window they are rejected (thin window) rather than judged on a stale VWAP.
    //
    // The heartbeat is a deadline, not a periodic tick: poll() sleeps until a socket is readable
    // or the OE client has been silent for the interval, whichever comes first (README
    // Assumption 26). Market data wakes poll() but never moves the deadline.
    using Clock = StalenessTimer::Clock;
    m_staleness = StalenessTimer{m_staleness.interval(), Clock::now()};
    SessionEnd end;
    while (!end.oe) {
        std::array<::pollfd, 2> fds{
            // poll() skips a negative fd: market data is no longer watched once it has ended.
            ::pollfd{.fd = end.md ? -1 : m_md.native_handle(), .events = POLLIN, .revents = 0},
            ::pollfd{.fd = m_oe.native_handle(), .events = POLLIN, .revents = 0},
        };

        if (::poll(fds.data(), fds.size(), m_staleness.poll_timeout_ms(Clock::now())) == -1) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            return std::unexpected{std::format("poll failed during the session: {}",
                                               std::generic_category().message(err))};
        }

        if (!end.md && ready(fds[0])) {
            if (auto served = serve<codec::Quote>(m_md, "md"); !served) {
                end.md = std::move(served.error());
                std::println("market data ended ({}); serving order entry until it finishes",
                             end.md->reason);
            }
        }
        if (ready(fds[1])) {
            if (auto served = serve<codec::Trade>(m_oe, "oe"); !served) {
                end.oe = std::move(served.error());
            }
        }

        if (const auto now = Clock::now(); !end.oe && m_staleness.expired(now)) {
            if (auto sent = send_heartbeat(now); !sent) {
                end.oe = std::move(sent.error());
            }
        }
    }
    return end;
}

template <typename Expected>
std::expected<void, Ended> Session::serve(net::Connection& connection, std::string_view name) {
    if (auto received = connection.receive(); !received) {
        const auto* net_error = std::get_if<net::NetError>(&received.error());
        const bool clean = net_error != nullptr && net_error->kind == net::NetErrorKind::PeerClosed;
        return std::unexpected{
            Ended{.reason = std::format("{}", received.error()), .clean = clean}};
    }
    // The tick: taken once the bytes are in user space, so it covers parse, decode, decide,
    // encode and send, but not time spent in the socket buffer before this recv().
    const std::uint64_t rx_ns = perf::now_ns();

    for (;;) {
        auto frame = connection.next_frame();
        if (!frame) {
            return std::unexpected{Ended{.reason = std::format("{}", frame.error())}};
        }
        if (!*frame) {
            return {};
        }

        const codec::Frame& f = **frame;
        if (f.type != type_of<Expected>()) {
            return std::unexpected{Ended{
                .reason = std::format("unexpected message type {}", std::to_underlying(f.type))}};
        }
        if (auto dispatched = dispatch<Expected>(f, name, rx_ns); !dispatched) {
            return dispatched;
        }
    }
}

template <typename Msg>
std::expected<void, Ended> Session::dispatch(const codec::Frame& frame, std::string_view name,
                                             std::uint64_t rx_ns) {
    auto msg = codec::decode<Msg>(frame.body);
    if (!msg) {
        return std::unexpected{
            Ended{.reason = std::format("bad message body: {}", codec::to_string(msg.error()))}};
    }

    return handle(*msg, name, rx_ns);
}

std::expected<void, Ended> Session::handle(const codec::Quote& quote, std::string_view name,
                                           std::uint64_t /*rx_ns*/) {
    const auto outcome = m_engine.on_message(quote);
    if (!outcome) {
        return std::unexpected{Ended{.reason = std::string{engine::to_string(outcome.error())}}};
    }
    if (*outcome == engine::Filter::Consumed && m_verbose) {
        print_consumed(quote, name);
    }
    return {};
}

std::expected<void, Ended> Session::handle(const codec::Trade& trade, std::string_view name,
                                           std::uint64_t rx_ns) {
    m_staleness.on_message(StalenessTimer::Clock::now());

    const engine::Decision decision = m_engine.on_message(trade);
    if (decision.verdict == engine::Verdict::Discarded) {
        return {};
    }

    const std::uint64_t id = m_next_order_id++;
    if (auto sent = m_oe.send(make_new_order(trade, decision, id, wall_clock_ns())); !sent) {
        return std::unexpected{
            Ended{.reason = std::format("cannot send NewOrder {}: {}", id, sent.error())}};
    }
    // The order: send() has returned, so the whole frame is with the kernel.
    m_latency.record(perf::now_ns() - rx_ns);
    if (m_verbose) {
        print_decision(trade, decision, id, name);
    }
    return {};
}

std::expected<void, Ended> Session::send_heartbeat(StalenessTimer::Clock::time_point now) {
    const auto silent_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(m_staleness.silence(now)).count();
    std::println(stderr,
                 "slipstream: warning: no message from order entry for {} ms; "
                 "sending a heartbeat",
                 silent_ms);

    if (auto sent = m_oe.send(codec::Heartbeat{.ts_ns = wall_clock_ns()}); !sent) {
        return std::unexpected{
            Ended{.reason = std::format("cannot send Heartbeat: {}", sent.error())}};
    }
    m_staleness.on_heartbeat(now);
    return {};
}

void Session::print_consumed(const codec::Quote& quote, std::string_view name) const {
    const auto& book = m_engine.book();
    const auto vwap = m_engine.vwap();
    std::println("{}: ts={} bid={} ask={} vwap={}", name, quote.ts_ns, format_side(book.bid()),
                 format_side(book.ask()), vwap ? std::format("{}", *vwap) : std::string{"none"});
}

void Session::print_decision(const codec::Trade& trade, const engine::Decision& decision,
                             std::uint64_t client_order_id, std::string_view name) const {
    const auto& book = m_engine.book();
    const auto vwap = m_engine.vwap();
    const std::string verdict = decision.accepted()
                                    ? std::string{"A"}
                                    : std::format("R ({})", engine::to_string(decision.reason));
    std::println("{}: trade={} ts={} side={} qty={} px={} bid={} ask={} vwap={} -> order={} {}",
                 name, trade.id, trade.ts_ns, trade.aggressor, trade.qty, trade.px,
                 format_side(book.bid()), format_side(book.ask()),
                 vwap ? std::format("{}", *vwap) : std::string{"none"}, client_order_id, verdict);
}

}  // namespace slipstream::app
