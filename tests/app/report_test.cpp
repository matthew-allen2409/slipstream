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
#include "perf/latency_recorder.hpp"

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
using slipstream::perf::LatencySummary;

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

const LatencySummary kNoOrders{};

const SessionEnd kOeClosed{.md = std::nullopt,
                           .oe = Ended{.reason = "peer closed the connection", .clean = true}};

class Report : public ::testing::Test {
protected:
    Engine engine{EngineConfig{.symbol = sym("SYNTH1"), .vwap_window_ns = 30 * kSec}};
};

TEST_F(Report, FullLayout) {
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 1 * kSec, 200, 200'000, 300, 210'000)));
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 2 * kSec, 250, 220'000, 400, 250'000)));
    ASSERT_TRUE(engine.on_message(quote("SYNTH2", 2 * kSec, 1, 1, 1, 1)));
    (void)engine.on_message(trade("SYNTH1"));
    (void)engine.on_message(trade("SYNTH3"));
    (void)engine.on_message(trade("SYNTH3"));

    EXPECT_EQ(format_report(engine, kOeClosed, kNoOrders),
              "=== SLIPSTREAM EXECUTION REPORT ===\n"
              "symbol              SYNTH1\n"
              "ended by            order entry (peer closed the connection)\n"
              "quotes              2 consumed, 1 discarded (other symbols)\n"
              "trades              1 consumed, 2 discarded (other symbols)\n"
              "final bid           250@22.0000\n"
              "final ask           400@25.0000\n"
              "rolling VWAP        22.2231   (2 quotes in the last 30000 ms)\n"
              "tick-to-order       n/a   (no orders sent)\n");
}

TEST_F(Report, NothingReceived) {
    EXPECT_EQ(format_report(engine, kOeClosed, kNoOrders),
              "=== SLIPSTREAM EXECUTION REPORT ===\n"
              "symbol              SYNTH1\n"
              "ended by            order entry (peer closed the connection)\n"
              "quotes              0 consumed, 0 discarded (other symbols)\n"
              "trades              0 consumed, 0 discarded (other symbols)\n"
              "final bid           none\n"
              "final ask           none\n"
              "rolling VWAP        none   (no quotes in the last 30000 ms)\n"
              "tick-to-order       n/a   (no orders sent)\n");
}

TEST_F(Report, OneQuoteIsSingular) {
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 1 * kSec, 1, 100'000, 1, 100'000)));
    EXPECT_NE(format_report(engine, kOeClosed, kNoOrders).find("(1 quote in the last 30000 ms)"),
              std::string::npos);
}

TEST_F(Report, EmptySideIsNone) {
    ASSERT_TRUE(engine.on_message(quote("SYNTH1", 1 * kSec, 0, 0, 150, 1'012'500)));
    const std::string report = format_report(engine, kOeClosed, kNoOrders);
    EXPECT_NE(report.find("final bid           none\n"), std::string::npos) << report;
    EXPECT_NE(report.find("final ask           150@101.2500\n"), std::string::npos) << report;
}

TEST_F(Report, OrderEntryEndedAbnormally) {
    const SessionEnd end{.md = std::nullopt,
                         .oe = Ended{.reason = "connection reset by peer", .clean = false}};
    EXPECT_NE(format_report(engine, end, kNoOrders)
                  .find("ended by            order entry (connection reset "
                        "by peer)\n"),
              std::string::npos);
}

TEST_F(Report, MarketDataFinishedFirst) {
    const SessionEnd end{.md = Ended{.reason = "a", .clean = true},
                         .oe = Ended{.reason = "b", .clean = true}};
    EXPECT_NE(format_report(engine, end, kNoOrders)
                  .find("ended by            order entry (b), after market "
                        "data (a)\n"),
              std::string::npos);
}

TEST_F(Report, TickToOrderInMicroseconds) {
    const LatencySummary latency{.count = 3098,
                                 .dropped = 0,
                                 .min = 900,
                                 .p50 = 1'949,
                                 .p99 = 6'400,
                                 .p999 = 21'750,
                                 .max = 48'012};
    const std::string report = format_report(engine, kOeClosed, latency);
    EXPECT_NE(report.find("tick-to-order p50   1.9 us\n"
                          "tick-to-order p99   6.4 us\n"
                          "tick-to-order p99.9 21.8 us\n"
                          "tick-to-order max   48.0 us\n"
                          "latency samples     3098\n"),
              std::string::npos)
        << report;
    EXPECT_TRUE(report.ends_with("latency samples     3098\n")) << report;
}

TEST_F(Report, TickToOrderShowsDroppedSamples) {
    const LatencySummary latency{
        .count = 10, .dropped = 4, .min = 1, .p50 = 1, .p99 = 1, .p999 = 1, .max = 1};
    EXPECT_NE(format_report(engine, kOeClosed, latency)
                  .find("latency samples     10   (4 more dropped: recorder full)\n"),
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
