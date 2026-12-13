#include "app/session.hpp"

#include <poll.h>

#include <array>
#include <cerrno>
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

Session::Session(engine::Engine& engine, net::Connection md, net::Connection oe,
                 bool verbose) noexcept
    : m_engine(engine), m_md(std::move(md)), m_oe(std::move(oe)), m_verbose(verbose) {}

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
    SessionEnd end;
    while (!end.md && !end.oe) {
        std::array<::pollfd, 2> fds{
            ::pollfd{.fd = m_md.native_handle(), .events = POLLIN, .revents = 0},
            ::pollfd{.fd = m_oe.native_handle(), .events = POLLIN, .revents = 0},
        };

        if (::poll(fds.data(), fds.size(), -1) == -1) {
            const int err = errno;
            if (err == EINTR) {
                continue;
            }
            return std::unexpected{std::format("poll failed during the session: {}",
                                               std::generic_category().message(err))};
        }

        if (ready(fds[0])) {
            if (auto served = serve<codec::Quote>(m_md, "md"); !served) {
                end.md = std::move(served.error());
            }
        }
        if (ready(fds[1])) {
            if (auto served = serve<codec::Trade>(m_oe, "oe"); !served) {
                end.oe = std::move(served.error());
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
        if (auto dispatched = dispatch<Expected>(f, name); !dispatched) {
            return dispatched;
        }
    }
}

template <typename Msg>
std::expected<void, Ended> Session::dispatch(const codec::Frame& frame, std::string_view name) {
    auto msg = codec::decode<Msg>(frame.body);
    if (!msg) {
        return std::unexpected{
            Ended{.reason = std::format("bad message body: {}", codec::to_string(msg.error()))}};
    }

    const auto kept = consumed(m_engine.on_message(*msg));
    if (!kept) {
        return std::unexpected{kept.error()};
    }
    if (*kept && m_verbose) {
        print_consumed(*msg, name);
    }
    return {};
}

void Session::print_consumed(const codec::Quote& quote, std::string_view name) const {
    const auto& book = m_engine.book();
    const auto vwap = m_engine.vwap();
    std::println("{}: ts={} bid={} ask={} vwap={}", name, quote.ts_ns, format_side(book.bid()),
                 format_side(book.ask()), vwap ? std::format("{}", *vwap) : std::string{"none"});
}

void Session::print_consumed(const codec::Trade& trade, std::string_view name) {
    std::println("{}: {}", name, trade);
}

}  // namespace slipstream::app
