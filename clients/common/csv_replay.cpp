#include "csv_replay.hpp"

#include <charconv>
#include <cstddef>
#include <format>
#include <system_error>
#include <utility>

namespace slipstream::replay {

namespace {

std::unexpected<ClientArgsError> invalid(std::string message) {
    return std::unexpected(
        ClientArgsError{.kind = ClientArgsError::Kind::Invalid, .message = std::move(message)});
}

/// @brief Parses a whole string as a port in [1, 65535].
std::expected<std::uint16_t, ClientArgsError> parse_port(std::string_view text) {
    std::uint16_t port = 0;
    const auto* const end = text.data() + text.size();
    // NOLINTNEXTLINE(bugprone-suspicious-stringview-data-usage): bounded by `end`.
    const auto [ptr, ec] = std::from_chars(text.data(), end, port);
    if (ec != std::errc{} || ptr != end || port == 0) {
        return invalid(std::format("--port: expected an integer in [1, 65535], got '{}'", text));
    }
    return port;
}

}  // namespace

std::expected<ClientOptions, ClientArgsError> parse_client_args(std::span<char* const> args) {
    const auto flags = args.subspan(args.empty() ? 0 : 1);

    // Help wins even if other arguments are invalid.
    for (const char* arg : flags) {
        const std::string_view a{arg};
        if (a == "-h" || a == "--help") {
            return std::unexpected(
                ClientArgsError{.kind = ClientArgsError::Kind::HelpRequested, .message = {}});
        }
    }

    ClientOptions options{};
    for (std::size_t i = 0; i < flags.size(); ++i) {
        const std::string_view flag{flags[i]};
        if (flag != "--csv" && flag != "--host" && flag != "--port") {
            return invalid(std::format("unknown option '{}'", flag));
        }
        if (i + 1 == flags.size()) {
            return invalid(std::format("{}: missing value", flag));
        }

        const std::string_view value{flags[++i]};
        if (flag == "--csv") {
            options.csv_path = value;
        } else if (flag == "--host") {
            options.host = value;
        } else {
            auto port = parse_port(value);
            if (!port) {
                return std::unexpected(std::move(port.error()));
            }
            options.port = *port;
        }
    }

    return options;
}

std::string_view client_usage() noexcept {
    return R"(  --csv PATH    replay file (default data/QandT.csv)
  --host H      slipstream address (default 127.0.0.1)
  --port P      slipstream port
  -h, --help    show this message
)";
}

}  // namespace slipstream::replay
