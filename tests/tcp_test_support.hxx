#pragma once

// Test-local POSIX TCP transports and raw-peer helpers
// for the real-socket hostile-peer tests.
//
// Two transports implement the public parley contracts
// (include/parley/framing.hxx for the synchronous
// contract, include/parley/async.hxx for the async
// contract) over real loopback TCP sockets:
//
// - tcp_sync_transport: poll-driven blocking transport.
//   The synchronous contract has no timeout concept, so
//   the idle timeout is baked into the transport: a
//   poll wait that exceeds the idle timeout reports
//   recv_status::error / send failure, which parley
//   surfaces as error::transport_error. This is the
//   only way to bound a synchronous operation against
//   a silent or stalled peer.
//
// - tcp_async_transport: thread-per-operation transport.
//   Each async_send / async_recv runs on its own thread
//   polling the non-blocking socket; the completion
//   runs exactly once from that thread. abort() shuts
//   the socket down, which wakes the pending poll; the
//   pending completion then runs once with
//   recv_status::closed, as the async contract
//   requires. The fd lives in shared state so thread
//   lifetime and fd lifetime cannot race: the fd is
//   closed only when the last state reference (held by
//   the transport and by every in-flight operation
//   thread) drops.
//
// Raw-peer helpers build loopback socket pairs and
// script hostile peer behavior (partial frames, RST
// via SO_LINGER{1,0}, half-close, byte trickle) with
// plain POSIX calls, independent of parley framing
// code paths except for the wire format itself.

#if defined(_WIN32)
#error "tcp_test_support.hxx requires POSIX sockets"
#endif

#if __cplusplus >= 202002L
#include <parley/async.hxx>
#endif
#include <parley/parley.hxx>

#include <atomic>
#include <chrono>
#include <cstdint>
#include <cstring>
#include <future>
#include <memory>
#include <thread>
#include <utility>
#include <vector>

#include <arpa/inet.h>
#include <fcntl.h>
#include <netinet/in.h>
#include <netinet/tcp.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

#include <gtest/gtest.h>

namespace hostile {

// ---- messages and protocols --------------------------------

struct Msg {
    std::uint32_t n = 0;
};
struct Yes {};
struct No {};

using recv_once = parley::recv<Msg>;
using recv_twice = parley::seq<parley::recv<Msg>, parley::recv<Msg>>;
using send_once = parley::send<Msg>;
using send_four = parley::seq<parley::send<Msg>, parley::send<Msg>,
                              parley::send<Msg>, parley::send<Msg>>;
using offer_proto =
    parley::offer<parley::branch<Yes, parley::recv<Msg>>,
                  parley::branch<No, parley::end>>;
using ping_pong = parley::seq<parley::send<Msg>, parley::recv<Msg>>;

// ---- timing -------------------------------------------------

using clock = std::chrono::steady_clock;

inline std::chrono::milliseconds elapsed_since(clock::time_point t0) {
    return std::chrono::duration_cast<std::chrono::milliseconds>(
        clock::now() - t0);
}

// Runs fn on a worker thread and waits at most `bound`.
// A timeout is a hang: the failure is recorded and the
// process aborts, so the test run reports the hang
// instead of blocking forever. Each test runs in its
// own process under ctest, so the abort names exactly
// the hanging test.
template <class F>
auto run_bounded(F&& fn, std::chrono::milliseconds bound,
                 const char* what) -> decltype(fn()) {
    auto fut = std::async(std::launch::async, std::forward<F>(fn));
    if (fut.wait_for(bound) != std::future_status::ready) {
        ADD_FAILURE() << "hang: " << what << " did not finish within "
                      << bound.count() << " ms";
        std::abort();
    }
    return fut.get();
}

// ---- raw socket helpers -------------------------------------

inline void set_nonblocking(int fd) {
    const int flags = ::fcntl(fd, F_GETFL, 0);
    if (flags >= 0) ::fcntl(fd, F_SETFL, flags | O_NONBLOCK);
}

inline void set_nodelay(int fd) {
    int one = 1;
    ::setsockopt(fd, IPPROTO_TCP, TCP_NODELAY, &one, sizeof(one));
}

struct socket_pair {
    int endpoint_fd = -1;  // parley side
    int peer_fd = -1;      // hostile raw peer side
};

// A connected loopback TCP pair: listen on an ephemeral
// port, connect, accept. Returns {-1, -1} on failure.
inline socket_pair loopback_pair() {
    const int listen_fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (listen_fd < 0) return {};
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = 0;
    if (::bind(listen_fd, reinterpret_cast<sockaddr*>(&addr),
               sizeof(addr)) < 0 ||
        ::listen(listen_fd, 1) < 0) {
        ::close(listen_fd);
        return {};
    }
    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    if (::getsockname(listen_fd, reinterpret_cast<sockaddr*>(&bound),
                      &len) < 0) {
        ::close(listen_fd);
        return {};
    }
    const int client = ::socket(AF_INET, SOCK_STREAM, 0);
    if (client < 0 ||
        ::connect(client, reinterpret_cast<sockaddr*>(&bound),
                  sizeof(bound)) < 0) {
        if (client >= 0) ::close(client);
        ::close(listen_fd);
        return {};
    }
    const int server = ::accept(listen_fd, nullptr, nullptr);
    ::close(listen_fd);
    if (server < 0) {
        ::close(client);
        return {};
    }
    set_nodelay(client);
    set_nodelay(server);
    return {client, server};
}

inline bool raw_send_all(int fd, const std::uint8_t* data,
                         std::size_t size) {
    std::size_t sent = 0;
    while (sent < size) {
        const ssize_t n =
            ::send(fd, data + sent, size - sent, MSG_NOSIGNAL);
        if (n < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (n == 0) return false;
        sent += static_cast<std::size_t>(n);
    }
    return true;
}

inline bool raw_send_all(int fd, const std::vector<std::uint8_t>& bytes) {
    return raw_send_all(fd, bytes.data(), bytes.size());
}

// Closes with SO_LINGER{1,0}: the kernel sends RST
// instead of FIN, discarding any unsent/unread data.
inline void raw_rst_close(int fd) {
    linger ling{1, 0};
    ::setsockopt(fd, SOL_SOCKET, SO_LINGER, &ling, sizeof(ling));
    ::close(fd);
}

// Reads until EOF, error, or timeout. Returns bytes read.
inline std::vector<std::uint8_t> raw_read_to_eof(
    int fd, std::chrono::milliseconds timeout) {
    std::vector<std::uint8_t> out;
    const auto deadline = clock::now() + timeout;
    for (;;) {
        const auto now = clock::now();
        if (now >= deadline) break;
        const int ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now)
                .count());
        pollfd pfd{fd, POLLIN, 0};
        const int r = ::poll(&pfd, 1, ms);
        if (r < 0) {
            if (errno == EINTR) continue;
            break;
        }
        if (r == 0) break;
        std::uint8_t buf[256];
        const ssize_t n = ::recv(fd, buf, sizeof(buf), 0);
        if (n > 0) {
            out.insert(out.end(), buf, buf + n);
            continue;
        }
        break;  // EOF or error
    }
    return out;
}

// Reads exactly `size` bytes or fails on EOF, error,
// or timeout. Used by handshake peers to drain the
// endpoint's hello before closing: closing a socket
// with unread received data makes the kernel send RST
// instead of FIN, which would discard the peer's own
// already-sent bytes at the endpoint and turn a
// deterministic truncation into a transport error.
inline bool raw_read_exact(int fd, std::size_t size,
                           std::chrono::milliseconds timeout) {
    std::vector<std::uint8_t> buf(size);
    std::size_t got = 0;
    const auto deadline = clock::now() + timeout;
    while (got < size) {
        const auto now = clock::now();
        if (now >= deadline) return false;
        const int ms = static_cast<int>(
            std::chrono::duration_cast<std::chrono::milliseconds>(
                deadline - now)
                .count());
        pollfd pfd{fd, POLLIN, 0};
        const int r = ::poll(&pfd, 1, ms);
        if (r < 0) {
            if (errno == EINTR) continue;
            return false;
        }
        if (r == 0) return false;
        const ssize_t n = ::recv(fd, buf.data() + got, size - got, 0);
        if (n > 0) {
            got += static_cast<std::size_t>(n);
            continue;
        }
        if (n < 0 && errno == EINTR) continue;
        return false;
    }
    return true;
}

// ---- wire-format builders (raw peer side) -------------------

inline void store_le32(std::uint8_t* out, std::uint32_t v) {
    out[0] = static_cast<std::uint8_t>(v & 0xff);
    out[1] = static_cast<std::uint8_t>((v >> 8) & 0xff);
    out[2] = static_cast<std::uint8_t>((v >> 16) & 0xff);
    out[3] = static_cast<std::uint8_t>((v >> 24) & 0xff);
}

inline std::vector<std::uint8_t> frame_of(
    const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out(4 + payload.size());
    store_le32(out.data(), static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(out.data() + 4, payload.data(), payload.size());
    }
    return out;
}

// A valid Msg frame: struct_codec<Msg, &Msg::n> encodes
// one field as a 4-byte little-endian field length (4)
// followed by the 4-byte little-endian value.
inline std::vector<std::uint8_t> msg_frame(std::uint32_t n) {
    std::vector<std::uint8_t> payload(8);
    store_le32(payload.data(), 4);
    store_le32(payload.data() + 4, n);
    return frame_of(payload);
}

inline std::vector<std::uint8_t> index_frame(std::uint32_t index) {
    std::vector<std::uint8_t> payload(4);
    store_le32(payload.data(), index);
    return frame_of(payload);
}

inline std::vector<std::uint8_t> length_prefix(std::uint32_t length) {
    std::vector<std::uint8_t> out(4);
    store_le32(out.data(), length);
    return out;
}

// ---- synchronous TCP transport ------------------------------

struct sync_stats {
    std::atomic<int> recv_timeouts{0};
    std::atomic<int> send_timeouts{0};
    std::atomic<std::size_t> bytes_received{0};
    std::atomic<std::size_t> bytes_sent{0};
};

// Blocking transport per the framing.hxx contract: never
// reports would_block. Each poll wait is bounded by the
// idle timeout; a wait that expires reports
// recv_status::error (receive) or false (send), which
// parley surfaces as error::transport_error.
class tcp_sync_transport {
public:
    explicit tcp_sync_transport(
        int fd,
        std::chrono::milliseconds idle_timeout =
            std::chrono::milliseconds(2000),
        std::shared_ptr<sync_stats> stats =
            std::make_shared<sync_stats>())
        : fd_(fd), idle_timeout_(idle_timeout), stats_(std::move(stats)) {
        set_nonblocking(fd_);
    }

    tcp_sync_transport(const tcp_sync_transport&) = delete;
    tcp_sync_transport& operator=(const tcp_sync_transport&) = delete;

    tcp_sync_transport(tcp_sync_transport&& other) noexcept
        : fd_(other.fd_),
          idle_timeout_(other.idle_timeout_),
          stats_(std::move(other.stats_)) {
        other.fd_ = -1;
    }
    tcp_sync_transport& operator=(tcp_sync_transport&& other) noexcept {
        if (this != &other) {
            close_fd();
            fd_ = other.fd_;
            idle_timeout_ = other.idle_timeout_;
            stats_ = std::move(other.stats_);
            other.fd_ = -1;
        }
        return *this;
    }
    ~tcp_sync_transport() { close_fd(); }

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        std::size_t sent = 0;
        while (sent < size) {
            const ssize_t n =
                ::send(fd_, data + sent, size - sent, MSG_NOSIGNAL);
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                stats_->bytes_sent += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (!wait_ready(POLLOUT)) {
                    stats_->send_timeouts++;
                    return false;
                }
                continue;
            }
            return false;
        }
        return true;
    }

    parley::recv_outcome recv_bytes(std::uint8_t* data,
                                    std::size_t size) {
        for (;;) {
            const ssize_t n = ::recv(fd_, data, size, 0);
            if (n > 0) {
                stats_->bytes_received += static_cast<std::size_t>(n);
                return {parley::recv_status::bytes,
                        static_cast<std::size_t>(n)};
            }
            if (n == 0) return {parley::recv_status::closed, 0};
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (!wait_ready(POLLIN)) {
                    stats_->recv_timeouts++;
                    return {parley::recv_status::error, 0};
                }
                continue;
            }
            return {parley::recv_status::error, 0};
        }
    }

private:
    // Waits up to the idle timeout for readiness. Returns
    // false on timeout or poll failure.
    bool wait_ready(short events) {
        const auto deadline = clock::now() + idle_timeout_;
        for (;;) {
            const auto now = clock::now();
            if (now >= deadline) return false;
            const int ms = static_cast<int>(
                std::chrono::duration_cast<std::chrono::milliseconds>(
                    deadline - now)
                    .count());
            pollfd pfd{fd_, events, 0};
            const int r = ::poll(&pfd, 1, ms);
            if (r > 0) return true;
            if (r < 0 && errno == EINTR) continue;
            return false;
        }
    }

    void close_fd() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    int fd_;
    std::chrono::milliseconds idle_timeout_;
    std::shared_ptr<sync_stats> stats_;
};

// ---- asynchronous TCP transport -----------------------------
// Requires the C++20 async layer.

#if __cplusplus >= 202002L

struct async_state {
    explicit async_state(int fd) : fd(fd) {}
    ~async_state() {
        if (fd >= 0) ::close(fd);
    }
    async_state(const async_state&) = delete;
    async_state& operator=(const async_state&) = delete;

    int fd;
    std::atomic<bool> aborted{false};
    std::atomic<int> abort_calls{0};
    std::atomic<int> send_completions{0};
    std::atomic<int> recv_completions{0};
    std::atomic<std::size_t> bytes_received{0};
    std::atomic<std::size_t> bytes_sent{0};
};

// Async transport per the async.hxx contract: every
// completion runs exactly once, on the operation's own
// thread. abort() shuts the socket down; the pending
// operation then completes once (closed for a receive,
// false for a send). would_block is never reported.
class tcp_async_transport {
public:
    explicit tcp_async_transport(int fd)
        : state_(std::make_shared<async_state>(fd)) {
        set_nonblocking(fd);
    }

    tcp_async_transport(const tcp_async_transport&) = delete;
    tcp_async_transport& operator=(const tcp_async_transport&) = delete;

    tcp_async_transport(tcp_async_transport&& other) noexcept
        : state_(std::move(other.state_)) {}
    tcp_async_transport& operator=(tcp_async_transport&& other) noexcept {
        if (this != &other) {
            shutdown_socket();
            state_ = std::move(other.state_);
        }
        return *this;
    }
    ~tcp_async_transport() { shutdown_socket(); }

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size,
                    F&& done) {
        auto state = state_;
        std::thread([state, data, size,
                     done = std::forward<F>(done)]() mutable {
            const bool ok = send_loop(state, data, size);
            state->send_completions++;
            done(ok);
        }).detach();
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        auto state = state_;
        std::thread([state, data, size,
                     done = std::forward<F>(done)]() mutable {
            const parley::recv_outcome outcome =
                recv_once(state, data, size);
            state->recv_completions++;
            done(outcome);
        }).detach();
    }

    void abort() {
        if (!state_) return;
        state_->abort_calls++;
        state_->aborted.store(true, std::memory_order_release);
        ::shutdown(state_->fd, SHUT_RDWR);
    }

    std::shared_ptr<async_state> state() const { return state_; }

private:
    void shutdown_socket() {
        if (state_) ::shutdown(state_->fd, SHUT_RDWR);
    }

    // Polls in short slices so an abort is observed even
    // if the shutdown does not wake the poll (it does on
    // Linux, but the slice keeps the bound explicit).
    static bool wait_ready(const std::shared_ptr<async_state>& state,
                           short events) {
        while (!state->aborted.load(std::memory_order_acquire)) {
            pollfd pfd{state->fd, events, 0};
            const int r = ::poll(&pfd, 1, 50);
            if (r > 0) return true;
            if (r < 0 && errno != EINTR) return false;
        }
        return false;
    }

    static bool send_loop(const std::shared_ptr<async_state>& state,
                          const std::uint8_t* data, std::size_t size) {
        std::size_t sent = 0;
        while (sent < size) {
            if (state->aborted.load(std::memory_order_acquire)) {
                return false;
            }
            const ssize_t n =
                ::send(state->fd, data + sent, size - sent, MSG_NOSIGNAL);
            if (n > 0) {
                sent += static_cast<std::size_t>(n);
                state->bytes_sent += static_cast<std::size_t>(n);
                continue;
            }
            if (n < 0 && errno == EINTR) continue;
            if (n < 0 && (errno == EAGAIN || errno == EWOULDBLOCK)) {
                if (!wait_ready(state, POLLOUT)) return false;
                continue;
            }
            return false;
        }
        return true;
    }

    static parley::recv_outcome recv_once(
        const std::shared_ptr<async_state>& state, std::uint8_t* data,
        std::size_t size) {
        for (;;) {
            if (state->aborted.load(std::memory_order_acquire)) {
                return {parley::recv_status::closed, 0};
            }
            const ssize_t n = ::recv(state->fd, data, size, 0);
            if (n > 0) {
                state->bytes_received += static_cast<std::size_t>(n);
                return {parley::recv_status::bytes,
                        static_cast<std::size_t>(n)};
            }
            if (n == 0) return {parley::recv_status::closed, 0};
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                if (!wait_ready(state, POLLIN)) {
                    return {parley::recv_status::closed, 0};
                }
                continue;
            }
            return {parley::recv_status::error, 0};
        }
    }

    std::shared_ptr<async_state> state_;
};

#endif  // __cplusplus >= 202002L

}  // namespace hostile

template <>
struct parley::codec<hostile::Msg>
    : parley::struct_codec<hostile::Msg, &hostile::Msg::n> {};

template <>
struct parley::payload_tag<hostile::Msg>
    : parley::field_tags<std::uint32_t> {};
