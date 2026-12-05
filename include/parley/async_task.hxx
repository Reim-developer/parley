#pragma once

// parley::task<T>, a minimal lazy coroutine type, plus
// sync_wait and the awaited-type helpers used to unify
// handler returns. This header carries the C++20
// requirement for the async API: including it (directly
// or through any other async header) under an older
// standard is a compile-time error naming the
// requirement. parley awaitables are plain standard
// awaitables and work inside any runtime's coroutine
// type without parley::task.

#if defined(__has_include) && __has_include(<coroutine>)
#include <coroutine>
#endif

#if !defined(__cpp_lib_coroutine) || __cpp_lib_coroutine < 201902L
static_assert(false, "parley: the async API requires C++20 coroutines");
#define PARLEY_DETAIL_ASYNC_AVAILABLE 0
#else
#define PARLEY_DETAIL_ASYNC_AVAILABLE 1
#endif

#include <atomic>
#include <condition_variable>
#include <exception>
#include <memory>
#include <mutex>
#include <optional>
#include <type_traits>
#include <utility>

#include <parley/result.hxx>
#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

// --- task ---------------------------------------------------
//
// Minimal lazy coroutine type: the coroutine starts on
// start() or on first co_await, and completion transfers
// symmetrically to the awaiting coroutine. An exception
// escaping the coroutine body is stored and rethrown by
// await_resume / sync_wait. A task is awaited at most
// once and started at most once.

namespace detail {

struct task_sync_state {
    std::mutex mutex;
    std::condition_variable cv;
    bool done = false;
    // Atomic mirror of `done` so task::done() is safe to
    // call from any thread while the coroutine runs.
    std::atomic<bool> finished{false};
};

template <class T>
struct task_promise_base {
    std::coroutine_handle<> continuation{};
    std::exception_ptr exception;
    std::shared_ptr<task_sync_state> sync;

    std::suspend_always initial_suspend() noexcept { return {}; }

    void unhandled_exception() noexcept {
        exception = std::current_exception();
    }
};

// final_suspend awaiter: notifies sync_wait, then
// transfers symmetrically to the awaiting coroutine.
struct task_final_awaiter {
    bool await_ready() noexcept { return false; }

    template <class Promise>
    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<Promise> h) noexcept {
        auto& promise = h.promise();
        if (promise.sync) {
            {
                std::lock_guard<std::mutex> lock(promise.sync->mutex);
                promise.sync->done = true;
            }
            promise.sync->finished.store(true,
                                         std::memory_order_release);
            promise.sync->cv.notify_all();
        }
        if (promise.continuation) return promise.continuation;
        return std::noop_coroutine();
    }

    void await_resume() noexcept {}
};

}  // namespace detail

template <class T>
class task {
public:
    struct promise_type : detail::task_promise_base<T> {
        std::optional<T> value;

        task get_return_object() {
            return task{
                std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        detail::task_final_awaiter final_suspend() noexcept { return {}; }

        template <class U>
        void return_value(U&& v) {
            value.emplace(std::forward<U>(v));
        }
    };

    task() = default;

    explicit task(std::coroutine_handle<promise_type> h)
        : h_(h), sync_(std::make_shared<detail::task_sync_state>()) {
        h_.promise().sync = sync_;
    }

    task(task&& other) noexcept
        : h_(std::exchange(other.h_, {})),
          sync_(std::move(other.sync_)) {}

    task& operator=(task&& other) noexcept {
        if (this != &other) {
            if (h_) h_.destroy();
            h_ = std::exchange(other.h_, {});
            sync_ = std::move(other.sync_);
        }
        return *this;
    }

    task(const task&) = delete;
    task& operator=(const task&) = delete;

    ~task() {
        if (h_) h_.destroy();
    }

    // Safe to call from any thread.
    bool done() const noexcept {
        return !h_ ||
               sync_->finished.load(std::memory_order_acquire);
    }

    // Starts the coroutine if it has not run yet.
    void start() {
        if (h_ && !done()) h_.resume();
    }

    bool await_ready() const noexcept { return done(); }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> continuation) noexcept {
        h_.promise().continuation = continuation;
        return h_;
    }

    T await_resume() {
        if (h_.promise().exception) {
            std::rethrow_exception(h_.promise().exception);
        }
        return std::move(*h_.promise().value);
    }

private:
    template <class U>
    friend U sync_wait(task<U>&&);

    std::coroutine_handle<promise_type> h_{};
    std::shared_ptr<detail::task_sync_state> sync_;
};

template <>
class task<void> {
public:
    struct promise_type : detail::task_promise_base<void> {
        task get_return_object() {
            return task{
                std::coroutine_handle<promise_type>::from_promise(*this)};
        }

        detail::task_final_awaiter final_suspend() noexcept { return {}; }

        void return_void() noexcept {}
    };

    task() = default;

    explicit task(std::coroutine_handle<promise_type> h)
        : h_(h), sync_(std::make_shared<detail::task_sync_state>()) {
        h_.promise().sync = sync_;
    }

    task(task&& other) noexcept
        : h_(std::exchange(other.h_, {})),
          sync_(std::move(other.sync_)) {}

    task& operator=(task&& other) noexcept {
        if (this != &other) {
            if (h_) h_.destroy();
            h_ = std::exchange(other.h_, {});
            sync_ = std::move(other.sync_);
        }
        return *this;
    }

    task(const task&) = delete;
    task& operator=(const task&) = delete;

    ~task() {
        if (h_) h_.destroy();
    }

    // Safe to call from any thread.
    bool done() const noexcept {
        return !h_ ||
               sync_->finished.load(std::memory_order_acquire);
    }

    void start() {
        if (h_ && !done()) h_.resume();
    }

    bool await_ready() const noexcept { return done(); }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> continuation) noexcept {
        h_.promise().continuation = continuation;
        return h_;
    }

    void await_resume() {
        if (h_.promise().exception) {
            std::rethrow_exception(h_.promise().exception);
        }
    }

private:
    friend void sync_wait(task<void>&&);

    std::coroutine_handle<promise_type> h_{};
    std::shared_ptr<detail::task_sync_state> sync_;
};

// Starts the task and blocks the calling thread until it
// completes, returning its value (or rethrowing its
// exception). Completions must be driven inline by the
// task's own operations or by other threads; sync_wait
// itself pumps nothing.
template <class T>
T sync_wait(task<T>&& t) {
    auto sync = t.sync_;
    t.start();
    {
        std::unique_lock<std::mutex> lock(sync->mutex);
        sync->cv.wait(lock, [&] { return sync->done; });
    }
    return t.await_resume();
}

inline void sync_wait(task<void>&& t) {
    auto sync = t.sync_;
    t.start();
    std::unique_lock<std::mutex> lock(sync->mutex);
    sync->cv.wait(lock, [&] { return sync->done; });
    t.await_resume();
}

namespace detail {

// The awaited type of a task<U> is U; of a plain value,
// the value type itself. Used to unify co_match handler
// returns.
template <class X>
struct awaited {
    using type = std::decay_t<X>;
};

template <class U>
struct awaited<task<U>> {
    using type = U;
};

template <class X>
using awaited_t = typename awaited<std::decay_t<X>>::type;

template <class X>
struct is_task : std::false_type {};

template <class U>
struct is_task<task<U>> : std::true_type {};

// Awaits u when it is a task, otherwise yields it as a
// plain value. Split by tag so no discarded branch
// co_awaits a non-awaitable.
template <class U>
task<std::decay_t<U>> await_or_value(U&& u, std::false_type) {
    co_return std::forward<U>(u);
}

template <class U>
task<awaited_t<U>> await_or_value(U&& u, std::true_type) {
    co_return co_await std::forward<U>(u);
}

template <class U>
task<void> await_or_value_void(U&& u, std::false_type) {
    (void)u;
    co_return;
}

template <class U>
task<void> await_or_value_void(U&& u, std::true_type) {
    co_await std::forward<U>(u);
    co_return;
}

// Runs one void-returning handler: plain void handlers
// are called directly, task<void> handlers are awaited.
// A function template (not a generic lambda) so the
// discarded branch is never instantiated.
template <class Visitor, class Alt>
task<void> run_handler_void(Visitor& visitor, Alt&& alt) {
    if constexpr (std::is_void_v<call_result_t<Visitor&, Alt&&>>) {
        visitor(std::move(alt));
    } else {
        auto u = visitor(std::move(alt));
        co_await await_or_value_void(std::move(u),
                                     is_task<std::decay_t<decltype(u)>>{});
    }
    co_return;
}
}  // namespace detail

}  // namespace parley

#endif  // PARLEY_DETAIL_ASYNC_AVAILABLE
