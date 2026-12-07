#include "engine/engine.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <string_view>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"

namespace {

using slipstream::codec::Aggressor;
using slipstream::codec::Quote;
using slipstream::codec::Trade;
using slipstream::core::Price;
using slipstream::core::Symbol;
using slipstream::engine::Decision;
using slipstream::engine::Engine;
using slipstream::engine::EngineConfig;
using slipstream::engine::EngineStats;
using slipstream::engine::Filter;
using slipstream::engine::RejectReason;
using slipstream::engine::Verdict;

Symbol sym(std::string_view name) {
    return *Symbol::from_string(name);
}

Quote quote(std::string_view symbol, std::uint64_t ts_ns = 0) {
    return Quote{.symbol = sym(symbol),
                 .ts_ns = ts_ns,
                 .bid_qty = 100,
                 .bid_px = Price::from_raw(1'012'300),
                 .ask_qty = 150,
                 .ask_px = Price::from_raw(1'012'500)};
}

Trade trade(std::string_view symbol, std::int64_t id = 0) {
    return Trade{.symbol = sym(symbol),
                 .ts_ns = 0,
                 .qty = 10,
                 .px = Price::from_raw(1'012'400),
                 .aggressor = Aggressor::Buy,
                 .id = id};
}

class EngineFilter : public ::testing::Test {
protected:
    Engine engine{EngineConfig{.symbol = sym("SYNTH1")}};
};

TEST_F(EngineFilter, StartsWithNoCounts) {
    EXPECT_EQ(engine.stats(), EngineStats{});
}

TEST_F(EngineFilter, ConsumesQuotesForItsSymbol) {
    EXPECT_EQ(engine.on_message(quote("SYNTH1")), Filter::Consumed);
    EXPECT_EQ(engine.stats(), (EngineStats{.quotes_consumed = 1}));
}

TEST_F(EngineFilter, DiscardsQuotesForOtherSymbols) {
    EXPECT_EQ(engine.on_message(quote("SYNTH2")), Filter::Discarded);
    EXPECT_EQ(engine.stats(), (EngineStats{.quotes_discarded = 1}));
}

TEST_F(EngineFilter, TradesForItsSymbolAreUndecidedInM2) {
    const Decision decision = engine.on_message(trade("SYNTH1"));
    EXPECT_EQ(decision.verdict, Verdict::Undecided) << "no decision logic until M3";
    EXPECT_EQ(decision.reason, RejectReason::None);
    EXPECT_FALSE(decision.accepted());
    EXPECT_EQ(engine.stats(), (EngineStats{.trades_consumed = 1}));
}

TEST_F(EngineFilter, DiscardsTradesForOtherSymbols) {
    EXPECT_EQ(engine.on_message(trade("SYNTH4")).verdict, Verdict::Discarded);
    EXPECT_EQ(engine.stats(), (EngineStats{.trades_discarded = 1}));
}

TEST_F(EngineFilter, SymbolMustMatchExactly) {
    // Prefixes and case differences are other symbols, not near-misses to accept.
    EXPECT_EQ(engine.on_message(quote("SYNTH")), Filter::Discarded);
    EXPECT_EQ(engine.on_message(quote("SYNTH11")), Filter::Discarded);
    EXPECT_EQ(engine.on_message(quote("synth1")), Filter::Discarded);
}

TEST_F(EngineFilter, MixedSequenceOnlyCountsItsSymbol) {
    // The shape of data/QandT.csv: five symbols interleaved, quotes and trades mixed.
    const char* const symbols[] = {"SYNTH1", "SYNTH2", "SYNTH3", "SYNTH1",
                                   "SYNTH4", "SYNTH5", "SYNTH1", "SYNTH2"};
    std::uint64_t ts = 0;
    for (const char* s : symbols) {
        (void)engine.on_message(quote(s, ++ts));
        (void)engine.on_message(trade(s, static_cast<std::int64_t>(ts)));
    }

    EXPECT_EQ(engine.stats(), (EngineStats{.quotes_consumed = 3,
                                           .quotes_discarded = 5,
                                           .trades_consumed = 3,
                                           .trades_discarded = 5}));
}

TEST(EngineFilterConfig, UsesTheConfiguredSymbol) {
    Engine engine{EngineConfig{.symbol = sym("SYNTH3")}};
    EXPECT_EQ(engine.on_message(quote("SYNTH3")), Filter::Consumed);
    EXPECT_EQ(engine.on_message(quote("SYNTH1")), Filter::Discarded);
}

TEST(Decision, OnlyAcceptedIsAccepted) {
    EXPECT_TRUE(Decision{.verdict = Verdict::Accepted}.accepted());
    EXPECT_FALSE(Decision{.verdict = Verdict::Undecided}.accepted());
    EXPECT_FALSE(Decision{.verdict = Verdict::Discarded}.accepted());
    EXPECT_FALSE((Decision{.verdict = Verdict::Rejected, .reason = RejectReason::Band}.accepted()));
}

TEST(Decision, DefaultsToUndecided) {
    EXPECT_EQ(Decision{}.verdict, Verdict::Undecided);
    EXPECT_EQ(Decision{}.reason, RejectReason::None);
}

}  // namespace
