#pragma once

/// @file
/// @brief std::formatter specializations for core types (Price, Symbol).
///
/// Kept out of fixed_point.hpp / symbol.hpp so hot-path code doesn't pull in <format>. Both
/// formatters inherit std::formatter<std::string_view>, so standard string specs work:
/// std::format("{:>12}", price) right-aligns in 12 columns.

#include <array>
#include <cstdint>
#include <format>
#include <string_view>

#include "core/fixed_point.hpp"
#include "core/symbol.hpp"

/// @brief Formats a Price as an exact decimal with kPriceDecimals places, e.g. "101.2500".
///
/// Pure integer arithmetic (no to_display()), so every raw value round-trips exactly, including
/// INT64_MIN.
template <>
struct std::formatter<slipstream::core::Price> : std::formatter<std::string_view> {
    auto format(slipstream::core::Price p, std::format_context& ctx) const {
        using slipstream::core::kPriceDecimals;
        using slipstream::core::kPriceScale;

        // Magnitude in unsigned so negating INT64_MIN is well defined.
        const bool negative = p.raw < 0;
        const auto raw = static_cast<std::uint64_t>(p.raw);
        const std::uint64_t magnitude = negative ? 0 - raw : raw;
        const auto scale = static_cast<std::uint64_t>(kPriceScale);

        // Worst case: '-' + 15 integer digits + '.' + 4 decimals = 21 chars.
        std::array<char, 32> buf{};
        const auto result =
            std::format_to_n(buf.data(), buf.size(), "{}{}.{:0{}}", negative ? "-" : "",
                             magnitude / scale, magnitude % scale, kPriceDecimals);

        return std::formatter<std::string_view>::format(
            std::string_view(buf.data(), static_cast<std::size_t>(result.size)), ctx);
    }
};

/// @brief Formats a Symbol as its name without padding, e.g. "AAPL".
template <>
struct std::formatter<slipstream::core::Symbol> : std::formatter<std::string_view> {
    auto format(const slipstream::core::Symbol& s, std::format_context& ctx) const {
        return std::formatter<std::string_view>::format(s.view(), ctx);
    }
};
