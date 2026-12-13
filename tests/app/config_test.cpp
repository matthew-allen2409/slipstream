#include "app/config.hpp"

#include <gtest/gtest.h>

#include <array>

namespace {

using slipstream::app::ConfigError;
using slipstream::app::parse_args;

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
}

TEST(ParseArgs, HelpIsRequested) {
    std::array<char*, 2> argv{const_cast<char*>("slipstream"), const_cast<char*>("--help")};
    const auto config = parse_args(argv);
    ASSERT_FALSE(config.has_value());
    EXPECT_EQ(config.error().kind, ConfigError::Kind::HelpRequested);
}

}  // namespace
