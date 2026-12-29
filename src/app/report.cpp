#include "app/report.hpp"

#include <cstdint>
#include <format>
#include <iterator>
#include <optional>
#include <string>
#include <string_view>
#include <utility>

#include "core/format.hpp"
#include "engine/engine.hpp"
#include "engine/l1_book.hpp"
#include "perf/latency_recorder.hpp"

namespace slipstream::app {

namespace {

constexpr std::uint64_t kNsPerMs = 1'000'000;

/// Appends "label<padding>value\n", the label padded to the spec's 20-column layout.
template <typename... Args>
void line(std::string& out, std::string_view label, std::format_string<Args...> fmt,
          Args&&... args) {
    std::format_to(std::back_inserter(out), "{:<20}", label);
    std::format_to(std::back_inserter(out), fmt, std::forward<Args>(args)...);
    out += '\n';
}

std::string format_level(const std::optional<engine::Level>& level) {
    return level ? std::format("{}@{}", level->qty, level->px) : std::string{"none"};
}

/// Order entry ends the session; market data may have finished before it (Assumption 13).
std::string format_ended(const SessionEnd& end) {
    if (end.oe && end.md) {
        return std::format("order entry ({}), after market data ({})", end.oe->reason,
                           end.md->reason);
    }
    if (end.oe) {
        return std::format("order entry ({})", end.oe->reason);
    }
    return end.md ? std::format("market data ({})", end.md->reason) : std::string{"unknown"};
}

/// Nanoseconds as microseconds to one decimal place: 1'949 -> "1.9 us". Floating point is fine
/// here: the report is printed once, after the session.
std::string format_us(std::uint64_t ns) {
    return std::format("{:.1f} us", static_cast<double>(ns) / 1'000.0);
}

void latency_lines(std::string& out, const perf::LatencySummary& latency) {
    if (latency.count == 0) {
        line(out, "tick-to-order", "n/a   (no orders sent)");
        return;
    }
    line(out, "tick-to-order p50", "{}", format_us(latency.p50));
    line(out, "tick-to-order p99", "{}", format_us(latency.p99));
    line(out, "tick-to-order p99.9", "{}", format_us(latency.p999));
    line(out, "tick-to-order max", "{}", format_us(latency.max));
    if (latency.dropped == 0) {
        line(out, "latency samples", "{}", latency.count);
    } else {
        line(out, "latency samples", "{}   ({} more dropped: recorder full)", latency.count,
             latency.dropped);
    }
}

}  // namespace

std::string format_report(const engine::Engine& engine, const SessionEnd& end,
                          const perf::LatencySummary& latency) {
    const auto& stats = engine.stats();
    const auto& book = engine.book();
    const auto& window = engine.vwap_window();

    std::string out = "=== SLIPSTREAM EXECUTION REPORT ===\n";
    line(out, "symbol", "{}", engine.config().symbol);
    line(out, "ended by", "{}", format_ended(end));
    line(out, "quotes", "{} consumed, {} discarded (other symbols)", stats.quotes_consumed,
         stats.quotes_discarded);
    line(out, "trades", "{} consumed, {} discarded (other symbols)", stats.trades_consumed,
         stats.trades_discarded);
    line(out, "final bid", "{}", format_level(book.bid()));
    line(out, "final ask", "{}", format_level(book.ask()));
    if (const auto vwap = engine.vwap()) {
        line(out, "rolling VWAP", "{}   ({} quote{} in the last {} ms)", *vwap, window.count(),
             window.count() == 1 ? "" : "s", window.window_ns() / kNsPerMs);
    } else {
        line(out, "rolling VWAP", "none   (no quotes in the last {} ms)",
             window.window_ns() / kNsPerMs);
    }
    latency_lines(out, latency);
    return out;
}

}  // namespace slipstream::app
