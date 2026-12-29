#pragma once

/// @file
/// @brief A running session: the two client connections, the engine they feed, and the poll loop.

#include <chrono>
#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "app/session_end.hpp"
#include "app/staleness_timer.hpp"
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "engine/engine.hpp"
#include "net/connection.hpp"
#include "perf/latency_recorder.hpp"

namespace slipstream::app {

/// @brief A running session, from OPEN until the order-entry client ends it (README
///   Assumption 13).
///
/// Owns both client connections and the poll loop; feeds every decoded message to the engine,
/// and answers every --symbol trade with a NewOrder on the OE connection (README Assumptions 4,
/// 25), and sends the OE client a heartbeat whenever it has been silent for the heartbeat interval
/// (spec §2.2, Assumption 26). The state serve() and handle() need lives here rather than in
/// their parameter lists.
///
/// Tick-to-order: every NewOrder records, in the LatencyRecorder, the time from the recv() that
/// brought its trade in to the moment the order's send() returned. Frames that arrive in one
/// recv() share its timestamp, so the Nth trade in a batch also counts the time spent on the
/// N-1 before it: that is queueing the order really experienced.
class Session {
public:
    /// @param engine  Fed every decoded message; must outlive the Session.
    /// @param md      The market-data client: may only send Quotes.
    /// @param oe      The order-entry client: may only send Trades.
    /// @param verbose Print one line per consumed message.
    /// @param heartbeat_interval How long the OE client may be silent before it gets a heartbeat.
    /// @param latency Gets one tick-to-order sample per NewOrder; must outlive the Session.
    Session(engine::Engine& engine, net::Connection md, net::Connection oe, bool verbose,
            std::chrono::milliseconds heartbeat_interval, perf::LatencyRecorder& latency) noexcept;

    /// @brief Sends @p msg to both clients (OPEN at the start of the session).
    /// @return Nothing, or why it could not be sent.
    [[nodiscard]] std::expected<void, std::string> broadcast(const codec::SessionControl& msg);

    /// @brief Polls both connections and serves whichever is ready, until the order-entry client
    ///   finishes. If market data finishes first, it stops being polled and trades are still
    ///   answered (README Assumption 13). poll() wakes for the heartbeat deadline too, so a silent
    ///   OE client gets one heartbeat per interval of silence. Call right after OPEN: silence is
    ///   counted from when run() starts.
    /// @return Why order entry ended the session (and market data, if it finished first), or a
    ///   fatal error in the loop itself.
    [[nodiscard]] std::expected<SessionEnd, std::string> run();

private:
    /// One readiness report's worth of work: receive once, then dispatch every complete frame.
    /// @p Expected is the only message type @p connection may send; anything else ends the
    /// session.
    template <typename Expected>
    std::expected<void, Ended> serve(net::Connection& connection, std::string_view name);

    /// Decodes @p frame as @p Msg and passes it to the handle() overload for its type. A bad
    /// body ends the session. @p rx_ns is perf::now_ns() just after the recv() that brought the
    /// frame in.
    template <typename Msg>
    std::expected<void, Ended> dispatch(const codec::Frame& frame, std::string_view name,
                                        std::uint64_t rx_ns);

    /// Feeds a quote to the engine; prints it with --verbose if consumed. An engine error ends
    /// the session.
    std::expected<void, Ended> handle(const codec::Quote& quote, std::string_view name,
                                      std::uint64_t rx_ns);

    /// Feeds a trade to the engine and, unless it was for another symbol, sends the NewOrder
    /// answering it on the OE connection, recording its tick-to-order latency from @p rx_ns. A
    /// failed send ends the session (the client has gone).
    std::expected<void, Ended> handle(const codec::Trade& trade, std::string_view name,
                                      std::uint64_t rx_ns);

    /// Logs the staleness warning and sends the OE client a Heartbeat. A failed send ends the
    /// session, like a failed NewOrder.
    std::expected<void, Ended> send_heartbeat(StalenessTimer::Clock::time_point now);

    /// The --verbose line for a consumed quote: its time, the L1 book and the VWAP after it.
    void print_consumed(const codec::Quote& quote, std::string_view name) const;
    /// The --verbose line for a decided trade: the trade, the book and VWAP it was judged
    /// against, and the NewOrder's status (with the reason if rejected).
    void print_decision(const codec::Trade& trade, const engine::Decision& decision,
                        std::uint64_t client_order_id, std::string_view name) const;

    engine::Engine& m_engine;
    net::Connection m_md;
    net::Connection m_oe;
    bool m_verbose = false;
    /// The heartbeat deadline. Reset by every OE message in handle(Trade): every OE message is a
    /// Trade (anything else ends the session), so that sees them all. Restarted by run().
    StalenessTimer m_staleness;
    perf::LatencyRecorder& m_latency;
    std::uint64_t m_next_order_id = 1;  ///< client_order_id of the next NewOrder (Assumption 25).
};

}  // namespace slipstream::app
