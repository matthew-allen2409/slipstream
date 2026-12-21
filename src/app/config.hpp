#pragma once

/// @file
/// @brief Command-line configuration for the slipstream binary.

#include <chrono>
#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>

#include "core/symbol.hpp"
#include "engine/engine.hpp"

namespace slipstream::app {

/// @brief Feed transport selected with `--transport`.
enum class Transport : std::uint8_t { Tcp, Udp, Grpc };

/// @brief A host/port pair to listen on.
struct Endpoint {
    std::string host = "127.0.0.1";  ///< Listen address.
    std::uint16_t port = 0;          ///< Listen port.
};

/// @brief Fully parsed and validated startup configuration.
struct Config {
    /// Engine thresholds. Every flag has a default, the spec's §2.1 example, so a bare
    /// `slipstream` runs: SYNTH1, max quantity 500, participation cap 0.15, a 30 s VWAP window
    /// and a 25.5 bp band.
    engine::EngineConfig engine{.symbol = *core::Symbol::from_string("SYNTH1"),
                                .max_quantity = 500,
                                .participation_cap_ppm = 150'000,
                                .vwap_window_ns = 30'000'000'000,
                                .band_tenth_bps = 255};
    Endpoint md{.host = "127.0.0.1", .port = 14200};  ///< Market data listen address.
    Endpoint oe{.host = "127.0.0.1", .port = 14300};  ///< Order entry listen address.
    Transport transport = Transport::Tcp;             ///< Feed transport.
    bool verbose = false;  ///< --verbose: one line per consumed quote (ts, L1, VWAP) and trade.
    /// --heartbeat-ms: how long the OE client may be silent before it gets a heartbeat. The
    /// spec's 5 s; settable so tests needn't wait that long. At most an hour (kMaxHeartbeatMs),
    /// so a poll() timeout in milliseconds fits an int.
    std::chrono::milliseconds heartbeat_interval{5000};
};

/// @brief The largest --heartbeat-ms: one hour.
inline constexpr std::uint32_t kMaxHeartbeatMs = 3'600'000;

/// @brief Why parse_args() did not produce a Config.
///
/// Startup only, so a heap-allocated message is acceptable here (unlike the hot-path error enums).
struct ConfigError {
    /// @brief Help was requested, or the arguments were invalid.
    enum class Kind : std::uint8_t { HelpRequested, Invalid };
    Kind kind = Kind::Invalid;  ///< What went wrong.
    std::string message;        ///< Human-readable detail (empty for HelpRequested).
};

/// @brief Parses the program arguments into a Config.
/// @param args argv as a span, including the program name at index 0.
/// Options not given keep their defaults (see the member initialisers); a repeated option takes
/// its last value. Values follow as the next argument or after '=' (`--symbol=SYNTH2`). Decimal
/// options become integers without floating point: --participation-cap 0.15 -> 150'000 ppm,
/// --band-bps 25.5 -> 255 tenths of a bp, --vwap-window-ms 30000 -> 30'000'000'000 ns.
/// @return The config, or a ConfigError if help was requested or an argument is invalid.
[[nodiscard]] std::expected<Config, ConfigError> parse_args(std::span<char* const> args);

/// @brief The `--help` text.
[[nodiscard]] std::string_view usage() noexcept;

}  // namespace slipstream::app
