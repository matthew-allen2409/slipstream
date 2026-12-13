#pragma once

/// @file
/// @brief Top of book (L1) for the configured symbol.

#include <optional>
#include <type_traits>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"

namespace slipstream::engine {

/// @brief One side of the book: a price and the quantity resting there.
struct Level {
    core::Price px;    ///< Price. Zero (or negative) is a valid price.
    core::Qty qty = 0; ///< Quantity. Always > 0 for a level held in the book.

    bool operator==(const Level&) const noexcept = default;
};

/// @brief Best bid and best ask, replaced wholesale by each quote.
///
/// A quote is the feed's full top of book, not an increment, so update() overwrites both sides.
/// A side with zero quantity is empty (README Assumption 15): its price is ignored and the side
/// reads as std::nullopt. That keeps "no bid" distinct from "bid at price 0", which is valid.
///
/// The book doesn't check the symbol: Engine filters to --symbol before calling update().
/// No allocation, trivially copyable.
class L1Book {
public:
    /// @brief Replaces both sides from @p quote. A side with qty 0 becomes empty.
    void update(const codec::Quote& quote) noexcept;

    /// @brief Best bid, or std::nullopt if the bid side is empty.
    [[nodiscard]] std::optional<Level> bid() const noexcept { return m_bid; }

    /// @brief Best ask, or std::nullopt if the ask side is empty.
    [[nodiscard]] std::optional<Level> ask() const noexcept { return m_ask; }

    /// @brief True when both sides are empty (no quote yet, or the last quote cancelled both).
    [[nodiscard]] bool empty() const noexcept { return !m_bid && !m_ask; }

private:
    std::optional<Level> m_bid;
    std::optional<Level> m_ask;
};

static_assert(std::is_trivially_copyable_v<L1Book>);

}  // namespace slipstream::engine
