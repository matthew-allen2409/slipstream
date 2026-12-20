#include "replay_session.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cerrno>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <expected>
#include <initializer_list>
#include <optional>
#include <span>
#include <thread>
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

using namespace std::chrono_literals;
using slipstream::codec::DecodeError;
using slipstream::codec::Heartbeat;
using slipstream::codec::MsgType;
using slipstream::codec::NewOrder;
using slipstream::codec::Quote;
using slipstream::codec::SessionControl;
using slipstream::codec::SessionState;
using slipstream::codec::Trade;
using slipstream::net::NetErrorKind;
using slipstream::net::RetryPolicy;
using slipstream::net::TcpListener;
using slipstream::net::TcpStream;
using slipstream::replay::Inbound;
using slipstream::replay::OpenResult;
using slipstream::replay::ReplaySession;
using slipstream::replay::ReplaySessionError;
using slipstream::replay::UnexpectedMessage;

using Bytes = std::vector<std::byte>;

constexpr const char* kLoopback = "127.0.0.1";
constexpr RetryPolicy kFastFail{.max_attempts = 3, .initial_delay = 1ms, .max_delay = 1ms};

/// One encoded frame.
template <typename Msg>
Bytes frame_of(const Msg& msg) {
    std::array<std::byte, slipstream::codec::header::kSize + slipstream::codec::kMaxBodySize> buf{};
    const auto len = slipstream::codec::encode(msg, buf);
    EXPECT_TRUE(len.has_value());
    return {buf.begin(), buf.begin() + static_cast<std::ptrdiff_t>(len.value_or(0))};
}

Bytes session_control(SessionState state) {
    return frame_of(SessionControl{.ts_ns = 1, .state = state});
}

Bytes concat(std::initializer_list<Bytes> parts) {
    Bytes out;
    for (const auto& p : parts) {
        out.insert(out.end(), p.begin(), p.end());
    }
    return out;
}

Quote sample_quote() {
    return Quote{.symbol = slipstream::core::Symbol::from_string("SYNTH1").value(),
                 .ts_ns = 34'200'003'000'000,
                 .bid_qty = 55,
                 .bid_px = slipstream::core::Price{873'700},
                 .ask_qty = 50,
                 .ask_px = slipstream::core::Price{874'900}};
}

Trade sample_trade() {
    return Trade{.symbol = slipstream::core::Symbol::from_string("SYNTH2").value(),
                 .ts_ns = 34'200'190'000'000,
                 .qty = 65,
                 .px = slipstream::core::Price{2'485'300},
                 .aggressor = slipstream::codec::Aggressor::Buy,
                 .id = 5};
}

NewOrder sample_new_order() {
    return NewOrder{.client_order_id = 42,
                    .symbol = slipstream::core::Symbol::from_string("SYNTH2").value(),
                    .status = slipstream::codec::OrderStatus::Accepted,
                    .ts_ns = 34'200'190'500'000,
                    .trade_id = 5,
                    .side = slipstream::codec::Side::Sell,
                    .qty = 65,
                    .limit_px = slipstream::core::Price{2'485'000}};
}

/// A connected client session and the server end of the same connection.
///
/// connect() completes in the kernel's listen backlog, so accept() needs no extra thread.
struct Connection {
    ReplaySession client;
    TcpStream server;
};

Connection connect_pair(TcpListener& listener) {
    auto client = ReplaySession::connect(kLoopback, listener.port(), kFastFail);
    auto server = listener.accept();
    if (!client || !server) {
        ADD_FAILURE() << "could not set up a connection";
        std::abort();
    }
    return {.client = std::move(*client), .server = std::move(*server)};
}

TcpListener listen_any_port() {
    auto listener = TcpListener::bind(kLoopback, 0);
    if (!listener) {
        ADD_FAILURE() << "bind failed";
        std::abort();
    }
    return std::move(*listener);
}

void send(TcpStream& stream, std::span<const std::byte> bytes) {
    ASSERT_TRUE(stream.send_all(bytes).has_value());
}

/// Closes the server end, then reads everything it sent into @p client's buffer.
///
/// Deterministic way to get several frames buffered at once: TCP may split a send() across
/// recv()s, but after the FIN every byte is in the client's buffer. (receive() requires complete
/// frames to be drained first; that only matters once the buffer is full, far beyond the few
/// frames these tests send.)
void receive_everything(ReplaySession& client, TcpStream& server) {
    {
        auto drop = std::move(server);
    }
    for (;;) {
        auto received = client.receive();
        if (!received) {
            const auto* err = std::get_if<slipstream::net::NetError>(&received.error().error);
            ASSERT_NE(err, nullptr);
            ASSERT_EQ(err->kind, NetErrorKind::PeerClosed);
            return;
        }
    }
}

/// Blocks until the next message: next_message(), and receive() whenever it needs more bytes.
std::expected<Inbound, ReplaySessionError> pull(ReplaySession& client) {
    for (;;) {
        auto msg = client.next_message();
        if (!msg) {
            return std::unexpected{msg.error()};
        }
        if (*msg) {
            return **msg;
        }
        if (auto received = client.receive(); !received) {
            return std::unexpected{received.error()};
        }
    }
}

/// The error a failed call reports, if it failed with alternative @p E.
template <typename E, typename T>
std::optional<E> error_as(const std::expected<T, ReplaySessionError>& result) {
    if (result) {
        ADD_FAILURE() << "expected a failure";
        return std::nullopt;
    }
    const auto* err = std::get_if<E>(&result.error().error);
    if (err == nullptr) {
        ADD_FAILURE() << "error holds a different alternative (index "
                      << result.error().error.index() << ")";
        return std::nullopt;
    }
    return *err;
}

// --- connect ---------------------------------------------------------------------------------

TEST(ReplaySession, ConnectFailsWhenNothingListens) {
    std::uint16_t port = 0;
    {
        const auto listener = listen_any_port();
        port = listener.port();
    }  // closed: nothing listens on `port` now

    const auto session = ReplaySession::connect(kLoopback, port, kFastFail);
    ASSERT_FALSE(session.has_value());
    const auto* err = std::get_if<slipstream::net::NetError>(&session.error().error);
    ASSERT_NE(err, nullptr);
    EXPECT_EQ(err->errno_value, ECONNREFUSED);
}

// --- wait_for_open: success ------------------------------------------------------------------

TEST(ReplaySession, OpenArrives) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, session_control(SessionState::Open));
    const auto result = client.wait_for_open();
    ASSERT_TRUE(result.has_value()) << describe(result.error());
    EXPECT_EQ(*result, OpenResult::Opened);
}

TEST(ReplaySession, OpenSplitAcrossSegments) {
    // The client must keep reading until the whole frame has arrived, not give up on the first
    // partial read.
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);
    const auto open = session_control(SessionState::Open);

    std::jthread slow_server([&server, &open] {
        const std::span<const std::byte> bytes(open);
        for (std::size_t i = 0; i < bytes.size(); ++i) {
            send(server, bytes.subspan(i, 1));
            std::this_thread::sleep_for(2ms);  // give each byte its own recv() on the client
        }
    });

    EXPECT_TRUE(client.wait_for_open().has_value());
}

TEST(ReplaySession, FrameAfterOpenInTheSameSegmentIsNotAnError) {
    // A Quote right behind OPEN must be left for later, not reported as unexpected.
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, concat({session_control(SessionState::Open), frame_of(sample_quote())}));
    EXPECT_TRUE(client.wait_for_open().has_value());
}

// --- wait_for_open: failures -----------------------------------------------------------------

TEST(ReplaySession, QuoteBeforeOpenIsUnexpected) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, concat({frame_of(sample_quote()), session_control(SessionState::Open)}));
    const auto err = error_as<UnexpectedMessage>(client.wait_for_open());
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->type, MsgType::Quote);
}

TEST(ReplaySession, HaltBeforeOpenIsUnexpected) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server,
         concat({session_control(SessionState::Halt), session_control(SessionState::Open)}));
    const auto err = error_as<UnexpectedMessage>(client.wait_for_open());
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->type, MsgType::SessionControl);
}

TEST(ReplaySession, CloseBeforeOpenIsAClosedSession) {
    // The operator closed the session before opening it: a normal end, not an error.
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, session_control(SessionState::Close));
    const auto result = client.wait_for_open();
    ASSERT_TRUE(result.has_value()) << describe(result.error());
    EXPECT_EQ(*result, OpenResult::Closed);
}

TEST(ReplaySession, PeerClosingBeforeOpenIsPeerClosed) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    {
        auto drop = std::move(server);
    }
    const auto err = error_as<slipstream::net::NetError>(client.wait_for_open());
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->kind, NetErrorKind::PeerClosed);
}

TEST(ReplaySession, PeerClosingMidFrameIsPeerClosed) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    const auto open = session_control(SessionState::Open);
    send(server, std::span(open).first(open.size() - 1));
    {
        auto drop = std::move(server);
    }
    const auto err = error_as<slipstream::net::NetError>(client.wait_for_open());
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->kind, NetErrorKind::PeerClosed);
}

TEST(ReplaySession, GarbageIsADecodeError) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    // A header with version 0xFF.
    const Bytes garbage{std::byte{9}, std::byte{0}, std::byte{4}, std::byte{0xFF}};
    send(server, garbage);
    EXPECT_EQ(error_as<DecodeError>(client.wait_for_open()), DecodeError::BadVersion);
}

TEST(ReplaySession, InvalidSessionStateIsADecodeError) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    // A well-framed SessionControl whose state byte (the last body byte) is not 0, 1 or 2.
    auto frame = session_control(SessionState::Open);
    frame.back() = std::byte{7};
    send(server, frame);
    EXPECT_EQ(error_as<DecodeError>(client.wait_for_open()), DecodeError::BadField);
}

TEST(ReplaySession, NewOrderBeforeOpenIsUnexpected) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, concat({frame_of(sample_new_order()), session_control(SessionState::Open)}));
    const auto err = error_as<UnexpectedMessage>(client.wait_for_open());
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->type, MsgType::NewOrder);
}

TEST(ReplaySession, HeartbeatBeforeOpenIsUnexpected) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, concat({frame_of(Heartbeat{.ts_ns = 7}), session_control(SessionState::Open)}));
    const auto err = error_as<UnexpectedMessage>(client.wait_for_open());
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->type, MsgType::Heartbeat);
}

// --- next_message ----------------------------------------------------------------------------

TEST(ReplaySession, NextMessageWithNothingBufferedIsNullopt) {
    // Must return straight away, not block in recv(): the server has sent nothing.
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    const auto msg = client.next_message();
    ASSERT_TRUE(msg.has_value());
    EXPECT_FALSE(msg->has_value());
}

TEST(ReplaySession, NextMessageDecodesEveryServerMessageType) {
    // All three buffered together, so this also checks several frames come out of one buffer,
    // in order, and that the buffer is empty afterwards.
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);
    const SessionControl halt{.ts_ns = 3, .state = SessionState::Halt};
    const NewOrder order = sample_new_order();
    const Heartbeat heartbeat{.ts_ns = 9};

    send(server, concat({frame_of(halt), frame_of(order), frame_of(heartbeat)}));
    receive_everything(client, server);

    const std::array<Inbound, 3> expected{halt, order, heartbeat};
    for (const auto& want : expected) {
        const auto msg = client.next_message();
        ASSERT_TRUE(msg.has_value());
        ASSERT_TRUE(msg->has_value()) << "ran out of messages";
        EXPECT_EQ(**msg, want);
    }

    const auto end = client.next_message();
    ASSERT_TRUE(end.has_value());
    EXPECT_FALSE(end->has_value()) << "nothing else was sent";
}

TEST(ReplaySession, PartialFrameIsNulloptUntilTheRestArrives) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);
    const NewOrder order = sample_new_order();
    const auto frame = frame_of(order);

    send(server, std::span(frame).first(frame.size() - 1));
    ASSERT_TRUE(client.receive().has_value());  // some (maybe all) of those bytes
    const auto partial = client.next_message();
    ASSERT_TRUE(partial.has_value());
    EXPECT_FALSE(partial->has_value()) << "a frame missing its last byte is not complete";

    send(server, std::span(frame).last(1));
    const auto msg = pull(client);
    ASSERT_TRUE(msg.has_value());
    EXPECT_EQ(*msg, Inbound{order});
}

TEST(ReplaySession, MessageAfterOpenIsKeptForNextMessage) {
    // wait_for_open() and the OE loop share one buffer: a NewOrder in the same segment as OPEN
    // must come out of next_message() afterwards, not be lost.
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);
    const NewOrder order = sample_new_order();

    send(server, concat({session_control(SessionState::Open), frame_of(order)}));
    ASSERT_TRUE(client.wait_for_open().has_value());

    const auto msg = pull(client);
    ASSERT_TRUE(msg.has_value());
    EXPECT_EQ(*msg, Inbound{order});
}

TEST(ReplaySession, QuoteFromServerIsUnexpected) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, frame_of(sample_quote()));
    const auto err = error_as<UnexpectedMessage>(pull(client));
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->type, MsgType::Quote);
}

TEST(ReplaySession, TradeFromServerIsUnexpected) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    send(server, frame_of(sample_trade()));
    const auto err = error_as<UnexpectedMessage>(pull(client));
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->type, MsgType::Trade);
}

TEST(ReplaySession, InvalidNewOrderBodyIsADecodeError) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    auto frame = frame_of(sample_new_order());
    frame[slipstream::codec::header::kSize + slipstream::codec::new_order::status] =
        std::byte{'X'};  // neither 'A' nor 'R'
    send(server, frame);
    EXPECT_EQ(error_as<DecodeError>(pull(client)), DecodeError::BadField);
}

TEST(ReplaySession, ServerClosingIsPeerClosedFromReceive) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);
    {
        auto drop = std::move(server);
    }

    const auto err = error_as<slipstream::net::NetError>(client.receive());
    ASSERT_TRUE(err.has_value());
    EXPECT_EQ(err->kind, NetErrorKind::PeerClosed);
}

// --- send ------------------------------------------------------------------------------------

TEST(ReplaySession, SentMessagesDecodeOnTheServer) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);

    const Quote quote = sample_quote();
    const Trade trade = sample_trade();
    ASSERT_TRUE(client.send(quote).has_value());
    ASSERT_TRUE(client.send(trade).has_value());
    {
        auto drop = std::move(client);
    }  // close, so the server's read loop ends

    // Read everything the client sent, then parse it as the server would.
    slipstream::codec::FrameParser parser;
    for (;;) {
        auto n = server.recv_some(parser.writable());
        if (!n) {
            ASSERT_EQ(n.error().kind, NetErrorKind::PeerClosed);
            break;
        }
        parser.commit(*n);
    }

    auto first = parser.next();
    ASSERT_TRUE(first.has_value() && first->has_value());
    ASSERT_EQ((*first)->type, MsgType::Quote);
    EXPECT_EQ(slipstream::codec::decode<Quote>((*first)->body), quote);

    auto second = parser.next();
    ASSERT_TRUE(second.has_value() && second->has_value());
    ASSERT_EQ((*second)->type, MsgType::Trade);
    EXPECT_EQ(slipstream::codec::decode<Trade>((*second)->body), trade);

    auto end = parser.next();
    ASSERT_TRUE(end.has_value());
    EXPECT_FALSE(end->has_value()) << "nothing else should have been sent";
}

TEST(ReplaySession, SendToClosedServerFails) {
    auto listener = listen_any_port();
    auto [client, server] = connect_pair(listener);
    {
        auto drop = std::move(server);
    }

    // The first sends after the peer closes can still succeed; keep going until one fails.
    std::expected<void, ReplaySessionError> result;
    for (int i = 0; i < 100'000 && result; ++i) {
        result = client.send(sample_quote());
    }
    ASSERT_FALSE(result.has_value()) << "send to a closed server never failed";
    const auto* err = std::get_if<slipstream::net::NetError>(&result.error().error);
    ASSERT_NE(err, nullptr);
    EXPECT_EQ(err->kind, NetErrorKind::Reset);
}

}  // namespace
