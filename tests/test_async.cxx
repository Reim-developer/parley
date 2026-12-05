// Async endpoints: coroutine operations over async
// transports. See docs/api.md for the async transport
// contract these tests exercise.
#include <parley/async.hxx>

#include <cstdint>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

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

using client_proto = parley::rec<
    Loop, parley::select<
              parley::branch<More, parley::seq<parley::send<Ping>,
                                               parley::recv<Pong>,
                                               parley::var<Loop>>>,
              parley::branch<Stop, parley::end>>>;

using client_ep =
    parley::async_endpoint<client_proto, parley::async_memory_transport>;
using server_ep = parley::async_endpoint<parley::dual_t<client_proto>,
                                         parley::async_memory_transport>;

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

parley::task<parley::result<std::uint32_t>> run_client(client_ep ep,
                                                       std::uint32_t rounds) {
    for (std::uint32_t i = 0; i < rounds; ++i) {
        auto more = co_await std::move(ep).co_select(More{});
        if (!more) co_return more.error_info();
        auto sent = co_await std::move(more).value().co_send(Ping{i});
        if (!sent) co_return sent.error_info();
        auto pong = co_await std::move(sent).value().co_recv();
        if (!pong) co_return pong.error_info();
        if (pong.value().msg.n != i + 1) {
            co_return parley::error::decode_failed;
        }
        ep = std::move(pong).value().next;
    }
    auto stop = co_await std::move(ep).co_select(Stop{});
    if (!stop) co_return stop.error_info();
    co_return rounds;
}

TEST(AsyncEndpoint, PingPongOverMemoryPair) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    auto server_task = run_server(std::move(server));
    server_task.start();
    auto client_result =
        parley::sync_wait(run_client(std::move(client), 1000));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 1000u);
    ASSERT_TRUE(server_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    ASSERT_TRUE(server_result) << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 1000u);
}

TEST(AsyncEndpoint, DeadEndpointYieldsInvalidState) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    (void)server;
    client_ep moved = std::move(client);
    EXPECT_FALSE(client.alive());
    EXPECT_TRUE(moved.alive());
    auto check = [](client_ep ep) -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_select(More{});
        co_return r ? parley::error::ok : r.error();
    };
    EXPECT_EQ(parley::sync_wait(check(std::move(client))),
              parley::error::invalid_state);
}

TEST(AsyncEndpoint, SingleSendRecv) {
    using proto = parley::send<Ping, parley::recv<Pong>>;
    auto [b, a] = parley::async_memory_pair<proto>();
    auto peer = [](parley::async_endpoint<parley::dual_t<proto>,
                                          parley::async_memory_transport>
                       ep) -> parley::task<parley::result<std::uint32_t>> {
        auto got = co_await std::move(ep).co_recv();
        if (!got) co_return got.error_info();
        auto sent = co_await std::move(got)
                        .value()
                        .next.co_send(Pong{got.value().msg.n * 2});
        if (!sent) co_return sent.error_info();
        co_return got.value().msg.n;
    };
    auto peer_task = peer(std::move(b));
    peer_task.start();
    auto mine = [](parley::async_endpoint<proto,
                                          parley::async_memory_transport>
                       ep) -> parley::task<parley::result<std::uint32_t>> {
        auto sent = co_await std::move(ep).co_send(Ping{21});
        if (!sent) co_return sent.error_info();
        auto got = co_await std::move(sent).value().co_recv();
        if (!got) co_return got.error_info();
        co_return got.value().msg.n;
    };
    auto r = parley::sync_wait(mine(std::move(a)));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    EXPECT_EQ(r.value(), 42u);
    EXPECT_TRUE(peer_task.done());
}

TEST(AsyncMatchLoop, CoLoopWithCoMatch) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    auto server_task = [](server_ep ep)
        -> parley::task<parley::result<std::uint32_t>> {
        co_return co_await parley::co_loop(
            std::move(ep),
            parley::co_body<std::uint32_t>([](auto&& ep)
                                               -> parley::task<
                                                   parley::result<
                                                       parley::loop_outcome<
                                                           server_ep,
                                                           std::uint32_t>>> {
                co_return co_await std::move(ep).co_match(
                    parley::overloaded{
                        parley::handler<More>(
                            [](auto&& o)
                                -> parley::task<parley::result<
                                    parley::loop_outcome<server_ep,
                                                         std::uint32_t>>> {
                                auto ping =
                                    co_await std::move(o).co_recv();
                                if (!ping) co_return ping.error_info();
                                auto pong = co_await std::move(ping)
                                                .value()
                                                .next.co_send(Pong{
                                                    ping.value().msg.n + 1});
                                if (!pong) co_return pong.error_info();
                                co_return parley::again(
                                    std::move(pong).value());
                            }),
                        parley::handler<Stop>([](auto&&) {
                            return parley::done(std::uint32_t{77});
                        })});
            }));
    }(std::move(server));
    server_task.start();
    auto client_result =
        parley::sync_wait(run_client(std::move(client), 1000));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 1000u);
    ASSERT_TRUE(server_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    ASSERT_TRUE(server_result) << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 77u);
}

TEST(AsyncMatchLoop, CoMatchGenericVisitorAndFlatten) {
    using proto = parley::offer<
        parley::branch<More, parley::recv<Ping>>,
        parley::branch<Stop, parley::end>>;
    auto [b, a] = parley::async_memory_pair<parley::dual_t<proto>>();
    // a: dual of proto = select<...>; b: proto (offer side).
    auto server = [](parley::async_endpoint<proto,
                                            parley::async_memory_transport>
                         ep) -> parley::task<parley::result<int>> {
        co_return co_await std::move(ep).co_match([](auto&& alt)
                                                      -> parley::task<
                                                          parley::result<
                                                              int>> {
            using Alt = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename Alt::label, More>) {
                auto ping = co_await std::move(alt.endpoint).co_recv();
                if (!ping) co_return ping.error_info();
                co_return static_cast<int>(ping.value().msg.n);
            } else {
                co_return -1;
            }
        });
    }(std::move(b));
    server.start();
    auto client = [](parley::async_endpoint<parley::dual_t<proto>,
                                            parley::async_memory_transport>
                         ep) -> parley::task<parley::result<void>> {
        auto sel = co_await std::move(ep).co_select(More{});
        if (!sel) co_return sel.error_info();
        auto sent = co_await std::move(sel).value().co_send(Ping{5});
        if (!sent) co_return sent.error_info();
        co_return parley::result<void>{};
    }(std::move(a));
    auto r = parley::sync_wait(std::move(client));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    ASSERT_TRUE(server.done());
}

TEST(AsyncTask, SyncWaitRethrows) {
    auto boom = []() -> parley::task<int> {
        throw std::runtime_error("boom");
        co_return 0;
    };
    EXPECT_THROW(parley::sync_wait(boom()), std::runtime_error);
}

TEST(AsyncCancellation, TokenBasics) {
    parley::cancellation_token empty;
    EXPECT_FALSE(empty.cancelled());
    parley::cancellation_source source;
    auto token = source.token();
    EXPECT_FALSE(token.cancelled());
    int calls = 0;
    {
        parley::cancellation_registration reg(token, [&] { ++calls; });
        source.cancel();
        EXPECT_EQ(calls, 1);
        source.cancel();
        EXPECT_EQ(calls, 1);
    }
    EXPECT_TRUE(token.cancelled());
    // Registering after cancel invokes immediately.
    parley::cancellation_registration late(token, [&] { ++calls; });
    EXPECT_EQ(calls, 2);
}

}  // namespace
