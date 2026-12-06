#pragma once

/// @file
/// @brief The paced row loop shared by md_client and oe_client.

#include <algorithm>
#include <chrono>
#include <concepts>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>
#include <variant>

#include "codec/messages.hpp"
#include "csv_error.hpp"
#include "pacer.hpp"
#include "qt_reader.hpp"

namespace slipstream::replay {

/// @brief Counters reported when a replay finishes.
struct ReplayStats {
    std::size_t rows_read{0};              ///< Every row read, of either type.
    std::chrono::nanoseconds max_late{0};  ///< Worst lateness of a paced row.
};

/// @brief How replay_rows() finished, plus its stats.
///
/// If neither `csv_error` nor `stopped` is set, the whole file was replayed.
struct ReplayResult {
    ReplayStats stats;
    std::optional<CsvError> csv_error;  ///< Set if the CSV went bad mid-file.
    bool stopped{false};                ///< Set if the handler or the wait returned false.
};

/// @brief A row's timestamp as a duration, for the Pacer.
[[nodiscard]] inline std::chrono::nanoseconds row_ts(const Row& row) {
    const auto ts = std::visit([](const auto& r) { return r.ts_ns; }, row);
    return std::chrono::nanoseconds(static_cast<std::int64_t>(ts));
}

/// @brief One of the two message types a Row can hold.
template <typename Msg>
concept RowMessage = std::same_as<Msg, codec::Quote> || std::same_as<Msg, codec::Trade>;

/// @brief Called with each due message. Returns true to keep going, false to stop the replay.
template <typename F, typename Msg>
concept MessageHandler =
    std::invocable<F&, const Msg&> && std::same_as<std::invoke_result_t<F&, const Msg&>, bool>;

/// @brief Waits until a deadline some way other than sleeping. Returns true to go on and hand the
/// row to the handler, false to stop the replay (the row is not handed on).
///
/// Must not return true before the deadline: replay_rows() trusts it and hands the row on.
/// The deadline may already have passed when it is called (the row is overdue).
template <typename W, typename Clock>
concept DeadlineWait = std::invocable<W&, typename Clock::time_point> &&
                       std::same_as<std::invoke_result_t<W&, typename Clock::time_point>, bool>;

/// @brief Replays rows from @p first onwards, handing each `Msg` row to @p on_msg when it is due.
///
/// Every row counts towards ReplayStats::rows_read, but only `Msg` rows are paced and handed on.
/// Rows of the other type are skipped without waiting. The pacer must already be started.
///
/// @tparam Msg codec::Quote for md_client, codec::Trade for oe_client.
/// @param reader Positioned just after @p first.
/// @param first The first row of the file, or std::nullopt if the file had no rows.
/// @param on_msg Called once per `Msg` row, after waiting for its deadline.
/// @param wait Called with each `Msg` row's deadline instead of sleeping until it. oe_client uses
///        this to read the socket while it waits. Lateness is measured when it returns.
/// @return The stats, and whether the replay stopped early (CSV error, or on_msg or wait
///         returned false).
template <RowMessage Msg, ReplayClock Clock, MessageHandler<Msg> OnMsg, DeadlineWait<Clock> Wait>
[[nodiscard]] ReplayResult replay_rows(QTReader& reader, Pacer<Clock>& pacer,
                                       std::optional<Row> first, OnMsg on_msg, Wait wait) {
    ReplayResult result{};
    std::optional<Row> row = first;
    while (row) {
        ++result.stats.rows_read;

        if (const auto* msg = std::get_if<Msg>(&*row)) {
            const auto due = pacer.deadline(row_ts(*row));
            if (!wait(due)) {
                result.stopped = true;
                return result;
            }
            result.stats.max_late = std::max(result.stats.max_late, pacer.lateness(due));
            if (!on_msg(*msg)) {
                result.stopped = true;
                return result;
            }
        }

        auto next = reader.next();
        if (!next) {
            result.csv_error = next.error();
            return result;
        }
        row = *next;
    }
    return result;
}

/// @brief As above, waiting by sleeping on the pacer's clock (md_client).
template <RowMessage Msg, ReplayClock Clock, MessageHandler<Msg> OnMsg>
[[nodiscard]] ReplayResult replay_rows(QTReader& reader, Pacer<Clock>& pacer,
                                       std::optional<Row> first, OnMsg on_msg) {
    return replay_rows<Msg>(reader, pacer, first, std::move(on_msg),
                            [&pacer](typename Clock::time_point due) {
                                pacer.sleep_until(due);
                                return true;
                            });
}

}  // namespace slipstream::replay
