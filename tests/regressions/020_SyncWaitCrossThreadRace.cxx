// Regression 020: sync_wait raced task destruction on
// cross-thread completion.
//
// Bug: task_final_awaiter::await_suspend published
// completion (done flag + notify) before its last
// promise access (reading the continuation). With a
// transport completing on another thread, sync_wait
// woke, returned, and destroyed the task — freeing
// the coroutine frame and the sync state — while the
// completing thread was still reading the promise:
// a data race and use-after-free window, reported by
// ThreadSanitizer in the real-socket hostile suite.
// Fix: the final awaiter captures the continuation
// and sync state into locals before publishing
// completion and touches no promise memory after.
// Teeth: run under ThreadSanitizer; the unfixed code
// reports the race within a few iterations.
#if __cplusplus >= 202002L

#include <parley/async.hxx>

#include <coroutine>
#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

namespace {

// Awaitable that completes on a fresh thread.
struct thread_hop {
    bool await_ready() const noexcept { return false; }
    void await_suspend(std::coroutine_handle<> h) const {
        std::thread([h] { h.resume(); }).detach();
    }
    void await_resume() const noexcept {}
};

parley::task<std::uint32_t> hop_and_compute(std::uint32_t n) {
    co_await thread_hop{};
    co_return n * 2;
}

}  // namespace

TEST(Regression020, SyncWaitCrossThreadCompletion) {
    for (std::uint32_t i = 0; i < 200; ++i) {
        EXPECT_EQ(parley::sync_wait(hop_and_compute(i)), i * 2);
    }
}

#endif
