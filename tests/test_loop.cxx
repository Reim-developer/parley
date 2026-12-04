// Loop driver: O(1)-stack iteration over recursive
// protocols, done values, and error propagation.
#include <parley/parley.hxx>

#include <cstdint>
#include <thread>
#include <utility>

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

// Namespace-scope outcome aliases: MSVC under C++20 does
// not resolve aliases declared in an enclosing lambda
// scope inside a nested generic lambda's trailing return
// type.
using server_ep =
    parley::endpoint<parley::dual_t<client_proto>, parley::memory_transport>;
using client_ep =
    parley::endpoint<client_proto, parley::memory_transport>;
using server_outcome = parley::loop_outcome<server_ep, std::uint32_t>;
using client_outcome = parley::loop_outcome<client_ep, std::uint32_t>;

TEST(LoopDriver, TwoHundredThousandIterations) {
    static constexpr std::uint32_t kRounds = 200000;
    auto [client, server] = parley::make_pair<client_proto>();

    std::uint32_t served = 0;
    parley::error server_error = parley::error::ok;
    std::thread server_thread([server = std::move(server), &served,
                               &server_error]() mutable {
        auto r = parley::loop(
            std::move(server),
            [&served](auto&& ep) -> parley::result<server_outcome> {
                return std::move(ep).match(
                    [&served](auto&& alt) -> parley::result<server_outcome> {
                        using Alt = std::decay_t<decltype(alt)>;
                        if constexpr (std::is_same_v<typename Alt::label,
                                                     More>) {
                            auto ping = std::move(alt.endpoint).recv();
                            if (!ping) return ping.error_info();
                            auto pong = std::move(ping)
                                            .value()
                                            .next.send(
                                                Pong{ping.value().msg.n +
                                                     1});
                            if (!pong) return pong.error_info();
                            ++served;
                            return parley::again(std::move(pong).value());
                        } else {
                            return parley::done(served);
                        }
                    });
            });
        if (!r) server_error = r.error();
    });

    std::uint32_t round = 0;
    auto r = parley::loop(
        std::move(client),
        [&round](auto&& ep) -> parley::result<client_outcome> {
            if (round >= kRounds) {
                auto stop = std::move(ep).select(Stop{});
                if (!stop) return stop.error_info();
                return parley::done(round);
            }
            auto more = std::move(ep).select(More{});
            if (!more) return more.error_info();
            auto sent = std::move(more).value().send(Ping{round});
            if (!sent) return sent.error_info();
            auto pong = std::move(sent).value().recv();
            if (!pong) return pong.error_info();
            if (pong.value().msg.n != round + 1) {
                return parley::error::protocol_violation;
            }
            ++round;
            return parley::again(std::move(pong).value().next);
        });

    server_thread.join();
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r.value(), kRounds);
    EXPECT_EQ(served, kRounds);
    EXPECT_EQ(server_error, parley::error::ok);
}

TEST(LoopDriver, ErrorPropagates) {
    auto [client, server] = parley::make_pair<client_proto>();
    // Server endpoint destroyed immediately: the client's
    // first recv meets a closed transport.
    {
        auto drop = std::move(server);
    }
    using EP = std::decay_t<decltype(client)>;
    using outcome = parley::loop_outcome<EP, int>;
    auto r = parley::loop(
        std::move(client), [](auto&& ep) -> parley::result<outcome> {
            auto more = std::move(ep).select(More{});
            if (!more) return more.error_info();
            auto sent = std::move(more).value().send(Ping{0});
            if (!sent) return sent.error_info();
            auto pong = std::move(sent).value().recv();
            if (!pong) return pong.error_info();
            return parley::done(0);
        });
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error(), parley::error::peer_closed);
}

TEST(LoopDriver, DoneVoid) {
    using proto = parley::rec<
        Loop, parley::select<parley::branch<More, parley::var<Loop>>,
                             parley::branch<Stop, parley::end>>>;
    auto [client, server] = parley::make_pair<proto>();
    int spins = 0;
    using EP = std::decay_t<decltype(client)>;
    using outcome = parley::loop_outcome<EP, void>;
    auto r = parley::loop(
        std::move(client), [&spins](auto&& ep) -> parley::result<outcome> {
            if (++spins < 5) {
                auto more = std::move(ep).select(More{});
                if (!more) return more.error_info();
                return parley::again(std::move(more).value());
            }
            auto stop = std::move(ep).select(Stop{});
            if (!stop) return stop.error_info();
            return parley::done();
        });
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(spins, 5);
    (void)server;
}

}  // namespace

TEST(LoopDriver, BodyWrapperNeedsNoTrailingReturnType) {
    auto [client, server] = parley::make_pair<client_proto>();
    std::thread server_thread([server = std::move(server)]() mutable {
        auto r = parley::loop(
            std::move(server),
            parley::body<std::uint32_t>([](auto&& ep) {
                return std::move(ep).match(
                    parley::handler<More>([](auto&& e) {
                        return parley::flow(std::move(e))
                            .recv_then([](auto&& got) {
                                return parley::flow(std::move(got.next))
                                    .send(Pong{got.msg.n + 1})
                                    .done();
                            })
                            .transform([](auto&& next) {
                                return parley::again(std::move(next));
                            });
                    }),
                    parley::handler<Stop>([](auto&&) {
                        return parley::done(std::uint32_t{7});
                    }));
            }));
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(r.value(), 7u);
    });
    auto step = parley::flow(std::move(client))
                    .select(More{})
                    .send(Ping{41})
                    .recv();
    ASSERT_TRUE(step.has_value());
    auto got = std::move(step).value();
    EXPECT_EQ(got.msg.n, 42u);
    auto end = parley::flow(std::move(got.next)).select(Stop{}).done();
    EXPECT_TRUE(end.has_value());
    server_thread.join();
}

TEST(LoopDriver, GenericLambdaHandlersUnifyLoopOutcomes) {
    auto [client, server] = parley::make_pair<client_proto>();
    std::thread server_thread([server = std::move(server)]() mutable {
        auto r = parley::loop(
            std::move(server),
            parley::body<std::uint32_t>([](auto&& ep) {
                return std::move(ep).match([](auto&& alt) {
                    using Alt = std::decay_t<decltype(alt)>;
                    if constexpr (std::is_same_v<typename Alt::label,
                                                 More>) {
                        return parley::flow(std::move(alt.endpoint))
                            .recv_then([](auto&& got) {
                                return parley::flow(std::move(got.next))
                                    .send(Pong{got.msg.n + 1})
                                    .done();
                            })
                            .transform([](auto&& next) {
                                return parley::again(std::move(next));
                            });
                    } else {
                        return parley::done(std::uint32_t{3});
                    }
                });
            }));
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(r.value(), 3u);
    });
    auto step = parley::flow(std::move(client))
                    .select(More{})
                    .send(Ping{1})
                    .recv();
    ASSERT_TRUE(step.has_value());
    auto got = std::move(step).value();
    auto end = parley::flow(std::move(got.next)).select(Stop{}).done();
    EXPECT_TRUE(end.has_value());
    server_thread.join();
}

TEST(LoopDriver, BodyWrapperTwoHundredThousandIterations) {
    static constexpr std::uint32_t kRounds = 200000;
    auto [client, server] = parley::make_pair<client_proto>();
    std::thread server_thread([server = std::move(server)]() mutable {
        std::uint32_t served = 0;
        auto r = parley::loop(
            std::move(server),
            parley::body<std::uint32_t>([&served](auto&& ep) {
                return std::move(ep).match(
                    parley::handler<More>([&served](auto&& e) {
                        ++served;
                        return parley::flow(std::move(e))
                            .recv_then([](auto&& got) {
                                return parley::flow(std::move(got.next))
                                    .send(Pong{got.msg.n})
                                    .done();
                            })
                            .transform([](auto&& next) {
                                return parley::again(std::move(next));
                            });
                    }),
                    parley::handler<Stop>([&served](auto&&) {
                        return parley::done(served);
                    }));
            }));
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(r.value(), kRounds);
    });
    auto current = std::move(client);
    for (std::uint32_t i = 0; i < kRounds; ++i) {
        auto step = parley::flow(std::move(current))
                        .select(More{})
                        .send(Ping{i})
                        .recv();
        ASSERT_TRUE(step.has_value());
        current = std::move(step).value().next;
    }
    auto end = parley::flow(std::move(current)).select(Stop{}).done();
    EXPECT_TRUE(end.has_value());
    server_thread.join();
}
