#pragma once

/// @file
/// @brief A replay client's connection to slipstream: connect, wait for OPEN, send rows.

#include <array>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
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

/// @brief A message the server may send to a replay client.
///
/// Quote and Trade only travel client → server, so they are not here: next_message() reports
/// them as UnexpectedMessage.
using Inbound = std::variant<codec::SessionControl, codec::NewOrder, codec::Heartbeat>;

/// @brief The wire type of a decoded message, for UnexpectedMessage.
[[nodiscard]] codec::MsgType type_of(const Inbound& msg) noexcept;

/// @brief How wait_for_open() finished.
enum class OpenResult : std::uint8_t {
    Opened,  ///< OPEN arrived: start replaying.
    Closed,  ///< CLOSE arrived first: the operator ended the session before it started. A
             ///< normal end, not an error: send nothing and exit 0.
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

    /// @brief Blocks until the server sends SessionControl{OPEN}, or CLOSE.
    ///
    /// Any bytes received after the OPEN frame stay buffered in the session's parser, so a frame
    /// that arrives in the same TCP segment as OPEN is not lost.
    /// @return OpenResult::Opened once OPEN arrives; OpenResult::Closed if CLOSE arrives first
    ///   (the session was closed before it opened). Otherwise:
    ///   - net::NetError (PeerClosed if the server closes first);
    ///   - codec::DecodeError if the server sends an invalid frame;
    ///   - UnexpectedMessage if any other message arrives first, including HALT.
    [[nodiscard]] std::expected<OpenResult, ReplaySessionError> wait_for_open();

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

    /// @brief The socket's file descriptor, for poll() / ppoll(). Still owned by the session.
    [[nodiscard]] int native_handle() const noexcept { return m_stream.native_handle(); }

    /// @brief Reads whatever the server has sent into the session's buffer, with one recv().
    ///
    /// Blocks until at least one byte arrives, so call it when poll() reports the socket
    /// readable (POLLIN, POLLHUP or POLLERR). It only buffers bytes; take complete messages out
    /// with the parser afterwards, as many as there are.
    ///
    /// The only place FrameParser::writable() and commit() are used, so the pair cannot be split.
    /// @pre Every complete frame already buffered has been taken out. Then at most one partial
    ///      frame remains, which always leaves room to read into. (Otherwise the read buffer
    ///      could be empty, and recv() into zero bytes returns 0, which looks like PeerClosed.)
    /// @return Nothing once some bytes are buffered, or the net::NetError from
    ///   net::TcpStream::recv_some(): PeerClosed when the server has closed and every byte it
    ///   sent has been read.
    [[nodiscard]] std::expected<void, ReplaySessionError> receive();

    /// @brief Takes the next complete message out of the bytes receive() has buffered.
    ///
    /// Never touches the socket, so it never blocks. Call it in a loop after each receive()
    /// until it returns nullopt; that also satisfies receive()'s precondition.
    /// @return
    ///   - the decoded message;
    ///   - nullopt if no complete frame is buffered yet (call receive() when the socket is
    ///     readable, then try again);
    ///   - codec::DecodeError if the bytes are not a valid frame or body (the session is
    ///     unusable after this);
    ///   - UnexpectedMessage for a valid frame the server should never send, such as a Quote.
    [[nodiscard]] std::expected<std::optional<Inbound>, ReplaySessionError> next_message();

    [[nodiscard]] std::expected<void, ReplaySessionError> shutdown_write();

private:
    explicit ReplaySession(net::TcpStream stream) noexcept : m_stream{std::move(stream)} {}

    net::TcpStream m_stream;
    codec::FrameParser m_parser{};  ///< Kept between calls, so no received bytes are lost.
};

}  // namespace slipstream::replay
