/// @file
/// @brief QTReader and parse_row: turn tokenized Q&T CSV records into Quote / Trade rows.

#include "qt_reader.hpp"

#include <array>
#include <charconv>
#include <concepts>
#include <cstdint>
#include <expected>
#include <optional>
#include <string_view>

#include "codec/messages.hpp"
#include "core/fixed_point.hpp"
#include "core/parse_fixed.hpp"
#include "csv_error.hpp"

namespace slipstream::replay {

/// @brief The only header line QTReader accepts, field by field, in Column order.
constexpr std::array<std::string_view, kColumns> kHeaderFields{
    "Timestamp", "Type",   "Symbol", "BidPrice", "BidQty",
    "AskPrice",  "AskQty", "Price",  "Qty",      "Aggressor"};

namespace {
/// @brief Checks whether `record` is exactly the expected header (see kHeaderFields).
/// @return True if every field matches its kHeaderFields entry exactly.
[[nodiscard]] constexpr bool is_expected_header(const CsvRecord<kColumns>& record) noexcept {
    return std::ranges::equal(record.fields, kHeaderFields);
}

/// @brief Builds an error of `kind` at `record`'s line, ready to return from a parse function.
[[nodiscard]] constexpr std::unexpected<CsvError> row_error(const CsvRecord<kColumns>& record,
                                                            CsvErrorKind kind) noexcept {
    return std::unexpected{CsvError{.line = record.line, .kind = kind}};
}

/// @brief Parses a base-10 unsigned integer that must fill the whole of `str`.
///
/// Rejects empty input, signs, whitespace, trailing characters ("12abc", "1.5", "0x10") and
/// values that do not fit in T.
///
/// @tparam T Unsigned integer type to produce.
/// @return The value, or std::nullopt if `str` is not exactly a number that fits in T.
template <std::unsigned_integral T>
[[nodiscard]] constexpr std::optional<T> parse_uint(std::string_view str) noexcept {
    T result{};

    const auto [ptr, ec] = std::from_chars(str.data(), str.data() + str.size(), result);

    if (ec != std::errc{} || (ptr != str.data() + str.size())) {
        return std::nullopt;
    }

    return result;
}

/// @brief Parses an `HH:MM:SS.mmm` time of day into nanoseconds since midnight.
///
/// The format is fixed width: exactly two digits each for hours, minutes and seconds, and
/// exactly three for milliseconds. Hours must be 0-23; minutes and seconds 0-59.
///
/// @return Nanoseconds since midnight, or std::nullopt if `timestamp` is malformed or out of range.
[[nodiscard]] constexpr std::optional<std::uint64_t> parse_hms_ts(
    std::string_view timestamp) noexcept {
    // Shape check first: substr() below relies on the length being exactly 12.
    if (timestamp.size() != 12 || timestamp[2] != ':' || timestamp[5] != ':' || timestamp[8] != '.')
        [[unlikely]] {
        return std::nullopt;
    }

    const auto hours = parse_uint<std::uint32_t>(timestamp.substr(0, 2));
    const auto minutes = parse_uint<std::uint32_t>(timestamp.substr(3, 2));
    const auto seconds = parse_uint<std::uint32_t>(timestamp.substr(6, 2));
    const auto milliseconds = parse_uint<std::uint32_t>(timestamp.substr(9, 3));

    if (!hours || !minutes || !seconds || !milliseconds) [[unlikely]] {
        return std::nullopt;
    }

    if (*hours > 23 || *minutes > 59 || *seconds > 59) [[unlikely]] {
        return std::nullopt;
    }

    constexpr std::uint64_t kNanoseconds_per_ms{1'000'000};
    constexpr std::uint64_t kNanoseconds_per_second{1'000'000'000};
    constexpr std::uint64_t kNanoseconds_per_minute{60 * kNanoseconds_per_second};
    constexpr std::uint64_t kNanoseconds_per_hour{60 * kNanoseconds_per_minute};

    return *hours * kNanoseconds_per_hour + *minutes * kNanoseconds_per_minute +
           *seconds * kNanoseconds_per_second + *milliseconds * kNanoseconds_per_ms;
}

/// @brief Parses a timestamp field in either supported format.
///
/// A field containing ':' is parsed as `HH:MM:SS.mmm` (see parse_hms_ts()); anything else as a
/// plain unsigned count of nanoseconds.
///
/// @return Nanoseconds, or std::nullopt if the field is not a valid timestamp.
[[nodiscard]] constexpr std::optional<std::uint64_t> parse_timestamp(
    std::string_view timestamp) noexcept {
    return timestamp.contains(':') ? parse_hms_ts(timestamp) : parse_uint<std::uint64_t>(timestamp);
}

/// @brief Parses a symbol field.
/// @return The symbol, or std::nullopt if it is empty or longer than core::Symbol::kSize.
[[nodiscard]] constexpr std::optional<core::Symbol> parse_symbol(std::string_view symbol) noexcept {
    return core::Symbol::from_string(symbol);
}

/// @brief Parses a decimal price field such as "101.25" into fixed point.
/// @return The price, or std::nullopt if core::parse_price() rejects it.
[[nodiscard]] constexpr std::optional<core::Price> parse_price(std::string_view str) noexcept {
    const auto price{core::parse_price(str)};

    if (!price) [[unlikely]] {
        return std::nullopt;
    }

    return *price;
}

/// @brief Parses a quantity field: a base-10 integer in the full core::Qty range.
/// @return The quantity, or std::nullopt if the field is not a valid quantity.
[[nodiscard]] constexpr std::optional<core::Qty> parse_qty(std::string_view str) noexcept {
    return parse_uint<core::Qty>(str);
}

/// @brief Parses a trade's aggressor field.
///
/// "B" is Buy and "S" is Sell. Matching is exact and case-sensitive. A trade must have a side, so
/// a blank field is an error like any other text (README Assumption 8).
///
/// @return The aggressor, or std::nullopt for any other text, including blank.
[[nodiscard]] constexpr std::optional<codec::Aggressor> parse_aggressor(
    std::string_view str) noexcept {
    if (str == "B") {
        return codec::Aggressor::Buy;
    }
    if (str == "S") {
        return codec::Aggressor::Sell;
    }

    return std::nullopt;
}

/// @brief Builds a Trade from a record whose Type field is "T".
///
/// Reads Symbol, Price, Qty and Aggressor; quote columns are ignored. The trade id is the
/// record's physical line number.
///
/// @param record The tokenized CSV line.
/// @param ts_ns  The record's already-parsed timestamp, in nanoseconds.
/// @return The trade, or a CsvError (BadSymbol, BadPrice, BadQty, BadAggressor) carrying
///         `record.line`.
[[nodiscard]] constexpr std::expected<Row, CsvError> parse_trade(const CsvRecord<kColumns>& record,
                                                                 std::uint64_t ts_ns) noexcept {
    const auto symbol{parse_symbol(record.get<Column::Symbol>())};
    const auto price{parse_price(record.get<Column::Price>())};
    const auto qty{parse_qty(record.get<Column::Qty>())};
    const auto aggressor{parse_aggressor(record.get<Column::Aggressor>())};

    if (!symbol) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadSymbol);
    }
    if (!price) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadPrice);
    }
    if (!qty) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadQty);
    }
    if (!aggressor) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadAggressor);
    }

    return codec::Trade{
        .symbol = *symbol,
        .ts_ns = ts_ns,
        .qty = *qty,
        .px = *price,
        .aggressor = *aggressor,
        .id = static_cast<std::int64_t>(record.line),
    };
}

/// @brief Builds a Quote from a record whose Type field is "Q".
///
/// Reads Symbol, BidPrice, BidQty, AskPrice and AskQty; trade columns are ignored.
///
/// @param record The tokenized CSV line.
/// @param ts_ns  The record's already-parsed timestamp, in nanoseconds.
/// @return The quote, or a CsvError (BadSymbol, BadPrice, BadQty) carrying `record.line`.
[[nodiscard]] constexpr std::expected<Row, CsvError> parse_quote(const CsvRecord<kColumns>& record,
                                                                 std::uint64_t ts_ns) noexcept {
    const auto symbol{parse_symbol(record.get<Column::Symbol>())};
    const auto bid_price{parse_price(record.get<Column::BidPrice>())};
    const auto bid_qty{parse_qty(record.get<Column::BidQty>())};
    const auto ask_price{parse_price(record.get<Column::AskPrice>())};
    const auto ask_qty{parse_qty(record.get<Column::AskQty>())};

    if (!symbol) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadSymbol);
    }
    if (!bid_price || !ask_price) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadPrice);
    }
    if (!bid_qty || !ask_qty) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadQty);
    }

    return codec::Quote{.symbol = *symbol,
                        .ts_ns = ts_ns,
                        .bid_qty = *bid_qty,
                        .bid_px = *bid_price,
                        .ask_qty = *ask_qty,
                        .ask_px = *ask_price};
}

}  // namespace

std::expected<Row, CsvError> parse_row(const CsvRecord<kColumns>& record) noexcept {
    const auto timestamp{parse_timestamp(record.get<Column::Timestamp>())};
    if (!timestamp) [[unlikely]] {
        return row_error(record, CsvErrorKind::BadTimestamp);
    }

    const auto type{record.get<Column::Type>()};
    if (type == "Q") {
        return parse_quote(record, *timestamp);
    }
    if (type == "T") {
        return parse_trade(record, *timestamp);
    }

    return row_error(record, CsvErrorKind::UnknownRowType);
}

std::expected<QTReader, CsvError> QTReader::open(const std::string& path) {
    return CsvReader<kColumns>::open(path).transform(
        [](CsvReader<kColumns>&& reader) { return QTReader{std::move(reader)}; });
}

std::expected<std::optional<Row>, CsvError> QTReader::next() {
    if (m_err) [[unlikely]] {
        return std::unexpected{*m_err};
    }

    auto record = m_csv_reader.next();

    if (!record) [[unlikely]] {
        return fail(record.error());
    }

    if (!*record) {
        return std::nullopt;
    }

    auto& rec = **record;

    bool is_first = !m_seen_first_record;
    m_seen_first_record = true;
    if (rec.get<Column::Timestamp>() == "Timestamp") {
        if (!is_first || !is_expected_header(rec)) [[unlikely]] {
            return fail({.line = rec.line, .kind = CsvErrorKind::BadHeader});
        }
        return next();
    }

    auto row = parse_row(rec);
    if (!row) [[unlikely]] {
        return fail(row.error());
    }

    const auto ts = std::visit([](const auto& r) { return r.ts_ns; }, *row);
    if (ts < m_last_ts) [[unlikely]] {
        return fail({.line = rec.line, .kind = CsvErrorKind::TimestampWentBackwards});
    }
    m_last_ts = ts;

    return *row;
}

QTReader::QTReader(CsvReader<kColumns>&& reader) : m_csv_reader{std::move(reader)} {}

}  // namespace slipstream::replay
