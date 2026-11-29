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

            std::chrono::nanoseconds wait_until_due(std::chrono::nanoseconds row_ts) {
                const auto deadline = m_start + (row_ts - m_anchor) / m_speed;
                m_clock.sleep_until(deadline);

                return m_clock.now() - deadline;
            }

        private:
            std::chrono::nanoseconds m_anchor;
            time_point               m_start{};
            std::uint32_t            m_speed;
            Clock&                   m_clock;
    };
}
