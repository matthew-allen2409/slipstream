// test_sink: a stand-in for slipstream's server side, for end-to-end client tests.
//
// Listens on 127.0.0.1 (an OS-chosen port, written to --port-file), accepts one client, stays
// silent for --open-delay-ms, then sends SessionControl{OPEN}. It then prints every frame the
// client sends, one per line in codec/format.hpp's format, until the client closes.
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
#include <print>
#include <span>
#include <string>
#include <string_view>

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

struct Options {
    std::string port_file;
    int open_delay_ms = 300;
};

Options parse_args(int argc, char** argv) {
    Options opts;
    const std::span args(argv, static_cast<std::size_t>(argc));
    for (std::size_t i = 1; i < args.size(); ++i) {
        const std::string_view flag{args[i]};
        if (i + 1 == args.size()) {
            fail(std::string{flag} + ": missing value");
        }
        const std::string_view value{args[++i]};
        if (flag == "--port-file") {
            opts.port_file = value;
        } else if (flag == "--open-delay-ms") {
            opts.open_delay_ms = std::stoi(std::string{value});
        } else {
            fail("unknown option " + std::string{flag});
        }
    }
    if (opts.port_file.empty()) {
        fail("usage: test_sink --port-file PATH [--open-delay-ms N]");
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

void print_frame(const codec::Frame& frame) {
    switch (frame.type) {
        case codec::MsgType::Quote: {
            const auto quote = codec::decode<codec::Quote>(frame.body);
            if (!quote) {
                fail(std::string{"bad Quote: "} + std::string{codec::to_string(quote.error())});
            }
            std::println("{}", *quote);
            return;
        }
        case codec::MsgType::Trade: {
            const auto trade = codec::decode<codec::Trade>(frame.body);
            if (!trade) {
                fail(std::string{"bad Trade: "} + std::string{codec::to_string(trade.error())});
            }
            std::println("{}", *trade);
            return;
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

    std::array<std::byte, codec::header::kSize + codec::kMaxBodySize> buf{};
    const auto len =
        codec::encode(codec::SessionControl{.ts_ns = 0, .state = codec::SessionState::Open}, buf);
    if (!len || !client->send_all(std::span(buf).first(*len))) {
        fail("could not send OPEN");
    }
    const auto open_sent = std::chrono::steady_clock::now();
    auto last_frame = open_sent;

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
            print_frame(**frame);
            last_frame = std::chrono::steady_clock::now();
        }
    }

    if (parser.buffered() != 0) {
        fail("client closed in the middle of a frame");
    }

    const auto ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(last_frame - open_sent).count();
    std::println(stderr, "last_frame_ms={}", ms);
    return 0;
}
