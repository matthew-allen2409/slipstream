#pragma once

/// @file
/// @brief The market data client's role: sends Quote rows to slipstream on the file's schedule.

#include <optional>
#include <print>
#include <string_view>

#include "codec/messages.hpp"
#include "replay_client.hpp"
#include "replay_rows.hpp"
#include "replay_session.hpp"

namespace slipstream::replay {

/// @brief Connects, waits for SessionControl{OPEN}, then sends each quote when it is due.
///
/// The replay clock starts when OPEN arrives, not at connect time (README Assumption 10).
/// Unidirectional: after OPEN nothing is read, only sent. At end of file the socket is closed.
///
/// Exit codes: 0 when every quote was sent; 1 on a CSV, connection or send error; 2 if
/// `--port` was not given.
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

        if (auto open = session->wait_for_open(); !open) {
            std::println(stderr, "{}: waiting for OPEN: {}", ctx.name, describe(open.error()));
            return 1;
        }

        ctx.pacer.start();

        std::optional<ReplaySessionError> send_error;
        const auto result = replay_rows<codec::Quote>(ctx.reader, ctx.pacer, ctx.first_row,
                                                      [&](const codec::Quote& quote) {
                                                          auto sent = session->send(quote);
                                                          if (!sent) {
                                                              send_error = sent.error();
                                                              return false;
                                                          }
                                                          return true;
                                                      });

        if (send_error) {
            std::println(stderr, "{}: send failed: {}", ctx.name, describe(*send_error));
            (void)report_replay(ctx.name, result);  // still print how far it got
            return 1;
        }
        return report_replay(ctx.name, result);
    }
};

static_assert(ReplayClientRole<MdClient>);

}  // namespace slipstream::replay
