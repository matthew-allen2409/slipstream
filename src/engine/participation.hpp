#pragma once

/// @file
/// @brief Rolling participation: our accepted volume as a share of market volume (README
///   Assumption 3, Known issue 1).

#include <cstddef>
#include <cstdint>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/ring_window.hpp"

namespace slipstream::engine {

/// @brief Quote-volume ring capacity. Matches the VWAP window (README Assumption 17).
inline constexpr std::size_t kParticipationQuoteCapacity = 4096;

/// @brief Executions ring capacity. In data/QandT.csv no symbol has more than 1,058 trades in
///   the whole hour (108 in any 300 s), so even accepting every trade fits.
inline constexpr std::size_t kExecutionCapacity = 2048;

/// @brief Tracks both sides of the participation fraction over the rolling window.
///
/// - **Market volume** (the denominator): Σ(bid_qty + ask_qty) over the --symbol quotes in the
///   window.
/// - **Executed volume** (the numerator): Σqty over the trades the engine **accepted** in the
///   window. Rejected trades never reach record().
///
/// Both rings evict on the same "now" with the same boundary as the VWAP window: an entry with
/// `ts_ns + window_ns <= now` has expired (Assumption 14).
///
/// Self-contained on purpose: it keeps its own quote-volume ring rather than reading volume from
/// VwapWindow, so a side-matched cap (Known issue 1) is a change to this class only.
///
/// No allocation (both rings are inline), no floating point. Doesn't check the symbol: Engine
/// filters before calling on_quote().
class Participation {
public:
    /// @param window_ns Window length in nanoseconds of feed time (the VWAP window's).
    /// @param cap_ppm Cap in parts per million: 0.15 -> 150'000.
    Participation(std::uint64_t window_ns, std::uint32_t cap_ppm) noexcept;

    /// @brief Moves "now" to @p quote's ts_ns (if later), evicts expired entries, then adds the
    ///   quote's volume (bid_qty + ask_qty). An empty quote, or one already a full window old by
    ///   "now", adds nothing.
    /// @return false if the quote-volume ring was full (fail closed, like Assumption 17).
    [[nodiscard]] bool on_quote(const codec::Quote& quote) noexcept;

    /// @brief Moves "now" to @p now_ns and evicts expired quotes and executions. Call before
    ///   allows() so both sides of the fraction cover the same window. Never moves backwards.
    void advance(std::uint64_t now_ns) noexcept;

    /// @brief Would accepting @p qty more keep us within the cap?
    ///   `(executed + qty) · 1'000'000 ≤ cap_ppm · market`, in 128 bits; inclusive.
    [[nodiscard]] bool allows(core::Qty qty) const noexcept;

    /// @brief Records an accepted trade of @p qty at "now" (moved to @p now_ns if later). Only
    ///   call after every gate passed.
    /// @return false if the executions ring was full: the caller must reject the trade rather
    ///   than under-count what we've done.
    [[nodiscard]] bool record(std::uint64_t now_ns, core::Qty qty) noexcept;

    /// @brief Σ(bid_qty + ask_qty) over the quotes in the window.
    [[nodiscard]] std::uint64_t market_volume() const noexcept { return m_market_volume; }

    /// @brief Σqty over the accepted trades in the window.
    [[nodiscard]] std::uint64_t executed_volume() const noexcept { return m_executed_volume; }

private:
    /// @brief One quote's contribution to market volume.
    struct QuoteVolume {
        std::uint64_t ts_ns = 0;   ///< The quote's feed timestamp.
        std::uint64_t volume = 0;  ///< bid_qty + ask_qty, widened: two u32s can overflow a u32.
    };

    /// @brief One accepted trade.
    struct Execution {
        std::uint64_t ts_ns = 0;  ///< "Now" when it was accepted (Assumption 19).
        core::Qty qty = 0;        ///< Accepted quantity.
    };

    /// @brief Pops quotes and executions that have expired as of m_now_ns, keeping the sums in
    ///   step.
    void evict() noexcept;

    core::RingWindow<QuoteVolume, kParticipationQuoteCapacity, core::OverflowPolicy::Reject>
        m_quotes;
    core::RingWindow<Execution, kExecutionCapacity, core::OverflowPolicy::Reject> m_executions;
    std::uint64_t m_market_volume = 0;    ///< Σ volume over m_quotes.
    std::uint64_t m_executed_volume = 0;  ///< Σ qty over m_executions.
    std::uint64_t m_window_ns = 0;        ///< Window length.
    std::uint32_t m_cap_ppm = 0;          ///< Cap, parts per million.
    std::uint64_t m_now_ns = 0;           ///< Latest "now" seen.
};

}  // namespace slipstream::engine
