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

TEST(LoopDriver, TwoHundredThousandIterations) {
    constexpr std::uint32_t kRounds = 200000;
    auto [client, server] = parley::make_pair<client_proto>();

    std::uint32_t served = 0;
    parley::error server_error = parley::error::ok;
    std::thread server_thread([server = std::move(server), &served,
                               &server_error]() mutable {
        using EP = std::decay_t<decltype(server)>;
        using outcome = parley::loop_outcome<EP, std::uint32_t>;
        auto r = parley::loop(
            std::move(server),
            [&served](auto&& ep) -> parley::result<outcome> {
                return std::move(ep).match(
                    [&served](auto&& alt) -> parley::result<outcome> {
                        using Alt = std::decay_t<decltype(alt)>;
                        if constexpr (std::is_same_v<typename Alt::label,
                                                     More>) {
                            auto ping = std::move(alt.endpoint).recv();
                            if (!ping) return ping.error_info();
                            auto pong = std::move(ping)
                                            .value()
                                            .second.send(
                                                Pong{ping.value().first.n +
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

    using EP = std::decay_t<decltype(client)>;
    using outcome = parley::loop_outcome<EP, std::uint32_t>;
    std::uint32_t round = 0;
    auto r = parley::loop(
        std::move(client),
        [&round](auto&& ep) -> parley::result<outcome> {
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
            if (pong.value().first.n != round + 1) {
                return parley::error::protocol_violation;
            }
            ++round;
            return parley::again(std::move(pong).value().second);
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
