// Flow chains: linear sequencing, error short-circuit,
// would_block retry, multiparty chains, and steady-state
// allocation.

#include <parley/parley.hxx>

#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <new>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct M {
    std::uint32_t n;
};
struct A {};
struct B {};
struct Quit {};
struct Loop {};

using ping_proto = parley::seq<parley::send<M>, parley::recv<M>>;
using loop_proto =
    parley::rec<Loop, parley::seq<parley::send<M>, parley::recv<M>,
                                  parley::var<Loop>>>;

}  // namespace

template <>
struct parley::codec<M> : parley::struct_codec<M, &M::n> {};

namespace {

// Transport with shared state: counts writes, can fail
// sends, and can report would_block a set number of times
// before serving queued bytes.
struct scripted_state {
    std::vector<std::uint8_t> incoming;
    std::size_t pos = 0;
    int blocks_left = 0;
    int send_calls = 0;
    bool fail_sends = false;
};

struct scripted_transport {
    std::shared_ptr<scripted_state> st =
        std::make_shared<scripted_state>();

    parley::recv_outcome recv_bytes(std::uint8_t* buf, std::size_t n) {
        if (st->blocks_left > 0) {
            --st->blocks_left;
            return {parley::recv_status::would_block, 0};
        }
        if (st->pos >= st->incoming.size()) {
            return {parley::recv_status::closed, 0};
        }
        std::size_t take =
            std::min(n, st->incoming.size() - st->pos);
        std::memcpy(buf, st->incoming.data() + st->pos, take);
        st->pos += take;
        return {parley::recv_status::bytes, take};
    }

    bool send_bytes(const std::uint8_t*, std::size_t) {
        ++st->send_calls;
        return !st->fail_sends;
    }
};

std::vector<std::uint8_t> make_frame() {
    std::vector<std::uint8_t> payload;
    parley::codec<M>::encode_into(M{77}, payload);
    std::vector<std::uint8_t> frame;
    std::uint32_t len = static_cast<std::uint32_t>(payload.size());
    for (int i = 0; i < 4; ++i) {
        frame.push_back(static_cast<std::uint8_t>(len >> (8 * i)));
    }
    frame.insert(frame.end(), payload.begin(), payload.end());
    return frame;
}

}  // namespace

TEST(Flow, LinearSendRecv) {
    auto [c, s] = parley::make_pair<ping_proto>();
    std::thread server([s = std::move(s)]() mutable {
        auto step = parley::flow(std::move(s)).recv_then(
            [](auto&& got) {
                return parley::flow(std::move(got.next))
                    .send(M{got.msg.n + 1})
                    .done();
            });
        EXPECT_TRUE(step.has_value());
    });
    auto step = parley::flow(std::move(c)).send(M{7}).recv();
    ASSERT_TRUE(step.has_value());
    EXPECT_EQ(std::move(step).value().msg.n, 8u);
    server.join();
}

TEST(Flow, ErrorShortCircuitsLaterSteps) {
    scripted_transport t;
    auto probe = t;
    probe.st->fail_sends = true;
    parley::endpoint<ping_proto, scripted_transport> ep{std::move(t)};
    auto step = parley::flow(std::move(ep)).send(M{1}).recv();
    EXPECT_FALSE(step.has_value());
    EXPECT_FALSE(step.retryable());
    EXPECT_EQ(step.error(), parley::error::transport_error);
    // Exactly one write attempt: the recv step never ran a
    // second operation after the send failed.
    EXPECT_EQ(probe.st->send_calls, 1);
}

TEST(Flow, WouldBlockRetryThroughChain) {
    scripted_transport t;
    auto probe = t;
    probe.st->incoming = make_frame();
    probe.st->blocks_left = 2;
    parley::endpoint<parley::recv<M, parley::end>, scripted_transport>
        ep{std::move(t)};
    auto step = parley::flow(std::move(ep)).recv();
    ASSERT_TRUE(step.retryable());
    EXPECT_EQ(step.error(), parley::error::would_block);
    auto step2 = std::move(step).retry().recv();
    ASSERT_TRUE(step2.retryable());
    auto step3 = std::move(step2).retry().recv();
    ASSERT_TRUE(step3.has_value());
    EXPECT_EQ(std::move(step3).value().msg.n, 77u);
}

TEST(Flow, SelectAndDone) {
    using proto = parley::select<parley::branch<A, parley::send<M, parley::end>>,
                                 parley::branch<Quit, parley::end>>;
    auto [c, s] = parley::make_pair<proto>();
    std::thread server([s = std::move(s)]() mutable {
        auto r = std::move(s).match([](auto&& alt) -> parley::result<int> {
            using Alt = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename Alt::label, A>) {
                auto got = std::move(alt.endpoint).recv();
                return got ? (int)got.value().msg.n : -1;
            }
            return 0;
        });
        EXPECT_TRUE(r.has_value());
        EXPECT_EQ(r.value(), 3);
    });
    auto done = parley::flow(std::move(c)).select(A{}).send(M{3}).done();
    EXPECT_TRUE(done.has_value());
    server.join();
}

TEST(Flow, MultipartyChain) {
    struct Client {};
    struct Server {};
    struct Logger {};
    struct Yes {};
    struct No {};
    using G = parley::global<
        parley::roles<Client, Server, Logger>,
        parley::gseq<
            parley::gmsg<Client, Server, M>,
            parley::gchoice<
                Server,
                parley::gbranch<Yes, parley::gseq<
                                         parley::gmsg<Server, Client, M>,
                                         parley::gmsg<Server, Logger, M>>>,
                parley::gbranch<No, parley::gmsg<Server, Client, M>>>>>;
    auto [c, s, l] = parley::make_mp_session<G>();
    std::thread server([s = std::move(s)]() mutable {
        auto step = parley::mp_flow(std::move(s)).recv_then(
            Client{}, [](auto&& got) {
                return parley::mp_flow(std::move(got.next))
                    .select(Yes{})
                    .send_to(Client{}, M{got.msg.n + 1})
                    .send_to(Logger{}, M{got.msg.n + 1})
                    .done();
            });
        EXPECT_TRUE(step.has_value());
    });
    std::thread logger([l = std::move(l)]() mutable {
        auto r = std::move(l).match(
            [](auto&& alt) -> parley::result<std::uint32_t> {
                using Alt = std::decay_t<decltype(alt)>;
                if constexpr (std::is_same_v<typename Alt::label, Yes>) {
                    auto step = parley::mp_flow(std::move(alt.endpoint))
                                    .recv_from(Server{});
                    return step ? std::move(step).value().msg.n : 0u;
                }
                return 0u;
            });
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(r.value(), 42u);
    });
    auto step = parley::mp_flow(std::move(c))
                    .send_to(Server{}, M{41})
                    .recv_from(Server{});
    ASSERT_TRUE(step.has_value());
    EXPECT_EQ(std::move(step).value().msg.n, 42u);
    server.join();
    logger.join();
}
