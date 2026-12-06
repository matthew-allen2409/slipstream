#pragma once

/// @file
/// @brief A replay client's connection to slipstream: connect, wait for OPEN, send rows.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>
#include <utility>
#include <variant>

#include "codec/codec.hpp"
#include "codec/error.hpp"
#include "codec/frame_parser.hpp"
#include "codec/wire.hpp"
#include "net/net_error.hpp"
#include "net/tcp.hpp"
#include "replay_rows.hpp"

namespace slipstream::replay {

/// @brief The server sent a frame the session did not expect at that point.
///
/// For example a Quote, a Heartbeat, or a SessionControl HALT / CLOSE before the first OPEN.
struct UnexpectedMessage {
    codec::MsgType type;  ///< The message type that arrived.
};

/// @brief Why a ReplaySession operation failed.
///
/// - net::NetError: the connection failed or closed (PeerClosed if the server hung up).
/// - codec::DecodeError: the server sent bytes that are not a valid frame. The stream cannot be
///   resynchronised after this, so the session is unusable.
/// - UnexpectedMessage: a valid frame, but not one the protocol allows here.
struct ReplaySessionError {
    std::variant<net::NetError, codec::DecodeError, UnexpectedMessage> error;
};

/// @brief A one-line, human-readable description of @p err, for error messages.
[[nodiscard]] std::string describe(const ReplaySessionError& err);

/// @brief One client's TCP session with slipstream. Move-only.
///
/// Obtained from connect(), so every ReplaySession is connected. Typical use:
/// connect(), then wait_for_open(), then send() each row as it comes due.
class ReplaySession {
public:
    ReplaySession(const ReplaySession&) = delete;
    ReplaySession& operator=(const ReplaySession&) = delete;
    ReplaySession(ReplaySession&&) = default;
    ReplaySession& operator=(ReplaySession&&) = default;
    ~ReplaySession() = default;

    /// @brief Connects to slipstream at @p host : @p port, retrying per @p policy.
    /// @return The session, or the net::NetError from net::TcpStream::connect().
    [[nodiscard]] static std::expected<ReplaySession, ReplaySessionError> connect(
        std::string_view host, std::uint16_t port, net::RetryPolicy policy = {});

    /// @brief Blocks until the server sends SessionControl{OPEN}.
    ///
    /// Any bytes received after the OPEN frame stay buffered in the session's parser, so a frame
    /// that arrives in the same TCP segment as OPEN is not lost.
    /// @return Nothing once OPEN arrives, or:
    ///   - net::NetError (PeerClosed if the server closes first);
    ///   - codec::DecodeError if the server sends an invalid frame;
    ///   - UnexpectedMessage if any other message arrives first, including HALT or CLOSE.
    [[nodiscard]] std::expected<void, ReplaySessionError> wait_for_open();

    /// @brief Encodes @p msg as one frame and sends all of it.
    /// @return Nothing on success, or the net::NetError from net::TcpStream::send_all().
    template <RowMessage Msg>
    [[nodiscard]] std::expected<void, ReplaySessionError> send(const Msg& msg) {
        // Big enough for any frame, so encode() cannot fail with BufferTooSmall.
        std::array<std::byte, codec::header::kSize + codec::kMaxBodySize> buf{};
        const auto len = codec::encode(msg, buf);
        if (!len) {
            // Unreachable: buf holds the largest possible frame.
            std::unreachable();
        }

        if (auto sent = m_stream.send_all(std::span(buf).first(*len)); !sent) {
            return std::unexpected{ReplaySessionError{sent.error()}};
        }
        return {};
    }

private:
    explicit ReplaySession(net::TcpStream stream) noexcept : m_stream{std::move(stream)} {}

    /// @brief One recv() straight into the parser's buffer.
    ///
    /// The only place writable() and commit() are used, so the pair cannot be split.
    /// @pre Every complete frame has been drained with next().
    [[nodiscard]] std::expected<void, ReplaySessionError> receive_more();

    net::TcpStream m_stream;
    codec::FrameParser m_parser{};  ///< Kept between calls, so no received bytes are lost.
};

}  // namespace slipstream::replay
