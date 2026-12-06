// Regression 012: awaiting a moved-from async
// operation awaitable.
//
// Bug: op_awaitable and hello_awaitable dereferenced
// their operation state unconditionally in
// await_ready/await_suspend/await_resume. Awaiting an
// awaitable that was moved from (state transferred to
// the moved-to awaitable) dereferenced a null
// shared_ptr.
//
// Failing behavior: co_await on the moved-from
// awaitable crashes instead of returning an error.
//
// Fix: a moved-from awaitable reports ready and
// resumes with error::invalid_state.
#include <parley/parley.hxx>

#include <gtest/gtest.h>

#if defined(PARLEY_DETAIL_ASYNC_AVAILABLE) && PARLEY_DETAIL_ASYNC_AVAILABLE

namespace {

parley::task<parley::result<std::uint32_t>> await_moved_from(
    parley::async_endpoint<parley::recv<std::uint32_t>,
                           parley::async_memory_transport>
        ep) {
    auto awaitable = std::move(ep).co_recv();
    auto moved_to = std::move(awaitable);
    auto r = co_await std::move(awaitable);
    if (!r) co_return r.error_info();
    co_return r.value().msg;
}

}  // namespace

TEST(Regression012, MovedFromAwaitableReturnsInvalidState) {
    auto [server, client] =
        parley::async_memory_pair<parley::recv<std::uint32_t>>();
    (void)server;
    auto r = parley::sync_wait(await_moved_from(std::move(client)));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::invalid_state);
}

#endif
