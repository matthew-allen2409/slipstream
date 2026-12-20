#include "app/config.hpp"

#include <charconv>
#include <concepts>
#include <cstdint>
#include <expected>
#include <format>
#include <limits>
#include <optional>
#include <string>
#include <string_view>
#include <system_error>
#include <utility>

#include "core/fixed_point.hpp"
#include "core/parse_fixed.hpp"
#include "core/symbol.hpp"

namespace slipstream::app {

namespace {

constexpr std::uint64_t kNsPerMs = 1'000'000;
constexpr std::uint32_t kPpmPerUnit = 1'000'000;  // participation cap 1.0 in ppm

std::unexpected<ConfigError> invalid(std::string message) {
    return std::unexpected{
        ConfigError{.kind = ConfigError::Kind::Invalid, .message = std::move(message)}};
}

/// Parses the whole of @p text as a base-10 unsigned integer: no sign, no spaces, no trailing junk.
template <std::unsigned_integral T>
std::optional<T> parse_uint(std::string_view text) {
    T value{};
    const char* const end = text.data() + text.size();
    const auto [ptr, ec] = std::from_chars(text.data(), end, value);
    if (text.empty() || ec != std::errc{} || ptr != end) {
        return std::nullopt;
    }
    return value;
}

/// Applies one option to @p config. @p value is the option's argument (unused for flags that
/// take none).
std::expected<void, ConfigError> apply(Config& config, std::string_view flag,
                                       std::string_view value) {
    engine::EngineConfig& engine = config.engine;

    if (flag == "--symbol") {
        const auto symbol = core::Symbol::from_string(value);
        if (!symbol) {
            return invalid(std::format("--symbol: expected 1 to {} characters, got '{}'",
                                       core::Symbol::kSize, value));
        }
        engine.symbol = *symbol;
    } else if (flag == "--max-quantity") {
        const auto qty = parse_uint<core::Qty>(value);
        if (!qty || *qty == 0) {
            return invalid(std::format(
                "--max-quantity: expected a whole number in [1, {}], got '{}'",
                std::numeric_limits<core::Qty>::max(), value));
        }
        engine.max_quantity = *qty;
    } else if (flag == "--participation-cap") {
        // A fraction to 6 decimal places, stored as parts per million: 0.15 -> 150'000.
        const auto ppm = core::parse_fixed<std::uint32_t, 6>(value);
        if (!ppm || *ppm > kPpmPerUnit) {
            return invalid(std::format(
                "--participation-cap: expected a fraction in [0, 1] with at most 6 decimal "
                "places, got '{}'",
                value));
        }
        engine.participation_cap_ppm = *ppm;
    } else if (flag == "--vwap-window-ms") {
        const auto ms = parse_uint<std::uint64_t>(value);
        if (!ms || *ms == 0 || *ms > std::numeric_limits<std::uint64_t>::max() / kNsPerMs) {
            return invalid(std::format(
                "--vwap-window-ms: expected a positive whole number of milliseconds, got '{}'",
                value));
        }
        engine.vwap_window_ns = *ms * kNsPerMs;
    } else if (flag == "--band-bps") {
        // Basis points to one decimal place, stored in tenths: 25.5 -> 255.
        const auto tenths = core::parse_fixed<std::uint32_t, 1>(value);
        if (!tenths) {
            return invalid(std::format(
                "--band-bps: expected a non-negative number with at most 1 decimal place, "
                "got '{}'",
                value));
        }
        engine.band_tenth_bps = *tenths;
    } else if (flag == "--md-host" || flag == "--oe-host") {
        if (value.empty()) {
            return invalid(std::format("{}: expected a host, got ''", flag));
        }
        (flag == "--md-host" ? config.md : config.oe).host = std::string{value};
    } else if (flag == "--md-port" || flag == "--oe-port") {
        // 0 asks the kernel for a free port; slipstream prints the one it got.
        const auto port = parse_uint<std::uint16_t>(value);
        if (!port) {
            return invalid(std::format("{}: expected a port in [0, 65535], got '{}'", flag, value));
        }
        (flag == "--md-port" ? config.md : config.oe).port = *port;
    } else if (flag == "--heartbeat-ms") {
        const auto ms = parse_uint<std::uint32_t>(value);
        if (!ms || *ms == 0 || *ms > kMaxHeartbeatMs) {
            return invalid(std::format(
                "--heartbeat-ms: expected a whole number of milliseconds in [1, {}], got '{}'",
                kMaxHeartbeatMs, value));
        }
        config.heartbeat_interval = std::chrono::milliseconds{*ms};
    } else if (flag == "--transport") {
        if (value != "tcp") {
            return invalid(std::format(
                "--transport: only 'tcp' is implemented (udp and grpc are M4), got '{}'", value));
        }
        config.transport = Transport::Tcp;
    } else {
        return invalid(std::format("unknown option '{}'", flag));
    }
    return {};
}

/// True for the options that take a value.
bool takes_value(std::string_view flag) {
    return flag == "--symbol" || flag == "--max-quantity" || flag == "--participation-cap" ||
           flag == "--vwap-window-ms" || flag == "--band-bps" || flag == "--md-host" ||
           flag == "--md-port" || flag == "--oe-host" || flag == "--oe-port" ||
           flag == "--transport" || flag == "--heartbeat-ms";
}

}  // namespace

std::string_view usage() noexcept {
    return R"(usage: slipstream [options]
  --symbol SYM              instrument to trade; others are discarded (default SYNTH1)
  --max-quantity N          ceiling on any single trade (default 500)
  --participation-cap F     fraction in [0,1] (default 0.15)
  --vwap-window-ms N        trailing rolling VWAP window (default 30000)
  --band-bps F              required edge in basis points (default 25.5)
  --md-host H --md-port P   market data listen address (default 127.0.0.1:14200)
  --oe-host H --oe-port P   order entry listen address (default 127.0.0.1:14300)
                            port 0 picks a free port; the one chosen is printed
  --transport tcp           feed transport (default tcp; udp and grpc are M4)
  --heartbeat-ms N          heartbeat the OE client after N ms of silence (default 5000)
  -v, --verbose             print each --symbol quote (ts, L1, VWAP) and trade
  -h, --help                show this message
Options take their value as the next argument or after '=' (--symbol=SYNTH2).
)";
}

std::expected<Config, ConfigError> parse_args(std::span<char* const> args) {
    const auto options = args.subspan(args.empty() ? 0 : 1);

    // Help wins wherever it appears, even after an invalid option.
    for (const char* arg : options) {
        const std::string_view a{arg};
        if (a == "-h" || a == "--help") {
            return std::unexpected(ConfigError{.kind = ConfigError::Kind::HelpRequested,
                                               .message = {}});
        }
    }

    Config config;  // options not given keep their defaults; a repeated option: the last wins
    for (std::size_t i = 0; i < options.size(); ++i) {
        std::string_view flag{options[i]};

        if (flag == "-v" || flag == "--verbose") {
            config.verbose = true;
            continue;
        }

        std::optional<std::string_view> value;
        if (const auto eq = flag.find('='); flag.starts_with("--") && eq != std::string_view::npos) {
            value = flag.substr(eq + 1);
            flag = flag.substr(0, eq);
        }

        if (!takes_value(flag)) {
            return invalid(std::format("unknown option '{}'", flag));
        }
        if (!value) {
            if (i + 1 == options.size()) {
                return invalid(std::format("{}: missing value", flag));
            }
            value = std::string_view{options[++i]};
        }
        if (auto applied = apply(config, flag, *value); !applied) {
            return std::unexpected{std::move(applied.error())};
        }
    }
    return config;
}

}  // namespace slipstream::app
