// test_sink: a stand-in for slipstream's server side, for end-to-end client tests.
//
// Listens on 127.0.0.1 (an OS-chosen port, written to --port-file), accepts one client, stays
// silent for --open-delay-ms, then sends SessionControl{OPEN}. It then prints every frame the
// client sends, one per line in codec/format.hpp's format, until the client closes.
//
// Options for bidirectional (oe_client) tests:
//   --reply none|immediate|after-eof
//       Answer each Trade with a canned NewOrder: straight away, or held back until the client's
//       FIN (which only reaches the client if it half-closes and keeps reading). Default none.
//   --close-after N       Send SessionControl{CLOSE} after the Nth client frame, then keep reading.
//   --disconnect-after N  Close the connection after the Nth client frame.
//   --close-at-eof        Send SessionControl{CLOSE} once the client has finished sending.
//
// Options for either client:
//   --halt-after N        Send SessionControl{HALT} after the Nth client frame, then keep reading.
//   --close-before-open   Send SessionControl{CLOSE} instead of OPEN: the session ends before it
//                         starts. The client must then close without sending anything.
//
// It fails (exit 1) if the client sends anything before OPEN, sends an invalid frame, or closes
// mid-frame. On stderr it reports `last_frame_ms=N`: when the last frame arrived, in
// milliseconds after OPEN was sent. A test can use that to check the client's clock started at
// OPEN rather than at connect.

#include <poll.h>

#include <array>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <fstream>
#include <optional>
#include <print>
#include <span>
#include <string>
#include <string_view>
#include <vector>

#include "codec/codec.hpp"
#include "codec/format.hpp"  // IWYU pragma: keep
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "codec/wire.hpp"
#include "net/net_error.hpp"
#include "net/tcp.hpp"

namespace {

using namespace slipstream;

[[noreturn]] void fail(std::string_view what) {
    std::println(stderr, "test_sink: {}", what);
    std::exit(1);
}

enum class Reply : std::uint8_t { None, Immediate, AfterEof };

struct Options {
    std::string port_file;
    int open_delay_ms = 300;
    Reply reply = Reply::None;
    std::size_t close_after = 0;       // 0: never
    std::size_t disconnect_after = 0;  // 0: never
    bool close_at_eof = false;
    std::size_t halt_after = 0;  // 0: never
    bool close_before_open = false;
};

std::size_t parse_count(std::string_view flag, std::string_view value) {
    const int n = std::stoi(std::string{value});
    if (n <= 0) {
        fail(std::string{flag} + ": must be at least 1");
    }
    return static_cast<std::size_t>(n);
}

Options parse_args(int argc, char** argv) {
    Options opts;
    const std::span args(argv, static_cast<std::size_t>(argc));
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view flag{args[i]};
        if (flag == "--close-at-eof") {
            opts.close_at_eof = true;
            continue;
        }
        if (flag == "--close-before-open") {
            opts.close_before_open = true;
            continue;
        }
        if (i + 1 == args.size()) {
            fail(std::string{flag} + ": missing value");
        }
        const std::string_view value{args[++i]};
        if (flag == "--port-file") {
            opts.port_file = value;
        } else if (flag == "--open-delay-ms") {
            opts.open_delay_ms = std::stoi(std::string{value});
        } else if (flag == "--reply") {
            if (value == "none") {
                opts.reply = Reply::None;
            } else if (value == "immediate") {
                opts.reply = Reply::Immediate;
            } else if (value == "after-eof") {
                opts.reply = Reply::AfterEof;
            } else {
                fail("--reply: expected none, immediate or after-eof");
            }
        } else if (flag == "--close-after") {
            opts.close_after = parse_count(flag, value);
        } else if (flag == "--disconnect-after") {
            opts.disconnect_after = parse_count(flag, value);
        } else if (flag == "--halt-after") {
            opts.halt_after = parse_count(flag, value);
        } else {
            fail("unknown option " + std::string{flag});
        }
    }
    if (opts.port_file.empty()) {
        fail(
            "usage: test_sink --port-file PATH [--open-delay-ms N] "
            "[--reply none|immediate|after-eof] [--close-after N] [--disconnect-after N] "
            "[--close-at-eof] [--halt-after N] [--close-before-open]");
    }
    return opts;
}

/// Writes the port to a temporary name, then renames it, so a reader never sees a half-written
/// file.
void publish_port(const std::string& path, std::uint16_t port) {
    const std::string tmp = path + ".tmp";
    {
        std::ofstream out{tmp};
        out << port << '\n';
    }
    if (std::rename(tmp.c_str(), path.c_str()) != 0) {
        fail("cannot write " + path);
    }
}

/// True if @p fd becomes readable (data or EOF) within @p ms milliseconds.
bool readable_within(int fd, int ms) {
    pollfd pfd{.fd = fd, .events = POLLIN, .revents = 0};
    const int rc = ::poll(&pfd, 1, ms);
    if (rc < 0) {
        fail("poll failed");
    }
    return rc > 0;
}

template <typename Msg>
void send_msg(net::TcpStream& client, const Msg& msg) {
    std::array<std::byte, codec::header::kSize + codec::kMaxBodySize> buf{};
    const auto len = codec::encode(msg, buf);
    if (!len || !client.send_all(std::span(buf).first(*len))) {
        fail("could not send to the client");
    }
}

void send_state(net::TcpStream& client, codec::SessionState state) {
    send_msg(client, codec::SessionControl{.ts_ns = 0, .state = state});
}

/// The canned answer to a trade: an accepted order for the same symbol, size and price, on the
/// aggressor's side.
codec::NewOrder order_for(const codec::Trade& trade, std::uint64_t order_id) {
    return codec::NewOrder{
        .client_order_id = order_id,
        .symbol = trade.symbol,
        .status = codec::OrderStatus::Accepted,
        .ts_ns = trade.ts_ns,
        .trade_id = trade.id,
        .side = trade.aggressor == codec::Aggressor::Sell ? codec::Side::Sell : codec::Side::Buy,
        .qty = trade.qty,
        .limit_px = trade.px};
}

/// Prints one client frame. @return The trade, if it was one.
std::optional<codec::Trade> print_frame(const codec::Frame& frame) {
    switch (frame.type) {
        case codec::MsgType::Quote: {
            const auto quote = codec::decode<codec::Quote>(frame.body);
            if (!quote) {
                fail(std::string{"bad Quote: "} + std::string{codec::to_string(quote.error())});
            }
            std::println("{}", *quote);
            return std::nullopt;
        }
        case codec::MsgType::Trade: {
            const auto trade = codec::decode<codec::Trade>(frame.body);
            if (!trade) {
                fail(std::string{"bad Trade: "} + std::string{codec::to_string(trade.error())});
            }
            std::println("{}", *trade);
            return *trade;
        }
        default:
            fail("client sent unexpected message type " +
                 std::to_string(static_cast<int>(frame.type)));
    }
}

}  // namespace

int main(int argc, char** argv) {
    const Options opts = parse_args(argc, argv);

    auto listener = net::TcpListener::bind("127.0.0.1", 0);
    if (!listener) {
        fail("bind failed");
    }
    publish_port(opts.port_file, listener->port());

    auto client = listener->accept();
    if (!client) {
        fail("accept failed");
    }

    // The client must stay silent until OPEN.
    if (readable_within(client->native_handle(), opts.open_delay_ms)) {
        fail("client sent data (or closed) before OPEN");
    }

    if (opts.close_before_open) {
        // The session ends before it starts: the client must close without sending a frame.
        send_state(*client, codec::SessionState::Close);
        codec::FrameParser parser;
        auto n = client->recv_some(parser.writable());
        if (n || n.error().kind != net::NetErrorKind::PeerClosed) {
            fail("client sent data after CLOSE (expected it to close)");
        }
        std::println(stderr, "last_frame_ms=0");
        return 0;
    }

    send_state(*client, codec::SessionState::Open);
    const auto open_sent = std::chrono::steady_clock::now();
    auto last_frame = open_sent;
    const auto report_timing = [&] {
        const auto ms =
            std::chrono::duration_cast<std::chrono::milliseconds>(last_frame - open_sent).count();
        std::println(stderr, "last_frame_ms={}", ms);
    };

    std::size_t frames = 0;
    std::uint64_t next_order_id = 1;
    std::vector<codec::NewOrder> held_back;  // --reply after-eof

    codec::FrameParser parser;
    for (;;) {
        auto n = client->recv_some(parser.writable());
        if (!n) {
            if (n.error().kind != net::NetErrorKind::PeerClosed) {
                fail("recv failed");
            }
            break;
        }
        parser.commit(*n);

        for (;;) {
            auto frame = parser.next();
            if (!frame) {
                fail(std::string{"invalid frame: "} + std::string{codec::to_string(frame.error())});
            }
            if (!*frame) {
                break;
            }
            const auto trade = print_frame(**frame);
            last_frame = std::chrono::steady_clock::now();
            ++frames;

            if (trade && opts.reply != Reply::None) {
                const auto order = order_for(*trade, next_order_id++);
                if (opts.reply == Reply::Immediate) {
                    send_msg(*client, order);
                } else {
                    held_back.push_back(order);
                }
            }
            if (frames == opts.halt_after) {
                send_state(*client, codec::SessionState::Halt);
            }
            if (frames == opts.close_after) {
                send_state(*client, codec::SessionState::Close);
            }
            if (frames == opts.disconnect_after) {
                std::fflush(stdout);
                report_timing();
                return 0;  // closes the connection
            }
        }
    }

    if (parser.buffered() != 0) {
        fail("client closed in the middle of a frame");
    }

    // The client has finished sending. If it half-closed, it is still reading.
    for (const auto& order : held_back) {
        send_msg(*client, order);
    }
    if (opts.close_at_eof) {
        send_state(*client, codec::SessionState::Close);
    }

    report_timing();
    return 0;
}
