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

/// @brief How a session ended: why each client that ended it did. At least one is set (both, if
///   both ended in the same poll round).
struct SessionEnd {
    std::optional<Ended> md;  ///< Set if market data ended the session.
    std::optional<Ended> oe;  ///< Set if order entry ended the session.

    /// @brief True if every client that ended the session closed cleanly.
    [[nodiscard]] bool clean() const noexcept {
        return (!md || md->clean) && (!oe || oe->clean);
    }
};

}  // namespace slipstream::app
