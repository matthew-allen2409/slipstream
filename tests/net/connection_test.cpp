#include "net/connection.hpp"

#include <gtest/gtest.h>
#include <sys/socket.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <span>
#include <utility>
#include <variant>
#include <vector>

#include "codec/codec.hpp"
#include "codec/error.hpp"
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "codec/wire.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"
#include "net/net_error.hpp"
#include "net/tcp.hpp"

namespace {

using slipstream::codec::DecodeError;
using slipstream::codec::Frame;
using slipstream::codec::MsgType;
using slipstream::codec::Quote;
using slipstream::codec::SessionControl;
using slipstream::codec::SessionState;
using slipstream::core::Price;
using slipstream::core::Symbol;
using slipstream::net::ClosedMidFrame;
using slipstream::net::Connection;
using slipstream::net::ConnectionError;
using slipstream::net::NetError;
using slipstream::net::NetErrorKind;
using slipstream::net::TcpListener;
using slipstream::net::TcpStream;
using slipstream::net::WireMessage;

using Bytes = std::vector<std::byte>;
using ReadResult = std::expected<void, ConnectionError>;

// --- fixtures ----------------------------------------------------------------------------------

/// A Connection wrapping the server side of a loopback pair, and the client that feeds it.
///
/// The sockets are blocking, so each test sends *before* calling receive(): its one recv
/// then returns at once with whatever has arrived, as it would after a readiness report.
struct Pair {
    TcpStream client;
    Connection server;
};

Pair connected_pair() {
    auto listener = TcpListener::bind("127.0.0.1", 0);
    if (!listener) {
        ADD_FAILURE() << "bind failed";
        std::abort();
    }
    auto client = TcpStream::connect("127.0.0.1", listener->port());
    auto server = listener->accept();
    if (!client || !server) {
        ADD_FAILURE() << "connect / accept failed";
        std::abort();
    }
    return {.client = std::move(*client), .server = Connection{std::move(*server)}};
}

Quote quote(std::uint64_t ts_ns) {
    return Quote{.symbol = *Symbol::from_string("SYNTH1"),
                 .ts_ns = ts_ns,
                 .bid_qty = 100,
                 .bid_px = Price::from_raw(1'012'300),
                 .ask_qty = 150,
                 .ask_px = Price::from_raw(1'012'500)};
}

/// The full wire frame (header + body) for @p q.
Bytes frame_of(const Quote& q) {
    std::array<std::byte, slipstream::codec::header::kSize + slipstream::codec::kMaxBodySize> buf{};
    const auto n = slipstream::codec::encode(q, buf);
    if (!n) {
        ADD_FAILURE() << "encode failed";
        std::abort();
    }
    return {buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(*n)};
}

Bytes concat(const Bytes& a, const Bytes& b) {
    Bytes out = a;
    out.insert(out.end(), b.begin(), b.end());
    return out;
}

void send(TcpStream& client, std::span<const std::byte> bytes) {
    ASSERT_TRUE(client.send_all(bytes).has_value());
}

/// Records every frame drained from a Connection, decoding Quotes so tests can check the bodies.
struct Recorder {
    std::vector<MsgType> types;
    std::vector<Quote> quotes;

    void operator()(const Frame& frame) {
        types.push_back(frame.type);
        if (frame.type == MsgType::Quote) {
            auto q = slipstream::codec::decode<Quote>(frame.body);
            ASSERT_TRUE(q.has_value()) << "a delivered frame should hold a whole, valid body";
            quotes.push_back(*q);
        }
    }
};

/// What the server loop does on one readiness report: receive() once, then next_frame() until it
/// has nothing, handing each frame to @p seen. Returns the first error.
ReadResult receive_and_drain(Connection& connection, Recorder& seen) {
    if (auto received = connection.receive(); !received) {
        return received;
    }
    for (;;) {
        auto frame = connection.next_frame();
        if (!frame) {
            return std::unexpected{frame.error()};
        }
        if (!*frame) {
            return {};
        }
        seen(**frame);
    }
}

/// The error a call finished with, as type E, or nullptr if it was some other kind (or none).
template <typename E, typename T>
const E* error_as(const std::expected<T, ConnectionError>& result) {
    return result ? nullptr : std::get_if<E>(&result.error());
}

// --- frames ------------------------------------------------------------------------------------

TEST(Connection, NativeHandleIsTheStreams) {
    auto listener = TcpListener::bind("127.0.0.1", 0);
    ASSERT_TRUE(listener.has_value());
    auto client = TcpStream::connect("127.0.0.1", listener->port());
    auto server = listener->accept();
    ASSERT_TRUE(client.has_value() && server.has_value());

    const int fd = server->native_handle();
    const Connection connection{std::move(*server)};
    EXPECT_EQ(connection.native_handle(), fd);
}

TEST(Connection, DeliversOneWholeFrame) {
    auto [client, server] = connected_pair();
    send(client, frame_of(quote(1)));

    Recorder seen;
    const auto result = receive_and_drain(server, seen);

    ASSERT_TRUE(result.has_value());
    ASSERT_EQ(seen.quotes.size(), 1U);
    EXPECT_EQ(seen.quotes[0], quote(1)) << "the body arrives intact";
}

TEST(Connection, TwoFramesInOneReadAreBothDelivered) {
    auto [client, server] = connected_pair();
    send(client, concat(frame_of(quote(1)), frame_of(quote(2))));

    Recorder seen;
    ASSERT_TRUE(receive_and_drain(server, seen).has_value());

    ASSERT_EQ(seen.quotes.size(), 2U) << "drain until next() has nothing, not just one frame";
    EXPECT_EQ(seen.quotes[0].ts_ns, 1U);
    EXPECT_EQ(seen.quotes[1].ts_ns, 2U) << "in the order they were sent";
}

TEST(Connection, FrameSplitAcrossReadsWaitsForTheRest) {
    auto [client, server] = connected_pair();
    const Bytes frame = frame_of(quote(7));
    const auto [first, rest] = std::pair{std::span(frame).first(10), std::span(frame).subspan(10)};

    Recorder seen;
    send(client, first);
    ASSERT_TRUE(receive_and_drain(server, seen).has_value()) << "half a frame is not an error";
    EXPECT_TRUE(seen.types.empty()) << "nothing to deliver yet";

    send(client, rest);
    ASSERT_TRUE(receive_and_drain(server, seen).has_value());
    ASSERT_EQ(seen.quotes.size(), 1U) << "the halves are joined";
    EXPECT_EQ(seen.quotes[0], quote(7));
}

TEST(Connection, HeaderSplitAcrossReadsWaitsForTheRest) {
    auto [client, server] = connected_pair();
    const Bytes frame = frame_of(quote(7));

    Recorder seen;
    send(client, std::span(frame).first(2));  // half of the 4-byte header
    ASSERT_TRUE(receive_and_drain(server, seen).has_value());
    EXPECT_TRUE(seen.types.empty());

    send(client, std::span(frame).subspan(2));
    ASSERT_TRUE(receive_and_drain(server, seen).has_value());
    ASSERT_EQ(seen.quotes.size(), 1U);
    EXPECT_EQ(seen.quotes[0], quote(7));
}

TEST(Connection, MoreThanOneParserBufferfulArrivesOverSeveralReads) {
    // More bytes than FrameParser holds, so one recv can't take them all. Whatever is left stays
    // in the kernel (the socket stays readable) and the next call picks it up. No frame is lost,
    // duplicated or reordered, including the one that straddles a read boundary.
    auto [client, server] = connected_pair();
    constexpr std::uint64_t kFrames = 200;
    Bytes all;
    for (std::uint64_t ts = 0; ts < kFrames; ++ts) {
        all = concat(all, frame_of(quote(ts)));
    }
    ASSERT_GT(all.size(), slipstream::codec::FrameParser::kCapacity);
    send(client, all);

    Recorder seen;
    int calls = 0;
    while (seen.quotes.size() < kFrames) {
        ASSERT_TRUE(receive_and_drain(server, seen).has_value()) << "after " << seen.quotes.size();
        ++calls;
    }

    EXPECT_GT(calls, 1) << "one recv per call: more than a bufferful takes several calls";
    ASSERT_EQ(seen.quotes.size(), kFrames);
    for (std::uint64_t ts = 0; ts < kFrames; ++ts) {
        EXPECT_EQ(seen.quotes[ts].ts_ns, ts);
    }
}

// --- how a connection finishes -----------------------------------------------------------------

TEST(Connection, CloseAfterAWholeFrameIsPeerClosed) {
    auto [client, server] = connected_pair();
    send(client, frame_of(quote(1)));
    {
        TcpStream closing = std::move(client);
    }  // close after a whole frame

    Recorder seen;
    ASSERT_TRUE(receive_and_drain(server, seen).has_value()) << "the data comes before the FIN";
    EXPECT_EQ(seen.quotes.size(), 1U);

    const auto result = receive_and_drain(server, seen);
    const auto* err = error_as<NetError>(result);
    ASSERT_NE(err, nullptr) << "a clean close is a NetError";
    EXPECT_EQ(err->kind, NetErrorKind::PeerClosed);
}

TEST(Connection, CloseWithNothingSentIsPeerClosed) {
    auto [client, server] = connected_pair();
    {
        TcpStream closing = std::move(client);
    }

    Recorder seen;
    const auto result = receive_and_drain(server, seen);
    const auto* err = error_as<NetError>(result);
    ASSERT_NE(err, nullptr);
    EXPECT_EQ(err->kind, NetErrorKind::PeerClosed);
    EXPECT_TRUE(seen.types.empty());
}

TEST(Connection, CloseMidFrameIsReportedAsSuch) {
    auto [client, server] = connected_pair();
    const Bytes frame = frame_of(quote(1));
    send(client, std::span(frame).first(10));
    {
        TcpStream closing = std::move(client);
    }

    Recorder seen;
    ASSERT_TRUE(receive_and_drain(server, seen).has_value()) << "the partial frame arrives first";
    EXPECT_TRUE(seen.types.empty());

    const auto result = receive_and_drain(server, seen);
    const auto* err = error_as<ClosedMidFrame>(result);
    ASSERT_NE(err, nullptr) << "not a plain PeerClosed: the client died partway through";
    EXPECT_EQ(err->buffered, 10U);
    EXPECT_TRUE(seen.types.empty()) << "the partial frame is never delivered";
}

TEST(Connection, BadHeaderFinishesTheConnectionAfterEarlierFrames) {
    auto [client, server] = connected_pair();
    Bytes bad = frame_of(quote(2));
    bad[slipstream::codec::header::version] = std::byte{0x7F};
    send(client, concat(frame_of(quote(1)), bad));

    Recorder seen;
    const auto result = receive_and_drain(server, seen);

    EXPECT_EQ(seen.quotes.size(), 1U) << "the good frame before the bad one is still delivered";
    const auto* err = error_as<DecodeError>(result);
    ASSERT_NE(err, nullptr);
    EXPECT_EQ(*err, DecodeError::BadVersion);
}

TEST(Connection, AbortiveCloseIsReset) {
    auto [client, server] = connected_pair();
    // SO_LINGER with a zero timeout makes close() send RST instead of FIN.
    const ::linger abort_on_close{.l_onoff = 1, .l_linger = 0};
    ASSERT_EQ(::setsockopt(client.native_handle(), SOL_SOCKET, SO_LINGER, &abort_on_close,
                           sizeof(abort_on_close)),
              0);
    {
        TcpStream closing = std::move(client);
    }

    Recorder seen;
    const auto result = receive_and_drain(server, seen);
    const auto* err = error_as<NetError>(result);
    ASSERT_NE(err, nullptr);
    EXPECT_EQ(err->kind, NetErrorKind::Reset);
}

// --- pull: receive() and next_frame() ---------------------------------------------------------

TEST(ConnectionPull, NextFrameWithNothingReceivedIsEmpty) {
    auto [client, server] = connected_pair();
    const auto frame = server.next_frame();
    ASSERT_TRUE(frame.has_value());
    EXPECT_FALSE(frame->has_value()) << "next_frame() never reads the socket, so never blocks";
}

TEST(ConnectionPull, CallerCanStopMidDrainAndResumeLater) {
    // The point of pulling: the caller can stop after any frame (say, to handle an error) and
    // the rest stay buffered, in order, without another receive().
    auto [client, server] = connected_pair();
    send(client, concat(frame_of(quote(1)), frame_of(quote(2))));
    ASSERT_TRUE(server.receive().has_value());

    auto first = server.next_frame();
    ASSERT_TRUE(first.has_value() && first->has_value());
    EXPECT_EQ(*slipstream::codec::decode<Quote>((*first)->body), quote(1));

    auto second = server.next_frame();
    ASSERT_TRUE(second.has_value() && second->has_value()) << "still there after stopping";
    EXPECT_EQ(*slipstream::codec::decode<Quote>((*second)->body), quote(2));

    auto none = server.next_frame();
    ASSERT_TRUE(none.has_value());
    EXPECT_FALSE(none->has_value());
}

TEST(ConnectionPull, BadHeaderErrorRepeats) {
    auto [client, server] = connected_pair();
    Bytes bad = frame_of(quote(1));
    bad[slipstream::codec::header::version] = std::byte{0x7F};
    send(client, bad);
    ASSERT_TRUE(server.receive().has_value())
        << "receive() only reads; the header is checked later";

    for (int i = 0; i < 2; ++i) {
        const auto frame = server.next_frame();
        const auto* err = error_as<DecodeError>(frame);
        ASSERT_NE(err, nullptr) << "call " << i;
        EXPECT_EQ(*err, DecodeError::BadVersion) << "a stream can't resync: the error sticks";
    }
}

// --- send --------------------------------------------------------------------------------------

static_assert(WireMessage<Quote>);
static_assert(WireMessage<SessionControl>);
static_assert(!WireMessage<int>, "only types codec::encode() knows");

/// Reads exactly @p n bytes from @p stream (blocking).
Bytes recv_exactly(TcpStream& stream, std::size_t n) {
    Bytes out(n);
    std::size_t got = 0;
    while (got < n) {
        const auto r = stream.recv_some(std::span(out).subspan(got));
        if (!r) {
            ADD_FAILURE() << "recv failed after " << got << " of " << n << " bytes";
            return out;
        }
        got += *r;
    }
    return out;
}

TEST(ConnectionSend, SendsExactlyTheEncodedFrame) {
    auto [client, server] = connected_pair();
    const Bytes expected = frame_of(quote(1));

    ASSERT_TRUE(server.send(quote(1)).has_value());

    EXPECT_EQ(recv_exactly(client, expected.size()), expected)
        << "header + body, and nothing from the rest of the encode buffer";
}

TEST(ConnectionSend, RoundTripsBetweenTwoConnections) {
    auto [client_stream, server] = connected_pair();
    Connection client{std::move(client_stream)};

    const SessionControl open{.ts_ns = 1'700'000'000'000'000'000, .state = SessionState::Open};
    ASSERT_TRUE(server.send(open).has_value());
    ASSERT_TRUE(server.send(quote(2)).has_value());

    std::vector<SessionControl> controls;
    std::vector<Quote> quotes;
    while (controls.size() + quotes.size() < 2) {
        ASSERT_TRUE(client.receive().has_value());
        for (;;) {
            auto frame = client.next_frame();
            ASSERT_TRUE(frame.has_value());
            if (!*frame) {
                break;
            }
            if ((*frame)->type == MsgType::SessionControl) {
                controls.push_back(*slipstream::codec::decode<SessionControl>((*frame)->body));
            } else if ((*frame)->type == MsgType::Quote) {
                quotes.push_back(*slipstream::codec::decode<Quote>((*frame)->body));
            }
        }
    }

    ASSERT_EQ(controls.size(), 1U);
    EXPECT_EQ(controls[0], open);
    ASSERT_EQ(quotes.size(), 1U);
    EXPECT_EQ(quotes[0], quote(2));
}

TEST(ConnectionSend, SendToClosedPeerIsReset) {
    auto [client, server] = connected_pair();
    {
        TcpStream closing = std::move(client);
    }

    // The first send after the peer closes usually succeeds (the peer answers it with RST), so
    // keep sending until the failure surfaces. MSG_NOSIGNAL means no SIGPIPE along the way.
    std::expected<void, ConnectionError> result;
    for (int i = 0; i < 1000 && result; ++i) {
        result = server.send(quote(static_cast<std::uint64_t>(i)));
    }
    const auto* err = error_as<NetError>(result);
    ASSERT_NE(err, nullptr) << "send to a closed peer never failed";
    EXPECT_EQ(err->kind, NetErrorKind::Reset);
}

}  // namespace
