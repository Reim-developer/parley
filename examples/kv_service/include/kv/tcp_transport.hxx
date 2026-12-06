// Blocking POSIX TCP transport for parley, modeled on
// examples/posix_sockets.cxx, with two additions an
// outside consumer needs in practice:
//
//   * The socket state lives in a shared handle. A parley
//     endpoint owns its transport and exposes no accessor
//     for it, so the application keeps a tcp_state handle
//     to shut the socket down from another thread (server
//     stop, client abort) while a session thread is
//     blocked in a receive.
//   * recv_bytes polls in short slices so shutdown is
//     observed promptly, and optionally enforces a
//     per-call deadline (client side hang detection).

#pragma once

#include <parley/parley.hxx>

#include <atomic>
#include <cerrno>
#include <cstdint>
#include <memory>
#include <utility>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <poll.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace kv {

struct tcp_state {
    explicit tcp_state(int fd) : fd_(fd) {}

    tcp_state(const tcp_state&) = delete;
    tcp_state& operator=(const tcp_state&) = delete;

    ~tcp_state() { close_fd(); }

    int fd() const { return fd_.load(); }

    // Wake any blocked send/recv and refuse further I/O.
    void shutdown_socket() {
        aborted_.store(true);
        const int f = fd_.load();
        if (f >= 0) ::shutdown(f, SHUT_RDWR);
    }

    void close_fd() {
        const int f = fd_.exchange(-1);
        if (f >= 0) ::close(f);
    }

    std::atomic<int> fd_;
    std::atomic<bool> aborted_{false};
};

class tcp_transport {
public:
    explicit tcp_transport(std::shared_ptr<tcp_state> state,
                           int recv_deadline_ms = 0)
        : state_(std::move(state)), recv_deadline_ms_(recv_deadline_ms) {}

    tcp_transport(const tcp_transport&) = delete;
    tcp_transport& operator=(const tcp_transport&) = delete;
    tcp_transport(tcp_transport&&) = default;
    tcp_transport& operator=(tcp_transport&&) = default;
    ~tcp_transport() = default;

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        std::size_t sent = 0;
        while (sent < size) {
            if (state_->aborted_.load()) return false;
            const ssize_t n =
                ::send(state_->fd(), data + sent, size - sent, MSG_NOSIGNAL);
            if (n < 0) {
                if (errno == EINTR) continue;
                return false;
            }
            if (n == 0) return false;
            sent += static_cast<std::size_t>(n);
        }
        return true;
    }

    parley::recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        int waited_ms = 0;
        for (;;) {
            if (state_->aborted_.load()) {
                return {parley::recv_status::closed, 0};
            }
            pollfd pfd{};
            pfd.fd = state_->fd();
            pfd.events = POLLIN;
            const int ready = ::poll(&pfd, 1, 50);
            if (ready < 0) {
                if (errno == EINTR) continue;
                return {parley::recv_status::error, 0};
            }
            if (ready == 0) {
                waited_ms += 50;
                if (recv_deadline_ms_ > 0 && waited_ms >= recv_deadline_ms_) {
                    return {parley::recv_status::error, 0};
                }
                continue;
            }
            const ssize_t n = ::recv(state_->fd(), data, size, 0);
            if (n > 0) {
                return {parley::recv_status::bytes,
                        static_cast<std::size_t>(n)};
            }
            if (n == 0) return {parley::recv_status::closed, 0};
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) continue;
            return {parley::recv_status::error, 0};
        }
    }

private:
    std::shared_ptr<tcp_state> state_;
    int recv_deadline_ms_;
};

// Listen on 127.0.0.1:port (0 = ephemeral). Returns the
// listen fd or -1; bound_port receives the actual port.
inline int listen_socket(std::uint16_t port, std::uint16_t& bound_port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        ::listen(fd, 16) < 0) {
        ::close(fd);
        return -1;
    }
    sockaddr_in bound{};
    socklen_t len = sizeof(bound);
    if (::getsockname(fd, reinterpret_cast<sockaddr*>(&bound), &len) < 0) {
        ::close(fd);
        return -1;
    }
    bound_port = ntohs(bound.sin_port);
    return fd;
}

// Connect to 127.0.0.1:port. Returns the fd or -1.
inline int connect_socket(std::uint16_t port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::connect(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) <
        0) {
        ::close(fd);
        return -1;
    }
    return fd;
}

}  // namespace kv
