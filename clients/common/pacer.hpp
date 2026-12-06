#pragma once

#include <concepts>
#include <cstdint>
#include <chrono>
#include <cassert>

namespace slipstream::replay {
    template <typename Clock>
    concept ReplayClock = requires(Clock& clock, typename Clock::time_point timestamp) {
        { clock.now() } -> std::same_as<typename Clock::time_point>;
        clock.sleep_until(timestamp);
        requires Clock::is_steady;
    };

    struct SteadyClock {
        using time_point = std::chrono::steady_clock::time_point;
        static constexpr bool is_steady = true;

        time_point now() const noexcept;
        void sleep_until(time_point time) const;
    };

    template <ReplayClock Clock>
    class Pacer {
        public:
            using time_point = typename Clock::time_point;

            Pacer(Clock& clock, std::chrono::nanoseconds anchor_ts, std::uint32_t speed = 1) noexcept :
                m_anchor{anchor_ts}, m_speed{speed}, m_clock{clock} {
                    assert(speed > 0);
                }

            void start() noexcept { m_start = m_clock.now(); }

            /// @brief When a row stamped @p row_ts is due: start() + (row_ts - anchor) / speed.
            ///
            /// Only computes; does not wait. For callers that wait some other way than
            /// sleeping (oe_client waits in ppoll() so it can read the socket meanwhile).
            /// @pre start() has been called.
            [[nodiscard]] time_point deadline(std::chrono::nanoseconds row_ts) const noexcept {
                return m_start + (row_ts - m_anchor) / m_speed;
            }

            /// @brief How long after @p due it is now. Negative if @p due is still ahead.
            [[nodiscard]] std::chrono::nanoseconds lateness(time_point due) const {
                return m_clock.now() - due;
            }

            /// @brief Sleeps on the clock until @p due (returns at once if it has passed).
            void sleep_until(time_point due) { m_clock.sleep_until(due); }

            /// @brief Sleeps until the row stamped @p row_ts is due.
            /// @return How late the wakeup was (>= 0 unless the clock misbehaves).
            std::chrono::nanoseconds wait_until_due(std::chrono::nanoseconds row_ts) {
                const auto due = deadline(row_ts);
                sleep_until(due);
                return lateness(due);
            }

        private:
            std::chrono::nanoseconds m_anchor;
            time_point               m_start{};
            std::uint32_t            m_speed;
            Clock&                   m_clock;
    };
}
