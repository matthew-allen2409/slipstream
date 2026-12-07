#pragma once

/// @file
/// @brief The slipstream server: listens for the MD and OE clients and serves the session.

#include "app/config.hpp"

namespace slipstream::app {

/// @brief Runs the server until the session ends.
///
/// Binds the market-data and order-entry listeners from @p config, then waits until one client
/// has connected to each, in either order. Extra connections on a port that already has its
/// client are refused (accepted and closed). Then sends OPEN to both and prints every Quote (MD)
/// and Trade (OE) received, until either client ends the session (README Assumption 13).
/// @return The process exit code:
///   - 0: a client closed cleanly (e.g. its CSV ran out);
///   - 1: an error (reported on stderr), or a client ended abnormally: a reset, a close
///     mid-frame, a bad frame, or a message that stream must not send.
[[nodiscard]] int run_server(const Config& config);

}  // namespace slipstream::app
