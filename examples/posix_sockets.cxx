// POSIX sockets transport: a blocking TCP transport
// over real sockets, running a handshake and a
// query/response session.
//
// Modes:
//   posix_sockets             loopback self-test: a
//                             server thread and a
//                             client in one process
//   posix_sockets server P    listen on port P, serve
//                             one client
//   posix_sockets client P    connect to 127.0.0.1:P
//
// The transport is a plain blocking stream socket.
// parley frames every message itself, so TCP works
// unchanged: send_bytes writes the whole buffer,
// recv_bytes reports bytes/closed/error per the
// transport contract.

#include <parley/parley.hxx>

#include <cerrno>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <string>
#include <thread>

#include <arpa/inet.h>
#include <netinet/in.h>
#include <sys/socket.h>
#include <sys/types.h>
#include <unistd.h>

namespace {

struct Query {};
struct Quit {};
struct Loop {};

struct Request {
    std::uint32_t n = 0;
};
struct Response {
    std::uint32_t n = 0;
};

}  // namespace

template <>
struct parley::codec<Request> : parley::struct_codec<Request, &Request::n> {};
template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::n> {};
template <>
struct parley::payload_tag<Request>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<Response>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};

namespace {

using client_proto = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::seq<parley::send<Request>,
                                                parley::recv<Response>,
                                                parley::var<Loop>>>,
              parley::branch<Quit, parley::end>>>;

// Blocking TCP transport. Move-only; closes the socket
// on destruction.
class tcp_transport {
public:
    explicit tcp_transport(int fd) : fd_(fd) {}

    tcp_transport(const tcp_transport&) = delete;
    tcp_transport& operator=(const tcp_transport&) = delete;

    tcp_transport(tcp_transport&& other) noexcept : fd_(other.fd_) {
        other.fd_ = -1;
    }
    tcp_transport& operator=(tcp_transport&& other) noexcept {
        if (this != &other) {
            close_fd();
            fd_ = other.fd_;
            other.fd_ = -1;
        }
        return *this;
    }
    ~tcp_transport() { close_fd(); }

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        std::size_t sent = 0;
        while (sent < size) {
            const ssize_t n =
                ::send(fd_, data + sent, size - sent, MSG_NOSIGNAL);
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
        for (;;) {
            const ssize_t n = ::recv(fd_, data, size, 0);
            if (n > 0) {
                return {parley::recv_status::bytes,
                        static_cast<std::size_t>(n)};
            }
            if (n == 0) return {parley::recv_status::closed, 0};
            if (errno == EINTR) continue;
            if (errno == EAGAIN || errno == EWOULDBLOCK) {
                return {parley::recv_status::would_block, 0};
            }
            return {parley::recv_status::error, 0};
        }
    }

private:
    void close_fd() {
        if (fd_ >= 0) {
            ::close(fd_);
            fd_ = -1;
        }
    }

    int fd_;
};

bool run_server(tcp_transport transport) {
    auto ep = parley::handshake<parley::dual_t<client_proto>>(
        std::move(transport));
    if (!ep) {
        std::printf("server: handshake failed: %s\n",
                    parley::to_string(ep.error()));
        return false;
    }
    auto loop_ep = std::move(ep).value();
    bool quit = false;
    while (!quit) {
        auto m = std::move(loop_ep).match(
            parley::handler<Query>([&](auto&& qep) {
                auto req = parley::flow(std::move(qep)).recv();
                if (!req) return false;
                auto got = std::move(req).value();
                std::printf("server: query %u\n", got.msg.n);
                auto sent = parley::flow(std::move(got.next))
                                .send(Response{got.msg.n + 1})
                                .done();
                if (!sent) return false;
                loop_ep = std::move(sent).value();
                return true;
            }),
            parley::handler<Quit>([&](auto&&) {
                quit = true;
                return true;
            }));
        if (!m || !m.value()) return false;
    }
    return true;
}

bool run_client(tcp_transport transport) {
    auto ep = parley::handshake<client_proto>(std::move(transport));
    if (!ep) {
        std::printf("client: handshake failed: %s\n",
                    parley::to_string(ep.error()));
        return false;
    }
    auto step = parley::flow(std::move(ep).value())
                    .select(Query{})
                    .send(Request{7})
                    .recv();
    if (!step) return false;
    auto got = std::move(step).value();
    std::printf("client: response %u\n", got.msg.n);
    auto done = parley::flow(std::move(got.next)).select(Quit{}).done();
    return got.msg.n == 8 && done.has_value();
}

int listen_socket(std::uint16_t port, std::uint16_t& bound_port) {
    const int fd = ::socket(AF_INET, SOCK_STREAM, 0);
    if (fd < 0) return -1;
    int one = 1;
    ::setsockopt(fd, SOL_SOCKET, SO_REUSEADDR, &one, sizeof(one));
    sockaddr_in addr{};
    addr.sin_family = AF_INET;
    addr.sin_addr.s_addr = htonl(INADDR_LOOPBACK);
    addr.sin_port = htons(port);
    if (::bind(fd, reinterpret_cast<sockaddr*>(&addr), sizeof(addr)) < 0 ||
        ::listen(fd, 1) < 0) {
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

int connect_socket(std::uint16_t port) {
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

bool serve_one(int listen_fd) {
    const int conn = ::accept(listen_fd, nullptr, nullptr);
    if (conn < 0) return false;
    return run_server(tcp_transport{conn});
}

int self_test() {
    std::uint16_t port = 0;
    const int listen_fd = listen_socket(0, port);
    if (listen_fd < 0) {
        std::printf("self-test: listen failed: %s\n",
                    std::strerror(errno));
        return 1;
    }
    bool server_ok = false;
    std::thread server([&] { server_ok = serve_one(listen_fd); });
    const int conn = connect_socket(port);
    bool client_ok = false;
    if (conn >= 0) client_ok = run_client(tcp_transport{conn});
    server.join();
    ::close(listen_fd);
    if (!client_ok || !server_ok) return 1;
    std::printf("posix_sockets ok\n");
    return 0;
}

}  // namespace

int main(int argc, char** argv) {
    if (argc == 1) return self_test();
    if (argc == 3 && std::strcmp(argv[1], "server") == 0) {
        std::uint16_t bound = 0;
        const int listen_fd = listen_socket(
            static_cast<std::uint16_t>(std::atoi(argv[2])), bound);
        if (listen_fd < 0) return 1;
        const bool ok = serve_one(listen_fd);
        ::close(listen_fd);
        return ok ? 0 : 1;
    }
    if (argc == 3 && std::strcmp(argv[1], "client") == 0) {
        const int conn = connect_socket(
            static_cast<std::uint16_t>(std::atoi(argv[2])));
        if (conn < 0) return 1;
        return run_client(tcp_transport{conn}) ? 0 : 1;
    }
    std::printf("usage: posix_sockets [server|client PORT]\n");
    return 1;
}
