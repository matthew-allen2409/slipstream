#pragma once

/// @file
/// @brief A ReplayClock the test controls, so timing tests need no real sleeping.

#include <algorithm>
#include <chrono>
#include <vector>

namespace slipstream::test {

/// @brief A clock the test controls, so timing tests need no real sleeping.
///
/// sleep_until() records each deadline it is asked for and jumps time forward to it. It never
/// moves time backwards: Pacer calls sleep_until() even for rows that are already overdue, and a
/// fake that set `now = deadline` would rewind time there and corrupt the lateness it reports.
struct FakeClock {
    using time_point = std::chrono::steady_clock::time_point;
    static constexpr bool is_steady = true;

    time_point current{};
    std::vector<time_point> sleeps;

    [[nodiscard]] time_point now() const noexcept { return current; }
    void sleep_until(time_point deadline) {
        sleeps.push_back(deadline);
        current = std::max(current, deadline);
    }
    /// @brief Simulates time passing outside the pacer (e.g. a slow send()).
    void advance(std::chrono::nanoseconds by) noexcept { current += by; }
};

}  // namespace slipstream::test
