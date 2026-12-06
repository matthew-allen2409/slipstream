#include "client_args.hpp"

#include <gtest/gtest.h>

#include <string>
#include <vector>

namespace {

using slipstream::replay::ClientArgsError;
using slipstream::replay::ClientOptions;
using slipstream::replay::parse_client_args;

/// @brief Owns argv strings so tests can build `char*` arrays from literals.
struct Argv {
    explicit Argv(std::vector<std::string> args) : storage(std::move(args)) {
        storage.insert(storage.begin(), "md_client");
        for (auto& s : storage) {
            ptrs.push_back(s.data());
        }
    }
    std::vector<std::string> storage;
    std::vector<char*> ptrs;
};

auto parse(std::vector<std::string> args) {
    Argv argv{std::move(args)};
    return parse_client_args(argv.ptrs);
}

TEST(ClientArgs, NoArgumentsGivesDefaults) {
    const auto opts = parse({});
    ASSERT_TRUE(opts.has_value());
    const ClientOptions defaults{};
    EXPECT_EQ(opts->csv_path, defaults.csv_path);
    EXPECT_EQ(opts->host, defaults.host);
    EXPECT_EQ(opts->port, defaults.port);
}

TEST(ClientArgs, EmptySpanGivesDefaults) {
    EXPECT_TRUE(parse_client_args({}).has_value());
}

TEST(ClientArgs, ParsesAllFlags) {
    const auto opts =
        parse({"--csv", "data/QandT_30s.csv", "--host", "10.0.0.1", "--port", "14200"});
    ASSERT_TRUE(opts.has_value());
    EXPECT_EQ(opts->csv_path, "data/QandT_30s.csv");
    EXPECT_EQ(opts->host, "10.0.0.1");
    EXPECT_EQ(opts->port, 14200);
}

TEST(ClientArgs, RepeatedFlagKeepsLastValue) {
    const auto opts = parse({"--csv", "a.csv", "--csv", "b.csv"});
    ASSERT_TRUE(opts.has_value());
    EXPECT_EQ(opts->csv_path, "b.csv");
}

TEST(ClientArgs, HelpIsReported) {
    for (const char* flag : {"-h", "--help"}) {
        const auto opts = parse({flag});
        ASSERT_FALSE(opts.has_value()) << flag;
        EXPECT_EQ(opts.error().kind, ClientArgsError::Kind::HelpRequested) << flag;
    }
}

TEST(ClientArgs, HelpWinsOverInvalidArguments) {
    const auto opts = parse({"--bogus", "--port", "nope", "--help"});
    ASSERT_FALSE(opts.has_value());
    EXPECT_EQ(opts.error().kind, ClientArgsError::Kind::HelpRequested);
}

TEST(ClientArgs, RejectsUnknownFlag) {
    const auto opts = parse({"--speed", "2"});
    ASSERT_FALSE(opts.has_value());
    EXPECT_EQ(opts.error().kind, ClientArgsError::Kind::Invalid);
    EXPECT_NE(opts.error().message.find("--speed"), std::string::npos);
}

TEST(ClientArgs, RejectsMissingValue) {
    for (const char* flag : {"--csv", "--host", "--port"}) {
        const auto opts = parse({flag});
        ASSERT_FALSE(opts.has_value()) << flag;
        EXPECT_EQ(opts.error().kind, ClientArgsError::Kind::Invalid) << flag;
        EXPECT_NE(opts.error().message.find(flag), std::string::npos) << flag;
    }
}

TEST(ClientArgs, PortBoundsAccepted) {
    EXPECT_EQ(parse({"--port", "1"})->port, 1);
    EXPECT_EQ(parse({"--port", "65535"})->port, 65535);
}

TEST(ClientArgs, RejectsBadPorts) {
    for (const char* port : {"0", "65536", "-1", "abc", "12x", "", " 80", "+80"}) {
        const auto opts = parse({"--port", port});
        ASSERT_FALSE(opts.has_value()) << "'" << port << "'";
        EXPECT_EQ(opts.error().kind, ClientArgsError::Kind::Invalid) << "'" << port << "'";
    }
}

}  // namespace
