#pragma once

/// @file
/// @brief The market data client's role: replays Quote rows on the file's schedule.
///
/// TODO(M1 #11): connect, wait for SessionControl{OPEN}, and send quotes as GCMD/1 frames
/// instead of printing them.

#include <print>
#include <string_view>

#include "codec/format.hpp"  // IWYU pragma: keep
#include "codec/messages.hpp"
#include "replay_client.hpp"
#include "replay_rows.hpp"

namespace slipstream::replay {

/// @brief Prints each quote when it is due.
struct MdClient {
    static constexpr std::string_view kName = "md_client";

    int run(ReplayContext& ctx) {
        ctx.pacer.start();
        const auto result = replay_rows<codec::Quote>(ctx.reader, ctx.pacer, ctx.first_row,
                                                      [](const codec::Quote& quote) {
                                                          std::println("{}", quote);
                                                          return true;
                                                      });
        return report_replay(ctx.name, result);
    }
};

static_assert(ReplayClientRole<MdClient>);

}  // namespace slipstream::replay
