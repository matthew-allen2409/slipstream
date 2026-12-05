#pragma once

/// @file
/// @brief Blocking TCP client and listener built on Fd.
///
/// These types wrap the POSIX socket calls so callers deal with "a connection" rather than with
/// file descriptors, errno, sockaddrs and flags. Every failure is reported as a NetError. EINTR
/// is retried internally and never reaches the caller.
///
/// All sockets are blocking. Non-blocking sockets for the M2 event loop come later.

#include <chrono>
#include <cstddef>
#include <cstdint>
#include <expected>
#include <span>
#include <string_view>
#include <utility>

#include "net/fd.hpp"
#include "net/net_error.hpp"

namespace slipstream::net {

/// @brief How hard connect_tcp() keeps trying while nothing is listening yet.
///
/// Only ECONNREFUSED ("no listener on that port") is retried. Every other failure is returned
/// straight away. The delay starts at @ref initial_delay and doubles after each failed attempt,
/// up to @ref max_delay.
struct RetryPolicy {
    int max_attempts = 20;                         ///< Total connect attempts, including the first.
    std::chrono::milliseconds initial_delay{50};   ///< Sleep after the first refused attempt.
    std::chrono::milliseconds max_delay{1000};     ///< Upper bound on any single sleep.
};

class TcpStream;

/// @brief Resolves @p host and connects to it, retrying per @p policy.
///
/// Every address returned by getaddrinfo() is tried in order on each attempt, each with a fresh
/// socket. The returned stream has TCP_NODELAY enabled.
/// @param host A hostname ("localhost") or numeric address ("127.0.0.1").
/// @param port TCP port, in host byte order.
/// @return The connected stream, or:
///   - NetErrorKind::Resolve if the host cannot be resolved;
///   - NetErrorKind::Other with errno ECONNREFUSED once all attempts have been refused;
///   - NetErrorKind::Other with the relevant errno for any other failure.
[[nodiscard]] std::expected<TcpStream, NetError> connect_tcp(std::string_view host,
                                                             std::uint16_t port,
                                                             RetryPolicy policy = {});

/// @brief A connected TCP socket. Move-only, and closes on destruction.
///
/// You can only get one from connect_tcp() or TcpListener::accept(), so every TcpStream is
/// connected and has TCP_NODELAY set.
class TcpStream {
public:
    TcpStream(TcpStream&&) noexcept = default;
    TcpStream& operator=(TcpStream&&) noexcept = default;
    TcpStream(const TcpStream&) = delete;
    TcpStream& operator=(const TcpStream&) = delete;
    ~TcpStream() = default;

    /// @brief Writes every byte of @p data, or fails.
    ///
    /// Loops over partial writes and retries EINTR. Uses MSG_NOSIGNAL, so writing to a closed
    /// peer never raises SIGPIPE.
    /// @return Nothing on success. NetErrorKind::Reset if the peer has gone (EPIPE /
    ///   ECONNRESET), NetErrorKind::Other otherwise. After a failure, an unknown prefix of
    ///   @p data may already have been sent.
    [[nodiscard]] std::expected<void, NetError> send_all(std::span<const std::byte> data);

    /// @brief Reads whatever is available into @p buf, blocking until at least one byte arrives.
    ///
    /// Retries EINTR.
    /// @pre `!buf.empty()`.
    /// @return The number of bytes read (1 to `buf.size()`). NetErrorKind::PeerClosed on an
    ///   orderly close (recv() returned 0), NetErrorKind::Reset on ECONNRESET,
    ///   NetErrorKind::Other otherwise.
    [[nodiscard]] std::expected<std::size_t, NetError> recv_some(std::span<std::byte> buf);

    /// @brief Half-closes the connection: sends FIN, but the stream can still receive.
    ///
    /// The peer sees PeerClosed on its next read once it has drained what was sent.
    [[nodiscard]] std::expected<void, NetError> shutdown_write();

    /// @brief The raw descriptor, for waiting on with poll() or epoll. Ownership is kept.
    ///
    /// Do reads and writes through the member functions, not on this descriptor directly.
    [[nodiscard]] int native_handle() const noexcept { return m_fd.get(); }

private:
    friend std::expected<TcpStream, NetError> connect_tcp(std::string_view, std::uint16_t,
                                                          RetryPolicy);
    friend class TcpListener;

    explicit TcpStream(Fd fd) noexcept : m_fd(std::move(fd)) {}

    Fd m_fd;
};

/// @brief A listening TCP socket that hands out connected TcpStreams.
class TcpListener {
public:
    TcpListener(TcpListener&&) noexcept = default;
    TcpListener& operator=(TcpListener&&) noexcept = default;
    TcpListener(const TcpListener&) = delete;
    TcpListener& operator=(const TcpListener&) = delete;
    ~TcpListener() = default;

    /// @brief Binds to @p host : @p port and starts listening.
    ///
    /// Sets SO_REUSEADDR so a restarted server can rebind while old connections sit in
    /// TIME_WAIT.
    /// @param host Address to bind, e.g. "127.0.0.1" (loopback only) or "0.0.0.0" (all).
    /// @param port Port in host byte order. 0 lets the OS pick a free port. Read it back with
    ///   port().
    /// @return The listener, or NetErrorKind::Resolve / NetErrorKind::Other on failure.
    [[nodiscard]] static std::expected<TcpListener, NetError> bind(std::string_view host,
                                                                   std::uint16_t port);

    /// @brief The port actually bound (the OS-chosen one if 0 was requested), in host byte order.
    [[nodiscard]] std::uint16_t port() const noexcept { return m_port; }

    /// @brief Blocks until a client connects, then returns its stream with TCP_NODELAY set.
    ///
    /// Retries EINTR.
    [[nodiscard]] std::expected<TcpStream, NetError> accept();

    /// @brief The raw listening descriptor, for waiting on with poll() or epoll.
    [[nodiscard]] int native_handle() const noexcept { return m_fd.get(); }

private:
    TcpListener(Fd fd, std::uint16_t port) noexcept : m_fd(std::move(fd)), m_port(port) {}

    Fd m_fd;
    std::uint16_t m_port;
};

}  // namespace slipstream::net
