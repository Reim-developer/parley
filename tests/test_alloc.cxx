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

void operator delete(void* p) noexcept { std::free(p); }
void operator delete(void* p, std::size_t) noexcept { std::free(p); }
#endif

namespace {

struct M {
    std::uint32_t n;
};
struct Loop {};

}  // namespace

template <>
struct parley::codec<M> : parley::struct_codec<M, &M::n> {};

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
