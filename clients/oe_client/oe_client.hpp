#pragma once

/// @file
/// @brief The order entry client's role: sends Trade rows to slipstream on the file's schedule and
/// prints the NewOrder / Heartbeat / SessionControl messages it sends back.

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

/// @brief Connects, waits for SessionControl{OPEN}, then sends each trade when it is due while
/// printing everything the server sends.
///
/// One thread: between trades it waits in ppoll() on the socket with the next trade's deadline as
/// the timeout, so replies are read (and printed) as they arrive and trades still go out on time.
///
/// At end of file it half-closes the socket (shutdown(SHUT_WR)) and keeps reading until the server
/// sends CLOSE or closes the connection, so replies to the last trades are not lost.
///
/// Exit codes: 0 when the replay ends normally, including the server sending CLOSE (even before
/// OPEN) or disconnecting part-way; 1 on a CSV, connection, send, receive or protocol error; 2 if
/// `--port` was not given.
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

        auto open = session->wait_for_open();
        if (!open) {
            std::println(stderr, "{}: waiting for OPEN: {}", ctx.name, describe(open.error()));
            return 1;
        }
        if (*open == OpenResult::Closed) {
            std::println(stderr, "{}: session closed before it opened", ctx.name);
            return 0;
        }

        // Print everything the server sends; CLOSE ends the session.
        ServerListener listener{*session, ctx.name, [](const Inbound& inbound) {
                                    std::visit([](const auto& msg) { std::println("{}", msg); },
                                               inbound);
                                    const auto* control =
                                        std::get_if<codec::SessionControl>(&inbound);
                                    return control != nullptr &&
                                                   control->state == codec::SessionState::Close
                                               ? Reaction::Stop
                                               : Reaction::Continue;
                                }};

        ctx.pacer.start();

        // Between trades, wait in ppoll() on the socket rather than sleeping, so replies are
        // printed as they arrive. A false return stops the replay before that trade is sent.
        const auto result = replay_rows<codec::Trade>(
            ctx.reader, ctx.pacer, ctx.first_row,
            [&](const codec::Trade& trade) {
                if (auto sent = session->send(trade); !sent) {
                    listener.fail("send failed", describe(sent.error()));
                    return false;
                }
                return true;
            },
            [&](std::chrono::steady_clock::time_point due) { return listener.wait_until(due); });

        // Out of trades (end of file, or a bad CSV row) with the connection still up: tell the
        // server no more trades are coming, then collect its replies until it closes.
        if (!listener.done()) {
            if (auto shut = session->shutdown_write(); !shut) {
                listener.fail("shutdown failed", describe(shut.error()));
            }
            listener.drain();
        }

        const int replay_status = report_replay(ctx.name, result);  // stats, and any CSV error
        return listener.failed() ? 1 : replay_status;
    }
};

static_assert(ReplayClientRole<OeClient>);

}  // namespace slipstream::replay
