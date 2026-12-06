// Endpoint flows over memory_transport: recursion, choice,
// nested recursion, and the offer variant API.

#include <parley/parley.hxx>

#include <string>
#include <thread>
#include <type_traits>
#include <utility>
#include <variant>

#include <gtest/gtest.h>

namespace {

struct Loop {};
struct Inner {};
struct Auth { std::string user; };
struct Welcome { std::uint32_t session; };
struct Query {};
struct Quit {};
struct Request { std::string text; };
struct Response { std::string rows; };
struct Ping { std::uint32_t n; };
struct Pong { std::uint32_t n; };
struct Accept {};
struct Reject {};

}  // namespace

template <>
struct parley::codec<Auth> : parley::struct_codec<Auth, &Auth::user> {};

template <>
struct parley::codec<Welcome>
    : parley::struct_codec<Welcome, &Welcome::session> {};

template <>
struct parley::codec<Request>
    : parley::struct_codec<Request, &Request::text> {};

template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::rows> {};

template <>
struct parley::codec<Ping> : parley::struct_codec<Ping, &Ping::n> {};

template <>
struct parley::codec<Pong> : parley::struct_codec<Pong, &Pong::n> {};

namespace {

using client_proto = parley::seq<
    parley::send<Auth>, parley::recv<Welcome>,
    parley::rec<Loop,
                parley::select<parley::branch<
                                   Query, parley::seq<parley::send<Request>,
                                                      parley::recv<Response>,
                                                      parley::var<Loop>>>,
                               parley::branch<Quit, parley::end>>>>;

// Serves queries until Quit; returns the number served.
template <class EP>
int serve(EP&& ep) {
    auto r = std::move(ep).match([](auto&& alt) -> int {
        using Alt = std::decay_t<decltype(alt)>;
        if constexpr (std::is_same_v<typename Alt::label, Query>) {
            auto req = std::move(alt.endpoint).recv();
            if (!req) return -1;
            const std::string text = req.value().msg.text;
            auto resp = std::move(req).value().next.send(
                Response{"rows for " + text});
            if (!resp) return -2;
            const int rest = serve(std::move(resp).value());
            return rest < 0 ? rest : rest + 1;
        } else {
            return 0;
        }
    });
    return r ? r.value() : -3;
}

TEST(Endpoint, RecvReturnsReceivedWithBindings) {
    auto [a, b] = parley::make_pair<parley::send<Ping>>();
    auto sent = std::move(a).send(Ping{9});
    ASSERT_TRUE(sent);
    auto got = std::move(b).recv();
    ASSERT_TRUE(got);
    auto [msg, next] = std::move(got).value();
    EXPECT_EQ(msg.n, 9u);
    static_assert(std::is_same_v<decltype(msg), Ping>);
    (void)next;
}

TEST(Endpoint, AndThenChainsOperations) {
    auto [a, b] = parley::make_pair<
        parley::seq<parley::send<Ping>, parley::recv<Pong>>>();
    std::thread peer([b = std::move(b)]() mutable {
        auto got = std::move(b).recv();
        if (!got) return;
        auto sent =
            std::move(got).value().next.send(Pong{got.value().msg.n + 1});
        (void)sent;
    });
    auto r = std::move(a)
                 .send(Ping{3})
                 .and_then([](auto&& ep) { return std::move(ep).recv(); })
                 .transform([](auto&& received) { return received.msg.n; });
    peer.join();
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r.value(), 4u);
}

TEST(Endpoint, TaggedHandlers) {
    using proto = parley::select<parley::branch<Query, parley::end>,
                                 parley::branch<Quit, parley::end>>;
    auto [client, server] = parley::make_pair<proto>();
    auto sel = std::move(client).select(Query{});
    ASSERT_TRUE(sel);
    auto r = std::move(server).match(
        parley::handler<Query>([](auto&& ep) {
            (void)ep;
            return 1;
        }),
        parley::handler<Quit>([](auto&& ep) {
            (void)ep;
            return 2;
        }));
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r.value(), 1);
}

TEST(Endpoint, TaggedHandlersFlattenResults) {
    using proto = parley::select<parley::branch<Query, parley::end>,
                                 parley::branch<Quit, parley::end>>;
    auto [client, server] = parley::make_pair<proto>();
    auto sel = std::move(client).select(Quit{});
    ASSERT_TRUE(sel);
    auto r = std::move(server).match(
        parley::handler<Query>([](auto&& ep) -> parley::result<int> {
            (void)ep;
            return parley::error::decode_failed;
        }),
        parley::handler<Quit>([](auto&& ep) -> parley::result<int> {
            (void)ep;
            return 7;
        }));
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(r.value(), 7);
}

TEST(Endpoint, SendAcceptsConstructibleArgument) {
    auto [a, b] = parley::make_pair<
        parley::seq<parley::send<std::string>, parley::send<std::uint32_t>>>();
    auto s1 = std::move(a).send("hello");
    ASSERT_TRUE(s1);
    auto s2 = std::move(s1).value().send(42);
    ASSERT_TRUE(s2);
    auto r1 = std::move(b).recv();
    ASSERT_TRUE(r1);
    EXPECT_EQ(r1.value().msg, "hello");
    auto r2 = std::move(r1).value().next.recv();
    ASSERT_TRUE(r2);
    EXPECT_EQ(r2.value().msg, 42u);
}

TEST(Endpoint, AuthQueryLoopWithRecursion) {
    auto [client, server] = parley::make_pair<client_proto>();

    auto c1 = std::move(client).send(Auth{"reim"});
    ASSERT_TRUE(c1);
    auto s1 = std::move(server).recv();
    ASSERT_TRUE(s1);
    EXPECT_EQ(s1.value().msg.user, "reim");
    auto s2 = std::move(s1).value().next.send(Welcome{7});
    ASSERT_TRUE(s2);
    auto c2 = std::move(c1).value().recv();
    ASSERT_TRUE(c2);
    EXPECT_EQ(c2.value().msg.session, 7u);

    // The server loop runs on a thread because it blocks on
    // offer while the client drives two queries then quits.
    int served = -99;
    auto server_ep = std::move(s2).value();
    std::thread server_thread([&] { served = serve(std::move(server_ep)); });

    auto client_ep = std::move(c2).value().next;
    for (int i = 0; i < 2; ++i) {
        auto sel = std::move(client_ep).select(Query{});
        ASSERT_TRUE(sel);
        auto sent = std::move(sel).value().send(
            Request{"q" + std::to_string(i)});
        ASSERT_TRUE(sent);
        auto resp = std::move(sent).value().recv();
        ASSERT_TRUE(resp);
        EXPECT_EQ(resp.value().msg.rows, "rows for q" + std::to_string(i));
        client_ep = std::move(resp).value().next;
    }
    auto quit = std::move(client_ep).select(Quit{});
    ASSERT_TRUE(quit);

    server_thread.join();
    EXPECT_EQ(served, 2);
}

TEST(Endpoint, PingPongRecursion) {
    using proto = parley::rec<Loop, parley::send<Ping, parley::recv<Pong, parley::var<Loop>>>>;
    auto [a, b] = parley::make_pair<proto>();

    auto a_ep = std::move(a);
    auto b_ep = std::move(b);
    for (std::uint32_t i = 0; i < 5; ++i) {
        auto sent = std::move(a_ep).send(Ping{i});
        ASSERT_TRUE(sent);
        auto got = std::move(b_ep).recv();
        ASSERT_TRUE(got);
        EXPECT_EQ(got.value().msg.n, i);
        auto replied = std::move(got).value().next.send(Pong{i * 10});
        ASSERT_TRUE(replied);
        auto back = std::move(sent).value().recv();
        ASSERT_TRUE(back);
        EXPECT_EQ(back.value().msg.n, i * 10);
        a_ep = std::move(back).value().next;
        b_ep = std::move(replied).value();
    }
}

TEST(Endpoint, OfferVariantApi) {
    using proto = parley::select<parley::branch<Accept, parley::send<Ping>>,
                                 parley::branch<Reject, parley::end>>;
    auto [a, b] = parley::make_pair<proto>();

    auto sel = std::move(a).select(Accept{});
    ASSERT_TRUE(sel);
    auto sent = std::move(sel).value().send(Ping{3});
    ASSERT_TRUE(sent);

    auto offered = std::move(b).offer();
    ASSERT_TRUE(offered);
    bool saw_accept = false;
    std::visit(
        [&](auto&& alt) {
            using Alt = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename Alt::label, Accept>) {
                saw_accept = true;
                auto got = std::move(alt.endpoint).recv();
                ASSERT_TRUE(got);
                EXPECT_EQ(got.value().msg.n, 3u);
            }
        },
        std::move(offered).value());
    EXPECT_TRUE(saw_accept);
}

TEST(Endpoint, NestedRecursion) {
    // Outer loop: send Ping; inner loop: exchange Pong/Ping,
    // then Quit returns to the outer head.
    using proto = parley::rec<
        Loop, parley::send<
                  Ping, parley::rec<
                            Inner, parley::recv<Pong, parley::select<
                                parley::branch<Query, parley::send<Ping, parley::var<Inner>>>,
                                parley::branch<Quit, parley::var<Loop>>>>>>>;
    auto [a, b] = parley::make_pair<proto>();

    auto a1 = std::move(a).send(Ping{1});
    ASSERT_TRUE(a1);
    auto b1 = std::move(b).recv();
    ASSERT_TRUE(b1);
    EXPECT_EQ(b1.value().msg.n, 1u);

    // b (dual) sends Pong, then offers Query/Quit.
    auto b2 = std::move(b1).value().next.send(Pong{1});
    ASSERT_TRUE(b2);
    auto a2 = std::move(a1).value().recv();
    ASSERT_TRUE(a2);
    EXPECT_EQ(a2.value().msg.n, 1u);

    // a selects Query and sends another Ping; b answers with
    // Pong and returns to the inner offer. b runs on a thread
    // because its second offer blocks until a selects Quit.
    auto a3 = std::move(a2).value().next.select(Query{});
    ASSERT_TRUE(a3);
    auto a4 = std::move(a3).value().send(Ping{2});
    ASSERT_TRUE(a4);

    int b_result = -99;
    auto b_ep = std::move(b2).value();
    std::thread b_thread([&] {
        auto b3 = std::move(b_ep).match([](auto&& alt) -> int {
            using Alt = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename Alt::label, Query>) {
                auto got = std::move(alt.endpoint).recv();
                if (!got) return -1;
                if (got.value().msg.n != 2u) return -2;
                auto sent = std::move(got).value().next.send(Pong{2});
                if (!sent) return -3;
                // Back at the inner offer: expect Quit next.
                auto quit =
                    std::move(sent).value().match([](auto&& alt2) -> int {
                        using Alt2 = std::decay_t<decltype(alt2)>;
                        if constexpr (std::is_same_v<typename Alt2::label,
                                                     Quit>) {
                            // Inner Quit returns to the outer head:
                            // recv Ping.
                            auto outer = std::move(alt2.endpoint).recv();
                            if (!outer) return -4;
                            return outer.value().msg.n == 3u ? 1 : -5;
                        }
                        return -6;
                    });
                return quit ? quit.value() : -7;
            }
            return 0;
        });
        b_result = b3 ? b3.value() : -8;
    });

    auto a5 = std::move(a4).value().recv();
    ASSERT_TRUE(a5);
    EXPECT_EQ(a5.value().msg.n, 2u);

    // Quit the inner loop, back to outer head: send Ping again.
    auto a6 = std::move(a5).value().next.select(Quit{});
    ASSERT_TRUE(a6);
    auto a7 = std::move(a6).value().send(Ping{3});
    ASSERT_TRUE(a7);

    b_thread.join();
    EXPECT_EQ(b_result, 1);
}

TEST(Endpoint, MovedFromEndpointIsInvalidState) {
    auto [a, b] = parley::make_pair<parley::send<Ping, parley::send<Pong>>>();
    auto moved = std::move(a);
    EXPECT_FALSE(a.alive());
    auto r = std::move(a).send(Ping{1});
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::invalid_state);
    // The moved-to endpoint still works.
    auto ok = std::move(moved).send(Ping{1});
    ASSERT_TRUE(ok);
    auto got = std::move(b).recv();
    ASSERT_TRUE(got);
}

TEST(Endpoint, ConsumedEndpointCannotBeReused) {
    auto [a, b] = parley::make_pair<parley::send<Ping, parley::send<Pong>>>();
    auto r1 = std::move(a).send(Ping{1});
    ASSERT_TRUE(r1);
    // a was consumed by the first send; a second send on the
    // same object is a runtime invalid_state, never UB.
    auto r2 = std::move(a).send(Ping{2});
    ASSERT_FALSE(r2);
    EXPECT_EQ(r2.error(), parley::error::invalid_state);
    (void)b;
}

TEST(Endpoint, EndEndpointHasNoOperations) {
    auto [a, b] = parley::make_pair<parley::end>();
    EXPECT_TRUE(a.alive());
    EXPECT_TRUE(b.alive());
    // Dropping end endpoints closes the transports cleanly.
}

TEST(Endpoint, NonBlockingMemoryTransportPolls) {
    auto transports = parley::make_memory_pair();
    transports.first.set_blocking(false);
    transports.second.set_blocking(false);
    EXPECT_FALSE(transports.first.blocking());
    parley::endpoint<parley::send<std::uint32_t>,
                     parley::memory_transport>
        a(std::move(transports.first));
    parley::endpoint<parley::recv<std::uint32_t>,
                     parley::memory_transport>
        b(std::move(transports.second));

    // No bytes yet: recv reports would_block and the
    // endpoint stays alive for a retry.
    auto early = std::move(b).recv();
    ASSERT_FALSE(early);
    EXPECT_EQ(early.error(), parley::error::would_block);
    EXPECT_TRUE(b.alive());

    auto sent = std::move(a).send(std::uint32_t{42});
    ASSERT_TRUE(sent);
    auto got = std::move(b).recv();
    ASSERT_TRUE(got);
    EXPECT_EQ(got.value().msg, 42u);
}

TEST(Endpoint, NonBlockingMemoryTransportResumesMidFrame) {
    auto transports = parley::make_memory_pair();
    transports.second.set_blocking(false);
    parley::endpoint<parley::recv<std::uint32_t>,
                     parley::memory_transport>
        b(std::move(transports.second));

    // Frame for uint32 7: 4-byte length (4) + LE payload.
    // Deliver it in two pieces; the first recv must
    // report would_block mid-frame and the retry must
    // resume assembly where it stopped.
    const std::uint8_t part1[] = {4, 0, 0, 0, 7};
    ASSERT_TRUE(transports.first.send_bytes(part1, sizeof(part1)));
    auto early = std::move(b).recv();
    ASSERT_FALSE(early);
    EXPECT_EQ(early.error(), parley::error::would_block);
    EXPECT_TRUE(b.alive());

    const std::uint8_t part2[] = {0, 0, 0};
    ASSERT_TRUE(transports.first.send_bytes(part2, sizeof(part2)));
    auto got = std::move(b).recv();
    ASSERT_TRUE(got);
    EXPECT_EQ(got.value().msg, 7u);
}

TEST(Endpoint, NonBlockingMemoryTransportReportsClosed) {
    auto transports = parley::make_memory_pair();
    transports.second.set_blocking(false);
    std::uint8_t buf[4];
    auto outcome = transports.second.recv_bytes(buf, sizeof(buf));
    EXPECT_EQ(outcome.status, parley::recv_status::would_block);
    transports.first.close();
    outcome = transports.second.recv_bytes(buf, sizeof(buf));
    EXPECT_EQ(outcome.status, parley::recv_status::closed);
}

TEST(Endpoint, TransportAccessorReachesOwnedTransport) {
    auto [a, b] = parley::make_pair<parley::send<Ping>>();
    // Configure the owned transport after construction:
    // non-blocking mode makes the receive poll.
    b.transport().set_blocking(false);
    EXPECT_FALSE(b.transport().blocking());
    auto early = std::move(b).recv();
    ASSERT_FALSE(early);
    EXPECT_EQ(early.error(), parley::error::would_block);

    // Shut the session down through the accessor: the
    // peer's receive reports the close.
    a.transport().close();
    auto got = std::move(b).recv();
    ASSERT_FALSE(got);
    EXPECT_EQ(got.error(), parley::error::peer_closed);
}

}  // namespace
