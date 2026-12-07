#pragma once

/// @file
/// @brief Notional: a 128-bit amount on the Price scale, for VWAP arithmetic.
///
/// Price is a storage format with no arithmetic. VWAP needs values Price cannot hold (px × qty)
/// and divisions that must round somewhere. Both live here, once:
/// @code
/// const Notional n = q.bid_px * q.bid_qty + q.ask_px * q.ask_qty;
/// const Price per_quote = divide(n, std::uint64_t{q.bid_qty} + q.ask_qty);
/// @endcode

#include <cassert>
#include <compare>
#include <cstdint>
#include <limits>

#include "core/fixed_point.hpp"
#include "core/int128.hpp"

namespace slipstream::core {

/// @brief An amount on the Price scale (units of 1 / kPriceScale), 128 bits wide.
///
/// Holds a price × quantity, or a sum of prices or notionals. One px × qty term is below 2^95
/// (|px| < 2^63, qty < 2^32), so up to 2^32 such terms sum without overflow (see int128.hpp).
struct Notional {
    i128 raw = 0;  ///< Scaled integer value, same scale as Price::raw.

    /// @brief A price as a notional, so prices can be summed (e.g. a window of per-quote VWAPs).
    [[nodiscard]] static constexpr Notional from_price(Price p) noexcept { return {p.raw}; }

    constexpr Notional& operator+=(Notional other) noexcept {
        raw += other.raw;
        return *this;
    }
    constexpr Notional& operator-=(Notional other) noexcept {
        raw -= other.raw;
        return *this;
    }
    [[nodiscard]] friend constexpr Notional operator+(Notional a, Notional b) noexcept {
        return a += b;
    }
    [[nodiscard]] friend constexpr Notional operator-(Notional a, Notional b) noexcept {
        return a -= b;
    }

    friend constexpr auto operator<=>(Notional, Notional) noexcept = default;
};

/// @brief Price × quantity, widened before multiplying so it cannot overflow.
[[nodiscard]] constexpr Notional operator*(Price p, Qty q) noexcept {
    return {i128{p.raw} * q};
}
/// @copydoc operator*(Price, Qty)
[[nodiscard]] constexpr Notional operator*(Qty q, Price p) noexcept {
    return p * q;
}

/// @brief @p n / @p by, rounded half away from zero to the Price grid.
///
/// The one place VWAP arithmetic rounds. A weighted average (notional / total qty) or a mean
/// (sum of prices / count) always lies between the values averaged, so it fits a Price.
///
/// @pre @p by > 0, and the result fits in a Price (asserted in debug builds).
[[nodiscard]] constexpr Price divide(Notional n, std::uint64_t by) noexcept {
    assert(by > 0 && "divide by zero");
    const i128 divisor = by;
    i128 quotient = n.raw / divisor;         // truncates toward zero
    const i128 remainder = n.raw % divisor;  // same sign as n.raw

    // |remainder| < divisor <= 2^64, so 2 × |remainder| cannot overflow.
    const i128 twice_abs_remainder = 2 * (remainder < 0 ? -remainder : remainder);
    if (twice_abs_remainder >= divisor) {
        quotient += n.raw < 0 ? -1 : 1;  // halfway or more: round away from zero
    }

    assert(quotient >= std::numeric_limits<std::int64_t>::min() &&
           quotient <= std::numeric_limits<std::int64_t>::max() && "result does not fit a Price");
    return Price::from_raw(static_cast<std::int64_t>(quotient));
}

}  // namespace slipstream::core
