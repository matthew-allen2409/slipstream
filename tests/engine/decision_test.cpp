// Decision-table tests for Engine::on_message(const Trade&): the M3 gates (m3_tickets.md #9).
//
// Written ahead of the implementation from README Assumptions 3, 4 and 18-24, so they are the
// spec the gates are built against. Every test feeds quotes and trades through the public API
// only: no sockets, no clock.

#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <random>
#include <string_view>
#include <vector>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/int128.hpp"
#include "core/symbol.hpp"
#include "engine/decision.hpp"
#include "engine/engine.hpp"

namespace {

using slipstream::codec::Aggressor;
using slipstream::codec::Quote;
using slipstream::codec::Trade;
using slipstream::core::i128;
using slipstream::core::Price;
using slipstream::core::Qty;
using slipstream::core::Symbol;
using slipstream::engine::Decision;
using slipstream::engine::Engine;
using slipstream::engine::EngineConfig;
using slipstream::engine::Filter;
using slipstream::engine::RejectReason;
using slipstream::engine::Verdict;

constexpr std::uint64_t kSec = 1'000'000'000;
constexpr std::uint64_t kMs = 1'000'000;
constexpr std::uint64_t kT0 = 34'200 * kSec;  // 09:30:00, like the real feed
constexpr std::uint64_t kWindow = 30 * kSec;

constexpr std::int64_t kFlatPx = 990'000;  // 99.0000

Symbol sym(std::string_view name) {
    return *Symbol::from_string(name);
}

Quote two_sided(std::uint64_t ts, std::int64_t bid, Qty bid_qty, std::int64_t ask, Qty ask_qty,
                std::string_view symbol = "SYNTH1") {
    return Quote{.symbol = sym(symbol),
                 .ts_ns = ts,
                 .bid_qty = bid_qty,
                 .bid_px = Price::from_raw(bid),
                 .ask_qty = ask_qty,
                 .ask_px = Price::from_raw(ask)};
}

/// Only an ask: the quote's VWAP is the ask price, so a run of these at one price is a market
/// whose VWAP equals its ask, and a buy at that price passes a zero band exactly.
Quote ask_only(std::uint64_t ts, std::int64_t ask = kFlatPx, Qty qty = 100) {
    return two_sided(ts, 0, 0, ask, qty);
}

Quote bid_only(std::uint64_t ts, std::int64_t bid, Qty qty = 100) {
    return two_sided(ts, bid, qty, 0, 0);
}

Trade trade(std::uint64_t ts, Aggressor side, Qty qty, std::int64_t px,
            std::string_view symbol = "SYNTH1") {
    static std::int64_t next_id = 1;
    return Trade{.symbol = sym(symbol),
                 .ts_ns = ts,
                 .qty = qty,
                 .px = Price::from_raw(px),
                 .aggressor = side,
                 .id = next_id++};
}

Trade buy(std::uint64_t ts, Qty qty = 10, std::int64_t px = kFlatPx) {
    return trade(ts, Aggressor::Buy, qty, px);
}

Trade sell(std::uint64_t ts, Qty qty = 10, std::int64_t px = kFlatPx) {
    return trade(ts, Aggressor::Sell, qty, px);
}

constexpr Decision kAccepted{.verdict = Verdict::Accepted, .reason = RejectReason::None};

constexpr Decision rejected(RejectReason reason) {
    return Decision{.verdict = Verdict::Rejected, .reason = reason};
}

/// SYNTH1, max 500, cap 15%, 30 s window, zero band, 10-quote floor.
EngineConfig base_config() {
    return EngineConfig{.symbol = sym("SYNTH1"),
                        .max_quantity = 500,
                        .participation_cap_ppm = 150'000,
                        .vwap_window_ns = kWindow,
                        .band_tenth_bps = 0,
                        .warmup_min_quotes = 10};
}

/// Feeds ask-only quotes at @p px every @p step from @p from to @p to inclusive.
void feed(Engine& engine, std::uint64_t from, std::uint64_t to, Qty qty = 100,
          std::int64_t px = kFlatPx, std::uint64_t step = kSec) {
    for (std::uint64_t ts = from; ts <= to; ts += step) {
        ASSERT_EQ(engine.on_message(ask_only(ts, px, qty)), Filter::Consumed) << ts;
    }
}

// The "flat market" most tests start from: one ask-only quote per second, 99.00 × 100, from
// kT0 to kT0 + 40 s. At kTrade the window (kT0 + 10 s, kT0 + 40 s] holds 30 quotes, VWAP is
// 99.00 = the ask, market volume is 3,000, so 15% participation allows 450.
constexpr std::uint64_t kTrade = kT0 + 40 * kSec;

class Gates : public ::testing::Test {
protected:
    void SetUp() override { feed(engine, kT0, kTrade); }

    Engine engine{base_config()};
};

TEST_F(Gates, FlatMarketBuyIsAccepted) {
    EXPECT_EQ(engine.on_message(buy(kTrade)), kAccepted)
        << "the baseline every other Gates test perturbs";
}

TEST_F(Gates, RejectedTradesAreStillConsumed) {
    engine.halt();
    (void)engine.on_message(buy(kTrade));
    EXPECT_EQ(engine.stats().trades_consumed, 1U);
}

TEST_F(Gates, OtherSymbolsAreDiscardedNotRejected) {
    const Decision decision = engine.on_message(trade(kTrade, Aggressor::Buy, 10, kFlatPx, "SYNTH2"));
    EXPECT_EQ(decision.verdict, Verdict::Discarded);
    EXPECT_EQ(decision.reason, RejectReason::None);
}

// --- warm-up (Assumption 18) --------------------------------------------------------------------

TEST(WarmUp, NoQuotesYet) {
    Engine engine{base_config()};
    EXPECT_EQ(engine.on_message(buy(kT0)), rejected(RejectReason::WarmUp));
}

TEST(WarmUp, PlentyOfQuotesButLessThanOneWindow) {
    Engine engine{base_config()};
    feed(engine, kT0, kT0 + 20 * kSec);  // 21 quotes in 20 s
    EXPECT_EQ(engine.on_message(buy(kT0 + 20 * kSec)), rejected(RejectReason::WarmUp));
}

TEST(WarmUp, OpensExactlyOneWindowAfterTheFirstQuote) {
    Engine engine{base_config()};
    feed(engine, kT0, kT0 + 29 * kSec);
    EXPECT_EQ(engine.on_message(buy(kT0 + kWindow - 1)), rejected(RejectReason::WarmUp))
        << "1 ns short of a full window";
    EXPECT_EQ(engine.on_message(buy(kT0 + kWindow)), kAccepted) << "now − first ≥ window";
}

TEST(WarmUp, CountsFromTheFirstQuoteForItsSymbol) {
    Engine engine{base_config()};
    ASSERT_EQ(engine.on_message(two_sided(kT0, kFlatPx, 100, kFlatPx, 100, "SYNTH2")),
              Filter::Discarded);
    feed(engine, kT0 + 20 * kSec, kT0 + 40 * kSec);
    EXPECT_EQ(engine.on_message(buy(kT0 + 40 * kSec)), rejected(RejectReason::WarmUp))
        << "SYNTH1 has only 20 s of history; SYNTH2's earlier quote doesn't count";
}

// --- quote floor (Assumption 18) ----------------------------------------------------------------

TEST(QuoteFloor, NineQuotesInTheWindowAfterWarmUp) {
    Engine engine{base_config()};
    feed(engine, kT0, kT0);                           // warm-up anchor, expired by the trade
    feed(engine, kT0 + 25 * kSec, kT0 + 33 * kSec);  // 9 quotes
    EXPECT_EQ(engine.on_message(buy(kT0 + 33 * kSec)), rejected(RejectReason::ThinWindow));
}

TEST(QuoteFloor, TenQuotesInTheWindowIsEnough) {
    Engine engine{base_config()};
    feed(engine, kT0, kT0);
    feed(engine, kT0 + 24 * kSec, kT0 + 33 * kSec);  // 10 quotes
    EXPECT_EQ(engine.on_message(buy(kT0 + 33 * kSec)), kAccepted);
}

TEST(QuoteFloor, QuotesWithBothSidesEmptyDoNotCount) {
    Engine engine{base_config()};
    feed(engine, kT0, kT0);
    feed(engine, kT0 + 24 * kSec, kT0 + 32 * kSec);  // 9 quotes
    ASSERT_EQ(engine.on_message(two_sided(kT0 + 32 * kSec + 500 * kMs, 0, 0, 0, 0)),
              Filter::Consumed);  // not in the window (Assumption 15)
    feed(engine, kT0 + 33 * kSec, kT0 + 33 * kSec);  // 10th real quote, restores the ask
    EXPECT_EQ(engine.on_message(buy(kT0 + 33 * kSec)), kAccepted) << "10 real quotes";

    Engine thin{base_config()};
    feed(thin, kT0, kT0);
    feed(thin, kT0 + 25 * kSec, kT0 + 32 * kSec);  // 8 quotes
    ASSERT_EQ(thin.on_message(two_sided(kT0 + 32 * kSec + 500 * kMs, 0, 0, 0, 0)),
              Filter::Consumed);
    feed(thin, kT0 + 33 * kSec, kT0 + 33 * kSec);
    EXPECT_EQ(thin.on_message(buy(kT0 + 33 * kSec)), rejected(RejectReason::ThinWindow))
        << "9 real quotes plus an empty one";
}

TEST_F(Gates, QuietSpellThinsTheWindowAgain) {
    ASSERT_EQ(engine.on_message(buy(kTrade)), kAccepted);
    // No quotes for 21 s. The trade moves "now" (Assumption 19): the window (kT0 + 31 s,
    // kT0 + 61 s] holds kT0 + 32 s ... kT0 + 40 s, 9 quotes.
    EXPECT_EQ(engine.on_message(buy(kT0 + 61 * kSec)), rejected(RejectReason::ThinWindow))
        << "the floor applies to every trade, not only at startup";
}

TEST_F(Gates, LongSilenceLeavesNoVwapToTradeOn) {
    EXPECT_EQ(engine.on_message(buy(kT0 + 100 * kSec)), rejected(RejectReason::ThinWindow))
        << "every quote is stale by now: never act on the last VWAP seen";
}

// --- "now" at decision time (Assumption 19) -----------------------------------------------------

TEST_F(Gates, TradeStampedBeforeTheLatestQuoteIsJudgedOnCurrentState) {
    EXPECT_EQ(engine.on_message(buy(kTrade - 500 * kMs)), kAccepted)
        << "MD and OE are separate streams; time doesn't move backwards";
}

TEST_F(Gates, OtherSymbolsTradesDoNotMoveTime) {
    (void)engine.on_message(trade(kT0 + 3'600 * kSec, Aggressor::Buy, 10, kFlatPx, "SYNTH2"));
    EXPECT_EQ(engine.on_message(buy(kTrade)), kAccepted)
        << "a SYNTH2 trade an hour ahead must not empty SYNTH1's window";
}

// --- HALT (Assumption 24) -----------------------------------------------------------------------

TEST(Halt, EngineStartsOpen) {
    const Engine engine{base_config()};
    EXPECT_FALSE(engine.halted());
}

TEST_F(Gates, HaltRejectsAndOpenResumes) {
    engine.halt();
    EXPECT_TRUE(engine.halted());
    EXPECT_EQ(engine.on_message(buy(kTrade)), rejected(RejectReason::Halted));
    engine.open();
    EXPECT_FALSE(engine.halted());
    EXPECT_EQ(engine.on_message(buy(kTrade)), kAccepted);
}

TEST_F(Gates, QuotesStillMoveTheVwapWhileHalted) {
    engine.halt();
    const auto before = engine.vwap();
    feed(engine, kTrade + kSec, kTrade + 5 * kSec, 100, kFlatPx + 1'000);
    EXPECT_NE(engine.vwap(), before);
}

TEST_F(Gates, HaltedTradesDoNotCountTowardParticipation) {
    engine.halt();
    ASSERT_EQ(engine.on_message(buy(kTrade, 450)), rejected(RejectReason::Halted));
    engine.open();
    EXPECT_EQ(engine.on_message(buy(kTrade, 450)), kAccepted) << "the full 15% is still free";
}

// --- side and book (Assumptions 20, 22) ---------------------------------------------------------

TEST_F(Gates, UnknownAggressorIsRejected) {
    EXPECT_EQ(engine.on_message(trade(kTrade, Aggressor::Unknown, 10, kFlatPx)),
              rejected(RejectReason::BadSide));
}

TEST_F(Gates, SellWithNoBidIsRejected) {
    EXPECT_EQ(engine.on_message(sell(kTrade)), rejected(RejectReason::NoBook))
        << "the flat market only has asks";
}

TEST_F(Gates, BuyWithNoAskIsRejected) {
    ASSERT_EQ(engine.on_message(bid_only(kTrade, kFlatPx)), Filter::Consumed);
    EXPECT_EQ(engine.on_message(buy(kTrade)), rejected(RejectReason::NoBook));
}

TEST_F(Gates, BuyAfterBothSidesCancelledIsRejected) {
    ASSERT_EQ(engine.on_message(two_sided(kTrade, 0, 0, 0, 0)), Filter::Consumed);
    EXPECT_EQ(engine.on_message(buy(kTrade)), rejected(RejectReason::NoBook))
        << "the window still has 30 quotes; the book is empty";
}

// --- max quantity (Assumption 21) ---------------------------------------------------------------

TEST(MaxQuantity, AtTheCeilingIsAcceptedAboveIsRejected) {
    EngineConfig config = base_config();
    config.participation_cap_ppm = 1'000'000;  // keep participation out of the way
    Engine engine{config};
    feed(engine, kT0, kTrade);
    EXPECT_EQ(engine.on_message(buy(kTrade, 501)), rejected(RejectReason::MaxQuantity))
        << "rejected, not clipped to 500";
    EXPECT_EQ(engine.on_message(buy(kTrade, 500)), kAccepted);
}

// --- band (Assumption 20) -----------------------------------------------------------------------
//
// Exact edges need an exact VWAP. Band = 1% (1,000 tenths of a bp). The window at the trade holds
// 99 background quotes whose per-quote VWAP is the same, plus one one-sided probe quote that sets
// the L1 side being tested. Choosing the numbers so the mean lands on 99.0000 exactly:
//   buy:  99 × 99.0100 + ask 98.0100 = 9,900.0000 → V = 99.0000, and 98.01 = 99 × (1 − 1%)
//   sell: 99 × 98.9900 + bid 99.9900 = 9,900.0000 → V = 99.0000, and 99.99 = 99 × (1 + 1%)

constexpr std::int64_t kBandV = 990'000;
constexpr std::int64_t kBuyEdgeAsk = 980'100;
constexpr std::int64_t kSellEdgeBid = 999'900;
constexpr std::uint64_t kBandTrade = kT0 + 60 * kSec;

EngineConfig band_config() {
    EngineConfig config = base_config();
    config.band_tenth_bps = 1'000;
    config.participation_cap_ppm = 1'000'000;
    return config;
}

/// Warm-up anchor at kT0 (expired by kBandTrade), 99 background quotes from kT0 + 31 s every
/// 250 ms, then @p probe at kT0 + 56 s. The window at kBandTrade is (kT0 + 30 s, kT0 + 60 s].
void band_market(Engine& engine, const Quote& background, const Quote& probe) {
    Quote q = background;
    q.ts_ns = kT0;
    ASSERT_EQ(engine.on_message(q), Filter::Consumed);
    for (std::uint64_t i = 0; i < 99; ++i) {
        q.ts_ns = kT0 + 31 * kSec + i * 250 * kMs;
        ASSERT_EQ(engine.on_message(q), Filter::Consumed);
    }
    Quote p = probe;
    p.ts_ns = kT0 + 56 * kSec;
    ASSERT_EQ(engine.on_message(p), Filter::Consumed);
    ASSERT_EQ(engine.vwap_window().count(), 100U);
}

/// Background VWAP 99.0100 (bid 99.00 × 100, ask 99.02 × 100); probe is an ask at @p ask.
void buy_band_market(Engine& engine, std::int64_t ask) {
    band_market(engine, two_sided(0, 990'000, 100, 990'200, 100), ask_only(0, ask));
}

/// Background VWAP 98.9900 (bid 98.98 × 100, ask 99.00 × 100); probe is a bid at @p bid.
void sell_band_market(Engine& engine, std::int64_t bid) {
    band_market(engine, two_sided(0, 989'800, 100, 990'000, 100), bid_only(0, bid));
}

TEST(Band, BuyExactlyOnTheEdgeIsAccepted) {
    Engine engine{band_config()};
    buy_band_market(engine, kBuyEdgeAsk);
    ASSERT_EQ(engine.vwap(), Price::from_raw(kBandV)) << "the construction above";
    EXPECT_EQ(engine.on_message(buy(kBandTrade, 10, kBuyEdgeAsk)), kAccepted)
        << "ask · 100000 ≤ V · (100000 − b) is inclusive";
}

TEST(Band, BuyOneTickCheaperIsAccepted) {
    Engine engine{band_config()};
    buy_band_market(engine, kBuyEdgeAsk - 1);
    ASSERT_EQ(engine.vwap(), Price::from_raw(kBandV)) << "989,999.99 rounds to 990,000";
    EXPECT_EQ(engine.on_message(buy(kBandTrade, 10, kBuyEdgeAsk - 1)), kAccepted);
}

TEST(Band, BuyOneTickTooExpensiveIsRejected) {
    Engine engine{band_config()};
    buy_band_market(engine, kBuyEdgeAsk + 1);
    ASSERT_EQ(engine.vwap(), Price::from_raw(kBandV));
    EXPECT_EQ(engine.on_message(buy(kBandTrade, 10, kBuyEdgeAsk + 1)),
              rejected(RejectReason::Band));
}

TEST(Band, BuyMustPayAtLeastTheAsk) {
    Engine engine{band_config()};
    buy_band_market(engine, kBuyEdgeAsk);
    EXPECT_EQ(engine.on_message(buy(kBandTrade, 10, kBuyEdgeAsk - 1)),
              rejected(RejectReason::Band))
        << "tpx below the ask: no seller would have filled it";
    EXPECT_EQ(engine.on_message(buy(kBandTrade, 10, kBuyEdgeAsk + 500)), kAccepted)
        << "paying through the ask is fine";
}

TEST(Band, SellExactlyOnTheEdgeIsAccepted) {
    Engine engine{band_config()};
    sell_band_market(engine, kSellEdgeBid);
    ASSERT_EQ(engine.vwap(), Price::from_raw(kBandV)) << "the construction above";
    EXPECT_EQ(engine.on_message(sell(kBandTrade, 10, kSellEdgeBid)), kAccepted)
        << "bid · 100000 ≥ V · (100000 + b) is inclusive";
}

TEST(Band, SellOneTickRicherIsAccepted) {
    Engine engine{band_config()};
    sell_band_market(engine, kSellEdgeBid + 1);
    ASSERT_EQ(engine.vwap(), Price::from_raw(kBandV));
    EXPECT_EQ(engine.on_message(sell(kBandTrade, 10, kSellEdgeBid + 1)), kAccepted);
}

TEST(Band, SellOneTickTooCheapIsRejected) {
    Engine engine{band_config()};
    sell_band_market(engine, kSellEdgeBid - 1);
    ASSERT_EQ(engine.vwap(), Price::from_raw(kBandV));
    EXPECT_EQ(engine.on_message(sell(kBandTrade, 10, kSellEdgeBid - 1)),
              rejected(RejectReason::Band));
}

TEST(Band, SellMustAcceptAtMostTheBid) {
    Engine engine{band_config()};
    sell_band_market(engine, kSellEdgeBid);
    EXPECT_EQ(engine.on_message(sell(kBandTrade, 10, kSellEdgeBid + 1)),
              rejected(RejectReason::Band))
        << "tpx above the bid: no buyer would have filled it";
    EXPECT_EQ(engine.on_message(sell(kBandTrade, 10, kSellEdgeBid - 500)), kAccepted);
}

TEST(Band, ZeroAskPriceIsValid) {
    Engine engine{band_config()};
    buy_band_market(engine, 0);  // a zero price is a price (Assumption 15)
    EXPECT_EQ(engine.on_message(buy(kBandTrade, 10, 0)), kAccepted);
}

TEST(Band, ZeroBandStillNeedsTheQuoteOnTheRightSideOfVwap) {
    Engine engine{base_config()};
    feed(engine, kT0, kTrade);
    // One quote with a richer ask lifts the ask above the window's mean.
    ASSERT_EQ(engine.on_message(ask_only(kTrade, kFlatPx + 100)), Filter::Consumed);
    EXPECT_EQ(engine.on_message(buy(kTrade, 10, kFlatPx + 100)), rejected(RejectReason::Band));
}

// --- participation (Assumption 3) ---------------------------------------------------------------

TEST_F(Gates, ExactlyOnTheCapIsAccepted) {
    EXPECT_EQ(engine.on_message(buy(kTrade, 450)), kAccepted) << "450 = 15% of 3,000";
}

TEST_F(Gates, OneOverTheCapIsRejected) {
    EXPECT_EQ(engine.on_message(buy(kTrade, 451)), rejected(RejectReason::Participation));
}

TEST_F(Gates, AcceptedTradesAccumulate) {
    EXPECT_EQ(engine.on_message(buy(kTrade, 300)), kAccepted);
    EXPECT_EQ(engine.on_message(buy(kTrade, 150)), kAccepted);
    EXPECT_EQ(engine.on_message(buy(kTrade, 1)), rejected(RejectReason::Participation));
}

TEST_F(Gates, RejectedTradesDoNotCount) {
    ASSERT_EQ(engine.on_message(buy(kTrade, 400, kFlatPx - 1)), rejected(RejectReason::Band));
    ASSERT_EQ(engine.on_message(buy(kTrade, 501)), rejected(RejectReason::MaxQuantity));
    EXPECT_EQ(engine.on_message(buy(kTrade, 450)), kAccepted);
}

TEST_F(Gates, CapFreesUpAsExecutionsLeaveTheWindow) {
    ASSERT_EQ(engine.on_message(buy(kTrade, 450)), kAccepted);
    feed(engine, kTrade + kSec, kTrade + 29 * kSec);
    EXPECT_EQ(engine.on_message(buy(kTrade + kWindow - 1, 1)),
              rejected(RejectReason::Participation))
        << "the 450 is still 1 ns inside the window";
    feed(engine, kTrade + kWindow, kTrade + kWindow);
    EXPECT_EQ(engine.on_message(buy(kTrade + kWindow, 450)), kAccepted)
        << "the 450 is exactly one window old: expired, like a quote (Assumption 14)";
}

TEST_F(Gates, CapTightensAsMarketVolumeLeavesTheWindow) {
    ASSERT_EQ(engine.on_message(buy(kTrade, 300)), kAccepted) << "10% of 3,000";
    // Thinner quotes from here: 29 × 50. At kTrade + 29 s the window holds the 100-lot quote at
    // kTrade plus these: 1,550, so the cap is 232.5 and 300 is already over it.
    feed(engine, kTrade + kSec, kTrade + 29 * kSec, 50);
    EXPECT_EQ(engine.on_message(buy(kTrade + 29 * kSec, 1)),
              rejected(RejectReason::Participation));
}

TEST(Participation, BothSidesCountTowardMarketVolume) {
    Engine engine{base_config()};
    // A locked book (bid = ask = 99.00), 100 each side: per-quote VWAP is 99.00 = the ask, and
    // each quote adds 200 of market volume. 30 in the window → 6,000 → cap 900.
    for (std::uint64_t ts = kT0; ts <= kTrade; ts += kSec) {
        ASSERT_EQ(engine.on_message(two_sided(ts, kFlatPx, 100, kFlatPx, 100)), Filter::Consumed);
    }
    EXPECT_EQ(engine.on_message(buy(kTrade, 500)), kAccepted) << "500 is also --max-quantity";
    EXPECT_EQ(engine.on_message(buy(kTrade, 400)), kAccepted) << "900 = 15% of 6,000";
    EXPECT_EQ(engine.on_message(buy(kTrade, 1)), rejected(RejectReason::Participation));
}

// --- gate order (Assumption 23) -----------------------------------------------------------------

TEST(GateOrder, WarmUpComesFirst) {
    Engine engine{base_config()};
    engine.halt();
    EXPECT_EQ(engine.on_message(trade(kT0, Aggressor::Unknown, 10'000, 0)),
              rejected(RejectReason::WarmUp));
}

TEST_F(Gates, HaltedBeforeBadSide) {
    engine.halt();
    EXPECT_EQ(engine.on_message(trade(kTrade, Aggressor::Unknown, 10, kFlatPx)),
              rejected(RejectReason::Halted));
}

TEST_F(Gates, BadSideBeforeMaxQuantity) {
    EXPECT_EQ(engine.on_message(trade(kTrade, Aggressor::Unknown, 501, kFlatPx)),
              rejected(RejectReason::BadSide));
}

TEST(GateOrder, MaxQuantityBeforeQuoteFloor) {
    Engine engine{base_config()};
    feed(engine, kT0, kT0);
    feed(engine, kT0 + 25 * kSec, kT0 + 33 * kSec);  // 9 in the window
    EXPECT_EQ(engine.on_message(buy(kT0 + 33 * kSec, 501)), rejected(RejectReason::MaxQuantity));
}

TEST(GateOrder, QuoteFloorBeforeNoBook) {
    Engine engine{base_config()};
    feed(engine, kT0, kT0);
    feed(engine, kT0 + 25 * kSec, kT0 + 33 * kSec);  // 9 in the window, asks only
    EXPECT_EQ(engine.on_message(sell(kT0 + 33 * kSec)), rejected(RejectReason::ThinWindow));
}

TEST_F(Gates, BandBeforeParticipation) {
    EXPECT_EQ(engine.on_message(buy(kTrade, 451, kFlatPx - 1)), rejected(RejectReason::Band));
}

// --- randomised: engine vs. a brute-force reference ----------------------------------------------
//
// The reference keeps every quote and execution and recomputes everything per trade by scanning
// history, straight from the README assumptions. It shares no code with the engine except the
// message types.

class Reference {
public:
    explicit Reference(const EngineConfig& config) : m_config(config) {}

    void on_quote(const Quote& q) {
        if (q.symbol != m_config.symbol) {
            return;
        }
        m_now = std::max(m_now, q.ts_ns);
        if (!m_first_ts) {
            m_first_ts = q.ts_ns;
        }
        m_book = q;
        const i128 qty = i128{q.bid_qty} + q.ask_qty;
        if (qty != 0) {
            const i128 notional = i128{q.bid_px.raw} * q.bid_qty + i128{q.ask_px.raw} * q.ask_qty;
            m_quotes.push_back({.ts = q.ts_ns, .vwap = round_div(notional, qty),
                                .volume = static_cast<std::uint64_t>(qty)});
        }
    }

    Decision on_trade(const Trade& t) {
        if (t.symbol != m_config.symbol) {
            return Decision{.verdict = Verdict::Discarded};
        }
        m_now = std::max(m_now, t.ts_ns);
        const std::uint64_t w = m_config.vwap_window_ns;
        const auto live = [&](std::uint64_t ts) { return ts + w > m_now; };

        if (!m_first_ts || m_now - *m_first_ts < w) {
            return rejected(RejectReason::WarmUp);
        }
        if (m_halted) {
            return rejected(RejectReason::Halted);
        }
        if (t.aggressor == Aggressor::Unknown) {
            return rejected(RejectReason::BadSide);
        }
        if (t.qty > m_config.max_quantity) {
            return rejected(RejectReason::MaxQuantity);
        }

        i128 sum = 0;
        i128 count = 0;
        i128 market = 0;
        for (const auto& q : m_quotes) {
            if (live(q.ts)) {
                sum += q.vwap;
                ++count;
                market += q.volume;
            }
        }
        if (count < m_config.warmup_min_quotes) {
            return rejected(RejectReason::ThinWindow);
        }

        const bool is_buy = t.aggressor == Aggressor::Buy;
        if (is_buy ? m_book.ask_qty == 0 : m_book.bid_qty == 0) {
            return rejected(RejectReason::NoBook);
        }

        const i128 v = round_div(sum, count);
        const i128 b = m_config.band_tenth_bps;
        const bool band_ok =
            is_buy ? (i128{m_book.ask_px.raw} * 100'000 <= v * (100'000 - b) &&
                      t.px.raw >= m_book.ask_px.raw)
                   : (i128{m_book.bid_px.raw} * 100'000 >= v * (100'000 + b) &&
                      t.px.raw <= m_book.bid_px.raw);
        if (!band_ok) {
            return rejected(RejectReason::Band);
        }

        i128 executed = 0;
        for (const auto& e : m_executions) {
            if (live(e.ts)) {
                executed += e.qty;
            }
        }
        if ((executed + t.qty) * 1'000'000 > i128{m_config.participation_cap_ppm} * market) {
            return rejected(RejectReason::Participation);
        }
        m_executions.push_back({.ts = m_now, .qty = t.qty});
        return kAccepted;
    }

    void set_halted(bool halted) { m_halted = halted; }

private:
    /// Rounds n / d half away from zero, for n ≥ 0, d > 0 (all prices here are positive).
    static i128 round_div(i128 n, i128 d) { return (2 * n + d) / (2 * d); }

    struct QuoteEntry {
        std::uint64_t ts;
        i128 vwap;
        std::uint64_t volume;
    };
    struct Execution {
        std::uint64_t ts;
        Qty qty;
    };

    EngineConfig m_config;
    std::vector<QuoteEntry> m_quotes;
    std::vector<Execution> m_executions;
    std::optional<std::uint64_t> m_first_ts;
    std::uint64_t m_now = 0;
    Quote m_book{};
    bool m_halted = false;
};

constexpr std::size_t kOutcomes = 9;  // RejectReason values; None counts acceptances
using Outcomes = std::array<int, kOutcomes>;

EngineConfig random_config() {
    EngineConfig config = base_config();
    config.vwap_window_ns = 10 * kSec;
    config.band_tenth_bps = 50;  // 5 bps
    config.participation_cap_ppm = 200'000;
    return config;
}

/// Replays a random feed for @p seed through the reference (and, with @p engine, through the
/// engine too, asserting they agree on every trade). Counts the reference's outcomes.
void random_feed(std::uint64_t seed, Engine* engine, Outcomes& outcomes) {
    const EngineConfig config = random_config();
    std::mt19937_64 rng{seed};
    const auto chance = [&](double p) { return std::bernoulli_distribution{p}(rng); };
    const auto between = [&](std::int64_t lo, std::int64_t hi) {
        return std::uniform_int_distribution<std::int64_t>{lo, hi}(rng);
    };

    Reference reference{config};
    bool halted = false;
    std::uint64_t ts = kT0;
    std::int64_t mid = kFlatPx;
    std::int64_t bid = kFlatPx - 100;
    std::int64_t ask = kFlatPx + 100;

    for (int i = 0; i < 20'000; ++i) {
        ts += static_cast<std::uint64_t>(between(0, 600)) * kMs;
        if (chance(0.002)) {
            ts += 8 * kSec;  // a quiet spell: exercises the quote floor
        }
        if (chance(0.003)) {
            halted = !halted;
            reference.set_halted(halted);
            if (engine != nullptr) {
                if (halted) {
                    engine->halt();
                } else {
                    engine->open();
                }
            }
        }

        if (chance(0.05)) {  // another symbol, stamped far ahead: must not move time
            if (engine != nullptr) {
                const std::uint64_t far = ts + 3'600 * kSec;
                ASSERT_EQ(engine->on_message(two_sided(far, 1, 1, 2, 1, "SYNTH2")),
                          Filter::Discarded);
                ASSERT_EQ(engine->on_message(trade(far, Aggressor::Buy, 1, 2, "SYNTH2")).verdict,
                          Verdict::Discarded);
            }
            continue;
        }

        if (chance(0.7)) {
            mid += between(-3, 3) * 100;
            bid = mid - between(1, 2) * 100;
            ask = mid + between(1, 2) * 100;
            const auto side_qty = [&] {
                return chance(0.05) ? Qty{0} : static_cast<Qty>(between(1, 300));
            };
            Qty bid_qty = side_qty();
            Qty ask_qty = side_qty();
            if (chance(0.01)) {
                bid_qty = 0;
                ask_qty = 0;
            }
            const Quote q = two_sided(ts, bid, bid_qty, ask, ask_qty);
            reference.on_quote(q);
            if (engine != nullptr) {
                ASSERT_TRUE(engine->on_message(q).has_value()) << "event " << i;
            }
            continue;
        }

        const double side = std::uniform_real_distribution<double>{0, 1}(rng);
        const Aggressor aggressor = side < 0.48   ? Aggressor::Buy
                                    : side < 0.96 ? Aggressor::Sell
                                                  : Aggressor::Unknown;
        const std::int64_t near = aggressor == Aggressor::Sell ? bid : ask;
        // Up to 50 ms before the latest quote now and then: MD and OE are separate streams.
        const std::uint64_t trade_ts =
            chance(0.1) ? ts - static_cast<std::uint64_t>(between(0, 50)) * kMs : ts;
        const Trade t = trade(trade_ts, aggressor, static_cast<Qty>(between(1, 600)),
                              near + between(-2, 2) * 100);

        const Decision expected = reference.on_trade(t);
        ++outcomes.at(static_cast<std::size_t>(expected.reason));
        if (engine != nullptr) {
            const Decision actual = engine->on_message(t);
            ASSERT_EQ(actual, expected)
                << "event " << i << ": trade id " << t.id << ", ts " << t.ts_ns << ", side "
                << static_cast<char>(t.aggressor) << ", qty " << t.qty << ", px " << t.px.raw
                << "; expected reason " << static_cast<int>(expected.reason) << ", got "
                << static_cast<int>(actual.reason);
        }
    }
}

constexpr std::uint64_t kSeeds[] = {1, 2, 3, 4, 5};

TEST(DecisionReference, GeneratorReachesEveryOutcome) {
    // Checks the test, not the engine: if the random feeds never hit a gate, the comparison
    // below proves less than it looks.
    Outcomes outcomes{};
    for (const std::uint64_t seed : kSeeds) {
        random_feed(seed, nullptr, outcomes);
    }
    for (std::size_t r = 0; r < kOutcomes; ++r) {
        EXPECT_GT(outcomes.at(r), 0) << "no trade ended with RejectReason " << r;
    }
}

TEST(DecisionReference, EngineMatchesBruteForceOnRandomFeeds) {
    for (const std::uint64_t seed : kSeeds) {
        SCOPED_TRACE(::testing::Message() << "seed " << seed);
        Engine engine{random_config()};
        Outcomes outcomes{};
        random_feed(seed, &engine, outcomes);
        if (::testing::Test::HasFatalFailure()) {
            return;
        }
    }
}

}  // namespace
