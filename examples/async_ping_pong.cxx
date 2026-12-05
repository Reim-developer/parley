// Async ping-pong: the coroutine form of ping_pong.cxx.
// Both endpoints run as parley::task coroutines over the
// in-memory async transport; the server loops with
// co_loop and co_match, the client drives rounds with
// co_await and finishes through sync_wait. The protocol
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
            co_return co_await std::move(ep).co_match(parley::overloaded{
                parley::handler<More>(
                    [](auto&& o)
                        -> parley::task<parley::result<parley::loop_outcome<
                            server_ep, std::uint32_t>>> {
                        auto ping = co_await std::move(o).co_recv();
                        if (!ping) co_return ping.error_info();
                        std::printf("server received Ping(%u)\n",
                                    ping.value().msg.n);
                        auto pong = co_await std::move(ping)
                                        .value()
                                        .next.co_send(
                                            Pong{ping.value().msg.n * 10});
                        if (!pong) co_return pong.error_info();
                        co_return parley::again(std::move(pong).value());
                    }),
                parley::handler<Stop>([](auto&&) {
                    return parley::done(std::uint32_t{0});
                })});
        }));
}

parley::task<parley::result<void>> run_client(client_ep ep) {
    for (std::uint32_t i = 0; i < 3; ++i) {
        auto more = co_await std::move(ep).co_select(More{});
        if (!more) co_return more.error_info();
        auto sent = co_await std::move(more).value().co_send(Ping{i});
        if (!sent) co_return sent.error_info();
        auto pong = co_await std::move(sent).value().co_recv();
        if (!pong) co_return pong.error_info();
        std::printf("client received Pong(%u)\n", pong.value().msg.n);
        ep = std::move(pong).value().next;
    }
    auto stop = co_await std::move(ep).co_select(Stop{});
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
