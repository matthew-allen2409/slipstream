#include "app/report.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

#include "app/session_end.hpp"
#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"
#include "engine/engine.hpp"

namespace {

using slipstream::app::Ended;
using slipstream::app::format_report;
using slipstream::app::SessionEnd;
using slipstream::codec::Aggressor;
using slipstream::codec::Quote;
using slipstream::codec::Trade;
using slipstream::core::Price;
using slipstream::core::Qty;
using slipstream::core::Symbol;
using slipstream::engine::Engine;
using slipstream::engine::EngineConfig;

constexpr std::uint64_t kSec = 1'000'000'000;

Symbol sym(std::string_view name) {
    return *Symbol::from_string(name);
}

Quote quote(std::string_view symbol, std::uint64_t ts_ns, Qty bid_qty, std::int64_t bid_px,
            Qty ask_qty, std::int64_t ask_px) {
    return Quote{.symbol = sym(symbol),
                 .ts_ns = ts_ns,
                 .bid_qty = bid_qty,
                 .bid_px = Price::from_raw(bid_px),
                 .ask_qty = ask_qty,
                 .ask_px = Price::from_raw(ask_px)};
}

Trade trade(std::string_view symbol) {
    return Trade{.symbol = sym(symbol),
                 .ts_ns = 0,
                 .qty = 10,
                 .px = Price::from_raw(1'012'400),
                 .aggressor = Aggressor::Buy,
                 .id = 1};
}

const SessionEnd kOeClosed{.md = std::nullopt,
                           .oe = Ended{.reason = "peer closed the connection", .clean = true}};

class Report : public ::testing::Test {
protected:
    Engine engine{EngineConfig{.symbol = sym("SYNTH1"), .vwap_window_ns = 30 * kSec}};
};

TEST_F(Report, FullLayout) {
    // The spec's worked example: VWAP 22.2231.
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 1 * kSec, 200, 200'000, 300, 210'000)));
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 2 * kSec, 250, 220'000, 400, 250'000)));
    ASSERT_TRUE(engine.on_message(quote("SYNTH2", 2 * kSec, 1, 1, 1, 1)));
    (void)engine.on_message(trade("SYNTH1"));
    (void)engine.on_message(trade("SYNTH3"));
    (void)engine.on_message(trade("SYNTH3"));

    EXPECT_EQ(format_report(engine, kOeClosed),
              "=== SLIPSTREAM EXECUTION REPORT ===\n"
              "symbol              SYNTH1\n"
              "ended by            order entry (peer closed the connection)\n"
              "quotes              2 consumed, 1 discarded (other symbols)\n"
              "trades              1 consumed, 2 discarded (other symbols)\n"
              "final bid           250@22.0000\n"
              "final ask           400@25.0000\n"
              "rolling VWAP        22.2231   (2 quotes in the last 30000 ms)\n");
}

TEST_F(Report, NothingReceived) {
    EXPECT_EQ(format_report(engine, kOeClosed),
              "=== SLIPSTREAM EXECUTION REPORT ===\n"
              "symbol              SYNTH1\n"
              "ended by            order entry (peer closed the connection)\n"
              "quotes              0 consumed, 0 discarded (other symbols)\n"
              "trades              0 consumed, 0 discarded (other symbols)\n"
              "final bid           none\n"
              "final ask           none\n"
              "rolling VWAP        none   (no quotes in the last 30000 ms)\n");
}

TEST_F(Report, OneQuoteIsSingular) {
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 1 * kSec, 1, 100'000, 1, 100'000)));
    EXPECT_NE(format_report(engine, kOeClosed).find("(1 quote in the last 30000 ms)"),
              std::string::npos);
}

TEST_F(Report, EmptySideIsNone) {
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 1 * kSec, 0, 0, 150, 1'012'500)));
    const std::string report = format_report(engine, kOeClosed);
    EXPECT_NE(report.find("final bid           none\n"), std::string::npos) << report;
    EXPECT_NE(report.find("final ask           150@101.2500\n"), std::string::npos) << report;
}

TEST_F(Report, OrderEntryEndedAbnormally) {
    const SessionEnd end{.md = std::nullopt,
                         .oe = Ended{.reason = "connection reset by peer", .clean = false}};
    EXPECT_NE(format_report(engine, end).find("ended by            order entry (connection reset "
                                              "by peer)\n"),
              std::string::npos);
}

TEST_F(Report, MarketDataFinishedFirst) {
    // The usual end of a replay: MD runs out of quotes, OE keeps going until its last trade.
    const SessionEnd end{.md = Ended{.reason = "a", .clean = true},
                         .oe = Ended{.reason = "b", .clean = true}};
    EXPECT_NE(format_report(engine, end).find("ended by            order entry (b), after market "
                                              "data (a)\n"),
              std::string::npos);
}

TEST(SessionEnd, CleanOnlyIfEveryEndWasClean) {
    EXPECT_TRUE(kOeClosed.clean());
    EXPECT_FALSE(
        (SessionEnd{.md = std::nullopt, .oe = Ended{.reason = "reset", .clean = false}}.clean()));
    EXPECT_FALSE((SessionEnd{.md = Ended{.reason = "eof", .clean = true},
                             .oe = Ended{.reason = "reset", .clean = false}}
                      .clean()));
    EXPECT_TRUE((SessionEnd{.md = Ended{.reason = "eof", .clean = true},
                            .oe = Ended{.reason = "eof", .clean = true}}
                     .clean()));
}

}  // namespace
