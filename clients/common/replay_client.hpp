#pragma once

/// @file
/// @brief Start-up shared by md_client and oe_client, and the interface each client implements.
///
/// run_replay_client() does everything that is the same for both clients: parse the command
/// line, open the CSV, read the first row and build the Pacer. It then hands a ReplayContext to
/// the client's role (MdClient, OeClient), which decides what to do with the rows.

#include <chrono>
#include <concepts>
#include <cstddef>
#include <optional>
#include <print>
#include <span>
#include <string_view>

#include "client_args.hpp"
#include "csv_error.hpp"
#include "pacer.hpp"
#include "qt_reader.hpp"
#include "replay_rows.hpp"

namespace slipstream::replay {

/// @brief Everything a client role needs to run. Owned by run_replay_client().
///
/// The pacer is built (anchored to the file's first row) but not started: the role calls
/// `pacer.start()` when replay should begin, e.g. once the server's OPEN arrives.
struct ReplayContext {
    std::string_view name;         ///< Program name, for messages.
    const ClientOptions& options;  ///< Parsed command line.
    QTReader& reader;              ///< Positioned just after first_row.
    Pacer<SteadyClock>& pacer;     ///< Not yet started.
    std::optional<Row> first_row;  ///< The file's first row; std::nullopt if it had none.
};

/// @brief What a client role must provide to be run by run_replay_client().
///
/// - `C::kName`: the program name, used in usage and error messages.
/// - `c.run(ctx)`: does the client's work and returns the process exit code.
template <typename C>
concept ReplayClientRole =
    std::default_initializable<C> && requires(C& client, ReplayContext& ctx) {
        { C::kName } -> std::convertible_to<std::string_view>;
        { client.run(ctx) } -> std::same_as<int>;
    };

/// @brief Prints a CSV error in the clients' standard format.
inline void report_csv_error(std::string_view name, const CsvError& err) {
    std::println(stderr, "{}: bad CSV at line {}: {}", name, err.line, to_string(err.kind));
}

/// @brief Prints a replay's stats (and its CSV error, if any) and returns the exit code.
/// @return 1 if the CSV went bad, otherwise 0.
inline int report_replay(std::string_view name, const ReplayResult& result) {
    if (result.csv_error) {
        report_csv_error(name, *result.csv_error);
    }
    std::println(stderr, "Rows read: {}", result.stats.rows_read);
    std::println(stderr, "Max wake delay: {}", result.stats.max_late);
    return result.csv_error ? 1 : 0;
}

/// @brief Runs a replay client: parses the CLI, opens the CSV, then calls `Client::run`.
///
/// The pacer is anchored to the first row of the file, whatever its type, so both clients share
/// one timeline (README Assumption 10).
/// @return The process exit code: 0 on success or help, 1 on a CSV error, 2 on bad arguments,
///         or whatever `Client::run` returns.
template <ReplayClientRole Client>
int run_replay_client(int argc, char** argv) {
    constexpr std::string_view name = Client::kName;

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

    auto first_row = reader->next();
    if (!first_row) {
        report_csv_error(name, first_row.error());
        return 1;
    }

    SteadyClock clock{};
    const auto anchor = *first_row ? row_ts(**first_row) : std::chrono::nanoseconds{0};
    Pacer pacer{clock, anchor};

    ReplayContext ctx{.name = name,
                      .options = options,
                      .reader = *reader,
                      .pacer = pacer,
                      .first_row = *first_row};
    Client client{};
    return client.run(ctx);
}

}  // namespace slipstream::replay
