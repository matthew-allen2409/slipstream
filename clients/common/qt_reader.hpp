#pragma once

/// @file
/// @brief Reads the quotes-and-trades (Q&T) replay CSV into Quote / Trade messages.
///
/// This is the layer above CsvReader: CsvReader splits lines into fields, and this file gives
/// those fields meaning (header, column types, timestamp ordering).

#include <codec/messages.hpp>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <optional>
#include <string>
#include <utility>
#include <variant>

#include "csv_error.hpp"
#include "csv_reader.hpp"

namespace slipstream::replay {

/// @brief One parsed data row: a quote or a trade.
using Row = std::variant<codec::Quote, codec::Trade>;

/// @brief Number of columns in every Q&T data line.
inline constexpr std::size_t kColumns{10};

/// @brief Column positions in a Q&T line, for CsvRecord::get().
///
/// Every line has all ten columns. Quote rows use BidPrice..AskQty and trade rows use
/// Price..Aggressor; the columns a row type does not use are ignored.
enum class Column : std::uint8_t {
    Timestamp = 0,  ///< `HH:MM:SS.mmm`, or a plain count of nanoseconds.
    Type = 1,       ///< "Q" for a quote, "T" for a trade.
    Symbol = 2,     ///< Instrument name, 1 to core::Symbol::kSize characters.
    BidPrice = 3,   ///< Quote: best bid price (decimal).
    BidQty = 4,     ///< Quote: best bid size.
    AskPrice = 5,   ///< Quote: best ask price (decimal).
    AskQty = 6,     ///< Quote: best ask size.
    Price = 7,      ///< Trade: traded price (decimal).
    Qty = 8,        ///< Trade: traded quantity.
    Aggressor = 9,  ///< Trade: "B", "S", or blank for unknown.
    Count = 10,     ///< Number of columns; not a real column.
};

static_assert(std::to_underlying(Column::Count) == kColumns);

/// @brief Turns one tokenized Q&T data line into a Quote or Trade.
///
/// Checks the timestamp first, then dispatches on the Type column. Only the columns used by
/// that row type are parsed. A trade's id is the record's physical line number.
///
/// @param record A data line from CsvReader (not the header).
/// @return The row, or a CsvError carrying `record.line`: BadTimestamp, UnknownRowType,
///         BadSymbol, BadPrice, BadQty or BadAggressor.
[[nodiscard]] std::expected<Row, CsvError> parse_row(const CsvRecord<kColumns>& record) noexcept;

/// @brief Reads a Q&T CSV file one Quote / Trade at a time.
///
/// - An optional header line is accepted, but only as the first record; it must match exactly.
/// - Timestamps must be non-decreasing across the file.
/// - Errors are sticky: after next() fails, every later call returns the same error.
/// - At end of file next() returns std::nullopt, on that call and every call after it.
///
/// Move-only, because it owns its CsvReader.
class QTReader {
public:
    /// @brief Opens `path` for reading.
    /// @return The reader, or a CsvError with kind FileOpenError and line 0.
    [[nodiscard]] static std::expected<QTReader, CsvError> open(const std::string& path);

    /// @brief Reads the next quote or trade.
    ///
    /// Skips comments, blank lines and the header.
    ///
    /// @return The next row; std::nullopt at end of file; or a CsvError, either passed through
    ///         from CsvReader or from parse_row(), BadHeader or TimestampWentBackwards.
    [[nodiscard]] std::expected<std::optional<Row>, CsvError> next();

private:
    /// @brief Takes ownership of an opened CsvReader. Use open() instead.
    explicit QTReader(CsvReader<kColumns>&&);

    /// @brief Records `err` as the sticky error and returns it, ready to be returned from next().
    std::unexpected<CsvError> fail(CsvError err) noexcept {
        m_err = err;
        return std::unexpected{err};
    }

    /// The underlying tokenizer.
    CsvReader<kColumns> m_csv_reader;
    /// Timestamp of the last row returned, for the ordering check.
    std::uint64_t m_last_ts{0};
    /// True once any record has been read, so a later header is rejected.
    bool m_seen_first_record{false};
    /// Set once next() has failed; returned by every later call.
    std::optional<CsvError> m_err{std::nullopt};
};

}  // namespace slipstream::replay
