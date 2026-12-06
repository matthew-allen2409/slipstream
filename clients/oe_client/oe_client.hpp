#pragma once

/// @file
/// @brief The order entry client's role: sends Trade rows to slipstream on the file's schedule and
/// prints the NewOrder / Heartbeat / SessionControl messages it sends back.

#include <poll.h>

#include <cerrno>
#include <chrono>
#include <cstring>
#include <ctime>
#include <optional>
#include <print>
#include <string>
#include <string_view>
#include <variant>

#include "codec/format.hpp"  // IWYU pragma: keep
#include "codec/messages.hpp"
#include "net/net_error.hpp"
#include "replay_client.hpp"
#include "replay_rows.hpp"
#include "replay_session.hpp"
#include "timespec.hpp"

namespace slipstream::replay {

/// @brief Connects, waits for SessionControl{OPEN}, then sends each trade when it is due while
/// printing everything the server sends.
///
/// One thread: between trades it waits in ppoll() on the socket with the next trade's deadline as
/// the timeout, so replies are read (and printed) as they arrive and trades still go out on time.
///
/// At end of file it half-closes the socket (shutdown(SHUT_WR)) and keeps reading until the server
/// sends CLOSE or closes the connection, so replies to the last trades are not lost.
///
/// Exit codes: 0 when the replay ends normally, including the server sending CLOSE or
/// disconnecting part-way; 1 on a CSV, connection, send, receive or protocol error; 2 if `--port`
/// was not given.
struct OeClient {
    static constexpr std::string_view kName = "oe_client";

    int run(ReplayContext& ctx) {
        if (ctx.options.port == 0) {
            std::println(stderr, "{}: --port is required", ctx.name);
            return 2;
        }

        auto session = ReplaySession::connect(ctx.options.host, ctx.options.port);
        if (!session) {
            std::println(stderr, "{}: cannot connect to {}:{}: {}", ctx.name, ctx.options.host,
                         ctx.options.port, describe(session.error()));
            return 1;
        }

        if (auto open = session->wait_for_open(); !open) {
            std::println(stderr, "{}: waiting for OPEN: {}", ctx.name, describe(open.error()));
            return 1;
        }

        bool server_done = false;  // CLOSE arrived, or the server disconnected: stop, exit 0
        bool failed = false;       // an error, already reported on stderr: stop, exit 1
        const auto done = [&] { return server_done || failed; };

        const auto fail = [&](std::string_view what, const std::string& detail) {
            std::println(stderr, "{}: {}: {}", ctx.name, what, detail);
            failed = true;
        };

        // One receive(), then print every complete message. Call only when the socket is readable.
        const auto handle_readable = [&] {
            if (auto received = session->receive(); !received) {
                const auto* net_err = std::get_if<net::NetError>(&received.error().error);
                if (net_err != nullptr && net_err->kind == net::NetErrorKind::PeerClosed) {
                    server_done = true;
                } else {
                    fail("receive failed", describe(received.error()));
                }
                return;
            }

            for (;;) {
                auto next = session->next_message();
                if (!next) {
                    fail("bad message from server", describe(next.error()));
                    return;
                }
                if (!*next) {
                    return;  // drained; anything left is a partial frame
                }

                const Inbound& inbound = **next;
                std::visit([](const auto& msg) { std::println("{}", msg); }, inbound);

                if (const auto* control = std::get_if<codec::SessionControl>(&inbound);
                    control != nullptr && control->state == codec::SessionState::Close) {
                    server_done = true;
                    return;  // ignore anything after CLOSE
                }
            }
        };

        // Waits until the socket is readable or @p timeout passes (nullptr: no timeout), and
        // handles whatever arrived. Returns early on a signal; callers loop.
        const auto poll_once = [&](const std::timespec* timeout) {
            ::pollfd pfd{.fd = session->native_handle(), .events = POLLIN, .revents = 0};
            const int ready = ::ppoll(&pfd, 1, timeout, nullptr);
            if (ready > 0) {
                handle_readable();  // POLLIN, or POLLHUP / POLLERR: recv() reports which
            } else if (ready < 0) {
                const int err = errno;  // saved before anything else can overwrite it
                if (err != EINTR) {
                    fail("ppoll failed", std::strerror(err));
                }
            }
            // ready == 0: timed out; the caller checks the time.
        };

        // replay_rows' wait hook: read the socket until the trade is due. false stops the replay
        // before this trade is sent.
        const auto wait_for_trade = [&](std::chrono::steady_clock::time_point due) -> bool {
            while (!done()) {
                const auto now = std::chrono::steady_clock::now();
                if (now >= due) {
                    return true;
                }
                const std::timespec timeout = to_timespec(due - now);
                poll_once(&timeout);
            }
            return false;
        };

        ctx.pacer.start();

        const auto result = replay_rows<codec::Trade>(
            ctx.reader, ctx.pacer, ctx.first_row,
            [&](const codec::Trade& trade) {
                if (auto sent = session->send(trade); !sent) {
                    fail("send failed", describe(sent.error()));
                    return false;
                }
                return true;
            },
            wait_for_trade);

        // Out of trades (end of file, or a bad CSV row) with the connection still up: tell the
        // server no more trades are coming, then collect its replies until it closes.
        if (!done()) {
            if (auto shut = session->shutdown_write(); !shut) {
                fail("shutdown failed", describe(shut.error()));
            }
            while (!done()) {
                poll_once(nullptr);
            }
        }

        const int replay_status = report_replay(ctx.name, result);  // stats, and any CSV error
        return failed ? 1 : replay_status;
    }
};

static_assert(ReplayClientRole<OeClient>);

}  // namespace slipstream::replay
