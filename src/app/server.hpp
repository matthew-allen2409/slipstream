#pragma once

/// @file
/// @brief The slipstream server: listens for the MD and OE clients and serves the session.

#include "app/config.hpp"

namespace slipstream::app {

/// @brief Runs the server until the session ends.
///
/// Binds the market-data and order-entry listeners from @p config, then waits until one client
/// has connected to each, in either order. Extra connections on a port that already has its
/// client are refused (accepted and closed). Then sends OPEN to both and feeds every Quote (MD)
/// and Trade (OE) to the engine, until either client ends the session (README Assumption 13).
/// With Config::verbose, prints a line per consumed message. When the session ends, closes both
/// connections and prints the report (format_report()), whichever way it ended.
/// @return The process exit code:
///   - 0: a client closed cleanly (e.g. its CSV ran out);
///   - 1: an error (reported on stderr), or a client ended abnormally: a reset, a close
///     mid-frame, a bad frame, or a message that stream must not send.
[[nodiscard]] int run_server(const Config& config);

}  // namespace slipstream::app
