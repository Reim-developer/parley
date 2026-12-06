// Steady-state allocation: after warm-up, endpoint
// operations over memory_transport perform no heap
// allocation. The endpoint reuses its encode and frame
// buffers, fixed-size codecs encode to a stack buffer, and
// the memory transport queues bytes in a reusable ring
// buffer. Decoding allocates only what the message type
// itself owns (the string case uses short strings, which
// stay in small-string storage).

#include <parley/parley.hxx>

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <cstdlib>
#include <new>
#include <string>
#include <thread>

#include <gtest/gtest.h>

namespace {

std::atomic<std::size_t> g_allocs{0};

}  // namespace

// Counting replaces the global operator new. Under
// AddressSanitizer or ThreadSanitizer the sanitizer owns
// the allocator, so the replacement is disabled and the
// tests run their round trips without the count
// assertion.
#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PARLEY_TEST_ALLOC_COUNTING 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PARLEY_TEST_ALLOC_COUNTING 0
#else
#define PARLEY_TEST_ALLOC_COUNTING 1
#endif
#else
#define PARLEY_TEST_ALLOC_COUNTING 1
#endif

#if PARLEY_TEST_ALLOC_COUNTING
void* operator new(std::size_t n) {
    g_allocs.fetch_add(1, std::memory_order_relaxed);
    void* p = std::malloc(n);
    if (!p) throw std::bad_alloc();
    return p;
}

#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic push
#pragma GCC diagnostic ignored "-Wmismatched-new-delete"
#endif
void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#if defined(__GNUC__) && !defined(__clang__)
#pragma GCC diagnostic pop
#endif
#endif

namespace {

struct M {
    std::uint32_t n;
};
struct Loop {};

}  // namespace

template <>
struct parley::codec<M> : parley::struct_codec<M, &M::n> {};

template <>
struct parley::payload_tag<M> : parley::field_tags<std::uint32_t> {};

namespace {

using fixed_proto =
    parley::rec<Loop, parley::seq<parley::send<M>, parley::recv<M>,
                                  parley::var<Loop>>>;

using string_proto =
    parley::rec<Loop, parley::seq<parley::send<std::string>,
                                  parley::recv<std::string>,
                                  parley::var<Loop>>>;

template <class A, class B, class Msg>
bool round_trips(A a, B b, int rounds, const Msg& m1, const Msg& m2) {
    for (int i = 0; i < rounds; ++i) {
        auto a1 = std::move(a).send(m1);
        if (!a1) return false;
        auto b1 = std::move(b).recv();
        if (!b1) return false;
        auto b2 = std::move(b1).value().next.send(m2);
        if (!b2) return false;
        auto a2 = std::move(a1).value().recv();
        if (!a2) return false;
        a = std::move(a2).value().next;
        b = std::move(b2).value();
    }
    return true;
}

TEST(Alloc, FixedSizeRoundTripsDoNotAllocate) {
    auto [a, b] = parley::make_pair<fixed_proto>();
    ASSERT_TRUE(round_trips(std::move(a), std::move(b), 100, M{1}, M{2}));
    auto [c, d] = parley::make_pair<fixed_proto>();
    ASSERT_TRUE(round_trips(std::move(c), std::move(d), 10, M{1}, M{2}));
    auto [e, f] = parley::make_pair<fixed_proto>();
    // Warm the buffers of this pair, then measure.
    bool ok = false;
    {
        auto e1 = std::move(e).send(M{1});
        auto f1 = std::move(f).recv();
        auto f2 = std::move(f1).value().next.send(M{2});
        auto e2 = std::move(e1).value().recv();
        e = std::move(e2).value().next;
        f = std::move(f2).value();
        ok = e2.has_value();
    }
    ASSERT_TRUE(ok);
    g_allocs.store(0, std::memory_order_relaxed);
    ASSERT_TRUE(round_trips(std::move(e), std::move(f), 1000, M{1}, M{2}));
#if PARLEY_TEST_ALLOC_COUNTING
    EXPECT_EQ(g_allocs.load(std::memory_order_relaxed), 0u);
#endif
}

TEST(Alloc, StringRoundTripsDoNotAllocate) {
    auto [a, b] = parley::make_pair<string_proto>();
    ASSERT_TRUE(round_trips(std::move(a), std::move(b), 100,
                            std::string("ping"), std::string("pong")));
    auto [c, d] = parley::make_pair<string_proto>();
    bool ok = false;
    {
        auto c1 = std::move(c).send(std::string("ping"));
        auto d1 = std::move(d).recv();
        auto d2 = std::move(d1).value().next.send(std::string("pong"));
        auto c2 = std::move(c1).value().recv();
        c = std::move(c2).value().next;
        d = std::move(d2).value();
        ok = c2.has_value();
    }
    ASSERT_TRUE(ok);
    g_allocs.store(0, std::memory_order_relaxed);
    ASSERT_TRUE(round_trips(std::move(c), std::move(d), 1000,
                            std::string("ping"), std::string("pong")));
#if PARLEY_TEST_ALLOC_COUNTING
    EXPECT_EQ(g_allocs.load(std::memory_order_relaxed), 0u);
#endif
}

}  // namespace

TEST(Alloc, FlowChainRoundTripsAllocateNothingAfterWarmup) {
    auto run_client = [](auto&& ep, int rounds) {
        auto current = std::move(ep);
        for (int i = 0; i < rounds; ++i) {
            auto step = parley::flow(std::move(current)).send(M{1}).recv();
            if (!step) {
                return parley::result<std::decay_t<decltype(current)>>{
                    step.error_info()};
            }
            current = std::move(step).value().next;
        }
        return parley::result<std::decay_t<decltype(current)>>{
            std::move(current)};
    };
    auto run_server = [](auto&& ep, int rounds) {
        auto current = std::move(ep);
        for (int i = 0; i < rounds; ++i) {
            auto step = parley::flow(std::move(current)).recv_then(
                [](auto&& got) {
                    return parley::flow(std::move(got.next))
                        .send(M{got.msg.n + 1})
                        .done();
                });
            if (!step) {
                return parley::result<std::decay_t<decltype(current)>>{
                    step.error_info()};
            }
            current = std::move(step).value();
        }
        return parley::result<std::decay_t<decltype(current)>>{
            std::move(current)};
    };
    auto [c, s] = parley::make_pair<fixed_proto>();
    std::thread server([s = std::move(s), &run_server]() mutable {
        auto warmed = run_server(std::move(s), 10);
        ASSERT_TRUE(warmed.has_value());
        auto counted = run_server(std::move(warmed).value(), 1000);
        ASSERT_TRUE(counted.has_value());
    });
    auto warmed = run_client(std::move(c), 10);
    ASSERT_TRUE(warmed.has_value());
    g_allocs.store(0, std::memory_order_relaxed);
    auto counted = run_client(std::move(warmed).value(), 1000);
    server.join();
    ASSERT_TRUE(counted.has_value());
#if PARLEY_TEST_ALLOC_COUNTING
    EXPECT_EQ(g_allocs.load(std::memory_order_relaxed), 0u);
#endif
}

#if defined(__cpp_lib_coroutine) && __cpp_lib_coroutine >= 201902L
// One coroutine frame drives a whole co_flow chain, so
// a chain adds about one allocation per round trip over
// the raw async operations (measured 1.1 over the
// in-memory transport; the bound leaves slack for
// standard library variance).
using async_client_ep =
    parley::async_endpoint<fixed_proto, parley::async_memory_transport>;
using async_server_ep = parley::async_endpoint<
    parley::dual_t<fixed_proto>, parley::async_memory_transport>;

parley::task<parley::result<void>> alloc_async_server(async_server_ep ep,
                                                      int rounds) {
    for (int i = 0; i < rounds; ++i) {
        auto got = co_await std::move(ep).co_recv();
        if (!got) co_return got.error_info();
        auto sent = co_await std::move(got).value().next.co_send(
            M{got.value().msg.n + 1});
        if (!sent) co_return sent.error_info();
        ep = std::move(sent).value();
    }
    co_return parley::result<void>{};
}

parley::task<parley::result<void>> alloc_async_raw_client(
    async_client_ep ep, int rounds) {
    for (int i = 0; i < rounds; ++i) {
        auto sent = co_await std::move(ep).co_send(M{1});
        if (!sent) co_return sent.error_info();
        auto got = co_await std::move(sent).value().co_recv();
        if (!got) co_return got.error_info();
        ep = std::move(got).value().next;
    }
    co_return parley::result<void>{};
}

parley::task<parley::result<void>> alloc_async_flow_client(
    async_client_ep ep, int rounds) {
    for (int i = 0; i < rounds; ++i) {
        auto got = co_await parley::co_flow(std::move(ep)).send(M{1}).recv();
        if (!got) co_return got.error_info();
        ep = std::move(got).value().next;
    }
    co_return parley::result<void>{};
}

std::size_t measure_async_allocs(bool flow, int rounds) {
    auto [server, client] = parley::async_memory_pair<fixed_proto>();
    auto server_task = alloc_async_server(std::move(server), rounds);
    server_task.start();
    g_allocs.store(0, std::memory_order_relaxed);
    auto r = flow ? parley::sync_wait(
                        alloc_async_flow_client(std::move(client), rounds))
                  : parley::sync_wait(
                        alloc_async_raw_client(std::move(client), rounds));
    std::size_t n = g_allocs.load(std::memory_order_relaxed);
    EXPECT_TRUE(r) << parley::to_string(r.error());
    return n;
}

TEST(Alloc, AsyncFlowChainDeltaBounded) {
    measure_async_allocs(false, 2);
    measure_async_allocs(true, 2);
    const std::size_t raw = measure_async_allocs(false, 10);
    const std::size_t flow = measure_async_allocs(true, 10);
#if PARLEY_TEST_ALLOC_COUNTING
    EXPECT_LE(flow - raw, 30u);
#else
    (void)raw;
    (void)flow;
#endif
}
#endif

namespace {

struct Query {};
struct Quit {};

using wide_loop = parley::rec<
    Loop, parley::select<parley::branch<
              Query, parley::send<M, parley::recv<M, parley::var<Loop>>>>,
          parley::branch<Quit, parley::end>>>;

using narrow_loop = parley::rec<
    Loop, parley::select<parley::branch<
              Query, parley::send<M, parley::recv<M, parley::var<Loop>>>>>>;

}  // namespace

TEST(Alloc, CoerceAllocatesNothing) {
    auto transports = parley::make_memory_pair();
    auto ep = parley::endpoint<narrow_loop, parley::memory_transport>(
        std::move(transports.first));
    g_allocs.store(0, std::memory_order_relaxed);
    auto coerced = std::move(ep).template coerce<wide_loop>();
#if PARLEY_TEST_ALLOC_COUNTING
    EXPECT_EQ(g_allocs.load(std::memory_order_relaxed), 0u);
#endif
    EXPECT_TRUE(coerced.alive());
}

namespace {

template <class P>
using hs_endpoint =
    parley::endpoint<P, parley::memory_transport>;

}  // namespace

TEST(Alloc, HandshakeSteadyStateAllocatesNothing) {
    auto transports = parley::make_memory_pair();
    parley::result<hs_endpoint<fixed_proto>> left{
        parley::error::invalid_state};
    parley::result<hs_endpoint<parley::dual_t<fixed_proto>>> right{
        parley::error::invalid_state};
    std::thread t_left([&] {
        left = parley::handshake<fixed_proto>(
            std::move(transports.first));
    });
    std::thread t_right([&] {
        right = parley::handshake<parley::dual_t<fixed_proto>>(
            std::move(transports.second));
    });
    t_left.join();
    t_right.join();
    ASSERT_TRUE(left);
    ASSERT_TRUE(right);
    auto a = std::move(left).value();
    auto b = std::move(right).value();
    // Warm the endpoint buffers, then measure: a
    // handshaked session has the same zero-allocation
    // steady state as a plain session.
    ASSERT_TRUE(round_trips(std::move(a), std::move(b), 10, M{1},
                            M{2}));
    auto transports2 = parley::make_memory_pair();
    parley::result<hs_endpoint<fixed_proto>> left2{
        parley::error::invalid_state};
    parley::result<hs_endpoint<parley::dual_t<fixed_proto>>> right2{
        parley::error::invalid_state};
    std::thread t_left2([&] {
        left2 = parley::handshake<fixed_proto>(
            std::move(transports2.first));
    });
    std::thread t_right2([&] {
        right2 = parley::handshake<parley::dual_t<fixed_proto>>(
            std::move(transports2.second));
    });
    t_left2.join();
    t_right2.join();
    ASSERT_TRUE(left2);
    ASSERT_TRUE(right2);
    auto c = std::move(left2).value();
    auto d = std::move(right2).value();
    {
        auto c1 = std::move(c).send(M{1});
        auto d1 = std::move(d).recv();
        auto d2 = std::move(d1).value().next.send(M{2});
        auto c2 = std::move(c1).value().recv();
        c = std::move(c2).value().next;
        d = std::move(d2).value();
        ASSERT_TRUE(c2.has_value());
    }
    g_allocs.store(0, std::memory_order_relaxed);
    ASSERT_TRUE(round_trips(std::move(c), std::move(d), 1000, M{1},
                            M{2}));
#if PARLEY_TEST_ALLOC_COUNTING
    EXPECT_EQ(g_allocs.load(std::memory_order_relaxed), 0u);
#endif
}
