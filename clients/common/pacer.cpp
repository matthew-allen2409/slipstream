#include "pacer.hpp"

#include <chrono>
#include <thread>

namespace slipstream::replay {

typename SteadyClock::time_point SteadyClock::now() const noexcept {
    return std::chrono::steady_clock::now();
}

void SteadyClock::sleep_until(time_point time) const {
    std::this_thread::sleep_until(time);
}

}
