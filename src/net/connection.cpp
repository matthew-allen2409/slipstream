#include "net/connection.hpp"

#include <cassert>
#include <expected>
#include <optional>

#include "codec/frame_parser.hpp"
#include "net/net_error.hpp"

namespace slipstream::net {

std::expected<void, ConnectionError> Connection::receive() {
    const auto space = m_parser.writable();
    assert(!space.empty() && "receive() with a full buffer: frames were not drained");

    auto bytes_read = m_stream.recv_some(space);
    if (!bytes_read) {
        // A close with part of a frame buffered means the client died mid-message.
        if (bytes_read.error().kind == NetErrorKind::PeerClosed && m_parser.buffered() > 0) {
            return std::unexpected{ConnectionError{ClosedMidFrame{m_parser.buffered()}}};
        }
        return std::unexpected{ConnectionError{bytes_read.error()}};
    }

    m_parser.commit(*bytes_read);
    return {};
}

std::expected<std::optional<codec::Frame>, ConnectionError> Connection::next_frame() {
    auto frame = m_parser.next();
    if (!frame) {
        return std::unexpected{ConnectionError{frame.error()}};
    }
    return *frame;
}

}  // namespace slipstream::net
