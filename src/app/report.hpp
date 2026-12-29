#pragma once

/// @file
/// @brief The end-of-session report.

#include <string>

#include "app/session_end.hpp"
#include "engine/engine.hpp"
#include "perf/latency_recorder.hpp"

namespace slipstream::app {

/// @brief The report printed when the session ends (spec §2.3 layout).
///
/// M2 has no orders, so it reports what the engine saw: the symbol, who ended the session and
/// why, message counts, the final L1 book and the rolling VWAP. M3 adds its execution lines
/// (executed qty, average fill, slippage, participation) under the same header and alignment.
/// The tick-to-order lines (M4) close the report: p50 / p99 / p99.9 in microseconds, as in the
/// spec, then the sample count and the max. With no orders sent they read "n/a".
/// @return The report, one "label  value" line each, ending in a newline.
[[nodiscard]] std::string format_report(const engine::Engine& engine, const SessionEnd& end,
                                        const perf::LatencySummary& latency);

}  // namespace slipstream::app
