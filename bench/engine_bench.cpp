/// @file
/// Microbenchmarks for each stage of the tick-to-order path, with no sockets.
///
/// slipstream's report measures trade-recv() to NewOrder-send() end to end. These split that
/// into its parts (parse, decode, decide, build + encode) so a regression can be pinned to a
/// stage, and BM_TradeToOrder runs them all back to back: the user-space floor of the report's
/// tick-to-order, with only the send() syscall and the clock reads left out.

#include <benchmark/benchmark.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <span>

#include "app/new_order.hpp"
#include "codec/codec.hpp"
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "codec/wire.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"
#include "engine/engine.hpp"
#include "perf/clock.hpp"
#include "synthetic_feed.hpp"

namespace {

using namespace slipstream;

using Buffer = std::array<std::byte, codec::header::kSize + codec::kMaxBodySize>;

constexpr std::uint64_t kMs = 1'000'000;
/// Feed time between quotes. With kWindowNs that keeps ~1000 quotes in the window, so every add
/// in steady state also evicts one: the O(1) amortised push + evict the window is built for.
constexpr std::uint64_t kQuoteStepNs = 1 * kMs;
constexpr std::uint64_t kWindowNs = 1'000 * kMs;

const core::Symbol kSymbol = *core::Symbol::from_string("SYNTH1");

engine::EngineConfig config() {
    return engine::EngineConfig{.symbol = kSymbol,
                                .max_quantity = 500,
                                .participation_cap_ppm = 150'000,
                                .vwap_window_ns = kWindowNs,
                                .band_tenth_bps = 255};
}

/// An engine past warm-up with a full window, fed by @p feed. Stops on a quote at the bottom of
/// the feed's price wave, so trades against this book take both branches: buys pass the band
/// (and are accepted until participation runs out), sells fail it.
void warm_up(engine::Engine& engine, bench::SyntheticFeed& feed) {
    constexpr std::uint64_t kQuotes = 2'048 + 1;  // two windows, ending on a trough (i % 256 == 0)
    for (std::uint64_t i = 0; i < kQuotes; ++i) {
        (void)engine.on_message(feed.next_quote());
    }
}

/// Encodes @p msg into @p buf. @return the whole frame.
template <typename Msg>
std::span<const std::byte> encode(const Msg& msg, Buffer& buf) {
    return std::span<const std::byte>(buf).first(*codec::encode(msg, buf));
}

void BM_NowNs(benchmark::State& state) {
    for (auto _ : state) {
        benchmark::DoNotOptimize(perf::now_ns());
    }
}
BENCHMARK(BM_NowNs);

/// One whole Trade frame into the parser and back out (the copy recv() would make, plus the
/// header checks).
void BM_FrameParseTrade(benchmark::State& state) {
    Buffer buf{};
    const auto frame = encode(bench::SyntheticFeed{kSymbol, kQuoteStepNs}.trade(1), buf);
    codec::FrameParser parser;
    for (auto _ : state) {
        benchmark::DoNotOptimize(parser.feed(frame));
        auto next = parser.next();
        benchmark::DoNotOptimize(next);
    }
}
BENCHMARK(BM_FrameParseTrade);

void BM_DecodeQuote(benchmark::State& state) {
    Buffer buf{};
    bench::SyntheticFeed feed{kSymbol, kQuoteStepNs};
    const auto body = encode(feed.next_quote(), buf).subspan(codec::header::kSize);
    for (auto _ : state) {
        benchmark::DoNotOptimize(body.data());
        auto msg = codec::decode<codec::Quote>(body);
        benchmark::DoNotOptimize(msg);
    }
}
BENCHMARK(BM_DecodeQuote);

void BM_DecodeTrade(benchmark::State& state) {
    Buffer buf{};
    bench::SyntheticFeed feed{kSymbol, kQuoteStepNs};
    (void)feed.next_quote();
    const auto body = encode(feed.trade(1), buf).subspan(codec::header::kSize);
    for (auto _ : state) {
        benchmark::DoNotOptimize(body.data());
        auto msg = codec::decode<codec::Trade>(body);
        benchmark::DoNotOptimize(msg);
    }
}
BENCHMARK(BM_DecodeTrade);

/// A quote into a full window: book update, VWAP push + evict, participation push + evict.
void BM_VwapPushEvict(benchmark::State& state) {
    engine::Engine engine{config()};
    bench::SyntheticFeed feed{kSymbol, kQuoteStepNs};
    warm_up(engine, feed);
    for (auto _ : state) {
        auto outcome = engine.on_message(feed.next_quote());
        benchmark::DoNotOptimize(outcome);
    }
}
BENCHMARK(BM_VwapPushEvict);

/// The decision for one trade on a warm engine: every gate, VWAP read, participation check.
void BM_DecideTrade(benchmark::State& state) {
    engine::Engine engine{config()};
    bench::SyntheticFeed feed{kSymbol, kQuoteStepNs};
    warm_up(engine, feed);
    std::uint64_t i = 0;
    for (auto _ : state) {
        engine::Decision decision = engine.on_message(feed.trade(i++));
        benchmark::DoNotOptimize(decision);
    }
}
BENCHMARK(BM_DecideTrade);

void BM_EncodeNewOrder(benchmark::State& state) {
    bench::SyntheticFeed feed{kSymbol, kQuoteStepNs};
    (void)feed.next_quote();
    const auto t = feed.trade(1);
    const engine::Decision accepted{.verdict = engine::Verdict::Accepted};
    Buffer buf{};
    std::uint64_t id = 1;
    for (auto _ : state) {
        const auto order = app::make_new_order(t, accepted, id++, 0);
        auto len = codec::encode(order, buf);
        benchmark::DoNotOptimize(len);
        benchmark::DoNotOptimize(buf.data());
    }
}
BENCHMARK(BM_EncodeNewOrder);

/// Everything slipstream does between recv() and send() for one trade: parse the frame, decode,
/// decide, build the NewOrder and encode it. Compare with the report's p50 to see how much of
/// tick-to-order is the kernel (send()) rather than our code.
void BM_TradeToOrder(benchmark::State& state) {
    engine::Engine engine{config()};
    bench::SyntheticFeed feed{kSymbol, kQuoteStepNs};
    warm_up(engine, feed);
    const std::uint64_t now = feed.now_ns();
    Buffer in{};
    Buffer out{};
    const auto frame = encode(feed.trade(0), in);  // a buy: passes the band at this trough
    codec::FrameParser parser;
    std::uint64_t id = 1;
    for (auto _ : state) {
        (void)parser.feed(frame);
        const auto parsed = parser.next();
        const auto decoded = codec::decode<codec::Trade>((**parsed).body);
        const engine::Decision decision = engine.on_message(*decoded);
        const auto order = app::make_new_order(*decoded, decision, id++, now);
        auto len = codec::encode(order, out);
        benchmark::DoNotOptimize(len);
        benchmark::DoNotOptimize(out.data());
    }
}
BENCHMARK(BM_TradeToOrder);

}  // namespace
