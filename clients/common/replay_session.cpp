#include "replay_session.hpp"

#include <cassert>
#include <format>
#include <optional>
#include <span>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

#include "net/format.hpp"

namespace slipstream::replay {

namespace {

std::string describe_net(const net::NetError& err) {
    if (err.kind == net::NetErrorKind::PeerClosed) {
        return "server closed the connection";
    }
    return std::format("{}", err);
}

using InboundResult = std::expected<std::optional<Inbound>, ReplaySessionError>;

/// Decodes @p body as message type @p Msg, wrapped as next_message() returns it.
template <typename Msg>
InboundResult decode_inbound(std::span<const std::byte> body) {
    auto msg = codec::decode<Msg>(body);
    if (!msg) {
        return std::unexpected{ReplaySessionError{msg.error()}};
    }
    return Inbound{*msg};
}

}  // namespace

codec::MsgType type_of(const Inbound& msg) noexcept {
    return std::visit(
        [](const auto& m) {
            using M = std::decay_t<decltype(m)>;
            if constexpr (std::is_same_v<M, codec::SessionControl>) {
                return codec::MsgType::SessionControl;
            } else if constexpr (std::is_same_v<M, codec::NewOrder>) {
                return codec::MsgType::NewOrder;
            } else {
                static_assert(std::is_same_v<M, codec::Heartbeat>, "type_of: add the new type");
                return codec::MsgType::Heartbeat;
            }
        },
        msg);
}

std::string describe(const ReplaySessionError& err) {
    return std::visit(
        [](const auto& e) -> std::string {
            using E = std::decay_t<decltype(e)>;
            if constexpr (std::is_same_v<E, net::NetError>) {
                return describe_net(e);
            } else if constexpr (std::is_same_v<E, codec::DecodeError>) {
                return std::format("invalid frame from server: {}", codec::to_string(e));
            } else {
                return std::format("unexpected message type {} from server",
                                   std::to_underlying(e.type));
            }
        },
        err.error);
}

std::expected<ReplaySession, ReplaySessionError> ReplaySession::connect(std::string_view host,
                                                                        std::uint16_t port,
                                                                        net::RetryPolicy policy) {
    auto stream = net::TcpStream::connect(host, port, policy);
    if (!stream) {
        return std::unexpected{ReplaySessionError{stream.error()}};
    }
    return ReplaySession{std::move(*stream)};
}

std::expected<OpenResult, ReplaySessionError> ReplaySession::wait_for_open() {
    for (;;) {
        auto msg = next_message();
        if (!msg) {
            return std::unexpected{msg.error()};
        }
        if (!*msg) {
            // Nothing complete buffered, so blocking here is fine: there is nothing else to do
            // until OPEN arrives.
            if (auto received = receive(); !received) {
                return std::unexpected{received.error()};
            }
            continue;
        }

        const auto* control = std::get_if<codec::SessionControl>(&**msg);
        if (control != nullptr && control->state == codec::SessionState::Open) {
            return OpenResult::Opened;  // anything after OPEN stays buffered for next_message()
        }
        if (control != nullptr && control->state == codec::SessionState::Close) {
            return OpenResult::Closed;  // the session ended before it started: a normal end
        }
        // A NewOrder or Heartbeat, or HALT before the session has opened.
        return std::unexpected{ReplaySessionError{UnexpectedMessage{type_of(**msg)}}};
    }
}

std::expected<void, ReplaySessionError> ReplaySession::receive() {
    const auto space = m_parser.writable();
    assert(!space.empty() && "receive() with a full buffer: drain complete frames first");
    auto n = m_stream.recv_some(space);
    if (!n) {
        return std::unexpected{ReplaySessionError{n.error()}};
    }
    m_parser.commit(*n);
    return {};
}

std::expected<std::optional<Inbound>, ReplaySessionError> ReplaySession::next_message() {
    auto parsed = m_parser.next();
    if (!parsed) {
        return std::unexpected{ReplaySessionError{parsed.error()}};
    }
    if (!*parsed) {
        return std::nullopt;  // need more bytes
    }

    const codec::Frame& frame = **parsed;
    switch (frame.type) {
        case codec::MsgType::SessionControl:
            return decode_inbound<codec::SessionControl>(frame.body);
        case codec::MsgType::NewOrder:
            return decode_inbound<codec::NewOrder>(frame.body);
        case codec::MsgType::Heartbeat:
            return decode_inbound<codec::Heartbeat>(frame.body);
        default:
            return std::unexpected{ReplaySessionError{UnexpectedMessage{frame.type}}};
    }
}

std::expected<void, ReplaySessionError> ReplaySession::shutdown_write() {
    auto result = m_stream.shutdown_write();

    if (!result) {
        return std::unexpected{ReplaySessionError{result.error()}};
    }

    return {};
}

}  // namespace slipstream::replay
