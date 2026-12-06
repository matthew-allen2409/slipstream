#pragma once

/// @file
/// @brief Converts a std::chrono duration to the timespec that ppoll() takes.

#include <chrono>
#include <ctime>

namespace slipstream::replay {

/// @brief @p timeout as a timespec for ppoll(), rounded down to whole nanoseconds.
///
/// A negative @p timeout (a deadline that has already passed) becomes zero, which makes ppoll()
/// check readiness and return at once. ppoll() would reject a negative timespec with EINVAL.
[[nodiscard]] inline timespec to_timespec(std::chrono::nanoseconds timeout) noexcept {
    if (timeout < std::chrono::nanoseconds::zero()) {
        timeout = std::chrono::nanoseconds::zero();
    }
    const auto secs = std::chrono::duration_cast<std::chrono::seconds>(timeout);
    return timespec{.tv_sec = static_cast<std::time_t>(secs.count()),
                    .tv_nsec = static_cast<long>((timeout - secs).count())};
}

}  // namespace slipstream::replay
