#pragma once

/// @file
/// @brief A running session: the two client connections, the engine they feed, and the poll loop.

#include <cstdint>
#include <expected>
#include <string>
#include <string_view>

#include "app/session_end.hpp"
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "engine/engine.hpp"
#include "net/connection.hpp"

namespace slipstream::app {

/// @brief A running session, from OPEN until the order-entry client ends it (README
///   Assumption 13).
///
/// Owns both client connections and the poll loop; feeds every decoded message to the engine,
/// and answers every --symbol trade with a NewOrder on the OE connection (README Assumptions 4,
/// 25). The state serve() and handle() need lives here rather than in their parameter lists, so
/// the rest of M3 (last OE activity for the heartbeat) has a home.
class Session {
public:
    /// @param engine  Fed every decoded message; must outlive the Session.
    /// @param md      The market-data client: may only send Quotes.
    /// @param oe      The order-entry client: may only send Trades.
    /// @param verbose Print one line per consumed message.
    Session(engine::Engine& engine, net::Connection md, net::Connection oe, bool verbose) noexcept;

    /// @brief Sends @p msg to both clients (OPEN at the start of the session).
    /// @return Nothing, or why it could not be sent.
    [[nodiscard]] std::expected<void, std::string> broadcast(const codec::SessionControl& msg);

    /// @brief Polls both connections and serves whichever is ready, until the order-entry client
    ///   finishes. If market data finishes first, it stops being polled and trades are still
    ///   answered (README Assumption 13).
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
    /// body ends the session.
    template <typename Msg>
    std::expected<void, Ended> dispatch(const codec::Frame& frame, std::string_view name);

    /// Feeds a quote to the engine; prints it with --verbose if consumed. An engine error ends
    /// the session.
    std::expected<void, Ended> handle(const codec::Quote& quote, std::string_view name);

    /// Feeds a trade to the engine and, unless it was for another symbol, sends the NewOrder
    /// answering it on the OE connection. A failed send ends the session (the client has gone).
    std::expected<void, Ended> handle(const codec::Trade& trade, std::string_view name);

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
    std::uint64_t m_next_order_id = 1;  ///< client_order_id of the next NewOrder (Assumption 25).
};

}  // namespace slipstream::app
