// Regression 026: allocation failure on hostile
// receive paths escaped as std::bad_alloc.
//
// Bug: several receive-path allocations were not
// guarded, so a peer that forced a large allocation
// (a maximum-size frame header, a large string or
// byte-string payload) made std::bad_alloc or
// std::length_error escape the operation instead of
// producing an error value: framing's read_frame_into
// resized the frame buffer unguarded, the string and
// vector<uint8_t> codecs constructed their results
// unguarded, and the async receive driver resized its
// payload buffer inside a transport completion, where
// an escaping exception can terminate the process.
// codec<std::vector<T>> already mapped bad_alloc to
// decode_failed; the discipline was inconsistent.
//
// Failing behavior: with allocation failure injected
// for large allocations, the operations below throw
// std::bad_alloc out of recv / co_recv / decode.
//
// Fix: the frame reader maps allocation failure to
// error::transport_error; the string, byte-string, and
// composite codecs map it to error::decode_failed; the
// async receive driver finishes with
// error::transport_error. Allocation failure is an
// error value on every receive path.
//
// The injection replaces the global operator new in
// this test binary and fails allocations at or above
// 256 KiB while armed. Sanitizer builds own the
// allocator, so the injection (and these tests) are
// disabled there, as in tests/test_alloc.cxx; the
// teeth are verified in the plain build.
#include <parley/parley.hxx>
#if __cplusplus >= 202002L
#include <parley/async.hxx>
#endif

#include <atomic>
#include <cstdint>
#include <cstddef>
#include <cstdlib>
#include <cstring>
#include <new>
#include <string>
#include <vector>

#include <gtest/gtest.h>

#if defined(__SANITIZE_ADDRESS__) || defined(__SANITIZE_THREAD__)
#define PARLEY_TEST_ALLOC_INJECTION 0
#elif defined(__has_feature)
#if __has_feature(address_sanitizer) || __has_feature(thread_sanitizer)
#define PARLEY_TEST_ALLOC_INJECTION 0
#else
#define PARLEY_TEST_ALLOC_INJECTION 1
#endif
#else
#define PARLEY_TEST_ALLOC_INJECTION 1
#endif

namespace {

std::atomic<bool> g_fail_large_allocs{false};
[[maybe_unused]] constexpr std::size_t fail_threshold = 256 * 1024;

struct alloc_failure_guard {
    alloc_failure_guard() {
        g_fail_large_allocs.store(true, std::memory_order_relaxed);
    }
    ~alloc_failure_guard() {
        g_fail_large_allocs.store(false, std::memory_order_relaxed);
    }
};

}  // namespace

#if PARLEY_TEST_ALLOC_INJECTION
void* operator new(std::size_t n) {
    if (g_fail_large_allocs.load(std::memory_order_relaxed) &&
        n >= fail_threshold) {
        throw std::bad_alloc();
    }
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

[[maybe_unused]] constexpr std::size_t payload_size = 1024 * 1024;

[[maybe_unused]] std::vector<std::uint8_t> big_payload() {
    return std::vector<std::uint8_t>(payload_size, std::uint8_t{0x61});
}

[[maybe_unused]] std::vector<std::uint8_t> big_frame() {
    std::vector<std::uint8_t> out(4 + payload_size, std::uint8_t{0x61});
    parley::detail::store_le32(
        out.data(), static_cast<std::uint32_t>(payload_size));
    return out;
}

struct scripted_transport {
    std::vector<std::uint8_t> incoming;
    std::size_t pos = 0;

    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }

    parley::recv_outcome recv_bytes(std::uint8_t* data,
                                    std::size_t size) {
        const std::size_t avail = incoming.size() - pos;
        const std::size_t n = size < avail ? size : avail;
        if (n == 0) return {parley::recv_status::closed, 0};
        std::memcpy(data, incoming.data() + pos, n);
        pos += n;
        return {parley::recv_status::bytes, n};
    }
};

}  // namespace

TEST(Regression026, StringDecodeAllocationFailureIsErrorValue) {
#if !PARLEY_TEST_ALLOC_INJECTION
    GTEST_SKIP() << "allocation injection unavailable under sanitizers";
#else
    const auto payload = big_payload();
    parley::result<std::string> decoded = parley::error::ok;
    try {
        alloc_failure_guard guard;
        decoded =
            parley::codec<std::string>::decode(payload.data(),
                                               payload.size());
    } catch (const std::bad_alloc&) {
        FAIL() << "bad_alloc escaped string decode";
    }
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error(), parley::error::decode_failed);
#endif
}

TEST(Regression026, ByteStringDecodeAllocationFailureIsErrorValue) {
#if !PARLEY_TEST_ALLOC_INJECTION
    GTEST_SKIP() << "allocation injection unavailable under sanitizers";
#else
    const auto payload = big_payload();
    parley::result<std::vector<std::uint8_t>> decoded =
        parley::error::ok;
    try {
        alloc_failure_guard guard;
        decoded = parley::codec<std::vector<std::uint8_t>>::decode(
            payload.data(), payload.size());
    } catch (const std::bad_alloc&) {
        FAIL() << "bad_alloc escaped byte-string decode";
    }
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error(), parley::error::decode_failed);
#endif
}

TEST(Regression026, FrameBufferAllocationFailureIsErrorValue) {
#if !PARLEY_TEST_ALLOC_INJECTION
    GTEST_SKIP() << "allocation injection unavailable under sanitizers";
#else
    scripted_transport t{big_frame()};
    parley::endpoint<parley::recv<std::string>, scripted_transport> ep{
        std::move(t)};
    parley::result<parley::received<std::string,
                                    parley::endpoint<parley::end,
                                                     scripted_transport>>>
        received = parley::error::ok;
    try {
        alloc_failure_guard guard;
        received = std::move(ep).recv();
    } catch (const std::bad_alloc&) {
        FAIL() << "bad_alloc escaped frame receive";
    }
    ASSERT_FALSE(received.has_value());
    EXPECT_EQ(received.error(), parley::error::transport_error);
#endif
}

#if __cplusplus >= 202002L
namespace {

struct async_scripted_transport {
    std::vector<std::uint8_t> incoming;
    std::size_t pos = 0;

    template <class F>
    void async_send(const std::uint8_t*, std::size_t, F&& done) {
        done(true);
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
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

    void abort() {}
};

[[maybe_unused]] parley::task<parley::error> async_recv_error(
    parley::async_endpoint<parley::recv<std::string>,
                           async_scripted_transport>
        ep) {
    auto r = co_await std::move(ep).co_recv();
    co_return r ? parley::error::ok : r.error();
}

}  // namespace

TEST(Regression026, AsyncPayloadAllocationFailureIsErrorValue) {
#if !PARLEY_TEST_ALLOC_INJECTION
    GTEST_SKIP() << "allocation injection unavailable under sanitizers";
#else
    async_scripted_transport t{big_frame()};
    parley::async_endpoint<parley::recv<std::string>,
                           async_scripted_transport>
        ep{std::move(t)};
    parley::error outcome = parley::error::ok;
    try {
        alloc_failure_guard guard;
        outcome =
            parley::sync_wait(async_recv_error(std::move(ep)));
    } catch (const std::bad_alloc&) {
        FAIL() << "bad_alloc escaped async receive completion";
    }
    EXPECT_EQ(outcome, parley::error::transport_error);
#endif
}
#endif
