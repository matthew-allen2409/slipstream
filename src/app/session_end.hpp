#pragma once

/// @file
/// @brief How a session ended: shared by Session (which produces it) and the report (which
///   prints it), without the report depending on the network layer.

#include <optional>
#include <string>

namespace slipstream::app {

/// @brief Why serving a connection stopped.
struct Ended {
    std::string reason;  ///< Human-readable cause, for the end-of-session report.
    bool clean = false;  ///< True only for an orderly close after a whole frame: the normal end.
};

/// @brief How a session ended. Order entry ends it (README Assumption 13), so after a session
///   `oe` is set; `md` is set too if market data finished first (or in the same poll round).
struct SessionEnd {
    std::optional<Ended> md;  ///< Set if market data finished, and why.
    std::optional<Ended> oe;  ///< Set when order entry finished, which ends the session.

    /// @brief True if every client that ended the session closed cleanly.
    [[nodiscard]] bool clean() const noexcept {
        return (!md || md->clean) && (!oe || oe->clean);
    }
};

}  // namespace slipstream::app
