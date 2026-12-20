#pragma once

/// @file
/// @brief Error type shared by CsvReader and QTReader.

#include <cstddef>
#include <cstdint>
#include <string_view>

namespace slipstream::replay {

/// @brief Why a CSV record could not be read or parsed.
///
/// FileOpenError through TooManyFields come from CsvReader. The rest come from QTReader /
/// parse_row().
enum class CsvErrorKind : std::uint8_t {
    FileOpenError = 0,       ///< The file could not be opened.
    ReadError,               ///< The stream failed for a reason other than end of file.
    TooFewFields,            ///< The line has fewer than `Columns` fields.
    TooManyFields,           ///< The line has more than `Columns` fields.
    BadHeader,               ///< A header line that is malformed, repeated, or not first.
    UnknownRowType,          ///< The Type field is not exactly "Q" or "T".
    BadTimestamp,            ///< The timestamp is neither valid `HH:MM:SS.mmm` nor nanoseconds.
    BadSymbol,               ///< The symbol is empty or too long.
    BadPrice,                ///< A price field is not a valid fixed-point decimal.
    BadQty,                  ///< A quantity field is not a valid unsigned integer.
    BadAggressor,            ///< The aggressor is not "B" or "S" (blank included).
    TimestampWentBackwards,  ///< The row's timestamp is earlier than the previous row's.
};

/// @brief Name of a CsvErrorKind, for log messages.
[[nodiscard]] constexpr std::string_view to_string(CsvErrorKind kind) noexcept {
    switch (kind) {
        case CsvErrorKind::FileOpenError:
            return "FileOpenError";
        case CsvErrorKind::ReadError:
            return "ReadError";
        case CsvErrorKind::TooFewFields:
            return "TooFewFields";
        case CsvErrorKind::TooManyFields:
            return "TooManyFields";
        case CsvErrorKind::BadHeader:
            return "BadHeader";
        case CsvErrorKind::UnknownRowType:
            return "UnknownRowType";
        case CsvErrorKind::BadTimestamp:
            return "BadTimestamp";
        case CsvErrorKind::BadSymbol:
            return "BadSymbol";
        case CsvErrorKind::BadPrice:
            return "BadPrice";
        case CsvErrorKind::BadQty:
            return "BadQty";
        case CsvErrorKind::BadAggressor:
            return "BadAggressor";
        case CsvErrorKind::TimestampWentBackwards:
            return "TimestampWentBackwards";
    }

    return "Unknown";
}

/// @brief A CsvReader failure and where it happened.
struct CsvError {
    std::size_t line;   ///< 1-based line; 0 for FileOpenError; approximate for ReadError.
    CsvErrorKind kind;  ///< What went wrong.
};

}  // namespace slipstream::replay
