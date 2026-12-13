#include "engine/l1_book.hpp"

#include <gtest/gtest.h>

#include <cstdint>
#include <type_traits>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"
#include "support/alloc_guard.hpp"

namespace {

using slipstream::codec::Quote;
using slipstream::core::Price;
using slipstream::core::Qty;
using slipstream::core::Symbol;
using slipstream::engine::L1Book;
using slipstream::engine::Level;
using slipstream::test::AllocGuard;

Price px(std::int64_t raw) {
    return Price::from_raw(raw);
}

Quote quote(Qty bid_qty, std::int64_t bid_px, Qty ask_qty, std::int64_t ask_px) {
    return Quote{.symbol = *Symbol::from_string("SYNTH1"),
                 .ts_ns = 0,
                 .bid_qty = bid_qty,
                 .bid_px = px(bid_px),
                 .ask_qty = ask_qty,
                 .ask_px = px(ask_px)};
}

static_assert(std::is_trivially_copyable_v<Level>);
static_assert(std::is_trivially_copyable_v<L1Book>);
static_assert(noexcept(std::declval<L1Book&>().update(std::declval<const Quote&>())));

TEST(L1Book, StartsEmpty) {
    const L1Book book;
    EXPECT_TRUE(book.empty());
    EXPECT_EQ(book.bid(), std::nullopt);
    EXPECT_EQ(book.ask(), std::nullopt);
}

TEST(L1Book, QuoteSetsBothSides) {
    L1Book book;
    book.update(quote(100, 1'012'300, 150, 1'012'500));

    EXPECT_FALSE(book.empty());
    EXPECT_EQ(book.bid(), (Level{.px = px(1'012'300), .qty = 100}));
    EXPECT_EQ(book.ask(), (Level{.px = px(1'012'500), .qty = 150}));
}

TEST(L1Book, EachQuoteReplacesBothSides) {
    L1Book book;
    book.update(quote(100, 1'012'300, 150, 1'012'500));
    // A worse bid and a better ask: still replaced, a quote is the new top of book, not a merge.
    book.update(quote(7, 1'000'000, 9, 1'010'000));

    EXPECT_EQ(book.bid(), (Level{.px = px(1'000'000), .qty = 7}));
    EXPECT_EQ(book.ask(), (Level{.px = px(1'010'000), .qty = 9}));
}

TEST(L1Book, ZeroBidQtyEmptiesBidOnly) {
    L1Book book;
    book.update(quote(100, 1'012'300, 150, 1'012'500));
    book.update(quote(0, 1'012'400, 150, 1'012'600));  // bid price ignored

    EXPECT_EQ(book.bid(), std::nullopt);
    EXPECT_EQ(book.ask(), (Level{.px = px(1'012'600), .qty = 150}));
    EXPECT_FALSE(book.empty());
}

TEST(L1Book, ZeroAskQtyEmptiesAskOnly) {
    L1Book book;
    book.update(quote(100, 1'012'300, 150, 1'012'500));
    book.update(quote(80, 1'012'200, 0, 1'012'600));  // ask price ignored

    EXPECT_EQ(book.bid(), (Level{.px = px(1'012'200), .qty = 80}));
    EXPECT_EQ(book.ask(), std::nullopt);
    EXPECT_FALSE(book.empty());
}

TEST(L1Book, BothQtysZeroEmptiesTheBook) {
    L1Book book;
    book.update(quote(100, 1'012'300, 150, 1'012'500));
    book.update(quote(0, 1'012'300, 0, 1'012'500));

    EXPECT_TRUE(book.empty());
    EXPECT_EQ(book.bid(), std::nullopt);
    EXPECT_EQ(book.ask(), std::nullopt);
}

TEST(L1Book, CancelledSideComesBack) {
    L1Book book;
    book.update(quote(0, 0, 0, 0));
    book.update(quote(5, 1'000'000, 6, 1'000'100));

    EXPECT_EQ(book.bid(), (Level{.px = px(1'000'000), .qty = 5}));
    EXPECT_EQ(book.ask(), (Level{.px = px(1'000'100), .qty = 6}));
}

TEST(L1Book, ZeroPriceWithQuantityIsAValidLevel) {
    L1Book book;
    book.update(quote(100, 0, 150, 0));

    EXPECT_EQ(book.bid(), (Level{.px = px(0), .qty = 100}));
    EXPECT_EQ(book.ask(), (Level{.px = px(0), .qty = 150}));
    EXPECT_FALSE(book.empty());
}

TEST(L1Book, NegativePriceIsAValidLevel) {
    L1Book book;
    book.update(quote(1, -37'6300, 2, -37'0000));

    EXPECT_EQ(book.bid(), (Level{.px = px(-37'6300), .qty = 1}));
    EXPECT_EQ(book.ask(), (Level{.px = px(-37'0000), .qty = 2}));
}

TEST(L1Book, CopyIsIndependent) {
    L1Book book;
    book.update(quote(100, 1'012'300, 150, 1'012'500));
    const L1Book snapshot = book;
    book.update(quote(0, 0, 0, 0));

    EXPECT_TRUE(book.empty());
    EXPECT_EQ(snapshot.bid(), (Level{.px = px(1'012'300), .qty = 100}));
}

TEST(L1Book, UpdateDoesNotAllocate) {
    L1Book book;
    const Quote full = quote(100, 1'012'300, 150, 1'012'500);
    const Quote cancel = quote(0, 0, 0, 0);

    const AllocGuard guard;
    for (int i = 0; i < 1'000; ++i) {
        book.update(i % 2 == 0 ? full : cancel);
    }
    const auto allocations = guard.allocations();
    EXPECT_EQ(allocations, 0U);
}

}  // namespace
