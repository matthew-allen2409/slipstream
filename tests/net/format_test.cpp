#include "net/format.hpp"

#include <gtest/gtest.h>
#include <netdb.h>

#include <cerrno>
#include <format>
#include <string>

#include "codec/error.hpp"
#include "net/connection.hpp"
#include "net/net_error.hpp"

namespace {

using slipstream::codec::DecodeError;
using slipstream::net::ClosedMidFrame;
using slipstream::net::ConnectionError;
using slipstream::net::NetError;
using slipstream::net::NetErrorKind;

TEST(NetErrorFormat, OtherShowsKindAndErrnoText) {
    const NetError err{.kind = NetErrorKind::Other, .errno_value = EADDRINUSE};
    EXPECT_EQ(std::format("{}", err), "socket error: Address already in use");
}

TEST(NetErrorFormat, ResetShowsKindAndErrnoText) {
    const NetError err{.kind = NetErrorKind::Reset, .errno_value = ECONNRESET};
    EXPECT_EQ(std::format("{}", err), "connection reset: Connection reset by peer");
}

TEST(NetErrorFormat, PeerClosedHasNoErrnoText) {
    const NetError err{.kind = NetErrorKind::PeerClosed};
    EXPECT_EQ(std::format("{}", err), "peer closed the connection");
}

TEST(NetErrorFormat, ResolveUsesGaiText) {
    const NetError err{.kind = NetErrorKind::Resolve, .errno_value = EAI_NONAME};
    EXPECT_EQ(std::format("{}", err),
              std::string{"address resolution failed: "} + ::gai_strerror(EAI_NONAME))
        << "an EAI_* code, not an errno";
}

TEST(NetErrorFormat, ZeroErrnoShowsKindOnly) {
    const NetError err{.kind = NetErrorKind::Other, .errno_value = 0};
    EXPECT_EQ(std::format("{}", err), "socket error");
}

TEST(NetErrorFormat, InsideALargerMessage) {
    const NetError err{.kind = NetErrorKind::Other, .errno_value = EADDRINUSE};
    EXPECT_EQ(std::format("cannot listen on {}:{}: {}", "127.0.0.1", 14200, err),
              "cannot listen on 127.0.0.1:14200: socket error: Address already in use");
}

TEST(ConnectionErrorFormat, NetErrorFormatsAsItself) {
    const ConnectionError err{NetError{.kind = NetErrorKind::PeerClosed}};
    EXPECT_EQ(std::format("{}", err), "peer closed the connection");
}

TEST(ConnectionErrorFormat, DecodeErrorIsABadFrame) {
    const ConnectionError err{DecodeError::BadVersion};
    EXPECT_EQ(std::format("{}", err),
              std::string{"bad frame: "} +
                  std::string{slipstream::codec::to_string(DecodeError::BadVersion)});
}

TEST(ConnectionErrorFormat, ClosedMidFrameShowsBytes) {
    const ConnectionError err{ClosedMidFrame{.buffered = 10}};
    EXPECT_EQ(std::format("{}", err), "peer closed mid-frame (10 bytes of a partial frame)");
}

TEST(ConnectionErrorFormat, InsideALargerMessage) {
    const ConnectionError err{NetError{.kind = NetErrorKind::Reset, .errno_value = ECONNRESET}};
    EXPECT_EQ(std::format("market data ended: {}", err),
              "market data ended: connection reset: Connection reset by peer");
}

}  // namespace
