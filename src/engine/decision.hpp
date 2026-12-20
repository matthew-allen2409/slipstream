#pragma once

/// @file
/// @brief The engine's accept/reject outcome for a trade.

#include <cstdint>
#include <string_view>

namespace slipstream::engine {

/// @brief Why a trade was rejected.
///
/// A rejection is a normal business outcome, not an error, so it is a value in Decision rather
/// than the error branch of a std::expected.
enum class RejectReason : std::uint8_t {
    None,           ///< Not rejected.
    WarmUp,         ///< < one full window of feed time since the first quote (Assumption 18)
    Halted,         ///< SessionControl HALT in effect (Assumption 24)
    ThinWindow,     ///< < warmup_min_quotes quotes in the VWAP window (Assumption 18)
    NoBook,         ///< no ask for a buy, or no bid for a sell
    Band,           ///< quote not cheap/rich enough vs VWAP, or tpx did not cross the quote
    MaxQuantity,    ///< qty > --max-quantity
    Participation,  ///< would breach --participation-cap
};

/// @brief A short name for @p r, for logs and the report.
[[nodiscard]] constexpr std::string_view to_string(RejectReason r) noexcept {
    switch (r) {
        case RejectReason::None:
            return "none";
        case RejectReason::WarmUp:
            return "warm-up";
        case RejectReason::Halted:
            return "halted";
        case RejectReason::ThinWindow:
            return "thin window";
        case RejectReason::NoBook:
            return "no book";
        case RejectReason::Band:
            return "band";
        case RejectReason::MaxQuantity:
            return "max quantity";
        case RejectReason::Participation:
            return "participation";
    }
    return "unknown";
}

/// @brief Maps a RejectReason to the GCOE/1 ExecReport reason_code.
/// @return 0=none, 1=risk, 2=price, 3=size, 4=throttle.
[[nodiscard]] constexpr std::uint8_t to_reason_code(RejectReason r) noexcept {
    switch (r) {
        case RejectReason::None:
            return 0;
        case RejectReason::WarmUp:
        case RejectReason::Halted:
        case RejectReason::ThinWindow:
        case RejectReason::NoBook:
        case RejectReason::Participation:
            return 1;
        case RejectReason::Band:
            return 2;
        case RejectReason::MaxQuantity:
            return 3;
    }
    return 0;
}

/// @brief What the engine concluded about a trade.
enum class Verdict : std::uint8_t {
    Discarded,  ///< Not for --symbol: counted and dropped, never answered (README Assumption 9).
    Accepted,   ///< Passed every gate.
    Rejected,   ///< Failed a gate; Decision::reason says which.
};

/// @brief Result of evaluating a trade.
struct Decision {
    Verdict verdict;                           ///< The outcome. No default: always name it.
    RejectReason reason = RejectReason::None;  ///< Why, if Rejected; None otherwise.

    /// @brief True if the trade passed every gate.
    [[nodiscard]] constexpr bool accepted() const noexcept { return verdict == Verdict::Accepted; }

    bool operator==(const Decision&) const noexcept = default;
};

}  // namespace slipstream::engine
