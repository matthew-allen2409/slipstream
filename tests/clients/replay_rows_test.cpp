#include "replay_rows.hpp"

#include <gtest/gtest.h>

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string_view>
#include <utility>
#include <vector>

#include "codec/messages.hpp"
#include "csv_error.hpp"
#include "pacer.hpp"
#include "qt_reader.hpp"
#include "support/fake_clock.hpp"
#include "support/temp_csv.hpp"

namespace {

using namespace std::chrono_literals;
using slipstream::codec::Quote;
using slipstream::codec::Trade;
using slipstream::replay::CsvErrorKind;
using slipstream::replay::Pacer;
using slipstream::replay::QTReader;
using slipstream::replay::replay_rows;
using slipstream::replay::ReplayResult;
using slipstream::replay::Row;
using slipstream::replay::row_ts;
using slipstream::test::FakeClock;
using slipstream::test::TempCsv;
using std::chrono::nanoseconds;

constexpr nanoseconds kNineThirty{9h + 30min};

/// A file that starts with a quote, so the trades' timeline is anchored to a row they skip.
constexpr std::string_view kMixed =
    "09:30:00.000,Q,SYNTH1,10.00,1,10.10,1,,,\n"
    "09:30:00.100,T,SYNTH1,,,,,10.05,5,B\n"
    "09:30:00.250,Q,SYNTH2,20.00,2,20.10,2,,,\n"
    "09:30:00.400,T,SYNTH2,,,,,20.05,7,S\n";

/// @brief Opens a CSV and reads its first row, as run_replay_client() does.
struct Replay {
    explicit Replay(std::string_view contents) : csv{contents} {
        auto opened = QTReader::open(csv.path());
        EXPECT_TRUE(opened.has_value());
        reader.emplace(std::move(*opened));
        auto row = reader->next();
        EXPECT_TRUE(row.has_value());
        first = *row;
    }

    /// The pacer's anchor: the file's first row, or 0 for an empty file.
    [[nodiscard]] nanoseconds anchor() const { return first ? row_ts(*first) : 0ns; }

    /// Runs replay_rows<Msg>, collecting each message's ts_ns. The handler returns false once it
    /// has seen @p stop_after messages.
    template <typename Msg>
    ReplayResult run(FakeClock& clock, std::vector<std::uint64_t>& seen,
                     std::size_t stop_after = SIZE_MAX) {
        Pacer pacer{clock, anchor()};
        pacer.start();
        return replay_rows<Msg>(*reader, pacer, first, [&](const Msg& msg) {
            seen.push_back(msg.ts_ns);
            return seen.size() < stop_after;
        });
    }

    TempCsv csv;
    std::optional<QTReader> reader;
    std::optional<Row> first;
};

/// File time @p offset after 09:30 as the ts_ns the codec uses.
std::uint64_t ts(nanoseconds offset) {
    return static_cast<std::uint64_t>((kNineThirty + offset).count());
}

/// The fake clock's reading @p offset after start() (start() is at the clock's epoch).
FakeClock::time_point at(nanoseconds offset) {
    return FakeClock::time_point{} + offset;
}

TEST(ReplayRows, HandsOnOnlyRowsOfTheRequestedType) {
    Replay replay{kMixed};
    FakeClock clock;
    std::vector<std::uint64_t> seen;

    const auto result = replay.run<Trade>(clock, seen);

    EXPECT_EQ(seen, (std::vector{ts(100ms), ts(400ms)}));
    EXPECT_EQ(result.stats.rows_read, 4U) << "rows of the other type still count";
    EXPECT_FALSE(result.csv_error.has_value());
    EXPECT_FALSE(result.stopped);
}

TEST(ReplayRows, PacesAgainstTheFilesFirstRowNotTheFirstMessage) {
    // The first trade is 100 ms after the file's first row (a quote), so it is due 100 ms after
    // start, not at start. This is what keeps md_client and oe_client on one timeline.
    Replay replay{kMixed};
    FakeClock clock;
    std::vector<std::uint64_t> seen;

    (void)replay.run<Trade>(clock, seen);

    EXPECT_EQ(clock.sleeps, (std::vector{at(100ms), at(400ms)}))
        << "only the requested type is waited for";
}

TEST(ReplayRows, QuotesArePacedToo) {
    Replay replay{kMixed};
    FakeClock clock;
    std::vector<std::uint64_t> seen;

    const auto result = replay.run<Quote>(clock, seen);

    EXPECT_EQ(seen, (std::vector{ts(0ms), ts(250ms)}));
    EXPECT_EQ(clock.sleeps, (std::vector{at(0ms), at(250ms)}));
    EXPECT_EQ(result.stats.rows_read, 4U);
}

TEST(ReplayRows, ReportsWorstLateness) {
    Replay replay{kMixed};
    FakeClock clock;
    Pacer pacer{clock, replay.anchor()};
    pacer.start();

    // The first trade's handler takes 500 ms, so the second trade (due at +400 ms) wakes at
    // +600 ms: 200 ms late.
    const auto result = replay_rows<Trade>(*replay.reader, pacer, replay.first, [&](const Trade&) {
        clock.advance(500ms);
        return true;
    });

    EXPECT_EQ(result.stats.max_late, 200ms);
}

TEST(ReplayRows, StopsWhenTheHandlerReturnsFalse) {
    Replay replay{kMixed};
    FakeClock clock;
    std::vector<std::uint64_t> seen;

    const auto result = replay.run<Trade>(clock, seen, /*stop_after=*/1);

    EXPECT_TRUE(result.stopped);
    EXPECT_EQ(seen, (std::vector{ts(100ms)}));
    EXPECT_EQ(result.stats.rows_read, 2U) << "nothing is read after the stop";
    EXPECT_FALSE(result.csv_error.has_value());
}

TEST(ReplayRows, StopsAtABadRowAndReportsIt) {
    Replay replay{
        "09:30:00.000,Q,SYNTH1,10.00,1,10.10,1,,,\n"
        "09:30:00.100,T,SYNTH1,,,,,10.05,5,B\n"
        "09:30:00.200,X,SYNTH1,,,,,,,\n"
        "09:30:00.300,T,SYNTH1,,,,,10.05,5,B\n"};
    FakeClock clock;
    std::vector<std::uint64_t> seen;

    const auto result = replay.run<Trade>(clock, seen);

    ASSERT_TRUE(result.csv_error.has_value());
    EXPECT_EQ(result.csv_error->kind, CsvErrorKind::UnknownRowType);
    EXPECT_EQ(result.csv_error->line, 3U);
    EXPECT_EQ(seen, (std::vector{ts(100ms)})) << "rows before the bad one are still sent";
    EXPECT_EQ(result.stats.rows_read, 2U);
    EXPECT_FALSE(result.stopped);
}

// --- wait hook -------------------------------------------------------------------------------

TEST(ReplayRows, WaitHookReplacesTheSleep) {
    Replay replay{kMixed};
    FakeClock clock;
    Pacer pacer{clock, replay.anchor()};
    pacer.start();
    std::vector<FakeClock::time_point> waited;
    std::vector<std::uint64_t> seen;

    const auto result = replay_rows<Trade>(
        *replay.reader, pacer, replay.first,
        [&](const Trade& trade) {
            seen.push_back(trade.ts_ns);
            return true;
        },
        [&](FakeClock::time_point due) {
            waited.push_back(due);
            clock.advance(due - clock.now());  // "wait" without sleeping on the clock
            return true;
        });

    EXPECT_EQ(waited, (std::vector{at(100ms), at(400ms)})) << "one wait per trade, at its deadline";
    EXPECT_TRUE(clock.sleeps.empty()) << "the hook replaces the sleep";
    EXPECT_EQ(seen, (std::vector{ts(100ms), ts(400ms)}));
    EXPECT_EQ(result.stats.rows_read, 4U);
    EXPECT_FALSE(result.stopped);
}

TEST(ReplayRows, LatenessIsMeasuredWhenTheWaitReturns) {
    Replay replay{kMixed};
    FakeClock clock;
    Pacer pacer{clock, replay.anchor()};
    pacer.start();
    const std::vector<nanoseconds> overshoot{300us, 800us};
    std::size_t calls = 0;

    const auto result = replay_rows<Trade>(
        *replay.reader, pacer, replay.first, [](const Trade&) { return true; },
        [&](FakeClock::time_point due) {
            clock.advance(due - clock.now() + overshoot.at(calls++));
            return true;
        });

    EXPECT_EQ(result.stats.max_late, 800us);
}

TEST(ReplayRows, WaitReturningFalseStopsBeforeTheRowIsHandedOn) {
    // oe_client's wait returns false when CLOSE arrives: the trade it was waiting for must not
    // be sent.
    Replay replay{kMixed};
    FakeClock clock;
    Pacer pacer{clock, replay.anchor()};
    pacer.start();
    std::vector<std::uint64_t> seen;
    std::size_t waits = 0;

    const auto result = replay_rows<Trade>(
        *replay.reader, pacer, replay.first,
        [&](const Trade& trade) {
            seen.push_back(trade.ts_ns);
            return true;
        },
        [&](FakeClock::time_point /*due*/) { return ++waits < 2; });

    EXPECT_TRUE(result.stopped);
    EXPECT_EQ(waits, 2U);
    EXPECT_EQ(seen, (std::vector{ts(100ms)})) << "the second trade was never handed on";
    EXPECT_EQ(result.stats.rows_read, 4U);
    EXPECT_FALSE(result.csv_error.has_value());
}

TEST(ReplayRows, EmptyFileReplaysNothing) {
    Replay replay{"# only a comment\n"};
    ASSERT_FALSE(replay.first.has_value());
    FakeClock clock;
    std::vector<std::uint64_t> seen;

    const auto result = replay.run<Quote>(clock, seen);

    EXPECT_TRUE(seen.empty());
    EXPECT_TRUE(clock.sleeps.empty());
    EXPECT_EQ(result.stats.rows_read, 0U);
    EXPECT_EQ(result.stats.max_late, 0ns);
    EXPECT_FALSE(result.csv_error.has_value());
    EXPECT_FALSE(result.stopped);
}

}  // namespace
