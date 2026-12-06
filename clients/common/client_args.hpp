#pragma once

/// @file
/// @brief Command-line options shared by the replay clients.

#include <cstdint>
#include <expected>
#include <span>
#include <string>
#include <string_view>

namespace slipstream::replay {

/// @brief Shared CLI options for both replay clients.
struct ClientOptions {
    std::string csv_path = "data/QandT.csv";  ///< Replay file.
    std::string host = "127.0.0.1";           ///< slipstream address.
    std::uint16_t port = 0;                   ///< slipstream port (0 = not given).
};

/// @brief Why parse_client_args() did not produce ClientOptions.
///
/// Startup only, so a heap-allocated message is acceptable (as with app::ConfigError).
struct ClientArgsError {
    /// @brief Help was requested, or the arguments were invalid.
    enum class Kind : std::uint8_t { HelpRequested, Invalid };
    Kind kind = Kind::Invalid;  ///< What went wrong.
    std::string message;        ///< Human-readable detail (empty for HelpRequested).
};

/// @brief Parses the client command line: `--csv PATH`, `--host H`, `--port P`, `-h/--help`.
///
/// Flags take their value as the next argument. A repeated flag keeps its last value. -h/--help
/// anywhere wins over any other error.
/// @param args argv as a span, including the program name at index 0.
/// @return The options, or a ClientArgsError for help, an unknown flag, a missing value, or a
///         port that is not an integer in [1, 65535].
[[nodiscard]] std::expected<ClientOptions, ClientArgsError> parse_client_args(
    std::span<char* const> args);

/// @brief The options section of the clients' `--help` text.
[[nodiscard]] std::string_view client_usage() noexcept;

}  // namespace slipstream::replay
