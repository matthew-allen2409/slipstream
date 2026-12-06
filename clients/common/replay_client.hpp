#pragma once

/// @file
/// @brief The replay loop shared by md_client and oe_client.

#include <algorithm>
#include <chrono>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <print>
#include <span>
#include <string_view>
#include <variant>

#include "client_args.hpp"
#include "codec/format.hpp"  // IWYU pragma: keep
#include "pacer.hpp"
#include "qt_reader.hpp"

namespace slipstream::replay {

namespace detail {

inline std::chrono::nanoseconds row_ts(const Row& row) {
    const auto ts = std::visit([](const auto& r) { return r.ts_ns; }, row);
    return std::chrono::nanoseconds(static_cast<std::int64_t>(ts));
}

inline void report_csv_error(std::string_view name, const CsvError& err) {
    std::println(stderr, "{}: bad CSV at line {}: {}", name, err.line, to_string(err.kind));
}

inline void print_stats(std::size_t rows_read, std::chrono::nanoseconds max_late) {
    std::println(stderr, "Rows read: {}", rows_read);
    std::println(stderr, "Max wake delay: {}", max_late);
}

}  // namespace detail

/// @brief Runs a replay client: parses the CLI, then prints every `Msg` row on schedule.
///
/// Every row (of either type) counts towards "Rows read", but only `Msg` rows are paced and
/// printed. The schedule is anchored to the first row of the file, whatever its type, so both
/// clients share one timeline (README Assumption 10).
/// @tparam Msg codec::Quote for md_client, codec::Trade for oe_client.
/// @param name Program name used in usage and error messages.
/// @return The process exit code: 0 on success or help, 1 on a CSV error, 2 on bad arguments.
template <typename Msg>
int run_replay_client(std::string_view name, int argc, char** argv) {
    const auto parsed = parse_client_args(std::span(argv, static_cast<std::size_t>(argc)));
    if (!parsed) {
        if (parsed.error().kind == ClientArgsError::Kind::HelpRequested) {
            std::print("usage: {} [options]\n{}", name, client_usage());
            return 0;
        }
        std::print(stderr, "{}: {}\nusage: {} [options]\n{}", name, parsed.error().message, name,
                   client_usage());
        return 2;
    }

    const ClientOptions& options = *parsed;
    auto reader = QTReader::open(options.csv_path);
    if (!reader) {
        std::println(stderr, "{}: cannot open {}: {}", name, options.csv_path,
                     to_string(reader.error().kind));
        return 1;
    }

    const auto first_row = reader->next();
    if (!first_row) {
        detail::report_csv_error(name, first_row.error());
        return 1;
    }
    if (!*first_row) {
        detail::print_stats(0, std::chrono::nanoseconds{0});
        return 0;
    }

    SteadyClock clock{};
    Pacer pacer{clock, detail::row_ts(**first_row)};
    pacer.start();

    std::size_t rows_read{0};
    std::chrono::nanoseconds max_late{0};
    auto handle = [&](const Row& row) {
        ++rows_read;
        const auto* msg = std::get_if<Msg>(&row);
        if (msg == nullptr) {
            return;
        }

        const auto late = pacer.wait_until_due(detail::row_ts(row));
        max_late = std::max(max_late, late);
        std::println("{}", *msg);
    };

    bool failed = false;
    std::optional<Row> row = *first_row;
    while (row) {
        handle(*row);

        auto next = reader->next();
        if (!next) {
            detail::report_csv_error(name, next.error());
            failed = true;
            break;
        }
        row = *next;
    }

    detail::print_stats(rows_read, max_late);
    return failed ? 1 : 0;
}

}  // namespace slipstream::replay
