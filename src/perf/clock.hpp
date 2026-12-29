#pragma once

/// @file
/// @brief Low-overhead monotonic clock.

#include <chrono>
#include <cstdint>

namespace slipstream::perf {

/// @brief Monotonic nanoseconds, for tick-to-order timing.
///
/// std::chrono::steady_clock is clock_gettime(CLOCK_MONOTONIC) on Linux (libstdc++ and libc++),
/// which the vDSO serves without a syscall: about 10 ns a call (bench: BM_NowNs). rdtsc would be
/// a few ns cheaper but needs calibrating to nanoseconds and an invariant TSC, which is not worth it for
/// latencies measured in microseconds.
[[nodiscard]] inline std::uint64_t now_ns() noexcept {
    return static_cast<std::uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(
                                          std::chrono::steady_clock::now().time_since_epoch())
                                          .count());
}

}  // namespace slipstream::perf
