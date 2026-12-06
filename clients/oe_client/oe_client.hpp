#pragma once

/// @file
/// @brief The order entry client's role: replays Trade rows on the file's schedule.
///
/// TODO(M1 #12): send trades to slipstream and print the NewOrder / Heartbeat / SessionControl
/// messages it sends back.

#include <print>
#include <string_view>

#include "codec/format.hpp"  // IWYU pragma: keep
#include "codec/messages.hpp"
#include "replay_client.hpp"
#include "replay_rows.hpp"

namespace slipstream::replay {

/// @brief Prints each trade when it is due.
struct OeClient {
    static constexpr std::string_view kName = "oe_client";

    int run(ReplayContext& ctx) {
        ctx.pacer.start();
        const auto result = replay_rows<codec::Trade>(ctx.reader, ctx.pacer, ctx.first_row,
                                                      [](const codec::Trade& trade) {
                                                          std::println("{}", trade);
                                                          return true;
                                                      });
        return report_replay(ctx.name, result);
    }
};

static_assert(ReplayClientRole<OeClient>);

}  // namespace slipstream::replay
