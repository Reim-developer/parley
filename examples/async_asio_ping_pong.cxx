// Async ping-pong over Asio TCP: the adapter pattern
// for running parley on a real runtime. The transport
// wraps an asio::ip::tcp::socket: async_write maps to
// the send completion, async_read_some to the receive
// completion (end-of-file maps to a peer close), and
// abort() cancels the socket's pending operations.
// parley schedules nothing; io_context drives every
// completion, and the endpoint coroutines resume on
// the io_context thread.
//
// asio::awaitable coroutines accept only Asio async
// operations and other asio::awaitable values in
// co_await, so parley operations integrate at the
// transport seam rather than by co_await inside
// asio::awaitable: the endpoint coroutines here are
// parley::task, started from Asio completion handlers.

#include <parley/parley.hxx>

#include <asio.hpp>

#include <cstdint>
#include <cstdio>
#include <memory>
#include <utility>

namespace {

struct Loop {};
struct More {};
struct Stop {};
struct Ping {
    std::uint32_t n;
};
struct Pong {
    std::uint32_t n;
};

}  // namespace

template <>
struct parley::codec<Ping> : parley::struct_codec<Ping, &Ping::n> {};

template <>
struct parley::codec<Pong> : parley::struct_codec<Pong, &Pong::n> {};

namespace {

using proto = parley::rec<
    Loop, parley::select<
              parley::branch<More, parley::seq<parley::send<Ping>,
                                               parley::recv<Pong>,
                                               parley::var<Loop>>>,
              parley::branch<Stop, parley::end>>>;

// The Asio adapter: one parley async transport over a
// TCP socket. Send data stays valid until the
// completion runs, as the transport contract requires.
struct tcp_transport {
    asio::ip::tcp::socket socket;

    template <class Done>
    void async_send(const std::uint8_t* data, std::size_t size,
                    Done done) {
        asio::async_write(socket, asio::buffer(data, size),
                          [done = std::move(done)](
                              const asio::error_code& ec, std::size_t) {
                              done(!ec);
                          });
    }

    template <class Done>
    void async_recv(std::uint8_t* data, std::size_t size, Done done) {
        socket.async_read_some(
            asio::buffer(data, size),
            [done = std::move(done)](const asio::error_code& ec,
                                     std::size_t n) {
                if (!ec) {
                    done(parley::recv_outcome{parley::recv_status::bytes,
                                              n});
                } else if (ec == asio::error::eof) {
                    done(parley::recv_outcome{parley::recv_status::closed,
                                              0});
                } else {
                    done(parley::recv_outcome{parley::recv_status::error,
                                              0});
                }
            });
    }

    void abort() {
        asio::error_code ec;
        socket.cancel(ec);
    }
};

using client_ep = parley::async_endpoint<proto, tcp_transport>;
using server_ep = parley::async_endpoint<parley::dual_t<proto>,
                                         tcp_transport>;

constexpr std::uint32_t kRounds = 1000;

parley::task<parley::result<std::uint32_t>> run_server(server_ep ep) {
    std::uint32_t served = 0;
    co_return co_await parley::co_loop(
        std::move(ep),
        parley::co_body<std::uint32_t>(
            [&served](auto&& ep)
                -> parley::task<parley::result<parley::loop_outcome<
                    server_ep, std::uint32_t>>> {
                co_return co_await parley::co_flow(std::move(ep))
                    .match(parley::overloaded{
                        parley::handler<More>(
                            [&served](auto&& o)
                                -> parley::task<parley::result<
                                    parley::loop_outcome<
                                        server_ep, std::uint32_t>>> {
                                auto replied =
                                    co_await parley::co_flow(
                                        std::move(o))
                                        .recv_then([](auto ping) {
                                            return parley::co_flow(
                                                       std::move(
                                                           ping.next))
                                                .send(Pong{ping.msg.n +
                                                           1});
                                        });
                                if (!replied) {
                                    co_return replied.error_info();
                                }
                                ++served;
                                co_return parley::again(
                                    std::move(replied).value());
                            }),
                        parley::handler<Stop>(
                            [&served](auto&&) {
                                return parley::done(served);
                            })});
            }));
}

parley::task<parley::result<std::uint32_t>> run_client(client_ep ep) {
    for (std::uint32_t i = 0; i < kRounds; ++i) {
        auto pong = co_await parley::co_flow(std::move(ep))
                        .select(More{})
                        .send(Ping{i})
                        .recv();
        if (!pong) co_return pong.error_info();
        if (pong.value().msg.n != i + 1) {
            co_return parley::error::decode_failed;
        }
        ep = std::move(pong).value().next;
    }
    auto stop = co_await parley::co_flow(std::move(ep)).select(Stop{});
    if (!stop) co_return stop.error_info();
    co_return kRounds;
}

}  // namespace

int main() {
    asio::io_context io;
    asio::ip::tcp::acceptor acceptor(
        io, asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(),
                                    0));
    const auto port = acceptor.local_endpoint().port();

    auto server_task =
        std::make_shared<parley::task<parley::result<std::uint32_t>>>();
    auto client_task =
        std::make_shared<parley::task<parley::result<std::uint32_t>>>();

    acceptor.async_accept(
        [&acceptor, server_task](const asio::error_code& ec,
                                 asio::ip::tcp::socket socket) {
            if (ec) return;
            acceptor.close();
            *server_task = run_server(server_ep{tcp_transport{
                std::move(socket)}});
            server_task->start();
        });

    asio::ip::tcp::socket client_socket(io);
    client_socket.async_connect(
        asio::ip::tcp::endpoint(asio::ip::address_v4::loopback(), port),
        [&client_socket, client_task](const asio::error_code& ec) {
            if (ec) return;
            *client_task = run_client(client_ep{tcp_transport{
                std::move(client_socket)}});
            client_task->start();
        });

    io.run();

    if (!server_task->done() || !client_task->done()) return 1;
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(*server_task)));
    auto client_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(*client_task)));
    if (!server_result || !client_result) return 1;
    if (server_result.value() != kRounds ||
        client_result.value() != kRounds) {
        return 1;
    }
    std::printf("async_asio_ping_pong ok: %u round trips over TCP\n",
                kRounds);
    return 0;
}
