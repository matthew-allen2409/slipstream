#include "net/tcp.hpp"

#include <gtest/gtest.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <ostream>
#include <span>
#include <thread>
#include <utility>
#include <vector>

#include "net/net_error.hpp"

namespace slipstream::net {
/// @brief Prints error kinds by name in gtest failure messages (found through ADL).
inline void PrintTo(NetErrorKind kind, std::ostream* os) { *os << to_string(kind); }
}  // namespace slipstream::net

namespace {

using namespace std::chrono_literals;
using slipstream::net::NetErrorKind;
using slipstream::net::RetryPolicy;
using slipstream::net::TcpListener;
using slipstream::net::TcpStream;

constexpr const char* kLoopback = "127.0.0.1";

/// Retries quickly, so tests that expect a refusal finish fast.
constexpr RetryPolicy kFastFail{.max_attempts = 3, .initial_delay = 1ms, .max_delay = 1ms};

TcpListener listen_any_port() {
    auto listener = TcpListener::bind(kLoopback, 0);
    if (!listener) {
        ADD_FAILURE() << "bind failed: " << to_string(listener.error().kind)
                      << " errno=" << listener.error().errno_value;
        std::abort();
    }
    return std::move(*listener);
}

/// A loopback port that nothing is listening on (bound once by the OS, then released).
std::uint16_t unused_port() {
    const auto listener = listen_any_port();
    return listener.port();
}

/// Connects a client to @p listener and accepts it. Because connect() completes in the kernel's
/// listen backlog before accept() is called, no thread is needed.
std::pair<TcpStream, TcpStream> connected_pair(TcpListener& listener) {
    auto client = TcpStream::connect(kLoopback, listener.port(), kFastFail);
    EXPECT_TRUE(client.has_value());
    auto server = listener.accept();
    EXPECT_TRUE(server.has_value());
    if (!client || !server) {
        std::abort();
    }
    return {std::move(*client), std::move(*server)};
}

/// Reads until the peer closes, failing the test on any error other than PeerClosed.
std::vector<std::byte> recv_until_closed(TcpStream& stream) {
    std::vector<std::byte> out;
    std::array<std::byte, 4096> buf{};
    for (;;) {
        const auto n = stream.recv_some(buf);
        if (!n) {
            EXPECT_EQ(n.error().kind, NetErrorKind::PeerClosed);
            return out;
        }
        EXPECT_GT(*n, 0U);
        EXPECT_LE(*n, buf.size());
        out.insert(out.end(), buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*n));
    }
}

std::vector<std::byte> pattern(std::size_t size) {
    std::vector<std::byte> v(size);
    for (std::size_t i = 0; i < size; ++i) {
        v[i] = static_cast<std::byte>((i * 31) % 251);  // 251 is prime: no power-of-2 alignment
    }
    return v;
}

// --- TcpListener -----------------------------------------------------------------------------

TEST(TcpListener, PortZeroPicksARealPort) {
    const auto listener = listen_any_port();
    EXPECT_NE(listener.port(), 0);
    EXPECT_GE(listener.native_handle(), 0);
}

TEST(TcpListener, BindToPortInUseFails) {
    const auto first = listen_any_port();
    const auto second = TcpListener::bind(kLoopback, first.port());
    ASSERT_FALSE(second.has_value());
    EXPECT_EQ(second.error().kind, NetErrorKind::Other);
    EXPECT_EQ(second.error().errno_value, EADDRINUSE);
}

// --- TcpStream::connect ----------------------------------------------------------------------

TEST(TcpStreamConnect, ConnectsToListener) {
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);
    EXPECT_GE(client.native_handle(), 0);
    EXPECT_GE(server.native_handle(), 0);
}

TEST(TcpStreamConnect, ResolvesHostnames) {
    auto listener = TcpListener::bind("localhost", 0);
    ASSERT_TRUE(listener.has_value());
    const auto client = TcpStream::connect("localhost", listener->port(), kFastFail);
    EXPECT_TRUE(client.has_value());
}

TEST(TcpStreamConnect, SetsNoDelay) {
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);
    for (const TcpStream* s : {&client, &server}) {
        int flag = 0;
        socklen_t len = sizeof flag;
        ASSERT_EQ(::getsockopt(s->native_handle(), IPPROTO_TCP, TCP_NODELAY, &flag, &len), 0);
        EXPECT_NE(flag, 0);
    }
}

TEST(TcpStreamConnect, GivesUpAfterMaxAttempts) {
    const auto port = unused_port();
    const auto start = std::chrono::steady_clock::now();
    const auto client = TcpStream::connect(kLoopback, port, kFastFail);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_FALSE(client.has_value());
    EXPECT_EQ(client.error().kind, NetErrorKind::Other);
    EXPECT_EQ(client.error().errno_value, ECONNREFUSED);
    // 3 attempts with 1 ms sleeps between them: well under a second, but not instant.
    EXPECT_GE(elapsed, 2ms);
    EXPECT_LT(elapsed, 1s);
}

TEST(TcpStreamConnect, BackoffDoublesFromInitialDelay) {
    // Sleeps should be 1 + 2 + 4 = 7 ms. Bugs such as always sleeping max_delay, or never
    // growing the delay, push this into seconds.
    const auto port = unused_port();
    const RetryPolicy policy{.max_attempts = 4, .initial_delay = 1ms, .max_delay = 1s};
    const auto start = std::chrono::steady_clock::now();
    const auto client = TcpStream::connect(kLoopback, port, policy);
    const auto elapsed = std::chrono::steady_clock::now() - start;

    ASSERT_FALSE(client.has_value());
    EXPECT_GE(elapsed, 7ms);
    EXPECT_LT(elapsed, 200ms);
}

TEST(TcpStreamConnect, RetriesUntilListenerAppears) {
    const auto port = unused_port();
    std::jthread late_server([port] {
        std::this_thread::sleep_for(200ms);
        auto listener = TcpListener::bind(kLoopback, port);
        ASSERT_TRUE(listener.has_value());
        const auto conn = listener->accept();
        EXPECT_TRUE(conn.has_value());
    });

    const RetryPolicy patient{.max_attempts = 50, .initial_delay = 10ms, .max_delay = 50ms};
    const auto client = TcpStream::connect(kLoopback, port, patient);
    EXPECT_TRUE(client.has_value());
}

TEST(TcpStreamConnect, UnresolvableHostIsResolveError) {
    // .invalid is reserved (RFC 6761) and never resolves.
    const auto client = TcpStream::connect("no-such-host.invalid", 9000, kFastFail);
    ASSERT_FALSE(client.has_value());
    EXPECT_EQ(client.error().kind, NetErrorKind::Resolve);
    EXPECT_NE(client.error().errno_value, 0);
}

// --- TcpStream -------------------------------------------------------------------------------

TEST(TcpStream, SmallRoundTrip) {
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);

    const auto msg = pattern(41);
    ASSERT_TRUE(client.send_all(msg).has_value());
    { auto drop = std::move(client); }  // close so the server's read loop ends

    EXPECT_EQ(recv_until_closed(server), msg);
}

TEST(TcpStream, LargeSendArrivesIntact) {
    // Far larger than the socket buffers, so send() must return partial writes and block.
    const auto data = pattern(std::size_t{8} * 1024 * 1024);
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);

    std::vector<std::byte> received;
    std::jthread reader([&server, &received] { received = recv_until_closed(server); });

    ASSERT_TRUE(client.send_all(data).has_value());
    { auto drop = std::move(client); }
    reader.join();

    ASSERT_EQ(received.size(), data.size());
    EXPECT_EQ(received, data);
}

TEST(TcpStream, RecvSomeReturnsAtMostBufferSize) {
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);
    ASSERT_TRUE(client.send_all(pattern(100)).has_value());

    std::array<std::byte, 10> buf{};
    const auto n = server.recv_some(buf);
    ASSERT_TRUE(n.has_value());
    EXPECT_GE(*n, 1U);
    EXPECT_LE(*n, buf.size());
}

TEST(TcpStream, OrderlyCloseIsPeerClosed) {
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);
    { auto drop = std::move(server); }

    std::array<std::byte, 16> buf{};
    const auto n = client.recv_some(buf);
    ASSERT_FALSE(n.has_value());
    EXPECT_EQ(n.error().kind, NetErrorKind::PeerClosed);
}

TEST(TcpStream, SendToClosedPeerIsResetNotSigpipe) {
    // If MSG_NOSIGNAL were missing, SIGPIPE would kill the test binary here.
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);
    { auto drop = std::move(server); }

    // The first send after the peer closes usually succeeds (the peer then answers with RST),
    // so keep sending until the failure surfaces.
    const auto chunk = pattern(std::size_t{64} * 1024);
    std::expected<void, slipstream::net::NetError> result;
    for (int i = 0; i < 1000 && result; ++i) {
        result = client.send_all(chunk);
    }
    ASSERT_FALSE(result.has_value()) << "send to a closed peer never failed";
    EXPECT_EQ(result.error().kind, NetErrorKind::Reset);
}

TEST(TcpStream, ShutdownWriteStillAllowsReceiving) {
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);

    const auto request = pattern(10);
    ASSERT_TRUE(client.send_all(request).has_value());
    ASSERT_TRUE(client.shutdown_write().has_value());

    // The server sees the data, then an orderly close...
    EXPECT_EQ(recv_until_closed(server), request);

    // ...but can still reply, and the half-closed client still receives it.
    const auto reply = pattern(20);
    ASSERT_TRUE(server.send_all(reply).has_value());
    { auto drop = std::move(server); }
    EXPECT_EQ(recv_until_closed(client), reply);
}

TEST(TcpStream, MoveTransfersOwnership) {
    auto listener = listen_any_port();
    auto [client, server] = connected_pair(listener);
    const int fd = client.native_handle();
    TcpStream moved{std::move(client)};
    EXPECT_EQ(moved.native_handle(), fd);
    EXPECT_EQ(client.native_handle(), -1);  // NOLINT(bugprone-use-after-move)
}

}  // namespace
