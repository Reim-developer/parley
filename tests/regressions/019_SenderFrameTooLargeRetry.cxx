// Regression 019: sender-side frame_too_large consumed
// the endpoint.
//
// Wart: a send whose encoded payload exceeded MaxFrame
// failed with error::frame_too_large before any byte
// was written, yet the endpoint was consumed
// (alive() == false), so the session died although the
// byte stream was untouched and a retry with a smaller
// payload would have been sound. Application error
// semantics flipped from "status reply, session alive"
// to "fatal error" at the MaxFrame boundary.
// Fix: sender-side frame-limit failures are
// non-consuming on the synchronous, asynchronous, and
// multiparty send paths, like would_block receives.
// A frame_too_large reported for a received frame
// remains consuming.
#include <parley/parley.hxx>
#if __cplusplus >= 202002L
#include <parley/async.hxx>
#endif

#include <cstdint>
#include <string>

#include <gtest/gtest.h>

namespace {

constexpr std::size_t small_frame = 64;

using proto = parley::send<std::string, parley::recv<std::string>>;

}  // namespace

TEST(Regression019, OversizedSendLeavesEndpointAlive) {
    auto transports = parley::make_memory_pair();
    parley::endpoint<proto, parley::memory_transport, small_frame> a(
        std::move(transports.first));
    parley::endpoint<parley::dual_t<proto>, parley::memory_transport,
                     small_frame>
        b(std::move(transports.second));

    auto too_big = std::move(a).send(std::string(200, 'x'));
    ASSERT_FALSE(too_big);
    EXPECT_EQ(too_big.error(), parley::error::frame_too_large);
    EXPECT_EQ(too_big.error_info().expected,
              static_cast<std::uint32_t>(small_frame));
    EXPECT_TRUE(a.alive());

    auto sent = std::move(a).send(std::string("ok"));
    ASSERT_TRUE(sent);
    auto got = std::move(b).recv();
    ASSERT_TRUE(got);
    EXPECT_EQ(got.value().msg, "ok");
    auto replied = std::move(got.value().next).send(std::string("done"));
    ASSERT_TRUE(replied);
    auto back = std::move(sent.value()).recv();
    ASSERT_TRUE(back);
    EXPECT_EQ(back.value().msg, "done");
}

TEST(Regression019, OversizedMpSendLeavesEndpointAlive) {
    struct A {};
    struct B {};
    using g = parley::global<
        parley::roles<A, B>,
        parley::gmsg<A, B, std::string>>;
    auto [a, b] = parley::make_mp_session<g>();

    // Default MaxFrame is 16 MiB; exceed it.
    auto too_big =
        std::move(a).send_to(B{}, std::string(17 * 1024 * 1024, 'x'));
    ASSERT_FALSE(too_big);
    EXPECT_EQ(too_big.error(), parley::error::frame_too_large);
    EXPECT_TRUE(a.alive());

    auto sent = std::move(a).send_to(B{}, std::string("ok"));
    ASSERT_TRUE(sent);
    auto got = std::move(b).recv_from(A{});
    ASSERT_TRUE(got);
    EXPECT_EQ(got.value().msg, "ok");
}

#if __cplusplus >= 202002L
TEST(Regression019, OversizedAsyncSendLeavesEndpointAlive) {
    auto run = []() -> parley::task<int> {
        auto transports = parley::make_async_memory_pair();
        parley::async_endpoint<proto, parley::async_memory_transport,
                               small_frame>
            a(std::move(transports.first));
        parley::async_endpoint<parley::dual_t<proto>,
                               parley::async_memory_transport,
                               small_frame>
            b(std::move(transports.second));

        auto too_big = co_await std::move(a).co_send(std::string(200, 'x'));
        if (too_big) co_return 1;
        if (too_big.error() != parley::error::frame_too_large) co_return 2;
        if (!a.alive()) co_return 3;

        auto sent = co_await std::move(a).co_send(std::string("ok"));
        if (!sent) co_return 4;
        auto got = co_await std::move(b).co_recv();
        if (!got) co_return 5;
        if (got.value().msg != "ok") co_return 6;
        co_return 0;
    };
    EXPECT_EQ(parley::sync_wait(run()), 0);
}
#endif
