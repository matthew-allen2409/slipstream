#pragma once

/// @file
/// @brief Reads what slipstream sends a replay client while the client waits for its next row.

#include <poll.h>

#include <cerrno>
#include <chrono>
#include <concepts>
#include <cstring>
#include <ctime>
#include <print>
#include <string>
#include <string_view>
#include <type_traits>
#include <variant>

#include "net/net_error.hpp"
#include "replay_session.hpp"
#include "timespec.hpp"

namespace slipstream::replay {

/// @brief What a client does with one message from the server.
enum class Reaction : std::uint8_t {
    Continue,  ///< Carry on replaying.
    Stop,      ///< The server ended the session (CLOSE): stop replaying, a normal end.
    Reject,    ///< Not a message this client may receive: a protocol error.
};

/// @brief Called with each message the server sends. Returns what to do next.
template <typename F>
concept InboundHandler = std::invocable<F&, const Inbound&> &&
                         std::same_as<std::invoke_result_t<F&, const Inbound&>, Reaction>;

/// @brief A replay client's view of the server between rows: one thread, no blocking sleep.
///
/// wait_until() is replay_rows()'s wait hook. Instead of sleeping until the next row is due, it
/// waits in ppoll() on the socket with that deadline as the timeout, so messages from the server
/// are handled as they arrive and rows still go out on time.
///
/// The session ends one of three ways: the handler returns Reaction::Stop (CLOSE) or the server
/// closes the connection, both normal ends (server_done()); or something fails: a receive,
/// ppoll(), a bad frame, or a message the handler rejects (failed(), already reported on stderr).
///
/// @tparam OnMessage Decides what each message means for this client (InboundHandler).
template <InboundHandler OnMessage>
class ServerListener {
public:
    /// @param session  The client's connection; must outlive the listener.
    /// @param name     The program's name, for error messages.
    /// @param on_message Called once per message the server sends.
    ServerListener(ReplaySession& session, std::string_view name, OnMessage on_message)
        : m_session(session), m_name(name), m_on_message(std::move(on_message)) {}

    /// @brief True once the session is over, normally or not.
    [[nodiscard]] bool done() const noexcept { return m_server_done || m_failed; }

    /// @brief True if the server ended the session: sent CLOSE or closed the connection.
    [[nodiscard]] bool server_done() const noexcept { return m_server_done; }

    /// @brief True if something went wrong (already reported on stderr).
    [[nodiscard]] bool failed() const noexcept { return m_failed; }

    /// @brief Reports @p what and @p detail on stderr and marks the session failed.
    void fail(std::string_view what, const std::string& detail) {
        std::println(stderr, "{}: {}: {}", m_name, what, detail);
        m_failed = true;
    }

    /// @brief Marks the session ended by the server, as if it had sent CLOSE. For a send that
    ///   fails because the server already hung up.
    void server_ended() noexcept { m_server_done = true; }

    /// @brief Waits until the socket is readable or @p timeout passes (nullptr: no timeout), and
    ///   handles whatever arrived. May return early on a signal; callers loop.
    void poll_once(const std::timespec* timeout) {
        ::pollfd pfd{.fd = m_session.native_handle(), .events = POLLIN, .revents = 0};
        const int ready = ::ppoll(&pfd, 1, timeout, nullptr);
        if (ready > 0) {
            handle_readable();  // POLLIN, or POLLHUP / POLLERR: recv() reports which
        } else if (ready < 0) {
            const int err = errno;  // saved before anything else can overwrite it
            if (err != EINTR) {
                fail("ppoll failed", std::strerror(err));
            }
        }
        // ready == 0: timed out; the caller checks the time.
    }

    /// @brief replay_rows()' wait hook: handles server messages until @p due.
    /// @return true once @p due has passed, so the row goes out; false if the session ended
    ///   first, which stops the replay before this row is sent.
    bool wait_until(std::chrono::steady_clock::time_point due) {
        while (!done()) {
            const auto now = std::chrono::steady_clock::now();
            if (now >= due) {
                return true;
            }
            const std::timespec timeout = to_timespec(due - now);
            poll_once(&timeout);
        }
        return false;
    }

    /// @brief Handles server messages until the session ends. For after the last row.
    void drain() {
        while (!done()) {
            poll_once(nullptr);
        }
    }

private:
    /// One receive(), then every complete message. Call only when the socket is readable.
    void handle_readable() {
        if (auto received = m_session.receive(); !received) {
            const auto* net_err = std::get_if<net::NetError>(&received.error().error);
            if (net_err != nullptr && net_err->kind == net::NetErrorKind::PeerClosed) {
                m_server_done = true;
            } else {
                fail("receive failed", describe(received.error()));
            }
            return;
        }

        for (;;) {
            auto next = m_session.next_message();
            if (!next) {
                fail("bad message from server", describe(next.error()));
                return;
            }
            if (!*next) {
                return;  // drained; anything left is a partial frame
            }

            switch (m_on_message(**next)) {
                case Reaction::Continue:
                    break;
                case Reaction::Stop:
                    m_server_done = true;
                    return;  // ignore anything after CLOSE
                case Reaction::Reject:
                    fail("bad message from server",
                         describe(ReplaySessionError{UnexpectedMessage{type_of(**next)}}));
                    return;
            }
        }
    }

    ReplaySession& m_session;
    std::string_view m_name;
    OnMessage m_on_message;
    bool m_server_done = false;
    bool m_failed = false;
};

/// @brief True if @p err means the server is gone: the connection was reset or closed, the
///   usual result of sending after the server hung up.
[[nodiscard]] inline bool server_hung_up(const ReplaySessionError& err) noexcept {
    const auto* net_err = std::get_if<net::NetError>(&err.error);
    return net_err != nullptr && (net_err->kind == net::NetErrorKind::Reset ||
                                  net_err->kind == net::NetErrorKind::PeerClosed);
}

}  // namespace slipstream::replay
