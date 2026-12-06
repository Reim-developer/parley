// Representative TU: async endpoints, co_flow chains,
// co_loop, and multiparty async flow.
#include <parley/async.hxx>

#include <cstdint>

struct Ping {
    std::uint32_t n;
};
struct Pong {
    std::uint32_t n;
};
struct Loop {};
struct More {};
struct Stop {};

template <>
struct parley::codec<Ping> : parley::struct_codec<Ping, &Ping::n> {};
template <>
struct parley::codec<Pong> : parley::struct_codec<Pong, &Pong::n> {};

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

parley::task<parley::result<std::uint32_t>> run_client(client_ep ep,
                                                       std::uint32_t rounds) {
    std::uint32_t total = 0;
    for (std::uint32_t i = 0; i < rounds; ++i) {
        auto step = co_await parley::co_flow(std::move(ep))
                        .select(More{})
                        .send(Ping{i})
                        .recv();
        if (!step) co_return step.error_info();
        total += step.value().msg.n;
        ep = std::move(step).value().next;
    }
    auto stop = co_await parley::co_flow(std::move(ep)).select(Stop{});
    if (!stop) co_return stop.error_info();
    co_return total;
}

parley::task<parley::result<std::uint32_t>> run_server(server_ep ep) {
    std::uint32_t served = 0;
    while (true) {
        auto offered = co_await std::move(ep).co_offer();
        if (!offered) co_return offered.error_info();
        bool stop = false;
        auto handled = co_await std::visit(
            [&](auto&& alt) -> parley::task<parley::result<void>> {
                using Alt = std::decay_t<decltype(alt)>;
                if constexpr (std::is_same_v<typename Alt::label, More>) {
                    auto ping = co_await std::move(alt.endpoint).co_recv();
                    if (!ping) co_return ping.error_info();
                    auto pong = co_await std::move(ping)
                                    .value()
                                    .next.co_send(
                                        Pong{ping.value().msg.n + 1});
                    if (!pong) co_return pong.error_info();
                    ++served;
                    ep = std::move(pong).value();
                    co_return parley::result<void>{};
                } else {
                    stop = true;
                    co_return parley::result<void>{};
                }
            },
            std::move(offered).value());
        if (!handled) co_return handled.error_info();
        if (stop) co_return served;
    }
}

int main() {
    auto [server, client] = parley::async_memory_pair<proto>();
    auto server_task = run_server(std::move(server));
    server_task.start();
    auto client_result =
        parley::sync_wait(run_client(std::move(client), 10));
    auto server_result = parley::sync_wait(std::move(server_task));
    return (client_result && server_result) ? 0 : 1;
}
