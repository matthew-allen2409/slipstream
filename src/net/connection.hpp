#pragma once

/// @file
/// @brief Connection: one client's socket plus the parser that turns its bytes into frames.
///
/// The server keeps one Connection per client. It knows about bytes and frames only; what a
/// frame *means* (a Quote for the book, a Trade to decide on) is up to the caller, so the engine
/// never depends on a socket (spec §7).
///
/// Reading is pull-based: receive() once per readiness report, then next_frame() until it
/// returns std::nullopt. The caller handles each frame inline, so it can stop at any frame (a
/// bad body, a message the stream shouldn't carry) with an ordinary return.
/// @code
/// // when poll / epoll reports md.native_handle() readable:
/// if (auto r = md.receive(); !r) { /* md has finished: r.error() says why */ }
/// for (;;) {
///     auto frame = md.next_frame();
///     if (!frame) { /* bad header: md has finished */ }
///     if (!*frame) { break; }  // drained: wait for the next readiness report
///     /* decode (*frame)->body by (*frame)->type, and handle it */
/// }
/// @endcode

#include <array>
#include <cassert>
#include <cstddef>
#include <expected>
#include <optional>
#include <span>
#include <utility>
#include <variant>

#include "codec/codec.hpp"
#include "codec/error.hpp"
#include "codec/frame_parser.hpp"
#include "codec/wire.hpp"
#include "net/net_error.hpp"
#include "net/tcp.hpp"

namespace slipstream::net {

/// @brief The peer closed while a frame was only partly received.
///
/// Reported instead of a plain PeerClosed so a client that died mid-message is distinguishable
/// from one that finished cleanly. The partial frame is discarded.
struct ClosedMidFrame {
    std::size_t buffered = 0;  ///< Bytes of the incomplete frame that had arrived.

    bool operator==(const ClosedMidFrame&) const noexcept = default;
};

/// @brief Why a Connection finished. After any of these the connection is unusable.
///
/// - NetError: the socket failed. NetErrorKind::PeerClosed is the normal end of a session (the
///   client closed after a whole frame); NetErrorKind::Reset is an abrupt one.
/// - codec::DecodeError: the client sent a bad frame header. A byte stream can't be
///   resynchronised after that, so the connection is finished.
/// - ClosedMidFrame: the client closed partway through a frame.
using ConnectionError = std::variant<NetError, codec::DecodeError, ClosedMidFrame>;

/// @brief A message codec::encode() can write as a frame (Quote, SessionControl, NewOrder, ...).
template <typename M>
concept WireMessage = requires(const M& msg, std::span<std::byte> out) {
    { codec::encode(msg, out) };
};

/// @brief One client connection: a TcpStream and its own FrameParser. Move-only.
///
/// Each connection needs its own parser: two clients are two independent byte streams, and a
/// frame can be split across reads on either one.
class Connection {
public:
    explicit Connection(TcpStream stream) noexcept : m_stream(std::move(stream)) {}

    /// @brief The socket's descriptor, for poll / epoll. Ownership is kept.
    [[nodiscard]] int native_handle() const noexcept { return m_stream.native_handle(); }

    /// @brief Reads once from the socket into this connection's parser.
    ///
    /// Call it when poll / epoll reports the socket readable. It does exactly one recv_some(),
    /// so it never blocks after a readiness report (level-triggered: bytes left in the kernel
    /// keep the socket readable, and the next wait returns at once). Then drain next_frame().
    ///
    /// @pre Every complete frame from the previous receive() has been taken with next_frame()
    ///   (asserted in debug builds: otherwise the parser could be full, with no room to read).
    /// @return Nothing while the connection is still usable. Otherwise why it finished: a
    ///   NetError (PeerClosed for a clean close), or ClosedMidFrame if part of a frame was
    ///   buffered when the peer closed.
    [[nodiscard]] std::expected<void, ConnectionError> receive();

    /// @brief The next complete frame already received, if any. Never touches the socket.
    ///
    /// The frame's body points into the parser's buffer: it is valid until the next call to
    /// next_frame() or receive(), so decode or copy it before then.
    /// @return
    ///   - a Frame: the next complete frame, in arrival order;
    ///   - std::nullopt: no complete frame buffered (the rest of a partial one may arrive with
    ///     the next receive());
    ///   - a codec::DecodeError (as a ConnectionError): a bad frame header. The connection is
    ///     finished; every later call returns the same error.
    [[nodiscard]] std::expected<std::optional<codec::Frame>, ConnectionError> next_frame();

    /// @brief Encodes @p msg as a frame and sends all of it.
    ///
    /// Blocks until the whole frame is with the kernel, so it is only for a blocking stream (all
    /// of them, for now). Later this becomes non-blocking: the frame goes into an outbound buffer
    /// and is flushed as the socket allows, with the same call for the caller.
    /// @return Nothing once sent. Otherwise the NetError (NetErrorKind::Reset if the peer has
    ///   gone); an unknown prefix of the frame may have been sent.
    template <WireMessage Msg>
    [[nodiscard]] std::expected<void, ConnectionError> send(const Msg& msg);

private:
    TcpStream m_stream;
    codec::FrameParser m_parser{};  ///< Kept between calls, so a partial frame waits here.
};

template <WireMessage Msg>
std::expected<void, ConnectionError> Connection::send(const Msg& msg) {
    std::array<std::byte, codec::header::kSize + codec::kMaxBodySize> buf{};
    const auto len = codec::encode(msg, buf);
    // encode() only fails with BufferTooSmall, and buf holds the largest frame there is.
    assert(len.has_value() && "buffer sized for the largest frame");

    auto sent = m_stream.send_all(std::span<const std::byte>(buf).first(*len));
    if (!sent) {
        return std::unexpected{ConnectionError{sent.error()}};
    }
    return {};
}

}  // namespace slipstream::net
