#include "replay_session.hpp"

#include <netdb.h>

#include <cstring>
#include <format>
#include <string>
#include <type_traits>
#include <utility>
#include <variant>

namespace slipstream::replay {

namespace {

std::string describe_net(const net::NetError& err) {
    switch (err.kind) {
        case net::NetErrorKind::PeerClosed:
            return "server closed the connection";
        case net::NetErrorKind::Resolve:
            return std::format("cannot resolve host: {}", ::gai_strerror(err.errno_value));
        default:
            return std::format("{}: {}", net::to_string(err.kind), std::strerror(err.errno_value));
    }
}

}  // namespace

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

std::expected<void, ReplaySessionError> ReplaySession::wait_for_open() {
    for (;;) {
        if (auto received = receive_more(); !received) {
            return received;
        }

        // One recv() can bring several frames, so handle every complete one before reading again.
        for (;;) {
            auto parsed = m_parser.next();
            if (!parsed) {
                return std::unexpected{ReplaySessionError{parsed.error()}};
            }
            if (!*parsed) {
                break;  // need more bytes
            }

            const codec::Frame& frame = **parsed;
            if (frame.type != codec::MsgType::SessionControl) {
                return std::unexpected{ReplaySessionError{UnexpectedMessage{frame.type}}};
            }

            const auto control = codec::decode<codec::SessionControl>(frame.body);
            if (!control) {
                return std::unexpected{ReplaySessionError{control.error()}};
            }
            if (control->state != codec::SessionState::Open) {
                // HALT or CLOSE before the session has opened.
                return std::unexpected{ReplaySessionError{UnexpectedMessage{frame.type}}};
            }

            return {};  // anything after OPEN stays buffered in m_parser
        }
    }
}

std::expected<void, ReplaySessionError> ReplaySession::receive_more() {
    auto n = m_stream.recv_some(m_parser.writable());
    if (!n) {
        return std::unexpected{ReplaySessionError{n.error()}};
    }
    m_parser.commit(*n);
    return {};
}

}  // namespace slipstream::replay
