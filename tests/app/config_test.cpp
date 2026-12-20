#include "app/config.hpp"

#include <gtest/gtest.h>

#include <array>
#include <chrono>
#include <expected>
#include <initializer_list>
#include <string>
#include <vector>

namespace {

using slipstream::app::ConfigError;
using slipstream::app::Config;
using slipstream::app::parse_args;

// Parses "slipstream" followed by @p options.
std::expected<Config, ConfigError> parse(std::initializer_list<const char*> options) {
    std::vector<char*> argv{const_cast<char*>("slipstream")};
    for (const char* o : options) {
        argv.push_back(const_cast<char*>(o));
    }
    return parse_args(argv);
}

// Expects @p options to be rejected as Invalid, with @p fragment somewhere in the message.
void expect_invalid(std::initializer_list<const char*> options, const std::string& fragment) {
    const auto config = parse(options);
    ASSERT_FALSE(config.has_value()) << "expected '" << fragment << "' to be rejected";
    EXPECT_EQ(config.error().kind, ConfigError::Kind::Invalid);
    EXPECT_NE(config.error().message.find(fragment), std::string::npos) << config.error().message;
}

TEST(ParseArgs, NoOptionsGivesDefaults) {
    std::array<char*, 1> argv{const_cast<char*>("slipstream")};
    const auto config = parse_args(argv);
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->md.host, "127.0.0.1");
    EXPECT_EQ(config->md.port, 14200);
    EXPECT_EQ(config->oe.host, "127.0.0.1");
    EXPECT_EQ(config->oe.port, 14300);
    EXPECT_EQ(config->engine.symbol.view(), "SYNTH1") << "until --symbol is parsed";
    EXPECT_EQ(config->engine.vwap_window_ns, 30'000'000'000U) << "30 s until --vwap-window-ms";
    // The spec's §2.1 example values, so a bare `slipstream` runs without rejecting everything.
    EXPECT_EQ(config->engine.max_quantity, 500U);
    EXPECT_EQ(config->engine.participation_cap_ppm, 150'000U) << "0.15";
    EXPECT_EQ(config->engine.band_tenth_bps, 255U) << "25.5 bps";
    EXPECT_EQ(config->engine.warmup_min_quotes, 10U);
    EXPECT_FALSE(config->verbose);
    EXPECT_EQ(config->heartbeat_interval, std::chrono::seconds{5}) << "the spec's 5 s";
}

TEST(ParseArgs, HeartbeatInterval) {
    const auto config = parse({"--heartbeat-ms", "250"});
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->heartbeat_interval, std::chrono::milliseconds{250});

    const auto longest = parse({"--heartbeat-ms=3600000"});
    ASSERT_TRUE(longest.has_value()) << longest.error().message;
    EXPECT_EQ(longest->heartbeat_interval, std::chrono::hours{1});

    expect_invalid({"--heartbeat-ms", "0"}, "--heartbeat-ms");
    expect_invalid({"--heartbeat-ms", "3600001"}, "--heartbeat-ms");  // keeps poll()'s int
    expect_invalid({"--heartbeat-ms", "1.5"}, "--heartbeat-ms");
    expect_invalid({"--heartbeat-ms", "-1"}, "--heartbeat-ms");
}

TEST(ParseArgs, VerboseLongForm) {
    std::array<char*, 2> argv{const_cast<char*>("slipstream"), const_cast<char*>("--verbose")};
    const auto config = parse_args(argv);
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_TRUE(config->verbose);
    EXPECT_EQ(config->md.port, 14200) << "other options keep their defaults";
}

TEST(ParseArgs, VerboseShortForm) {
    std::array<char*, 2> argv{const_cast<char*>("slipstream"), const_cast<char*>("-v")};
    const auto config = parse_args(argv);
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_TRUE(config->verbose);
}

TEST(ParseArgs, UnknownOptionIsInvalid) {
    std::array<char*, 3> argv{const_cast<char*>("slipstream"), const_cast<char*>("--verbose"),
                              const_cast<char*>("--bogus")};
    const auto config = parse_args(argv);
    ASSERT_FALSE(config.has_value());
    EXPECT_EQ(config.error().kind, ConfigError::Kind::Invalid);
    EXPECT_NE(config.error().message.find("--bogus"), std::string::npos) << config.error().message;
}

TEST(ParseArgs, HelpIsRequested) {
    std::array<char*, 2> argv{const_cast<char*>("slipstream"), const_cast<char*>("--help")};
    const auto config = parse_args(argv);
    ASSERT_FALSE(config.has_value());
    EXPECT_EQ(config.error().kind, ConfigError::Kind::HelpRequested);
}

TEST(ParseArgs, EveryOption) {
    const auto config = parse({"--symbol", "SYNTH4", "--max-quantity", "500",
                               "--participation-cap", "0.15", "--vwap-window-ms", "30000",
                               "--band-bps", "25.5", "--md-host", "0.0.0.0", "--md-port", "15200",
                               "--oe-host", "localhost", "--oe-port", "15300", "--transport", "tcp",
                               "--verbose"});
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->engine.symbol.view(), "SYNTH4");
    EXPECT_EQ(config->engine.max_quantity, 500U);
    EXPECT_EQ(config->engine.participation_cap_ppm, 150'000U);
    EXPECT_EQ(config->engine.vwap_window_ns, 30'000'000'000U);
    EXPECT_EQ(config->engine.band_tenth_bps, 255U);
    EXPECT_EQ(config->md.host, "0.0.0.0");
    EXPECT_EQ(config->md.port, 15200);
    EXPECT_EQ(config->oe.host, "localhost");
    EXPECT_EQ(config->oe.port, 15300);
    EXPECT_TRUE(config->verbose);
}

TEST(ParseArgs, EqualsForm) {
    const auto config = parse({"--symbol=SYNTH2", "--vwap-window-ms=250", "--md-port=0"});
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->engine.symbol.view(), "SYNTH2");
    EXPECT_EQ(config->engine.vwap_window_ns, 250'000'000U);
    EXPECT_EQ(config->md.port, 0) << "0: let the kernel pick";
}

TEST(ParseArgs, LastRepeatWins) {
    const auto config = parse({"--symbol", "SYNTH2", "--symbol", "SYNTH3"});
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->engine.symbol.view(), "SYNTH3");
}

TEST(ParseArgs, DecimalsBecomeIntegersExactly) {
    // Values a double would get wrong (0.29 * 1e6 = 289999.99...) must come out exact.
    const auto config = parse({"--participation-cap", "0.29", "--band-bps", "0.3"});
    ASSERT_TRUE(config.has_value()) << config.error().message;
    EXPECT_EQ(config->engine.participation_cap_ppm, 290'000U);
    EXPECT_EQ(config->engine.band_tenth_bps, 3U);
}

TEST(ParseArgs, ParticipationCapBounds) {
    EXPECT_EQ(parse({"--participation-cap", "0"})->engine.participation_cap_ppm, 0U);
    EXPECT_EQ(parse({"--participation-cap", "1"})->engine.participation_cap_ppm, 1'000'000U);
    EXPECT_EQ(parse({"--participation-cap", "1.000000"})->engine.participation_cap_ppm, 1'000'000U);
    expect_invalid({"--participation-cap", "1.000001"}, "--participation-cap");
    expect_invalid({"--participation-cap", "-0.1"}, "--participation-cap");
    expect_invalid({"--participation-cap", "0.1234567"}, "--participation-cap");
}

TEST(ParseArgs, BadValuesAreInvalid) {
    expect_invalid({"--symbol", ""}, "--symbol");
    expect_invalid({"--symbol", "THIRTEENCHARS"}, "--symbol");
    expect_invalid({"--max-quantity", "0"}, "--max-quantity");
    expect_invalid({"--max-quantity", "-5"}, "--max-quantity");
    expect_invalid({"--max-quantity", "4294967296"}, "--max-quantity");
    expect_invalid({"--max-quantity", "12abc"}, "--max-quantity");
    expect_invalid({"--vwap-window-ms", "0"}, "--vwap-window-ms");
    expect_invalid({"--vwap-window-ms", "1.5"}, "--vwap-window-ms");
    expect_invalid({"--vwap-window-ms", "18446744073710"}, "--vwap-window-ms");
    expect_invalid({"--band-bps", "25.55"}, "--band-bps");
    expect_invalid({"--band-bps", "-1"}, "--band-bps");
    expect_invalid({"--md-port", "65536"}, "--md-port");
    expect_invalid({"--oe-port", "http"}, "--oe-port");
    expect_invalid({"--md-host", ""}, "--md-host");
    expect_invalid({"--transport", "udp"}, "--transport");
}

TEST(ParseArgs, MissingValueIsInvalid) {
    expect_invalid({"--symbol"}, "--symbol: missing value");
}

TEST(ParseArgs, HelpWinsAnywhere) {
    const auto config = parse({"--bogus", "--help"});
    ASSERT_FALSE(config.has_value());
    EXPECT_EQ(config.error().kind, ConfigError::Kind::HelpRequested);
}

}  // namespace
