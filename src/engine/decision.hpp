#pragma once

/// @file
/// @brief The engine's accept/reject outcome for a trade.

#include <cstdint>

namespace slipstream::engine {

/// @brief Why a trade was rejected.
///
/// A rejection is a normal business outcome, not an error, so it is a value in Decision rather
/// than the error branch of a std::expected.
enum class RejectReason : std::uint8_t {
    None,           ///< Not rejected.
    WarmUp,         ///< < one full window of feed time, or < 10 quotes observed
    Halted,         ///< SessionControl HALT in effect
    NoBook,         ///< no L1 quote for the symbol yet
    Band,           ///< quote not cheap/rich enough vs VWAP, or tpx did not cross the quote
    MaxQuantity,    ///< qty > --max-quantity
    Participation,  ///< would breach --participation-cap
};

/// @brief Maps a RejectReason to the GCOE/1 ExecReport reason_code.
/// @return 0=none, 1=risk, 2=price, 3=size, 4=throttle.
[[nodiscard]] constexpr std::uint8_t to_reason_code(RejectReason r) noexcept {
    switch (r) {
        case RejectReason::None:
            return 0;
        case RejectReason::WarmUp:
        case RejectReason::Halted:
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
    Undecided,  ///< For --symbol, but not evaluated: M2 has no decision logic yet.
    Accepted,   ///< Passed every gate.
    Rejected,   ///< Failed a gate; Decision::reason says which.
};

/// @brief Result of evaluating a trade.
struct Decision {
    Verdict verdict = Verdict::Undecided;      ///< The outcome.
    RejectReason reason = RejectReason::None;  ///< Why, if Rejected; None otherwise.

    /// @brief True if the trade passed every gate.
    [[nodiscard]] constexpr bool accepted() const noexcept { return verdict == Verdict::Accepted; }

    bool operator==(const Decision&) const noexcept = default;
};

}  // namespace slipstream::engine
