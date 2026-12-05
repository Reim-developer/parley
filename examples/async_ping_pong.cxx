// Async ping-pong: the coroutine form of ping_pong.cxx.
// Both endpoints run as parley::task coroutines over the
// in-memory async transport and write their operations
// as co_flow chains: each chain runs its steps in
// order and the first failure short-circuits the rest.
// The server loops with co_loop; the client drives
// rounds and finishes through sync_wait. The protocol
// is checked at compile time exactly as in the
// synchronous form.

#include <parley/parley.hxx>

#include <cstdio>
#include <cstdint>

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

using client_ep =
    parley::async_endpoint<proto, parley::async_memory_transport>;
using server_ep = parley::async_endpoint<parley::dual_t<proto>,
                                         parley::async_memory_transport>;

parley::task<parley::result<std::uint32_t>> run_server(server_ep ep) {
    co_return co_await parley::co_loop(
        std::move(ep),
        parley::co_body<std::uint32_t>([](auto&& ep)
                                           -> parley::task<parley::result<
                                               parley::loop_outcome<
                                                   server_ep,
                                                   std::uint32_t>>> {
            co_return co_await parley::co_flow(std::move(ep))
                .match(parley::overloaded{
                    parley::handler<More>(
                        [](auto&& o)
                            -> parley::task<parley::result<
                                parley::loop_outcome<server_ep,
                                                     std::uint32_t>>> {
                            auto replied =
                                co_await parley::co_flow(std::move(o))
                                    .recv_then([](auto ping) {
                                        std::printf(
                                            "server received Ping(%u)\n",
                                            ping.msg.n);
                                        return parley::co_flow(
                                                   std::move(ping.next))
                                            .send(Pong{ping.msg.n * 10});
                                    });
                            if (!replied) {
                                co_return replied.error_info();
                            }
                            co_return parley::again(
                                std::move(replied).value());
                        }),
                    parley::handler<Stop>([](auto&&) {
                        return parley::done(std::uint32_t{0});
                    })});
        }));
}

parley::task<parley::result<void>> run_client(client_ep ep) {
    for (std::uint32_t i = 0; i < 3; ++i) {
        auto pong = co_await parley::co_flow(std::move(ep))
                        .select(More{})
                        .send(Ping{i})
                        .recv();
        if (!pong) co_return pong.error_info();
        std::printf("client received Pong(%u)\n", pong.value().msg.n);
        ep = std::move(pong).value().next;
    }
    auto stop = co_await parley::co_flow(std::move(ep)).select(Stop{});
    if (!stop) co_return stop.error_info();
    co_return parley::result<void>{};
}

}  // namespace

int main() {
    auto [server, client] = parley::async_memory_pair<proto>();
    auto server_task = run_server(std::move(server));
    server_task.start();
    auto client_result = parley::sync_wait(run_client(std::move(client)));
    if (!client_result) return 1;
    if (!server_task.done()) return 1;
    std::printf("async_ping_pong ok\n");
    return 0;
}
