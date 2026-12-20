#pragma once

/// @file
/// @brief The trading decision engine.

#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include "codec/messages.hpp"
#include "core/symbol.hpp"
#include "engine/decision.hpp"
#include "engine/l1_book.hpp"
#include "engine/participation.hpp"
#include "engine/vwap.hpp"

namespace slipstream::engine {

/// @brief Engine thresholds.
///
/// All thresholds pre-converted to integers at startup: no floating point past argument parsing.
struct EngineConfig {
    core::Symbol symbol;                      ///< Only instrument traded; others are discarded.
    core::Qty max_quantity = 0;               ///< Ceiling on any single trade.
    std::uint32_t participation_cap_ppm = 0;  ///< Parts per million: 0.15 -> 150'000
    std::uint64_t vwap_window_ns = 0;         ///< Rolling VWAP window length.
    std::uint32_t band_tenth_bps = 0;         ///< Tenths of a bp: 25.5 bps -> 255
    std::uint32_t warmup_min_quotes = 10;     ///< Quotes required in the window (Assumption 18).
};

/// @brief What the engine did with a message.
enum class Filter : std::uint8_t {
    Consumed,   ///< For the configured symbol: used.
    Discarded,  ///< For another symbol: counted and dropped (README Assumption 9).
};

/// @brief Why the engine can no longer be trusted. Fatal: the caller should end the session.
enum class EngineError : std::uint8_t {
    /// More --symbol quotes inside one VWAP window than its capacity (kVwapWindowCapacity).
    /// The window failed closed (README Assumption 17): its VWAP no longer covers the window.
    VwapWindowOverflow,
    /// More --symbol quotes inside one window than the participation ring holds. It fails closed
    /// like the VWAP window: market volume no longer covers the window.
    ParticipationWindowOverflow,
};

/// @brief A short description of @p error, for logs.
[[nodiscard]] constexpr std::string_view to_string(EngineError error) noexcept {
    switch (error) {
        case EngineError::VwapWindowOverflow:
            return "VWAP window overflowed: too many quotes in one window for its capacity";
        case EngineError::ParticipationWindowOverflow:
            return "participation window overflowed: too many quotes in one window for its capacity";
    }
    return "unknown engine error";
}

/// @brief Message counts, for the end-of-session report.
struct EngineStats {
    std::uint64_t quotes_consumed = 0;   ///< Quotes for the configured symbol.
    std::uint64_t quotes_discarded = 0;  ///< Quotes for any other symbol.
    std::uint64_t trades_consumed = 0;   ///< Trades for the configured symbol.
    std::uint64_t trades_discarded = 0;  ///< Trades for any other symbol.

    bool operator==(const EngineStats&) const noexcept = default;
};

/// @brief Pure decision engine: L1 book + rolling VWAP + gates.
///
/// No I/O, no clock, no allocation (the VWAP and participation rings are inline: Engine is about 160 KB). Messages go in through on_message() and
/// results come back as return values; the caller does the I/O (decoding, printing, sending
/// orders). So the engine never sees a socket (spec §7), needs no callback or sink to emit
/// anything, and gives the same results for the same input every time.
///
class Engine {
public:
    /// @param config Thresholds (copied).
    explicit Engine(const EngineConfig& config) noexcept;

    /// @brief The configuration the engine was constructed with.
    [[nodiscard]] const EngineConfig& config() const noexcept { return m_config; }

    /// @brief Takes a market-data quote. Quotes for other symbols are counted and dropped
    ///   before they reach any state; the rest update the L1 book and the VWAP window.
    /// @return Filter::Consumed or Filter::Discarded, or EngineError::VwapWindowOverflow if
    ///   the window was full. After an error vwap() no longer covers the whole window: stop.
    [[nodiscard]] std::expected<Filter, EngineError> on_message(const codec::Quote& quote) noexcept;

    /// @brief Takes a candidate trade and says what to do with it.
    /// @return Verdict::Discarded for another symbol (counted and dropped, never moves time).
    ///   Otherwise Accepted, or Rejected with the first gate that failed, in the order of README
    ///   Assumption 23. An accepted trade counts toward participation.
    [[nodiscard]] Decision on_message(const codec::Trade& trade) noexcept;

    /// @brief Stops accepting trades (HALT). Quotes still update the book and VWAP; every
    ///   --symbol trade is rejected with RejectReason::Halted (Assumption 24).
    void halt() noexcept { m_halted = true; }

    /// @brief Resumes trading after halt() (OPEN). The engine starts open.
    void open() noexcept { m_halted = false; }

    /// @brief True between halt() and open().
    [[nodiscard]] bool halted() const noexcept { return m_halted; }

    /// @brief Counts of messages consumed and discarded so far.
    [[nodiscard]] const EngineStats& stats() const noexcept { return m_stats; }

    /// @brief Top of book for the configured symbol, as of the last quote consumed.
    [[nodiscard]] const L1Book& book() const noexcept { return m_book; }

    /// @brief Rolling VWAP of the configured symbol, or std::nullopt if the window is empty.
    [[nodiscard]] std::optional<core::Price> vwap() const noexcept { return m_vwap.vwap(); }

    /// @brief The rolling VWAP window (count() for warm-up, window_ns()).
    [[nodiscard]] const VwapWindow<>& vwap_window() const noexcept { return m_vwap; }

private:
    EngineConfig m_config;
    EngineStats m_stats;
    L1Book m_book;
    VwapWindow<> m_vwap;
    Participation m_participation;
    bool m_halted = false;
    std::optional<std::uint64_t> m_open_ns;  ///< ts_ns of the first --symbol quote: warm-up start.
    std::uint64_t m_now_ns = 0;              ///< Latest feed time seen (Assumption 19).
};

}  // namespace slipstream::engine
