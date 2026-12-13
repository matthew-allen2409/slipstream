#include "engine/engine.hpp"

#include <gtest/gtest.h>

#include <cstddef>
#include <cstdint>
#include <optional>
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
using slipstream::engine::EngineError;
using slipstream::engine::EngineStats;
using slipstream::engine::Filter;
using slipstream::engine::Level;
using slipstream::engine::RejectReason;
using slipstream::engine::Verdict;
using slipstream::engine::kVwapWindowCapacity;

constexpr std::uint64_t kSec = 1'000'000'000;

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

TEST_F(EngineFilter, StartsWithAnEmptyBook) {
    EXPECT_TRUE(engine.book().empty());
}

TEST_F(EngineFilter, QuoteForItsSymbolUpdatesTheBook) {
    (void)engine.on_message(quote("SYNTH1"));
    EXPECT_EQ(engine.book().bid(), (Level{.px = Price::from_raw(1'012'300), .qty = 100}));
    EXPECT_EQ(engine.book().ask(), (Level{.px = Price::from_raw(1'012'500), .qty = 150}));
}

TEST_F(EngineFilter, QuoteForAnotherSymbolLeavesTheBookAlone) {
    (void)engine.on_message(quote("SYNTH1"));
    Quote other = quote("SYNTH2");
    other.bid_qty = 0;  // would empty the bid if it got through
    other.ask_px = Price::from_raw(9'999'900);
    (void)engine.on_message(other);

    EXPECT_EQ(engine.book().bid(), (Level{.px = Price::from_raw(1'012'300), .qty = 100}));
    EXPECT_EQ(engine.book().ask(), (Level{.px = Price::from_raw(1'012'500), .qty = 150}));
}

TEST_F(EngineFilter, TradesLeaveTheBookAlone) {
    (void)engine.on_message(trade("SYNTH1"));
    EXPECT_TRUE(engine.book().empty());
}

// --- rolling VWAP ------------------------------------------------------------------------------

class EngineVwap : public ::testing::Test {
protected:
    Engine engine{EngineConfig{.symbol = sym("SYNTH1"), .vwap_window_ns = 30 * kSec}};
};

TEST_F(EngineVwap, StartsWithNoVwap) {
    EXPECT_EQ(engine.vwap(), std::nullopt);
    EXPECT_EQ(engine.vwap_window().count(), 0U);
    EXPECT_EQ(engine.vwap_window().window_ns(), 30 * kSec) << "from the config";
}

TEST_F(EngineVwap, QuoteForItsSymbolUpdatesTheVwap) {
    // (100 × 101.23 + 150 × 101.25) / 250 = 101.242
    ASSERT_EQ(engine.on_message(quote("SYNTH1", 1 * kSec)), Filter::Consumed);
    EXPECT_EQ(engine.vwap(), Price::from_raw(1'012'420));
    EXPECT_EQ(engine.vwap_window().count(), 1U);
}

TEST_F(EngineVwap, QuoteForAnotherSymbolLeavesTheVwapAlone) {
    ASSERT_EQ(engine.on_message(quote("SYNTH1", 1 * kSec)), Filter::Consumed);
    Quote other = quote("SYNTH2", 2 * kSec);
    other.bid_px = Price::from_raw(9'999'900);
    other.ask_px = Price::from_raw(9'999'900);
    ASSERT_EQ(engine.on_message(other), Filter::Discarded);

    EXPECT_EQ(engine.vwap(), Price::from_raw(1'012'420));
    EXPECT_EQ(engine.vwap_window().count(), 1U);
}

TEST_F(EngineVwap, OtherSymbolsDoNotMoveTime) {
    // A SYNTH2 quote far in the future must not evict SYNTH1's window: feed time is the time
    // of the latest --symbol quote (Assumption 14).
    ASSERT_EQ(engine.on_message(quote("SYNTH1", 1 * kSec)), Filter::Consumed);
    ASSERT_EQ(engine.on_message(quote("SYNTH2", 3'600 * kSec)), Filter::Discarded);
    ASSERT_EQ(engine.on_message(quote("SYNTH1", 2 * kSec)), Filter::Consumed);
    EXPECT_EQ(engine.vwap_window().count(), 2U);
}

TEST_F(EngineVwap, UsesTheConfiguredWindow) {
    ASSERT_EQ(engine.on_message(quote("SYNTH1", 1 * kSec)), Filter::Consumed);
    ASSERT_EQ(engine.on_message(quote("SYNTH1", 31 * kSec)), Filter::Consumed);
    EXPECT_EQ(engine.vwap_window().count(), 1U) << "the 1 s quote is exactly 30 s old: expired";
}

TEST_F(EngineVwap, QuoteWithBothSidesEmptyIsConsumedButAddsNoVwap) {
    ASSERT_EQ(engine.on_message(quote("SYNTH1", 1 * kSec)), Filter::Consumed);
    Quote cancel = quote("SYNTH1", 2 * kSec);
    cancel.bid_qty = 0;
    cancel.ask_qty = 0;

    EXPECT_EQ(engine.on_message(cancel), Filter::Consumed) << "it is for --symbol";
    EXPECT_TRUE(engine.book().empty());
    EXPECT_EQ(engine.vwap(), Price::from_raw(1'012'420)) << "the window keeps its quote";
}

TEST_F(EngineVwap, TradesDoNotEnterTheVwap) {
    (void)engine.on_message(trade("SYNTH1"));
    EXPECT_EQ(engine.vwap(), std::nullopt);
}

TEST_F(EngineVwap, WindowOverflowIsReported) {
    // Fill the window with quotes that are all in it (same timestamp), then one more.
    for (std::size_t i = 0; i < kVwapWindowCapacity; ++i) {
        ASSERT_EQ(engine.on_message(quote("SYNTH1", 1 * kSec)), Filter::Consumed) << i;
    }
    const auto overflow = engine.on_message(quote("SYNTH1", 1 * kSec));
    ASSERT_FALSE(overflow.has_value());
    EXPECT_EQ(overflow.error(), EngineError::VwapWindowOverflow);
    EXPECT_EQ(engine.vwap_window().count(), kVwapWindowCapacity);
}

TEST_F(EngineVwap, OtherSymbolsCannotOverflowTheWindow) {
    for (std::size_t i = 0; i < 2 * kVwapWindowCapacity; ++i) {
        ASSERT_EQ(engine.on_message(quote("SYNTH2", 1 * kSec)), Filter::Discarded) << i;
    }
    EXPECT_EQ(engine.vwap_window().count(), 0U);
}

TEST(EngineError, HasADescription) {
    EXPECT_FALSE(to_string(EngineError::VwapWindowOverflow).empty());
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
