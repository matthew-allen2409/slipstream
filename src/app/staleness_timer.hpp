#pragma once

/// @file
/// @brief When to send the OE client a staleness heartbeat (spec §2.2, README Assumption 26).

#include <algorithm>
#include <chrono>

namespace slipstream::app {

/// @brief A single deadline: "the OE client has been silent for one interval".
///
/// Not a periodic timer. The session loop asks poll_timeout() before each poll(), so it sleeps
/// exactly until the deadline or until a socket is readable, whichever comes first. After poll()
/// returns, for whatever reason, the loop asks expired(): a wakeup for market data or a signal
/// can come early, so poll() returning 0 is never taken to mean the deadline passed.
///
/// Two events move the deadline, both to now + interval:
///   - on_message(): a message arrived from the OE client;
///   - on_heartbeat(): a heartbeat was just sent, so the next one is due after another full
///     interval of silence. Re-arming from now rather than from the old deadline means a loop
///     that stalled for several intervals sends one heartbeat, not a burst of catch-up ones.
///
/// Market data never touches it: the spec counts silence from the OE client only.
///
/// Never reads the clock itself; callers pass `now`, so tests need no sleeping.
class StalenessTimer {
public:
    using Clock = std::chrono::steady_clock;  ///< Monotonic: NTP adjustments can't fire it.

    /// @param interval How long the OE client may be silent; the spec's 5 s by default.
    /// @param now      When the session opened: silence is counted from here until the first
    ///                 OE message.
    constexpr StalenessTimer(Clock::duration interval, Clock::time_point now) noexcept
        : m_interval(interval), m_last_message(now), m_deadline(now + interval) {}

    /// @brief A message arrived from the OE client.
    constexpr void on_message(Clock::time_point now) noexcept {
        m_last_message = now;
        m_deadline = now + m_interval;
    }

    /// @brief A heartbeat was just sent: the next is due after another interval of silence.
    constexpr void on_heartbeat(Clock::time_point now) noexcept { m_deadline = now + m_interval; }

    /// @brief True once the OE client has been silent until the deadline.
    [[nodiscard]] constexpr bool expired(Clock::time_point now) const noexcept {
        return now >= m_deadline;
    }

    /// @brief How long since the last OE message (or since the session opened): for the warning.
    [[nodiscard]] constexpr Clock::duration silence(Clock::time_point now) const noexcept {
        return now - m_last_message;
    }

    /// @brief The poll() timeout: whole milliseconds until the deadline, rounded up and never
    ///   negative.
    ///
    /// Rounded up because poll() never wakes before its timeout: truncating 4.9996 s to 4999 ms
    /// would wake 0.4 ms early, find the deadline not yet passed, and spin on 0 ms polls until it
    /// does. 0 once the deadline has passed: poll() just checks the sockets and returns.
    [[nodiscard]] constexpr int poll_timeout_ms(Clock::time_point now) const noexcept {
        const auto remaining = std::chrono::ceil<std::chrono::milliseconds>(m_deadline - now);
        return static_cast<int>(std::max<std::chrono::milliseconds::rep>(remaining.count(), 0));
    }

    /// @brief The configured interval.
    [[nodiscard]] constexpr Clock::duration interval() const noexcept { return m_interval; }

private:
    Clock::duration m_interval;
    Clock::time_point m_last_message;
    Clock::time_point m_deadline;
};

}  // namespace slipstream::app
