// Async flow chains: sequential operations as one
// expression, with short-circuit failure semantics.
#include <parley/async.hxx>
#include <parley/memory_transport.hxx>

#include <cstdint>
#include <cstring>
#include <memory>
#include <utility>
#include <variant>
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
using server_outcome = parley::loop_outcome<server_ep, int>;

// Server written with co_loop and a co_flow chain inside
// the loop body: match dispatches, recv_then continues
// into the reply send.
parley::task<parley::result<int>> run_chain_server(server_ep ep) {
    int served = 0;
    auto body = [&](server_ep e) -> parley::task<parley::result<server_outcome>> {
        co_return co_await parley::co_flow(std::move(e)).match(
            parley::handler<More>([&](auto more_ep)
                                     -> parley::task<parley::result<server_outcome>> {
                auto replied = co_await parley::co_flow(std::move(more_ep))
                                   .recv_then([](auto rec) {
                                       return parley::co_flow(
                                                  std::move(rec.next))
                                           .send(Pong{rec.msg.n + 1});
                                   });
                if (!replied) co_return replied.error_info();
                ++served;
                co_return parley::again(std::move(replied).value());
            }),
            parley::handler<Stop>(
                [&](auto) -> parley::task<parley::result<server_outcome>> {
                    co_return parley::done(served);
                }));
    };
    co_return co_await parley::co_loop(std::move(ep), std::move(body));
}

parley::task<parley::result<std::uint32_t>> run_chain_client(
    client_ep ep, std::uint32_t rounds) {
    for (std::uint32_t i = 0; i < rounds; ++i) {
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
    auto stop = co_await parley::co_flow(std::move(ep)).select<Stop>();
    if (!stop) co_return stop.error_info();
    co_return rounds;
}

TEST(AsyncFlow, ChainPingPong) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    auto server_task = run_chain_server(std::move(server));
    server_task.start();
    auto client_result =
        parley::sync_wait(run_chain_client(std::move(client), 100));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 100u);
    ASSERT_TRUE(server_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<int>> t)
            -> parley::task<parley::result<int>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    ASSERT_TRUE(server_result) << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 100);
}

TEST(AsyncFlow, ChainMatchesManualTranscript) {
    // The same exchange through raw operations and through
    // a chain produces the same wire bytes.
    using proto = parley::seq<parley::send<Ping>, parley::recv<Pong>,
                              parley::end>;
    auto run = [](bool use_chain) {
        auto [server, client] = parley::async_memory_pair<proto>();
        auto server_task = [](auto ep) -> parley::task<parley::result<void>> {
            auto ping = co_await std::move(ep).co_recv();
            if (!ping) co_return ping.error_info();
            auto sent = co_await std::move(ping).value().next.co_send(
                Pong{ping.value().msg.n * 2});
            if (!sent) co_return sent.error_info();
            co_return parley::result<void>{};
        }(std::move(server));
        server_task.start();
        auto client_task = [](auto ep, bool chain)
            -> parley::task<parley::result<std::uint32_t>> {
            if (chain) {
                auto r = co_await parley::co_flow(std::move(ep))
                             .send(Ping{21})
                             .recv();
                if (!r) co_return r.error_info();
                co_return r.value().msg.n;
            }
            auto sent = co_await std::move(ep).co_send(Ping{21});
            if (!sent) co_return sent.error_info();
            auto r = co_await std::move(sent).value().co_recv();
            if (!r) co_return r.error_info();
            co_return r.value().msg.n;
        }(std::move(client), use_chain);
        auto r = parley::sync_wait(std::move(client_task));
        return r ? r.value() : 0u;
    };
    EXPECT_EQ(run(false), 42u);
    EXPECT_EQ(run(true), 42u);
}

TEST(AsyncFlow, OfferTerminal) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    auto client_task = [](client_ep ep) -> parley::task<parley::result<void>> {
        auto r = co_await parley::co_flow(std::move(ep)).select(Stop{});
        if (!r) co_return r.error_info();
        co_return parley::result<void>{};
    }(std::move(client));
    client_task.start();
    auto server_task = [](server_ep ep) -> parley::task<parley::result<bool>> {
        auto offered = co_await parley::co_flow(std::move(ep)).offer();
        if (!offered) co_return offered.error_info();
        co_return std::holds_alternative<
            parley::offered<Stop,
                            parley::async_endpoint<
                                parley::end, parley::async_memory_transport>>>(
            offered.value());
    }(std::move(server));
    auto r = parley::sync_wait(std::move(server_task));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    EXPECT_TRUE(r.value());
}

TEST(AsyncFlow, RecvThenResultContinuation) {
    using proto = parley::seq<parley::recv<Ping>, parley::send<Pong>,
                              parley::end>;
    // async_memory_pair returns the dual endpoint first.
    auto [sender, receiver] = parley::async_memory_pair<proto>();
    auto sender_task = [](auto ep) -> parley::task<parley::result<void>> {
        auto sent = co_await std::move(ep).co_send(Ping{9});
        if (!sent) co_return sent.error_info();
        auto pong = co_await std::move(sent).value().co_recv();
        if (!pong) co_return pong.error_info();
        EXPECT_EQ(pong.value().msg.n, 10u);
        co_return parley::result<void>{};
    }(std::move(sender));
    sender_task.start();
    auto receiver_task = [](auto ep) -> parley::task<parley::result<void>> {
        auto done = co_await parley::co_flow(std::move(ep)).recv_then(
            [](auto rec) -> parley::task<parley::result<
                parley::async_endpoint<parley::end,
                                       parley::async_memory_transport>>> {
                co_return co_await std::move(rec.next).co_send(
                    Pong{rec.msg.n + 1});
            });
        if (!done) co_return done.error_info();
        co_return parley::result<void>{};
    }(std::move(receiver));
    auto r = parley::sync_wait(std::move(receiver_task));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    ASSERT_TRUE(sender_task.done());
}

// Transport whose sends fail and which counts calls, to
// prove later chain steps never run after a failure.
struct failing_transport {
    int send_calls = 0;
    int recv_calls = 0;
    std::vector<std::uint8_t> sent;

    template <class Done>
    void async_send(const std::uint8_t* data, std::size_t size, Done done) {
        ++send_calls;
        sent.insert(sent.end(), data, data + size);
        done(false);
    }

    template <class Done>
    void async_recv(std::uint8_t*, std::size_t, Done done) {
        ++recv_calls;
        done(parley::recv_outcome{parley::recv_status::error, 0});
    }
};

TEST(AsyncFlow, ShortCircuitSkipsLaterSteps) {
    using proto = parley::seq<parley::send<Ping>, parley::send<Pong>,
                              parley::recv<Ping>, parley::end>;
    parley::async_endpoint<proto, failing_transport> ep{
        failing_transport{}};
    auto task = [](auto e) -> parley::task<parley::result<void>> {
        auto r = co_await parley::co_flow(std::move(e))
                     .send(Ping{1})
                     .send(Pong{2})
                     .recv();
        if (!r) co_return r.error_info();
        co_return parley::result<void>{};
    }(std::move(ep));
    auto r = parley::sync_wait(std::move(task));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::transport_error);
}

// Transport with shared counters, so tests can observe
// calls after the endpoint consumed it.
struct shared_failing_transport {
    std::shared_ptr<int> sends = std::make_shared<int>(0);
    std::shared_ptr<int> recvs = std::make_shared<int>(0);

    template <class Done>
    void async_send(const std::uint8_t*, std::size_t, Done done) {
        ++*sends;
        done(false);
    }
    template <class Done>
    void async_recv(std::uint8_t*, std::size_t, Done done) {
        ++*recvs;
        done(parley::recv_outcome{parley::recv_status::error, 0});
    }
};

// Scripted incoming bytes with a shared send counter.
struct counting_transport {
    std::shared_ptr<int> sends = std::make_shared<int>(0);
    std::vector<std::uint8_t> incoming;
    std::size_t pos = 0;

    template <class Done>
    void async_send(const std::uint8_t*, std::size_t, Done done) {
        ++*sends;
        done(true);
    }
    template <class Done>
    void async_recv(std::uint8_t* data, std::size_t size, Done done) {
        const std::size_t avail = incoming.size() - pos;
        const std::size_t n = size < avail ? size : avail;
        if (n == 0) {
            done(parley::recv_outcome{parley::recv_status::closed, 0});
            return;
        }
        std::memcpy(data, incoming.data() + pos, n);
        pos += n;
        done(parley::recv_outcome{parley::recv_status::bytes, n});
    }
};

TEST(AsyncFlow, ShortCircuitCounters) {
    using proto = parley::seq<parley::send<Ping>, parley::send<Pong>,
                              parley::recv<Ping>, parley::end>;
    shared_failing_transport transport;
    auto sends = transport.sends;
    auto recvs = transport.recvs;
    parley::async_endpoint<proto, shared_failing_transport> ep{
        std::move(transport)};
    auto task = [](auto e) -> parley::task<parley::result<void>> {
        auto r = co_await parley::co_flow(std::move(e))
                     .send(Ping{1})
                     .send(Pong{2})
                     .recv();
        if (!r) co_return r.error_info();
        co_return parley::result<void>{};
    }(std::move(ep));
    auto r = parley::sync_wait(std::move(task));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::transport_error);
    EXPECT_EQ(*sends, 1);
    EXPECT_EQ(*recvs, 0);
}

TEST(AsyncFlow, CancelledTokenStopsChain) {
    using proto = parley::seq<parley::send<Ping>, parley::end>;
    parley::async_endpoint<proto, failing_transport> ep{
        failing_transport{}};
    parley::cancellation_source source;
    source.cancel();
    auto task = [](auto e, parley::cancellation_token token)
        -> parley::task<parley::result<void>> {
        auto r = co_await parley::co_flow(std::move(e), token).send(Ping{1});
        if (!r) co_return r.error_info();
        co_return parley::result<void>{};
    }(std::move(ep), source.token());
    auto r = parley::sync_wait(std::move(task));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::cancelled);
}

TEST(AsyncFlow, CancellationBetweenSteps) {
    // The continuation cancels the source after the
    // receive completes; the following send step must
    // observe the cancellation and never send.
    using proto = parley::seq<parley::recv<Ping>, parley::send<Pong>,
                              parley::end>;
    counting_transport transport;
    auto sends = transport.sends;
    auto payload = parley::codec<Ping>::encode(Ping{5});
    transport.incoming.resize(4);
    parley::detail::store_le32(
        transport.incoming.data(),
        static_cast<std::uint32_t>(payload.size()));
    transport.incoming.insert(transport.incoming.end(), payload.begin(),
                              payload.end());
    parley::async_endpoint<proto, counting_transport> ep{
        std::move(transport)};
    parley::cancellation_source source;
    auto task = [](auto e, parley::cancellation_token token,
                   parley::cancellation_source& src)
        -> parley::task<parley::result<void>> {
        auto r = co_await parley::co_flow(std::move(e), token).recv_then(
            [&](auto rec) {
                src.cancel();
                return parley::co_flow(std::move(rec.next), token)
                    .send(Pong{rec.msg.n + 1});
            });
        if (!r) co_return r.error_info();
        co_return parley::result<void>{};
    }(std::move(ep), source.token(), source);
    auto r = parley::sync_wait(std::move(task));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::cancelled);
    EXPECT_EQ(*sends, 0);
}

TEST(AsyncFlow, StoredChainAwaitedLater) {
    using proto = parley::seq<parley::send<Ping>, parley::end>;
    auto [receiver, sender] = parley::async_memory_pair<proto>();
    auto chain = parley::co_flow(std::move(sender)).send(Ping{3});
    auto task = [](auto c) -> parley::task<parley::result<void>> {
        auto r = co_await std::move(c);
        if (!r) co_return r.error_info();
        co_return parley::result<void>{};
    }(std::move(chain));
    auto r = parley::sync_wait(std::move(task));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    auto receiver_task =
        [](auto ep) -> parley::task<parley::result<std::uint32_t>> {
        auto ping = co_await std::move(ep).co_recv();
        if (!ping) co_return ping.error_info();
        co_return ping.value().msg.n;
    }(std::move(receiver));
    auto br = parley::sync_wait(std::move(receiver_task));
    ASSERT_TRUE(br);
    EXPECT_EQ(br.value(), 3u);
}

}  // namespace
