#include "net/tcp.hpp"

#include <netdb.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <sys/socket.h>

#include <algorithm>
#include <cerrno>
#include <memory>
#include <string>
#include <thread>

namespace slipstream::net {

namespace {

/// Owns the linked list getaddrinfo() returns; freeaddrinfo() runs on destruction.
using AddrInfoPtr = std::unique_ptr<addrinfo, decltype(&::freeaddrinfo)>;

/// Classifies an errno into a NetError. One place, so every call site agrees.
NetError from_errno(int err) {
    switch (err) {
        case EPIPE:
        case ECONNRESET: return NetError{.kind = NetErrorKind::Reset, .errno_value = err};
        case EAGAIN: return NetError{.kind = NetErrorKind::WouldBlock, .errno_value = err};
        default: return NetError{.kind = NetErrorKind::Other, .errno_value = err};
    }
}

/// Resolves host:port to a list of TCP addresses (IPv4 and/or IPv6).
/// @param flags Extra AI_* flags, e.g. AI_PASSIVE for a listener.
std::expected<AddrInfoPtr, NetError> resolve(std::string_view host, std::uint16_t port,
                                             int flags) {
    addrinfo hints{};
    hints.ai_family = AF_UNSPEC;
    hints.ai_socktype = SOCK_STREAM;
    hints.ai_flags = AI_NUMERICSERV | flags;

    const std::string host_str{host};
    const std::string port_str = std::to_string(port);

    addrinfo* list = nullptr;
    const int rc = ::getaddrinfo(host_str.c_str(), port_str.c_str(), &hints, &list);
    if (rc != 0) {
        return std::unexpected{NetError{.kind = NetErrorKind::Resolve, .errno_value = rc}};
    }
    return AddrInfoPtr{list, &::freeaddrinfo};
}

/// Turns off Nagle's algorithm so small frames go out immediately.
std::expected<void, NetError> set_nodelay(const Fd& fd) {
    const int one = 1;
    if (::setsockopt(fd.get(), IPPROTO_TCP, TCP_NODELAY, &one, sizeof one) != 0) {
        return std::unexpected{from_errno(errno)};
    }
    return {};
}

/// Why one pass over the address list failed.
struct ConnectFailure {
    int err = 0;             ///< errno to report if we give up
    bool retryable = false;  ///< true if any address said "nobody listening (yet)"
};

/// Tries each resolved address in order with a fresh socket, returning the first that connects.
///
/// "localhost" often resolves to ::1 and then 127.0.0.1. If IPv6 isn't usable, ::1 fails with a
/// non-retryable error, so a failure on one address must not stop us trying the next.
std::expected<Fd, ConnectFailure> connect_any(const addrinfo* list) {
    ConnectFailure failure{};
    for (const addrinfo* ai = list; ai != nullptr; ai = ai->ai_next) {
        // Owned by Fd from the start, so every exit path closes it.
        Fd fd{::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol)};
        if (!fd) {
            if (!failure.retryable) {
                failure.err = errno;
            }
            continue;
        }

        if (::connect(fd.get(), ai->ai_addr, ai->ai_addrlen) == 0) {
            return fd;
        }

        const int err = errno;
        if (err == ECONNREFUSED || err == EINTR) {
            failure = ConnectFailure{.err = err, .retryable = true};
        } else if (!failure.retryable) {
            failure.err = err;
        }
    }
    return std::unexpected{failure};
}

/// Binds a fresh socket to the first resolved address that accepts it.
///
/// Like connect_any, a failure on one address (e.g. ::1 with IPv6 disabled) moves on to the next.
/// The last failure's errno is the one reported.
std::expected<Fd, NetError> bind_any(const addrinfo* list) {
    NetError failure{};
    for (const addrinfo* ai = list; ai != nullptr; ai = ai->ai_next) {
        Fd fd{::socket(ai->ai_family, ai->ai_socktype | SOCK_CLOEXEC, ai->ai_protocol)};
        if (!fd) {
            failure = from_errno(errno);
            continue;
        }

        const int one = 1;
        if (::setsockopt(fd.get(), SOL_SOCKET, SO_REUSEADDR, &one, sizeof one) != 0) {
            failure = from_errno(errno);
            continue;
        }

        if (::bind(fd.get(), ai->ai_addr, ai->ai_addrlen) == 0) {
            return fd;
        }
        failure = from_errno(errno);
    }
    return std::unexpected{failure};
}

/// The local port @p fd is bound to, in host byte order.
///
/// Needed when binding port 0: only the kernel knows which port it picked.
std::expected<std::uint16_t, NetError> local_port(const Fd& fd) {
    sockaddr_storage addr{};  // large enough for any address family
    socklen_t len = sizeof addr;
    if (::getsockname(fd.get(), reinterpret_cast<sockaddr*>(&addr), &len) != 0) {
        return std::unexpected{from_errno(errno)};
    }

    switch (addr.ss_family) {
        case AF_INET: return ntohs(reinterpret_cast<const sockaddr_in*>(&addr)->sin_port);
        case AF_INET6: return ntohs(reinterpret_cast<const sockaddr_in6*>(&addr)->sin6_port);
        default:
            return std::unexpected{NetError{.kind = NetErrorKind::Other, .errno_value = EAFNOSUPPORT}};
    }
}

}  // namespace

std::expected<TcpStream, NetError> TcpStream::connect(std::string_view host, std::uint16_t port,
                                                      RetryPolicy policy) {
    auto addrs = resolve(host, port, 0);
    if (!addrs) {
        return std::unexpected{addrs.error()};
    }

    const int max_attempts = std::max(policy.max_attempts, 1);
    auto delay = policy.initial_delay;

    for (int attempt = 1;; ++attempt) {
        auto fd = connect_any(addrs->get());
        if (fd) {
            if (auto nodelay = set_nodelay(*fd); !nodelay) {
                return std::unexpected{nodelay.error()};
            }
            return TcpStream{std::move(*fd)};
        }

        const ConnectFailure failure = fd.error();
        if (!failure.retryable || attempt >= max_attempts) {
            return std::unexpected{from_errno(failure.err)};
        }

        std::this_thread::sleep_for(delay);
        delay = std::min(delay * 2, policy.max_delay);
    }
}

std::expected<void, NetError> TcpStream::send_all(std::span<const std::byte> data) {
    while (!data.empty()) {
        ::ssize_t result = ::send(m_fd.get(), data.data(), data.size(), MSG_NOSIGNAL);

        if (result == -1) {
            if (errno == EINTR) {
                continue;
            }

            return std::unexpected{from_errno(errno)};
        }

        if (result == 0) {
            return std::unexpected{NetError{.kind = NetErrorKind::Other}};
        }

        data = data.subspan(static_cast<std::size_t>(result));
    }

    return {};
}

std::expected<std::size_t, NetError> TcpStream::recv_some(std::span<std::byte> buf) {
    // Unlike send_all there is no loop to fill the buffer: return whatever arrived, and let
    // FrameParser reassemble frames. Looping until the buffer is full would block forever when
    // the peer has sent less than buf.size() and is waiting for a reply.
    for (;;) {
        const ::ssize_t result = ::recv(m_fd.get(), buf.data(), buf.size(), 0);

        if (result > 0) {
            return static_cast<std::size_t>(result);
        }

        // 0 is not an error code: it is the peer's FIN. Everything they sent has been read.
        if (result == 0) {
            return std::unexpected{NetError{.kind = NetErrorKind::PeerClosed}};
        }

        // Interrupted before any data arrived: nothing was read, so just wait again.
        if (errno == EINTR) {
            continue;
        }

        return std::unexpected{from_errno(errno)};  // ECONNRESET → Reset
    }
}

std::expected<void, NetError> TcpStream::shutdown_write() {
    // Sends FIN once queued data has gone. The read side stays open, so the caller can keep
    // receiving replies until the peer closes too. Not retried on EINTR: shutdown doesn't block.
    if (::shutdown(m_fd.get(), SHUT_WR) != 0) {
        return std::unexpected{from_errno(errno)};
    }
    return {};
}

std::expected<TcpListener, NetError> TcpListener::bind(std::string_view host,
                                                       std::uint16_t port) {
    auto addrs = resolve(host, port, AI_PASSIVE);
    if (!addrs) {
        return std::unexpected{addrs.error()};
    }

    auto fd = bind_any(addrs->get());
    if (!fd) {
        return std::unexpected{fd.error()};
    }

    if (::listen(fd->get(), SOMAXCONN) != 0) {
        return std::unexpected{from_errno(errno)};
    }

    const auto bound_port = local_port(*fd);
    if (!bound_port) {
        return std::unexpected{bound_port.error()};
    }

    return TcpListener{std::move(*fd), *bound_port};
}

std::expected<TcpStream, NetError> TcpListener::accept(Blocking mode) {
    int flags = SOCK_CLOEXEC;
    if (mode == Blocking::No) {
        flags |= SOCK_NONBLOCK;  // set atomically on the new socket: no window where it blocks
    }

    int raw = -1;
    int err = 0;
    do {
        raw = ::accept4(m_fd.get(), nullptr, nullptr, flags);
        err = errno;  // saved straight away: anything that runs next may overwrite errno
    } while (raw == -1 && err == EINTR);

    if (raw == -1) {
        // The queued client reset before we accepted it. Nothing is waiting now, the same as
        // EAGAIN, so report it the same way rather than as a failure.
        if (err == ECONNABORTED) {
            return std::unexpected{NetError{.kind = NetErrorKind::WouldBlock, .errno_value = err}};
        }
        return std::unexpected{from_errno(err)};
    }
    Fd fd{raw};

    auto result = set_nodelay(fd);
    if (!result) {
        return std::unexpected(result.error());
    }

    return TcpStream{std::move(fd)};
}

}  // namespace slipstream::net
