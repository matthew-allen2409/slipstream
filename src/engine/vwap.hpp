#pragma once

/// @file
/// @brief Rolling VWAP over a window of feed time (README Assumptions 2, 14-17).

#include <cassert>
#include <cstddef>
#include <cstdint>
#include <optional>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/notional.hpp"
#include "core/ring_window.hpp"

namespace slipstream::engine {

/// @brief One quote's VWAP: (bid_qty·bid_px + ask_qty·ask_px) / (bid_qty + ask_qty).
///
/// Computed in 128 bits (core::Notional) and rounded half away from zero to the Price grid
/// (Assumption 16). A side with zero quantity contributes nothing (Assumption 15), so a one-sided
/// quote's VWAP is that side's price.
/// @return std::nullopt if both quantities are zero: there is nothing to average.
[[nodiscard]] constexpr std::optional<core::Price> quote_vwap(const codec::Quote& quote) noexcept {
    // Widen before adding: two u32 quantities can overflow a u32.
    const std::uint64_t total_qty = std::uint64_t{quote.bid_qty} + quote.ask_qty;
    if (total_qty == 0) {
        return std::nullopt;
    }

    const core::Notional notional = quote.bid_px * quote.bid_qty + quote.ask_px * quote.ask_qty;
    return core::divide(notional, total_qty);
}

/// @brief Default window capacity: 4,096 quotes (README Assumption 17 has the measurement).
inline constexpr std::size_t kVwapWindowCapacity = 4096;

/// @brief What VwapWindow::add() did with a quote.
enum class AddResult : std::uint8_t {
    Added,     ///< The quote's VWAP entered the window.
    NoVwap,    ///< Both sides were empty, or the quote had already expired by "now": expired
               ///< entries were evicted, nothing was added.
    Overflow,  ///< The window was full even after eviction; the quote was not added. Fail
               ///< closed: the caller must stop trusting vwap() (Assumption 17).
};

/// @brief Rolling mean of per-quote VWAPs over the last `window_ns` of feed time.
///
/// - **Feed time** (Assumptions 14, 19): "now" is the latest of the quotes added and the times
///   passed to advance(). The window holds entries with `ts_ns > now − window_ns`; an entry
///   exactly one window old has expired. "Now" never moves backwards, and quote timestamps must
///   never decrease relative to each other (asserted). A quote may be stamped before a "now" that
///   a trade moved forward (the two arrive on separate streams).
/// - **The mean** (Assumption 2): vwap() is the mean of the per-quote VWAPs in the window, not
///   textbook Σ(px·qty) / Σqty.
/// - **O(1)**: a running 128-bit sum is kept, adding on push and subtracting on evict, so vwap()
///   never loops. Each entry is pushed once and evicted once.
/// - **Fail closed** (Assumption 17): a push into a full window is refused and reported.
///
/// No allocation (the ring buffer is inline, about 16 bytes per entry), no floating point.
/// The window does not check the symbol: Engine filters before calling add().
///
/// @tparam Capacity Maximum entries held; a power of two (RingWindow's requirement).
template <std::size_t Capacity = kVwapWindowCapacity>
class VwapWindow {
public:
    /// @brief One quote in the window.
    struct Entry {
        std::uint64_t ts_ns = 0;  ///< The quote's feed timestamp.
        core::Price vwap;         ///< Its per-quote VWAP (quote_vwap()).
    };

    /// @param window_ns Window length in nanoseconds of feed time.
    explicit constexpr VwapWindow(std::uint64_t window_ns) noexcept : m_window_ns(window_ns) {}

    /// @brief Moves "now" to @p quote's ts_ns (if later), evicts expired entries, then adds the
    ///   quote's VWAP. A quote already a full window old by "now" is not added (it has expired).
    /// @pre quote.ts_ns is not earlier than the previous quote's (asserted).
    [[nodiscard]] constexpr AddResult add(const codec::Quote& quote) noexcept;

    /// @brief Moves "now" to @p now_ns (if later) and evicts expired entries, without adding.
    ///   Engine calls this on each trade so VWAP never covers stale quotes (Assumption 19).
    constexpr void advance(std::uint64_t now_ns) noexcept;

    /// @brief Mean of the per-quote VWAPs in the window, or std::nullopt if it is empty.
    [[nodiscard]] constexpr std::optional<core::Price> vwap() const noexcept;

    /// @brief Entries in the window (for M3's warm-up).
    [[nodiscard]] constexpr std::size_t count() const noexcept { return m_entries.size(); }

    /// @brief The window length this was constructed with.
    [[nodiscard]] constexpr std::uint64_t window_ns() const noexcept { return m_window_ns; }

private:
    /// @brief Pops entries that have expired as of m_now_ns, subtracting each from m_sum.
    constexpr void evict() noexcept;

    core::RingWindow<Entry, Capacity, core::OverflowPolicy::Reject> m_entries;
    core::Notional m_sum;           ///< Σ entry.vwap over m_entries.
    std::uint64_t m_window_ns = 0;  ///< Window length.
    std::uint64_t m_now_ns = 0;        ///< Latest "now": from add() or advance().
    std::uint64_t m_last_quote_ns = 0; ///< ts_ns of the latest quote added; for the ordering assert.
};

template <std::size_t Capacity>
constexpr void VwapWindow<Capacity>::evict() noexcept {
    // Expired means ts_ns <= now - window (Assumption 14). Written as an addition: early on
    // now < window, and now - window would wrap to a huge value and evict everything.
    while (!m_entries.empty() && m_entries.front().ts_ns + m_window_ns <= m_now_ns) {
        m_sum -= core::Notional::from_price(m_entries.front().vwap);
        m_entries.pop_front();
    }
}

template <std::size_t Capacity>
constexpr AddResult VwapWindow<Capacity>::add(const codec::Quote& quote) noexcept {
    assert(quote.ts_ns >= m_last_quote_ns && "feed time must not go backwards");
    m_last_quote_ns = quote.ts_ns;
    advance(quote.ts_ns);

    const std::optional<core::Price> vwap = quote_vwap(quote);
    if (!vwap || quote.ts_ns + m_window_ns <= m_now_ns) {
        return AddResult::NoVwap;
    }

    if (!m_entries.push(Entry{.ts_ns = quote.ts_ns, .vwap = *vwap})) {
        return AddResult::Overflow;
    }
    m_sum += core::Notional::from_price(*vwap);
    return AddResult::Added;
}

template <std::size_t Capacity>
constexpr void VwapWindow<Capacity>::advance(std::uint64_t now_ns) noexcept {
    if (now_ns > m_now_ns) {
        m_now_ns = now_ns;
    }
    evict();
}

template <std::size_t Capacity>
constexpr std::optional<core::Price> VwapWindow<Capacity>::vwap() const noexcept {
    if (m_entries.empty()) {
        return std::nullopt;
    }
    return core::divide(m_sum, count());
}

}  // namespace slipstream::engine
