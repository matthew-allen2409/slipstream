#pragma once

/// @file
/// @brief A running session: the two client connections, the engine they feed, and the poll loop.

#include <expected>
#include <string>
#include <string_view>

#include "app/session_end.hpp"
#include "codec/frame_parser.hpp"
#include "codec/messages.hpp"
#include "engine/engine.hpp"
#include "net/connection.hpp"

namespace slipstream::app {

/// @brief A running session, from OPEN until either client ends it (README Assumption 13).
///
/// Owns both client connections and the poll loop; feeds every decoded message to the engine.
/// The state serve() and dispatch() need lives here rather than in their parameter lists, so the
/// M3 additions (last OE activity for the heartbeat, sending NewOrders back on the OE
/// connection) have a home.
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

    /// @brief Polls both connections and serves whichever is ready, until either client ends the
    ///   session.
    /// @return Who ended the session and why, or a fatal error in the loop itself.
    [[nodiscard]] std::expected<SessionEnd, std::string> run();

private:
    /// One readiness report's worth of work: receive once, then dispatch every complete frame.
    /// @p Expected is the only message type @p connection may send; anything else ends the
    /// session.
    template <typename Expected>
    std::expected<void, Ended> serve(net::Connection& connection, std::string_view name);

    /// Decodes @p frame as @p Msg and hands it to the engine; prints it with --verbose if
    /// consumed. An engine error ends the session.
    template <typename Msg>
    std::expected<void, Ended> dispatch(const codec::Frame& frame, std::string_view name);

    /// The --verbose line for a consumed quote: its time, the L1 book and the VWAP after it.
    void print_consumed(const codec::Quote& quote, std::string_view name) const;
    /// The --verbose line for a consumed trade.
    static void print_consumed(const codec::Trade& trade, std::string_view name);

    engine::Engine& m_engine;
    net::Connection m_md;
    net::Connection m_oe;
    bool m_verbose = false;
};

}  // namespace slipstream::app
