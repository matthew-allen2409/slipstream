#include "qt_reader.hpp"

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <cstdint>
#include <map>
#include <optional>
#include <ostream>
#include <string>
#include <string_view>
#include <utility>
#include <variant>
#include <vector>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/symbol.hpp"
#include "support/temp_csv.hpp"

// gtest printers so failures show field values instead of byte dumps.
namespace slipstream::codec {
/// @brief Prints a Quote's fields in gtest failure messages. Found by ADL.
void PrintTo(const Quote& q, std::ostream* os) {
    *os << "Quote{" << q.symbol.view() << " ts=" << q.ts_ns << " bid=" << q.bid_qty << "@"
        << q.bid_px.raw << " ask=" << q.ask_qty << "@" << q.ask_px.raw << "}";
}
/// @brief Prints a Trade's fields in gtest failure messages. Found by ADL.
void PrintTo(const Trade& t, std::ostream* os) {
    *os << "Trade{" << t.symbol.view() << " ts=" << t.ts_ns << " " << t.qty << "@" << t.px.raw
        << " aggr=" << static_cast<char>(t.aggressor) << " id=" << t.id << "}";
}
}  // namespace slipstream::codec

namespace {

using slipstream::codec::Aggressor;
using slipstream::codec::Quote;
using slipstream::codec::Trade;
using slipstream::core::Price;
using slipstream::core::Symbol;
using slipstream::replay::Column;
using slipstream::replay::CsvError;
using slipstream::replay::CsvErrorKind;
using slipstream::replay::CsvRecord;
using slipstream::replay::kColumns;
using slipstream::replay::parse_row;
using slipstream::replay::QTReader;
using slipstream::replay::Row;
using slipstream::test::TempCsv;

// ---------------------------------------------------------------------------------------------
// Helpers
// ---------------------------------------------------------------------------------------------

/// @brief Field storage for building a CsvRecord by hand.
using Fields = std::array<std::string_view, kColumns>;

/// @brief The valid Q&T header line, without a newline.
constexpr std::string_view kHeader =
    "Timestamp,Type,Symbol,BidPrice,BidQty,AskPrice,AskQty,Price,Qty,Aggressor";

constexpr std::uint64_t kNsPerMs = 1'000'000;       ///< Nanoseconds per millisecond.
constexpr std::uint64_t kNsPerSec = 1'000'000'000;  ///< Nanoseconds per second.

/// @brief Nanoseconds since midnight for HH:MM:SS.mmm (the file's fixed base date is 1970-01-01).
constexpr std::uint64_t hms(std::uint64_t h, std::uint64_t m, std::uint64_t s, std::uint64_t ms) {
    return ((h * 60 + m) * 60 + s) * kNsPerSec + ms * kNsPerMs;
}

/// @brief Makes a Symbol from `name`, which must be valid.
Symbol sym(std::string_view name) {
    return Symbol::from_string(name).value();
}

/// @brief Overwrites column `c` of `f` with `value`.
void set(Fields& f, Column c, std::string_view value) {
    f[std::to_underlying(c)] = value;
}

/// @brief Fields for a valid quote line; override any argument to test that field.
Fields quote_fields(std::string_view ts = "09:30:00.003", std::string_view symbol = "SYNTH3",
                    std::string_view bid_px = "87.37", std::string_view bid_qty = "55",
                    std::string_view ask_px = "87.49", std::string_view ask_qty = "50") {
    return {ts, "Q", symbol, bid_px, bid_qty, ask_px, ask_qty, "", "", ""};
}

/// @brief Fields for a valid trade line; override any argument to test that field.
Fields trade_fields(std::string_view ts = "09:30:00.190", std::string_view symbol = "SYNTH2",
                    std::string_view px = "248.53", std::string_view qty = "65",
                    std::string_view aggressor = "B") {
    return {ts, "T", symbol, "", "", "", "", px, qty, aggressor};
}

/// @brief Runs parse_row() on `f` as if it were read from physical line `line`.
std::expected<Row, CsvError> parse(const Fields& f, std::size_t line = 1) {
    return parse_row(CsvRecord<kColumns>{.line = line, .fields = f});
}

/// @brief The first quote in QandT.csv.
Quote first_file_quote() {
    return Quote{.symbol = sym("SYNTH3"),
                 .ts_ns = hms(9, 30, 0, 3),
                 .bid_qty = 55,
                 .bid_px = Price::from_raw(873'700),
                 .ask_qty = 50,
                 .ask_px = Price::from_raw(874'900)};
}

/// @brief The first trade in QandT.csv (line 25).
Trade first_file_trade() {
    return Trade{.symbol = sym("SYNTH2"),
                 .ts_ns = hms(9, 30, 0, 190),
                 .qty = 65,
                 .px = Price::from_raw(2'485'300),
                 .aggressor = Aggressor::Buy,
                 .id = 25};
}

/// @brief Everything read_all() collected from a reader.
struct ReadAllResult {
    std::vector<Row> rows;          ///< Rows read before EOF or the error, in order.
    std::optional<CsvError> error;  ///< The error that stopped reading, if any.
};

/// @brief Reads rows until EOF or the first error. Bounded so a reader that never reports EOF fails
/// the test instead of hanging it.
ReadAllResult read_all(QTReader& reader, std::size_t limit = 100'000) {
    ReadAllResult out;
    for (std::size_t i = 0; i < limit; ++i) {
        auto row = reader.next();
        if (!row) {
            out.error = row.error();
            return out;
        }
        if (!row->has_value()) {
            return out;
        }
        out.rows.push_back(**row);
    }
    ADD_FAILURE() << "reader did not reach EOF within " << limit << " rows";
    return out;
}

/// @brief Joins `ls` into file contents, ending every line with '\\n'.
std::string lines(std::initializer_list<std::string_view> ls) {
    std::string out;
    for (const auto l : ls) {
        out += l;
        out += '\n';
    }
    return out;
}

// ---------------------------------------------------------------------------------------------
// parse_row: happy paths
// ---------------------------------------------------------------------------------------------

TEST(ParseRow, Quote) {
    const auto row = parse(quote_fields());
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    ASSERT_TRUE(std::holds_alternative<Quote>(*row));
    EXPECT_EQ(std::get<Quote>(*row), first_file_quote());
}

TEST(ParseRow, TradeIdIsTheLineNumber) {
    const auto row = parse(trade_fields(), 25);
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    ASSERT_TRUE(std::holds_alternative<Trade>(*row));
    EXPECT_EQ(std::get<Trade>(*row), first_file_trade());
}

TEST(ParseRow, TradeIdFollowsLineNotCallCount) {
    const auto a = parse(trade_fields(), 7);
    const auto b = parse(trade_fields(), 10'021);
    ASSERT_TRUE(a.has_value() && b.has_value());
    EXPECT_EQ(std::get<Trade>(*a).id, 7);
    EXPECT_EQ(std::get<Trade>(*b).id, 10'021);
}

TEST(ParseRow, Aggressor) {
    const std::array<std::pair<std::string_view, Aggressor>, 2> cases{{
        {"B", Aggressor::Buy},
        {"S", Aggressor::Sell},
    }};
    for (const auto& [text, expected] : cases) {
        const auto row = parse(trade_fields("09:30:00.190", "SYNTH2", "248.53", "65", text));
        ASSERT_TRUE(row.has_value()) << '"' << text << '"';
        EXPECT_EQ(std::get<Trade>(*row).aggressor, expected) << '"' << text << '"';
    }
}

TEST(ParseRow, QuoteIgnoresTradeColumns) {
    // Decision encoded here: unused columns are not required to be empty.
    Fields f = quote_fields();
    set(f, Column::Price, "junk");
    set(f, Column::Qty, "junk");
    set(f, Column::Aggressor, "junk");
    const auto row = parse(f);
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    EXPECT_EQ(std::get<Quote>(*row), first_file_quote());
}

TEST(ParseRow, TradeIgnoresQuoteColumns) {
    Fields f = trade_fields();
    set(f, Column::BidPrice, "junk");
    set(f, Column::BidQty, "junk");
    set(f, Column::AskPrice, "junk");
    set(f, Column::AskQty, "junk");
    const auto row = parse(f, 25);
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    EXPECT_EQ(std::get<Trade>(*row), first_file_trade());
}

// One-sided quotes. The spec expresses an empty side as qty 0 with a price still present (any
// value, including 0), not as blank fields. QandT.csv never does this, so only these tests cover
// it.

TEST(ParseRow, QuoteWithZeroBidQtyIsOneSided) {
    const auto row = parse(quote_fields("09:30:00.003", "SYNTH3", "87.37", "0", "87.49", "50"));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    const auto& q = std::get<Quote>(*row);
    EXPECT_EQ(q.bid_qty, 0u);
    EXPECT_EQ(q.bid_px, Price::from_raw(873'700));  // Price is kept even though the side is empty.
    EXPECT_EQ(q.ask_qty, 50u);
    EXPECT_EQ(q.ask_px, Price::from_raw(874'900));
}

TEST(ParseRow, QuoteWithZeroAskQtyIsOneSided) {
    const auto row = parse(quote_fields("09:30:00.003", "SYNTH3", "87.37", "55", "87.49", "0"));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    const auto& q = std::get<Quote>(*row);
    EXPECT_EQ(q.bid_qty, 55u);
    EXPECT_EQ(q.ask_qty, 0u);
    EXPECT_EQ(q.ask_px, Price::from_raw(874'900));
}

TEST(ParseRow, QuoteWithZeroPriceAndQtyOnOneSide) {
    // "Some firms also just zero out the bid price too": a 0 price is valid.
    const auto row = parse(quote_fields("09:30:00.003", "SYNTH3", "0", "0", "87.49", "50"));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    const auto& q = std::get<Quote>(*row);
    EXPECT_EQ(q.bid_qty, 0u);
    EXPECT_EQ(q.bid_px, Price::from_raw(0));
}

TEST(ParseRow, QuoteWithBothSidesZeroed) {
    // Decision encoded here: both sides cancelled is still a valid quote, not an error.
    const auto row = parse(quote_fields("09:30:00.003", "SYNTH3", "0", "0", "0", "0"));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    const auto& q = std::get<Quote>(*row);
    EXPECT_EQ(q.bid_qty, 0u);
    EXPECT_EQ(q.ask_qty, 0u);
}

TEST(ParseRow, PricesAreFixedPoint) {
    const auto row = parse(quote_fields("09:30:00.003", "SYNTH5", "1250", "1", "0.0001", "2"));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    const auto& q = std::get<Quote>(*row);
    EXPECT_EQ(q.bid_px, Price::from_raw(12'500'000));
    EXPECT_EQ(q.ask_px, Price::from_raw(1));
}

TEST(ParseRow, QtyAcceptsFullUint32Range) {
    const auto row = parse(trade_fields("09:30:00.190", "SYNTH2", "248.53", "4294967295", "B"));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    EXPECT_EQ(std::get<Trade>(*row).qty, 4'294'967'295u);
}

TEST(ParseRow, SymbolOfExactlyTwelveChars) {
    const auto row = parse(quote_fields("09:30:00.003", "ABCDEFGHIJKL"));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    EXPECT_EQ(std::get<Quote>(*row).symbol, sym("ABCDEFGHIJKL"));
}

// ---------------------------------------------------------------------------------------------
// parse_row: timestamps
// ---------------------------------------------------------------------------------------------

/// @brief One valid-timestamp case: field text and the nanoseconds it must parse to.
struct TimestampCase {
    std::string_view text;  ///< The Timestamp field.
    std::uint64_t ns;       ///< Expected ts_ns.

    /// @brief Prints the text as the gtest parameter description.
    friend std::ostream& operator<<(std::ostream& os, const TimestampCase& c) {
        return os << '"' << c.text << '"';
    }
};

class ParseRowTimestampValid : public ::testing::TestWithParam<TimestampCase> {};

TEST_P(ParseRowTimestampValid, ParsesToNanoseconds) {
    const auto row = parse(quote_fields(GetParam().text));
    ASSERT_TRUE(row.has_value()) << to_string(row.error().kind);
    EXPECT_EQ(std::get<Quote>(*row).ts_ns, GetParam().ns);
}

INSTANTIATE_TEST_SUITE_P(Cases, ParseRowTimestampValid,
                         ::testing::Values(
                             // HH:MM:SS.mmm
                             TimestampCase{"00:00:00.000", 0},
                             TimestampCase{"00:00:00.001", kNsPerMs},
                             TimestampCase{"09:30:00.003", hms(9, 30, 0, 3)},
                             TimestampCase{"12:34:56.789", hms(12, 34, 56, 789)},
                             TimestampCase{"23:59:59.999", hms(23, 59, 59, 999)},
                             // Plain nanoseconds
                             TimestampCase{"0", 0},
                             TimestampCase{"34200003000000", hms(9, 30, 0, 3)},
                             TimestampCase{"18446744073709551615", 18'446'744'073'709'551'615u}));

class ParseRowTimestampInvalid : public ::testing::TestWithParam<std::string_view> {};

TEST_P(ParseRowTimestampInvalid, IsBadTimestamp) {
    const auto row = parse(quote_fields(GetParam()), 42);
    ASSERT_FALSE(row.has_value());
    EXPECT_EQ(row.error().kind, CsvErrorKind::BadTimestamp);
    EXPECT_EQ(row.error().line, 42u);
}

INSTANTIATE_TEST_SUITE_P(Cases, ParseRowTimestampInvalid,
                         ::testing::Values("",
                                           // Shape
                                           "9:30:00.003",    // 1-digit hour
                                           "09:30:00.03",    // 2 ms digits
                                           "09:30:00.0030",  // 4 ms digits
                                           "09:30:00",       // no ms
                                           "09:30:00.",      // empty ms
                                           "09:30",          // no seconds
                                           "09-30-00.003",   // wrong separators
                                           "09:30:00:003",   // ':' instead of '.'
                                           " 9:30:00.003",   // leading space
                                           "09:30:00.003 ",  // trailing space
                                           "+9:30:00.003",   // sign
                                           "0a:30:00.003",   // non-digit
                                           "09:30:00.00a",   // non-digit in ms
                                           // Ranges
                                           "24:00:00.000", "99:00:00.000", "09:60:00.000",
                                           "09:30:60.000",
                                           // Plain nanoseconds
                                           "-1", "12abc", "1e9", "1.5", "18446744073709551616"));

// ---------------------------------------------------------------------------------------------
// parse_row: field errors
// ---------------------------------------------------------------------------------------------

/// @brief One bad-field case: put `value` in `column` of an otherwise valid row.
struct FieldErrorCase {
    Column column;           ///< The column to overwrite.
    std::string_view value;  ///< The bad value.
    CsvErrorKind kind;       ///< The error it must produce.

    /// @brief Prints the column and value as the gtest parameter description.
    friend std::ostream& operator<<(std::ostream& os, const FieldErrorCase& c) {
        return os << "column " << static_cast<int>(std::to_underlying(c.column)) << " = \""
                  << c.value << '"';
    }
};

class ParseRowQuoteFieldError : public ::testing::TestWithParam<FieldErrorCase> {};

TEST_P(ParseRowQuoteFieldError, IsReported) {
    Fields f = quote_fields();
    set(f, GetParam().column, GetParam().value);
    const auto row = parse(f, 42);
    ASSERT_FALSE(row.has_value());
    EXPECT_EQ(row.error().kind, GetParam().kind);
    EXPECT_EQ(row.error().line, 42u);
}

INSTANTIATE_TEST_SUITE_P(
    Cases, ParseRowQuoteFieldError,
    ::testing::Values(
        // Row type
        FieldErrorCase{Column::Type, "", CsvErrorKind::UnknownRowType},
        FieldErrorCase{Column::Type, "q", CsvErrorKind::UnknownRowType},
        FieldErrorCase{Column::Type, "X", CsvErrorKind::UnknownRowType},
        FieldErrorCase{Column::Type, "QT", CsvErrorKind::UnknownRowType},
        FieldErrorCase{Column::Type, " Q", CsvErrorKind::UnknownRowType},
        // Symbol
        FieldErrorCase{Column::Symbol, "", CsvErrorKind::BadSymbol},
        FieldErrorCase{Column::Symbol, "ABCDEFGHIJKLM", CsvErrorKind::BadSymbol},  // 13 chars
        // Prices
        FieldErrorCase{Column::BidPrice, "", CsvErrorKind::BadPrice},
        FieldErrorCase{Column::BidPrice, "abc", CsvErrorKind::BadPrice},
        FieldErrorCase{Column::BidPrice, "87.37001", CsvErrorKind::BadPrice},  // 5 decimals
        FieldErrorCase{Column::BidPrice, "8.7.3", CsvErrorKind::BadPrice},
        FieldErrorCase{Column::AskPrice, "", CsvErrorKind::BadPrice},
        FieldErrorCase{Column::AskPrice, "87,49", CsvErrorKind::BadPrice},
        // Quantities
        FieldErrorCase{Column::BidQty, "", CsvErrorKind::BadQty},
        FieldErrorCase{Column::BidQty, "-1", CsvErrorKind::BadQty},
        FieldErrorCase{Column::BidQty, "1.5", CsvErrorKind::BadQty},
        FieldErrorCase{Column::BidQty, "abc", CsvErrorKind::BadQty},
        FieldErrorCase{Column::AskQty, "", CsvErrorKind::BadQty},
        FieldErrorCase{Column::AskQty, "4294967296", CsvErrorKind::BadQty}));  // uint32 max + 1

class ParseRowTradeFieldError : public ::testing::TestWithParam<FieldErrorCase> {};

TEST_P(ParseRowTradeFieldError, IsReported) {
    Fields f = trade_fields();
    set(f, GetParam().column, GetParam().value);
    const auto row = parse(f, 42);
    ASSERT_FALSE(row.has_value());
    EXPECT_EQ(row.error().kind, GetParam().kind);
    EXPECT_EQ(row.error().line, 42u);
}

INSTANTIATE_TEST_SUITE_P(
    Cases, ParseRowTradeFieldError,
    ::testing::Values(FieldErrorCase{Column::Symbol, "", CsvErrorKind::BadSymbol},
                      FieldErrorCase{Column::Price, "", CsvErrorKind::BadPrice},
                      FieldErrorCase{Column::Price, "x248", CsvErrorKind::BadPrice},
                      FieldErrorCase{Column::Price, "248.530001", CsvErrorKind::BadPrice},
                      FieldErrorCase{Column::Qty, "", CsvErrorKind::BadQty},
                      FieldErrorCase{Column::Qty, "0x10", CsvErrorKind::BadQty},
                      FieldErrorCase{Column::Qty, "4294967296", CsvErrorKind::BadQty},
                      FieldErrorCase{Column::Aggressor, "", CsvErrorKind::BadAggressor},
                      FieldErrorCase{Column::Aggressor, "?", CsvErrorKind::BadAggressor},
                      FieldErrorCase{Column::Aggressor, "X", CsvErrorKind::BadAggressor},
                      FieldErrorCase{Column::Aggressor, "b", CsvErrorKind::BadAggressor},
                      FieldErrorCase{Column::Aggressor, "BS", CsvErrorKind::BadAggressor},
                      FieldErrorCase{Column::Aggressor, " B", CsvErrorKind::BadAggressor}));

// ---------------------------------------------------------------------------------------------
// QTReader: open
// ---------------------------------------------------------------------------------------------

TEST(QTReaderOpen, MissingFileIsFileOpenError) {
    auto reader = QTReader::open("/nonexistent/slipstream/definitely_missing.csv");
    ASSERT_FALSE(reader.has_value());
    EXPECT_EQ(reader.error().kind, CsvErrorKind::FileOpenError);
    EXPECT_EQ(reader.error().line, 0u);
}

// ---------------------------------------------------------------------------------------------
// QTReader: header
// ---------------------------------------------------------------------------------------------

/// @brief A valid quote line, without a newline.
constexpr std::string_view kQuoteLine = "09:30:00.003,Q,SYNTH3,87.37,55,87.49,50,,,";
/// @brief A valid trade line, without a newline.
constexpr std::string_view kTradeLine = "09:30:00.190,T,SYNTH2,,,,,248.53,65,B";

TEST(QTReaderHeader, HeaderIsSkipped) {
    TempCsv csv{lines({kHeader, kQuoteLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_FALSE(result.error.has_value());
    ASSERT_EQ(result.rows.size(), 1u);
    EXPECT_EQ(std::get<Quote>(result.rows[0]), first_file_quote());
}

TEST(QTReaderHeader, HeaderIsOptional) {
    TempCsv csv{lines({kQuoteLine, kTradeLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_FALSE(result.error.has_value());
    EXPECT_EQ(result.rows.size(), 2u);
}

TEST(QTReaderHeader, CommentsBeforeHeaderAreFine) {
    TempCsv csv{lines({"# comment", "#", kHeader, kQuoteLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_FALSE(result.error.has_value());
    EXPECT_EQ(result.rows.size(), 1u);
}

TEST(QTReaderHeader, HeaderOnlyFileIsEmpty) {
    TempCsv csv{lines({"# comment", kHeader})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_FALSE(result.error.has_value());
    EXPECT_TRUE(result.rows.empty());
}

TEST(QTReaderHeader, HeaderAfterDataIsBadHeader) {
    TempCsv csv{lines({kQuoteLine, kHeader, kTradeLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_EQ(result.rows.size(), 1u);
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(result.error->kind, CsvErrorKind::BadHeader);
    EXPECT_EQ(result.error->line, 2u);
}

TEST(QTReaderHeader, RepeatedHeaderIsBadHeader) {
    TempCsv csv{lines({kHeader, kHeader, kQuoteLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_TRUE(result.rows.empty());
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(result.error->kind, CsvErrorKind::BadHeader);
    EXPECT_EQ(result.error->line, 2u);
}

class QTReaderHeaderMismatch : public ::testing::TestWithParam<std::string_view> {};

TEST_P(QTReaderHeaderMismatch, IsBadHeader) {
    // Decision encoded here: a record whose first field is "Timestamp" is a header attempt.
    // It must be the first record and match exactly; anything else is BadHeader.
    TempCsv csv{lines({"# comment", GetParam(), kQuoteLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_TRUE(result.rows.empty());
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(result.error->kind, CsvErrorKind::BadHeader);
    EXPECT_EQ(result.error->line, 2u);
}

INSTANTIATE_TEST_SUITE_P(
    Cases, QTReaderHeaderMismatch,
    ::testing::Values("Timestamp,Typ,Symbol,BidPrice,BidQty,AskPrice,AskQty,Price,Qty,Aggressor",
                      "Timestamp,Symbol,Type,BidPrice,BidQty,AskPrice,AskQty,Price,Qty,Aggressor",
                      "Timestamp,type,symbol,bidprice,bidqty,askprice,askqty,price,qty,aggressor",
                      "Timestamp,Type,Symbol,BidPrice,BidQty,AskPrice,AskQty,Price,Qty,"));

// ---------------------------------------------------------------------------------------------
// QTReader: timestamp ordering
// ---------------------------------------------------------------------------------------------

TEST(QTReaderOrdering, EqualTimestampsAreAllowed) {
    // Same-millisecond rows are intentional in the file.
    TempCsv csv{
        lines({"09:30:00.003,Q,SYNTH3,87.37,55,87.49,50,,,", "09:30:00.003,T,SYNTH3,,,,,87.40,10,S",
               "09:30:00.003,Q,SYNTH1,101.25,100,101.26,100,,,"})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_FALSE(result.error.has_value());
    EXPECT_EQ(result.rows.size(), 3u);
}

TEST(QTReaderOrdering, FirstRowMayBeAtTimeZero) {
    TempCsv csv{lines({"00:00:00.000,Q,SYNTH3,87.37,55,87.49,50,,,"})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_FALSE(result.error.has_value());
    EXPECT_EQ(result.rows.size(), 1u);
}

TEST(QTReaderOrdering, BackwardsTimestampIsAnError) {
    TempCsv csv{lines({kHeader, "09:30:01.000,Q,SYNTH3,87.37,55,87.49,50,,,",
                       "09:30:00.999,Q,SYNTH3,87.37,55,87.49,50,,,"})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_EQ(result.rows.size(), 1u);
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(result.error->kind, CsvErrorKind::TimestampWentBackwards);
    EXPECT_EQ(result.error->line, 3u);
}

TEST(QTReaderOrdering, FormatsMayBeMixedAndAreComparedAsNanoseconds) {
    // Decision encoded here: a file may mix HH:MM:SS.mmm and plain-nanosecond timestamps.
    TempCsv csv{lines({"34200003000000,Q,SYNTH3,87.37,55,87.49,50,,,",     // 09:30:00.003
                       "09:30:00.003,T,SYNTH3,,,,,87.40,10,S",             // equal: fine
                       "34200002999999,Q,SYNTH3,87.37,55,87.49,50,,,"})};  // 1 ns earlier
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_EQ(result.rows.size(), 2u);
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(result.error->kind, CsvErrorKind::TimestampWentBackwards);
    EXPECT_EQ(result.error->line, 3u);
}

// ---------------------------------------------------------------------------------------------
// QTReader: errors, EOF, ids
// ---------------------------------------------------------------------------------------------

TEST(QTReaderErrors, ParseErrorCarriesFileLineNumber) {
    TempCsv csv{
        lines({"# comment", kHeader, kQuoteLine, "09:30:00.004,Q,SYNTH3,bad,55,87.49,50,,,"})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_EQ(result.rows.size(), 1u);
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(result.error->kind, CsvErrorKind::BadPrice);
    EXPECT_EQ(result.error->line, 4u);
}

TEST(QTReaderErrors, TokenizerErrorsPassThrough) {
    TempCsv csv{lines({kHeader, "09:30:00.003,Q,SYNTH3,87.37,55"})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    EXPECT_TRUE(result.rows.empty());
    ASSERT_TRUE(result.error.has_value());
    EXPECT_EQ(result.error->kind, CsvErrorKind::TooFewFields);
    EXPECT_EQ(result.error->line, 2u);
}

TEST(QTReaderErrors, ParseErrorIsSticky) {
    TempCsv csv{lines({"09:30:00.003,X,SYNTH3,87.37,55,87.49,50,,,", kQuoteLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    for (int i = 0; i < 3; ++i) {
        auto row = reader->next();
        ASSERT_FALSE(row.has_value()) << "call " << i;
        EXPECT_EQ(row.error().kind, CsvErrorKind::UnknownRowType) << "call " << i;
        EXPECT_EQ(row.error().line, 1u) << "call " << i;
    }
}

TEST(QTReaderErrors, OrderingErrorIsSticky) {
    TempCsv csv{lines({"09:30:01.000,Q,SYNTH3,87.37,55,87.49,50,,,",
                       "09:30:00.000,Q,SYNTH3,87.37,55,87.49,50,,,",
                       "09:30:02.000,Q,SYNTH3,87.37,55,87.49,50,,,"})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    auto first = reader->next();
    ASSERT_TRUE(first.has_value() && first->has_value());
    for (int i = 0; i < 3; ++i) {
        auto row = reader->next();
        ASSERT_FALSE(row.has_value()) << "call " << i;
        EXPECT_EQ(row.error().kind, CsvErrorKind::TimestampWentBackwards) << "call " << i;
        EXPECT_EQ(row.error().line, 2u) << "call " << i;
    }
}

TEST(QTReaderEof, EmptyFileIsEof) {
    TempCsv csv{""};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    auto row = reader->next();
    ASSERT_TRUE(row.has_value());
    EXPECT_FALSE(row->has_value());
}

TEST(QTReaderEof, EofIsRepeatable) {
    TempCsv csv{lines({kQuoteLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    auto first = reader->next();
    ASSERT_TRUE(first.has_value());
    ASSERT_TRUE(first->has_value());
    for (int i = 0; i < 3; ++i) {
        auto row = reader->next();
        ASSERT_TRUE(row.has_value()) << "call " << i;
        EXPECT_FALSE(row->has_value()) << "call " << i;
    }
}

TEST(QTReaderIds, TradeIdIsThePhysicalLineNumber) {
    // The quote shares the trades' timestamp: kQuoteLine is earlier than kTradeLine, so using it
    // here would (correctly) be TimestampWentBackwards.
    TempCsv csv{lines({"# comment", kHeader, "", kTradeLine,
                       "09:30:00.190,Q,SYNTH3,87.37,55,87.49,50,,,", kTradeLine})};
    auto reader = QTReader::open(csv.path());
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    ASSERT_FALSE(result.error.has_value())
        << "line " << result.error->line << ": " << to_string(result.error->kind);
    ASSERT_EQ(result.rows.size(), 3u);
    EXPECT_EQ(std::get<Trade>(result.rows[0]).id, 4);
    EXPECT_EQ(std::get<Trade>(result.rows[2]).id, 6);
}

// ---------------------------------------------------------------------------------------------
// The real replay file (ticket 8 "done when")
// ---------------------------------------------------------------------------------------------

TEST(QTReaderRealFile, ReadsQandT) {
    auto reader = QTReader::open(SLIPSTREAM_DATA_DIR "/QandT.csv");
    ASSERT_TRUE(reader.has_value());

    const auto result = read_all(*reader);
    ASSERT_FALSE(result.error.has_value())
        << "line " << result.error->line << ": " << to_string(result.error->kind);
    ASSERT_EQ(result.rows.size(), 10'000u);

    std::size_t quotes = 0;
    std::size_t trades = 0;
    std::map<std::string, std::size_t> per_symbol;
    std::uint64_t prev_ts = 0;
    for (const auto& row : result.rows) {
        std::visit(
            [&](const auto& msg) {
                EXPECT_GE(msg.ts_ns, prev_ts) << "timestamps must be non-decreasing";
                prev_ts = msg.ts_ns;
                ++per_symbol[std::string{msg.symbol.view()}];
            },
            row);
        if (std::holds_alternative<Quote>(row)) {
            ++quotes;
        } else {
            ++trades;
        }
    }
    EXPECT_EQ(quotes, 6'905u);
    EXPECT_EQ(trades, 3'095u);
    EXPECT_EQ(per_symbol, (std::map<std::string, std::size_t>{{"SYNTH1", 3'200},
                                                              {"SYNTH2", 2'400},
                                                              {"SYNTH3", 900},
                                                              {"SYNTH4", 2'500},
                                                              {"SYNTH5", 1'000}}));

    // Spot checks: first quote, first trade, last row.
    EXPECT_EQ(std::get<Quote>(result.rows[0]), first_file_quote());
    EXPECT_EQ(std::get<Trade>(result.rows[3]), first_file_trade());  // line 25 = 4th data row
    EXPECT_EQ(std::get<Trade>(result.rows.back()), (Trade{.symbol = sym("SYNTH3"),
                                                          .ts_ns = hms(10, 30, 56, 755),
                                                          .qty = 22,
                                                          .px = Price::from_raw(872'600),
                                                          .aggressor = Aggressor::Sell,
                                                          .id = 10'021}));
}

}  // namespace
