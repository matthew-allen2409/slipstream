#pragma once

/// @file
/// @brief The market data client's role: sends Quote rows to slipstream on the file's schedule.

#include <chrono>
#include <print>
#include <string_view>
#include <variant>

#include "codec/format.hpp"  // IWYU pragma: keep
#include "codec/messages.hpp"
#include "replay_client.hpp"
#include "replay_rows.hpp"
#include "replay_session.hpp"
#include "server_listener.hpp"

namespace slipstream::replay {

/// @brief Connects, waits for SessionControl{OPEN}, then sends each quote when it is due.
///
/// The replay clock starts when OPEN arrives, not at connect time (README Assumption 10).
/// Quotes only flow client to server, but the client still listens: between quotes it waits in
/// ppoll() on the socket (ServerListener) rather than sleeping, so it sees a CLOSE as soon as the
/// server sends it. HALT and OPEN are noted on stderr and otherwise ignored: a halt stops orders,
/// not market data, so quotes keep flowing and VWAP keeps updating. At end of file the socket is
/// closed. Nothing is printed on stdout.
///
/// Exit codes: 0 when every quote was sent, or the server ended the session first (CLOSE, even
/// before OPEN, or hanging up); 1 on a CSV, connection, send or protocol error (the server sent
/// something market data never receives, such as a NewOrder); 2 if `--port` was not given.
struct MdClient {
    static constexpr std::string_view kName = "md_client";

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

        auto open = session->wait_for_open();
        if (!open) {
            std::println(stderr, "{}: waiting for OPEN: {}", ctx.name, describe(open.error()));
            return 1;
        }
        if (*open == OpenResult::Closed) {
            std::println(stderr, "{}: session closed before it opened", ctx.name);
            return 0;
        }

        // Market data receives only session control. CLOSE ends the session; HALT and OPEN are
        // noted; anything else (a NewOrder, a Heartbeat) is meant for order entry: an error.
        const std::string_view name = ctx.name;
        ServerListener listener{*session, name, [name](const Inbound& inbound) {
                                    const auto* control =
                                        std::get_if<codec::SessionControl>(&inbound);
                                    if (control == nullptr) {
                                        return Reaction::Reject;
                                    }
                                    std::println(stderr, "{}: server sent {}", name, *control);
                                    return control->state == codec::SessionState::Close
                                               ? Reaction::Stop
                                               : Reaction::Continue;
                                }};

        ctx.pacer.start();

        const auto result = replay_rows<codec::Quote>(
            ctx.reader, ctx.pacer, ctx.first_row,
            [&](const codec::Quote& quote) {
                if (auto sent = session->send(quote); !sent) {
                    if (server_hung_up(sent.error())) {
                        // The server closed without a CLOSE we saw (killed, or it ended the
                        // session): a normal end for a client that only sends.
                        std::println(stderr, "{}: server closed the connection", name);
                        listener.server_ended();
                    } else {
                        listener.fail("send failed", describe(sent.error()));
                    }
                    return false;
                }
                return true;
            },
            [&](std::chrono::steady_clock::time_point due) { return listener.wait_until(due); });

        const int replay_status = report_replay(ctx.name, result);  // stats, and any CSV error
        return listener.failed() ? 1 : replay_status;
    }
};

static_assert(ReplayClientRole<MdClient>);

}  // namespace slipstream::replay
