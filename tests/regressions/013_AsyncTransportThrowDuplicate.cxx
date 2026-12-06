// Regression 013: async transport throws and duplicate
// completions.
//
// Bug: the async operation driver called the
// transport's async_send/async_recv without exception
// handling, so a transport that throws synchronously
// (a common adapter failure mode) propagated the
// exception out of the operation instead of returning
// transport_error. The outcome slot was a plain bool
// plus a non-atomic outcome value, so a duplicate
// completion overwrote the first outcome before the
// driver consumed it.
//
// Failing behavior: a throwing async_recv escapes as
// an exception; a duplicate error completion after a
// successful byte completion fails the receive.
//
// Fix: channel calls run under try/catch mapped to
// transport_error, and the outcome slot is a
// four-state atomic handoff (empty/writing/ready/
// reading) so the first completion wins and later
// duplicates are dropped.
#include <parley/parley.hxx>

#include <stdexcept>

#include <gtest/gtest.h>

#if defined(PARLEY_DETAIL_ASYNC_AVAILABLE) && PARLEY_DETAIL_ASYNC_AVAILABLE

namespace {

struct throwing_transport {
    template <class F>
    void async_send(const std::uint8_t*, std::size_t, F&&) {
        throw std::runtime_error("send failed to start");
    }
    template <class F>
    void async_recv(std::uint8_t*, std::size_t, F&&) {
        throw std::runtime_error("recv failed to start");
    }
};

struct duplicate_transport {
    std::uint8_t frame[8] = {4, 0, 0, 0, 42, 0, 0, 0};
    std::size_t pos = 0;

    template <class F>
    void async_send(const std::uint8_t*, std::size_t, F&& done) {
        done(true);
    }
    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        const std::size_t n = std::min(size, sizeof(frame) - pos);
        std::memcpy(data, frame + pos, n);
        pos += n;
        done(parley::recv_outcome{parley::recv_status::bytes, n});
        done(parley::recv_outcome{parley::recv_status::error, 0});
    }
};

template <class Transport>
parley::task<parley::result<std::uint32_t>> recv_one(Transport transport) {
    parley::async_endpoint<parley::recv<std::uint32_t>, Transport> ep(
        std::move(transport));
    auto r = co_await std::move(ep).co_recv();
    if (!r) co_return r.error_info();
    co_return r.value().msg;
}

}  // namespace

TEST(Regression013, ThrowingTransportYieldsTransportError) {
    auto r = parley::sync_wait(recv_one(throwing_transport{}));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::transport_error);
}

TEST(Regression013, DuplicateCompletionFirstWins) {
    auto r = parley::sync_wait(recv_one(duplicate_transport{}));
    ASSERT_TRUE(r);
    EXPECT_EQ(r.value(), 42u);
}

#endif
