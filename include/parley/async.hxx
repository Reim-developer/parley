#pragma once

// Async (coroutine) endpoints: the endpoint discipline of
// endpoint.hxx with operations as awaitables.
//
// This header requires C++20 coroutines. The rest of
// parley remains C++17; including this header under an
// older standard is a compile-time error naming the
// requirement.
//
// parley supplies no runtime and no executor. An async
// transport is any user type with:
//
//     void async_send(const std::uint8_t* data,
//                     std::size_t size, F&& done);
//     void async_recv(std::uint8_t* data, std::size_t size,
//                     F&& done);
//
// async_send writes all `size` bytes, then invokes
// done(true); on failure it invokes done(false) (an
// adapter over a partial-write API such as asio's
// async_write loops internally). async_recv reads up to
// `size` bytes, then invokes done(outcome) with a
// parley::recv_outcome: bytes (1..size bytes read),
// closed (the peer closed), or error (the transport
// failed). Partial reads are expected; parley loops
// until the frame is complete. would_block is not part
// of the async contract: a completion reporting it is a
// transport contract violation and fails the operation
// with error::transport_error.
//
// Every completion is invoked exactly once, on any
// thread, possibly synchronously inside async_send or
// async_recv. The buffers parley passes stay valid until
// the completion runs. A transport may also provide:
//
//     void abort();
//
// abort() abandons the pending operation: its completion
// still runs exactly once (with closed or an error).
// parley calls abort() when an operation is cancelled,
// when the transport provides it.
//
// A multiparty async transport addresses roles by index:
//
//     void async_send_to(std::size_t role,
//                        const std::uint8_t* data,
//                        std::size_t size, F&& done);
//     void async_recv_from(std::size_t role,
//                          std::uint8_t* data,
//                          std::size_t size, F&& done);
//
// with the same completion contract, and the same
// optional abort().
//
// Framing is identical to the synchronous endpoints:
// 4-byte little-endian length prefix, branch selections
// as branch-index frames. An async endpoint and a
// synchronous endpoint over compatible byte streams
// interoperate.
//
// Operations consume the endpoint and return the next
// state, as in the synchronous API:
//
//     auto sent = co_await std::move(ep).co_send(Ask{42});
//     if (!sent) { /* sent.error() */ }
//     auto got = co_await std::move(sent).value().co_recv();
//
// Every operation accepts an optional trailing
// cancellation_token. Cancelling fails the operation
// with error::cancelled and consumes the endpoint, as
// for other runtime failures. Using a consumed endpoint
// yields error::invalid_state.
//
// Lifetime: an operation's buffers and transport are
// held by shared operation state until the transport's
// completion runs, so a completion never touches freed
// memory and never resumes a destroyed coroutine frame.
// Destroying a task whose operation is still pending is
// permitted only when no completion can run concurrently
// with the destruction: cancel the operation first and
// destroy the task after the completion has run, or
// keep the task alive until the operation completes.
//
// parley::task<T> is a minimal lazy coroutine type
// provided for tests and examples. parley awaitables
// are plain standard awaitables and work inside any
// runtime's coroutine type (for example asio::awaitable)
// without parley::task.

#if defined(__has_include) && __has_include(<coroutine>)
#include <coroutine>
#endif

#if !defined(__cpp_lib_coroutine) || __cpp_lib_coroutine < 201902L
static_assert(false, "parley: the async API requires C++20 coroutines");
#else

#include <atomic>
#include <condition_variable>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <exception>
#include <functional>
#include <memory>
#include <mutex>
#include <optional>
#include <tuple>
#include <type_traits>
#include <utility>
#include <variant>
#include <vector>

#include <parley/codec.hxx>
#include <parley/endpoint.hxx>
#include <parley/framing.hxx>
#include <parley/local.hxx>
#include <parley/mp_endpoint.hxx>
#include <parley/outcome.hxx>
#include <parley/protocol.hxx>
#include <parley/result.hxx>

namespace parley {

// --- cancellation ------------------------------------------
//
// A cancellation_source cancels its tokens. Tokens are
// passed per operation; a default-constructed token
// never cancels. cancel() is thread-safe and may run on
// any thread; registered callbacks run outside the
// internal lock. Registering a callback on an
// already-cancelled token invokes it immediately.

namespace detail {

struct cancellation_state {
    std::mutex mutex;
    bool cancelled = false;
    std::vector<std::pair<std::uint64_t, std::function<void()>>> callbacks;
    std::uint64_t next_id = 1;
};

}  // namespace detail

class cancellation_token {
public:
    cancellation_token() = default;

    explicit cancellation_token(
        std::shared_ptr<detail::cancellation_state> state)
        : state_(std::move(state)) {}

    bool cancelled() const noexcept {
        if (!state_) return false;
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->cancelled;
    }

    bool valid() const noexcept { return state_ != nullptr; }

private:
    friend class cancellation_source;
    friend struct cancellation_registration;

    // Registers f to run on cancel; returns a registration
    // id, or 0 when f was invoked immediately (already
    // cancelled) or the token is empty.
    template <class F>
    std::uint64_t add_callback(F&& f) const {
        if (!state_) return 0;
        std::uint64_t id = 0;
        bool invoke_now = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->cancelled) {
                invoke_now = true;
            } else {
                id = state_->next_id++;
                state_->callbacks.emplace_back(
                    id, std::function<void()>(std::forward<F>(f)));
            }
        }
        if (invoke_now) f();
        return id;
    }

    void remove_callback(std::uint64_t id) const noexcept {
        if (!state_ || id == 0) return;
        std::lock_guard<std::mutex> lock(state_->mutex);
        auto& cbs = state_->callbacks;
        for (auto it = cbs.begin(); it != cbs.end(); ++it) {
            if (it->first == id) {
                cbs.erase(it);
                return;
            }
        }
    }

    std::shared_ptr<detail::cancellation_state> state_;
};

// RAII handle for one cancellation callback registration.
// Destruction unregisters the callback; a callback that
// cancel() has already claimed may still run once.
struct cancellation_registration {
    cancellation_registration() = default;

    template <class F>
    cancellation_registration(const cancellation_token& token, F&& f)
        : token_(token), id_(token.add_callback(std::forward<F>(f))) {}

    cancellation_registration(const cancellation_registration&) = delete;
    cancellation_registration& operator=(
        const cancellation_registration&) = delete;

    cancellation_registration(cancellation_registration&& other) noexcept
        : token_(std::move(other.token_)), id_(other.id_) {
        other.id_ = 0;
    }

    cancellation_registration& operator=(
        cancellation_registration&& other) noexcept {
        if (this != &other) {
            reset();
            token_ = std::move(other.token_);
            id_ = other.id_;
            other.id_ = 0;
        }
        return *this;
    }

    ~cancellation_registration() { reset(); }

    void reset() noexcept {
        token_.remove_callback(id_);
        id_ = 0;
    }

private:
    cancellation_token token_;
    std::uint64_t id_ = 0;
};

class cancellation_source {
public:
    cancellation_source()
        : state_(std::make_shared<detail::cancellation_state>()) {}

    cancellation_token token() const { return cancellation_token{state_}; }

    bool cancelled() const noexcept {
        std::lock_guard<std::mutex> lock(state_->mutex);
        return state_->cancelled;
    }

    // Cancels the token and runs every registered
    // callback once, outside the internal lock. Further
    // calls do nothing.
    void cancel() {
        std::vector<std::pair<std::uint64_t, std::function<void()>>> cbs;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->cancelled) return;
            state_->cancelled = true;
            cbs.swap(state_->callbacks);
        }
        for (auto& cb : cbs) cb.second();
    }

private:
    std::shared_ptr<detail::cancellation_state> state_;
};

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

// --- async transport shape detection ------------------------
//
// Completion probes: a transport's async_send must be
// callable with a completion invocable as void(bool),
// async_recv with one invocable as void(recv_outcome).
// The probes convert to std::function forms as well, so
// transports taking std::function completions match.

struct send_completion_probe {
    void operator()(bool) const noexcept {}
};

struct recv_completion_probe {
    void operator()(recv_outcome) const noexcept {}
};

template <class T, class = void>
struct async_transport_shape : std::false_type {};

template <class T>
struct async_transport_shape<
    T, std::void_t<decltype(std::declval<T&>().async_send(
                       std::declval<const std::uint8_t*>(),
                       std::declval<std::size_t>(),
                       std::declval<send_completion_probe>())),
                   decltype(std::declval<T&>().async_recv(
                       std::declval<std::uint8_t*>(),
                       std::declval<std::size_t>(),
                       std::declval<recv_completion_probe>()))>>
    : std::true_type {};

template <class T>
inline constexpr bool async_transport_shape_v =
    async_transport_shape<T>::value;

template <class T, class = void>
struct async_mp_transport_shape : std::false_type {};

template <class T>
struct async_mp_transport_shape<
    T, std::void_t<decltype(std::declval<T&>().async_send_to(
                       std::declval<std::size_t>(),
                       std::declval<const std::uint8_t*>(),
                       std::declval<std::size_t>(),
                       std::declval<send_completion_probe>())),
                   decltype(std::declval<T&>().async_recv_from(
                       std::declval<std::size_t>(),
                       std::declval<std::uint8_t*>(),
                       std::declval<std::size_t>(),
                       std::declval<recv_completion_probe>()))>>
    : std::true_type {};

template <class T>
inline constexpr bool async_mp_transport_shape_v =
    async_mp_transport_shape<T>::value;

template <class T, class = void>
struct has_abort : std::false_type {};

template <class T>
struct has_abort<T, std::void_t<decltype(std::declval<T&>().abort())>>
    : std::true_type {};

template <class T>
inline constexpr bool has_abort_v = has_abort<T>::value;

// --- channels ------------------------------------------------
//
// A channel adapts a binary or multiparty async transport
// to one peer-addressed shape for the shared operation
// machinery. peer is ignored by the binary channel.

template <class T>
struct binary_channel {
    T transport;

    template <class F>
    void send(std::size_t, const std::uint8_t* data, std::size_t size,
              F&& done) {
        transport.async_send(data, size, std::forward<F>(done));
    }

    template <class F>
    void recv(std::size_t, std::uint8_t* data, std::size_t size,
              F&& done) {
        transport.async_recv(data, size, std::forward<F>(done));
    }

    void abort() {
        if constexpr (has_abort_v<T>) transport.abort();
    }
};

template <class T>
struct mp_channel_adapter {
    T transport;

    template <class F>
    void send(std::size_t peer, const std::uint8_t* data,
              std::size_t size, F&& done) {
        transport.async_send_to(peer, data, size, std::forward<F>(done));
    }

    template <class F>
    void recv(std::size_t peer, std::uint8_t* data, std::size_t size,
              F&& done) {
        transport.async_recv_from(peer, data, size, std::forward<F>(done));
    }

    void abort() {
        if constexpr (has_abort_v<T>) transport.abort();
    }
};

// --- operation state machine ---------------------------------
//
// One async operation (a frame send or a frame receive)
// runs through async_op_state, shared between the
// awaitable in the coroutine frame and the transport
// completion. The state owns the channel and the frame
// buffers until the completion runs, so no buffer
// dangles and no completion resumes a destroyed frame:
// the awaitable's destructor clears `alive`, and finish()
// resumes only a live, suspended coroutine, exactly once.
//
// finish() claims completion with the `finished` CAS (a
// single writer of `err`), then publishes through the
// `phase` CAS: 0 = await_suspend has not suspended yet,
// 1 = suspended, 2 = completed. await_suspend CASes
// 0 -> 1 and suspends; if the CAS fails the operation
// already completed (inline or on another thread) and
// await_suspend returns false, so the coroutine continues
// without a stack-growing resume chain. finish() CASes
// 1 -> 2 to resume. Completions may run on any thread,
// concurrently with await_suspend.
//
// Send and receive drivers are trampolines: a completion
// records its outcome and calls drive(); drive() runs
// only one at a time (the `driving` CAS) and loops while
// completions arrive inline, so a transport completing
// synchronously per byte cannot recurse per byte.

template <class Channel>
struct async_op_state
    : std::enable_shared_from_this<async_op_state<Channel>> {
    Channel channel;
    std::size_t peer = 0;
    std::size_t max_frame = 0;
    std::coroutine_handle<> handle{};
    error_info err{error::ok, 0, 0};

    std::atomic<bool> finished{false};
    std::atomic<int> phase{0};
    std::atomic<bool> alive{true};
    std::atomic<bool> cancelled{false};

    // Driver outcome slot.
    std::atomic<bool> driving{false};
    std::atomic<bool> has_outcome{false};
    bool send_ok = false;
    recv_outcome recv_oc{recv_status::error, 0};
    std::size_t requested = 0;

    // Send state: one frame to each peer in send_peers.
    std::vector<std::uint8_t> frame;
    std::vector<std::size_t> send_peers;
    std::size_t send_step = 0;

    // Receive state: frame assembly.
    std::uint8_t header[4] = {};
    std::size_t header_got = 0;
    std::uint32_t length = 0;
    bool have_header = false;
    std::vector<std::uint8_t> payload;
    std::size_t payload_got = 0;

    explicit async_op_state(Channel ch) : channel(std::move(ch)) {}

    void finish(error_info e) {
        bool expected = false;
        if (!finished.compare_exchange_strong(
                expected, true, std::memory_order_acq_rel)) {
            return;
        }
        err = e;
        int p = 0;
        if (phase.compare_exchange_strong(p, 2,
                                          std::memory_order_acq_rel)) {
            return;
        }
        if (p == 1 && alive.load(std::memory_order_acquire)) {
            handle.resume();
        }
    }

    void cancel() {
        cancelled.store(true, std::memory_order_release);
        finish(error_info{error::cancelled, 0, 0});
        channel.abort();
    }

    // --- send driver ---

    void kick_send() { drive_send(); }

    void on_send_outcome(bool ok) {
        send_ok = ok;
        has_outcome.store(true, std::memory_order_seq_cst);
        drive_send();
    }

    void drive_send() {
        bool expected = false;
        if (!driving.compare_exchange_strong(
                expected, true, std::memory_order_seq_cst)) {
            return;
        }
        while (true) {
            if (finished.load(std::memory_order_seq_cst)) break;
            if (has_outcome.load(std::memory_order_seq_cst)) {
                has_outcome.store(false, std::memory_order_seq_cst);
                if (!send_ok) {
                    finish(error_info{error::transport_error, 0, 0});
                    break;
                }
                ++send_step;
                if (send_step >= send_peers.size()) {
                    finish(error_info{error::ok, 0, 0});
                    break;
                }
            }
            auto self = this->shared_from_this();
            channel.send(send_peers[send_step], frame.data(), frame.size(),
                         [self](bool ok) { self->on_send_outcome(ok); });
            if (!has_outcome.load(std::memory_order_seq_cst)) break;
        }
        driving.store(false, std::memory_order_seq_cst);
        if (has_outcome.load(std::memory_order_seq_cst) &&
            !finished.load(std::memory_order_seq_cst)) {
            drive_send();
        }
    }

    // --- receive driver ---

    void kick_recv() { drive_recv(); }

    void on_recv_outcome(recv_outcome o) {
        recv_oc = o;
        has_outcome.store(true, std::memory_order_seq_cst);
        drive_recv();
    }

    void drive_recv() {
        bool expected = false;
        if (!driving.compare_exchange_strong(
                expected, true, std::memory_order_seq_cst)) {
            return;
        }
        while (true) {
            if (finished.load(std::memory_order_seq_cst)) break;
            if (has_outcome.load(std::memory_order_seq_cst)) {
                has_outcome.store(false, std::memory_order_seq_cst);
                if (!process_recv_outcome()) break;
                continue;
            }
            std::uint8_t* buf = nullptr;
            std::size_t n = 0;
            if (!have_header) {
                buf = header + header_got;
                n = 4 - header_got;
            } else {
                buf = payload.data() + payload_got;
                n = length - payload_got;
            }
            requested = n;
            auto self = this->shared_from_this();
            channel.recv(peer, buf, n, [self](recv_outcome o) {
                self->on_recv_outcome(o);
            });
            if (!has_outcome.load(std::memory_order_seq_cst)) break;
        }
        driving.store(false, std::memory_order_seq_cst);
        if (has_outcome.load(std::memory_order_seq_cst) &&
            !finished.load(std::memory_order_seq_cst)) {
            drive_recv();
        }
    }

    // Consumes recv_oc. Returns false when the operation
    // finished. Error mapping mirrors the synchronous
    // frame reader (read_exact/read_frame_into).
    bool process_recv_outcome() {
        const recv_outcome o = recv_oc;
        switch (o.status) {
            case recv_status::bytes: {
                if (o.bytes == 0 || o.bytes > requested) {
                    finish(error_info{error::transport_error, 0, 0});
                    return false;
                }
                if (!have_header) {
                    header_got += o.bytes;
                    if (header_got == 4) {
                        length = load_le32(header);
                        if (length > max_frame) {
                            finish(error_info{error::frame_too_large,
                                              context_u32(max_frame),
                                              length});
                            return false;
                        }
                        payload.resize(length);
                        have_header = true;
                        if (length == 0) {
                            finish(error_info{error::ok, 0, 0});
                            return false;
                        }
                    }
                } else {
                    payload_got += o.bytes;
                    if (payload_got == length) {
                        finish(error_info{error::ok, 0, 0});
                        return false;
                    }
                }
                return true;
            }
            case recv_status::closed:
                if (!have_header && header_got == 0) {
                    finish(error_info{error::peer_closed, 0, 0});
                } else if (!have_header) {
                    finish(error_info{error::truncated_frame, 4,
                                      context_u32(header_got)});
                } else {
                    finish(error_info{error::truncated_frame,
                                      context_u32(length),
                                      context_u32(payload_got)});
                }
                return false;
            case recv_status::would_block:
            case recv_status::error:
                finish(error_info{error::transport_error, 0, 0});
                return false;
        }
        finish(error_info{error::transport_error, 0, 0});
        return false;
    }
};

// Awaitable base: registers cancellation, kicks the
// driver, and suspends unless the operation already
// completed.
template <class Channel>
struct op_awaitable {
    std::shared_ptr<async_op_state<Channel>> st;
    cancellation_token token;
    cancellation_registration registration;
    bool is_send = true;

    op_awaitable() = default;
    op_awaitable(std::shared_ptr<async_op_state<Channel>> state,
                 cancellation_token tok, bool send)
        : st(std::move(state)), token(std::move(tok)), is_send(send) {}

    op_awaitable(const op_awaitable&) = delete;
    op_awaitable& operator=(const op_awaitable&) = delete;

    // Moving transfers ownership of the operation; the
    // moved-from awaitable must not clear `alive`.
    op_awaitable(op_awaitable&& other) noexcept
        : st(std::move(other.st)),
          token(std::move(other.token)),
          registration(std::move(other.registration)),
          is_send(other.is_send) {}

    op_awaitable& operator=(op_awaitable&& other) noexcept {
        if (this != &other) {
            if (st) st->alive.store(false, std::memory_order_release);
            st = std::move(other.st);
            token = std::move(other.token);
            registration = std::move(other.registration);
            is_send = other.is_send;
        }
        return *this;
    }

    ~op_awaitable() {
        if (st) st->alive.store(false, std::memory_order_release);
    }

    bool await_ready() const noexcept {
        return st->finished.load(std::memory_order_acquire);
    }

    bool await_suspend(std::coroutine_handle<> h) {
        st->handle = h;
        if (token.cancelled()) {
            st->finish(error_info{error::cancelled, 0, 0});
            return false;
        }
        registration = cancellation_registration(
            token, [state = st] { state->cancel(); });
        if (is_send) {
            st->kick_send();
        } else {
            st->kick_recv();
        }
        int p = 0;
        return st->phase.compare_exchange_strong(
            p, 1, std::memory_order_acq_rel);
    }
};

// Send awaitable: Build maps the channel to the
// operation result (the next endpoint) on success.
template <class Channel, class Build>
struct send_awaitable : op_awaitable<Channel> {
    Build build;

    send_awaitable(std::shared_ptr<async_op_state<Channel>> state,
                   cancellation_token tok, Build b)
        : op_awaitable<Channel>(std::move(state), std::move(tok), true),
          build(std::move(b)) {}

    send_awaitable(send_awaitable&&) = default;
    send_awaitable& operator=(send_awaitable&&) = default;
    send_awaitable(const send_awaitable&) = delete;
    send_awaitable& operator=(const send_awaitable&) = delete;

    auto await_resume() {
        using result_type = decltype(build(std::move(this->st->channel)));
        if (this->st->err.code != error::ok) {
            return result_type(this->st->err);
        }
        return build(std::move(this->st->channel));
    }
};

// Receive awaitable: Build maps the channel and the
// received frame payload to the operation result.
template <class Channel, class Build>
struct recv_awaitable : op_awaitable<Channel> {
    Build build;

    recv_awaitable(std::shared_ptr<async_op_state<Channel>> state,
                   cancellation_token tok, Build b)
        : op_awaitable<Channel>(std::move(state), std::move(tok), false),
          build(std::move(b)) {}

    recv_awaitable(recv_awaitable&&) = default;
    recv_awaitable& operator=(recv_awaitable&&) = default;
    recv_awaitable(const recv_awaitable&) = delete;
    recv_awaitable& operator=(const recv_awaitable&) = delete;

    auto await_resume() {
        using result_type = decltype(build(std::move(this->st->channel),
                                           std::move(this->st->payload)));
        if (this->st->err.code != error::ok) {
            return result_type(this->st->err);
        }
        return build(std::move(this->st->channel),
                     std::move(this->st->payload));
    }
};

// Offer variant construction for async endpoints,
// mirroring the synchronous offer machinery.
template <class Head, class T, std::size_t MaxFrame>
struct async_offer_variant {
    using type = std::variant<std::monostate>;
};

}  // namespace detail

template <class P, class T, std::size_t MaxFrame = default_max_frame>
class async_endpoint;

namespace detail {

template <class... B, class T, std::size_t MaxFrame>
struct async_offer_variant<offer<B...>, T, MaxFrame> {
    using type = std::variant<offered<
        typename B::label, async_endpoint<typename B::cont, T, MaxFrame>>...>;
};

template <class Head, class T, std::size_t MaxFrame>
using async_offer_variant_t =
    typename async_offer_variant<Head, T, MaxFrame>::type;

template <class Variant, class T, std::size_t MaxFrame, class... B>
struct async_offer_maker;

template <class Variant, class T, std::size_t MaxFrame, class B0,
          class... Rest>
struct async_offer_maker<Variant, T, MaxFrame, B0, Rest...> {
    static Variant make(std::size_t index, binary_channel<T>&& channel) {
        if (index == 0) {
            return Variant{offered<typename B0::label,
                                   async_endpoint<typename B0::cont, T,
                                                  MaxFrame>>{
                async_endpoint<typename B0::cont, T, MaxFrame>::adopt(
                    std::move(channel))}};
        }
        return async_offer_maker<Variant, T, MaxFrame, Rest...>::make(
            index - 1, std::move(channel));
    }
};

template <class Variant, class T, std::size_t MaxFrame>
struct async_offer_maker<Variant, T, MaxFrame> {
    static Variant make(std::size_t, binary_channel<T>&&) {
        // Unreachable: co_offer validates the index first.
        std::abort();
    }
};

template <class Head, class T, std::size_t MaxFrame>
struct async_make_offered {
    using variant_type = std::variant<std::monostate>;
    static variant_type make(std::size_t, binary_channel<T>&&) {
        // Unreachable: co_offer asserts the head is an offer.
        std::abort();
    }
};

template <class... B, class T, std::size_t MaxFrame>
struct async_make_offered<offer<B...>, T, MaxFrame> {
    using variant_type = async_offer_variant_t<offer<B...>, T, MaxFrame>;
    static variant_type make(std::size_t index,
                             binary_channel<T>&& channel) {
        return async_offer_maker<variant_type, T, MaxFrame, B...>::make(
            index, std::move(channel));
    }
};

}  // namespace detail

// async_endpoint<P, T>: one side of a session, with
// operations as awaitables. Consumption semantics,
// diagnostics, and runtime-failure discipline mirror
// endpoint<P, T>: a failed operation (including
// cancellation) consumes the endpoint; using a consumed
// endpoint yields error::invalid_state.
template <class P, class T, std::size_t MaxFrame>
class async_endpoint {
    static_assert(detail::is_protocol_v<P>,
                  "parley: endpoint protocol is not built from parley "
                  "combinators (send/recv/select/offer/branch/rec/var/end)");
    static_assert(detail::vars_bound_v<P>,
                  "parley: var<...> used outside its rec<...>");
    static_assert(detail::choices_distinct_v<P>,
                  "parley: duplicate branch label in select/offer");
    static_assert(detail::async_transport_shape_v<T>,
                  "parley: async transport must provide "
                  "async_send(const std::uint8_t*, std::size_t, "
                  "completion) and async_recv(std::uint8_t*, "
                  "std::size_t, completion)");
    static_assert(sizeof(detail::head_t<P>) > 0,
                  "parley: invalid protocol");

    using channel_type = detail::binary_channel<T>;
    using state_type = detail::async_op_state<channel_type>;

public:
    using protocol = P;
    using transport_type = T;
    static constexpr std::size_t max_frame = MaxFrame;

    explicit async_endpoint(T transport)
        : channel_(channel_type{std::move(transport)}) {}

    async_endpoint(const async_endpoint&) = delete;
    async_endpoint& operator=(const async_endpoint&) = delete;

    async_endpoint(async_endpoint&& other) noexcept(
        std::is_nothrow_move_constructible_v<T>)
        : channel_(std::move(other.channel_)), alive_(other.alive_) {
        other.alive_ = false;
    }

    async_endpoint& operator=(async_endpoint&& other) noexcept(
        std::is_nothrow_move_assignable_v<T>) {
        if (this != &other) {
            channel_ = std::move(other.channel_);
            alive_ = other.alive_;
            other.alive_ = false;
        }
        return *this;
    }

    ~async_endpoint() = default;

    // Constructs an endpoint adopting the channel of a
    // consumed endpoint. Used by the offer machinery.
    static async_endpoint adopt(channel_type&& channel) {
        return async_endpoint(std::move(channel), adopt_tag{});
    }

    bool alive() const noexcept { return alive_; }

    template <class Msg>
    [[nodiscard]] auto co_send(Msg&& msg,
                               cancellation_token token = {}) && {
        detail::assert_send_head<P>();
        static_assert(
            detail::head_kind_v<P> != detail::head_kind::send ||
                std::is_constructible_v<detail::head_msg_t<P>, Msg&&>,
            "parley: wrong message type for send; the protocol's next "
            "send carries a different type");
        detail::assert_message_codec<detail::head_msg_t<P>>();
        auto st = make_state();
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (detail::has_codec_v<detail::head_msg_t<P>> &&
                             std::is_constructible_v<
                                 detail::head_msg_t<P>, Msg&&>) {
            encode_frame(st, std::forward<Msg>(msg));
        }
        alive_ = false;
        using next = async_endpoint<detail::next_t<P>, T, MaxFrame>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    [[nodiscard]] auto co_recv(cancellation_token token = {}) && {
        detail::assert_recv_head<P>();
        detail::assert_message_codec<detail::head_msg_t<P>>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (!detail::has_codec_v<detail::head_msg_t<P>>) {
            st->finish(error_info{error::decode_failed, 0, 0});
        }
        alive_ = false;
        using msg_type = std::conditional_t<
            detail::head_kind_v<P> == detail::head_kind::recv,
            detail::head_msg_t<P>, std::monostate>;
        using next = async_endpoint<detail::next_t<P>, T, MaxFrame>;
        auto build = [](channel_type&& ch,
                        std::vector<std::uint8_t>&& payload)
            -> result<received<msg_type, next>> {
            if constexpr (detail::has_codec_v<msg_type>) {
                auto decoded =
                    codec<msg_type>::decode(payload.data(), payload.size());
                if (!decoded) {
                    error_info info = decoded.error_info();
                    if (info.observed == 0) {
                        info.observed = detail::context_u32(payload.size());
                    }
                    return info;
                }
                return received<msg_type, next>{
                    std::move(decoded).value(), next::adopt(std::move(ch))};
            } else {
                return error_info{error::decode_failed, 0, 0};
            }
        };
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Label>
    [[nodiscard]] auto co_select(Label,
                                 cancellation_token token = {}) && {
        return std::move(*this).template co_select<std::decay_t<Label>>(
            std::move(token));
    }

    template <class Label>
    [[nodiscard]] auto co_select(cancellation_token token = {}) && {
        detail::assert_select_head<P>();
        static_assert(detail::head_kind_v<P> != detail::head_kind::select ||
                          detail::branch_index_v<P, Label> !=
                              static_cast<std::size_t>(-1),
                      "parley: select label is not a branch of this "
                      "protocol choice");
        auto st = make_state();
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else {
            st->frame.resize(8);
            detail::store_le32(st->frame.data(), 4);
            detail::store_le32(
                st->frame.data() + 4,
                static_cast<std::uint32_t>(
                    detail::branch_index_v<P, Label>));
            st->send_peers = {0};
        }
        alive_ = false;
        using next = async_endpoint<detail::branch_cont_t<P, Label>, T,
                                    MaxFrame>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    [[nodiscard]] auto co_offer(cancellation_token token = {}) && {
        detail::assert_offer_head<P>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        }
        alive_ = false;
        using variant = detail::async_offer_variant_t<detail::head_t<P>, T,
                                                      MaxFrame>;
        auto build = [](channel_type&& ch,
                        std::vector<std::uint8_t>&& payload)
            -> result<variant> {
            if (payload.size() != 4) {
                return error_info{error::protocol_violation, 4,
                                  detail::context_u32(payload.size())};
            }
            const std::uint32_t index =
                detail::load_le32(payload.data());
            constexpr std::size_t count = detail::branch_count_v<P>;
            if (index >= count) {
                return error_info{error::protocol_violation,
                                  detail::context_u32(count), index};
            }
            return detail::async_make_offered<detail::head_t<P>, T,
                                              MaxFrame>::make(
                index, std::move(ch));
        };
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Visitor>
    [[nodiscard]] auto co_match(Visitor&& visitor,
                                cancellation_token token = {}) &&;

    template <class... Hs,
              std::enable_if_t<
                  std::conjunction_v<detail::is_tagged_handler<
                      std::decay_t<Hs>>...>,
                  int> = 0>
    [[nodiscard]] auto co_match(Hs&&... hs) && {
        return std::move(*this).co_match(
            detail::make_overload_set(std::forward<Hs>(hs)...));
    }

private:
    struct adopt_tag {};

    async_endpoint(channel_type&& channel, adopt_tag)
        : channel_(std::move(channel)) {}

    template <class, class, std::size_t>
    friend class async_endpoint;

    std::shared_ptr<state_type> make_state() {
        return std::make_shared<state_type>(std::move(channel_));
    }

    template <class Msg>
    void encode_frame(std::shared_ptr<state_type>& st, Msg&& msg) {
        using msg_type = detail::head_msg_t<P>;
        st->frame.resize(4);
        if constexpr (std::is_same_v<std::decay_t<Msg>, msg_type>) {
            detail::encode_into<msg_type>(msg, st->frame);
        } else {
            msg_type converted(std::forward<Msg>(msg));
            detail::encode_into<msg_type>(converted, st->frame);
        }
        const std::size_t payload = st->frame.size() - 4;
        if (payload > MaxFrame) {
            st->finish(error_info{error::frame_too_large,
                                  detail::context_u32(MaxFrame),
                                  detail::context_u32(payload)});
            return;
        }
        detail::store_le32(st->frame.data(),
                           static_cast<std::uint32_t>(payload));
        st->send_peers = {0};
    }

    channel_type channel_;
    bool alive_ = true;
};

// --- in-memory async transport ------------------------------
//
// Two ends connected by byte queues. Completions run
// inline: async_send delivers to the peer's inbox and
// completes a pending peer receive synchronously;
// async_recv completes synchronously when bytes are
// available and stays pending otherwise. close() (or
// destruction) completes the peer's pending receive with
// closed once its inbox is drained; abort() completes
// this end's pending receive with closed. Thread-safe:
// state is mutex-guarded and completions run outside
// the lock.

class async_memory_transport {
public:
    async_memory_transport() = default;

    async_memory_transport(const async_memory_transport&) = delete;
    async_memory_transport& operator=(const async_memory_transport&) =
        delete;

    async_memory_transport(async_memory_transport&& other) noexcept
        : state_(std::move(other.state_)), side_(other.side_) {}

    async_memory_transport& operator=(
        async_memory_transport&& other) noexcept {
        if (this != &other) {
            close();
            state_ = std::move(other.state_);
            side_ = other.side_;
        }
        return *this;
    }

    ~async_memory_transport() { close(); }

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size, F&& done) {
        if (!state_) {
            done(false);
            return;
        }
        std::function<void(recv_outcome)> fire;
        recv_outcome outcome{recv_status::error, 0};
        bool sent = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->closed[side_]) {
                sent = true;
                state_->inbox[1 - side_].push(data, size);
                fire = take_pending_locked(1 - side_, outcome);
            }
        }
        done(sent);
        if (fire) fire(outcome);
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        if (!state_ || size == 0) {
            done(recv_outcome{recv_status::closed, 0});
            return;
        }
        recv_outcome outcome{recv_status::error, 0};
        bool complete_now = false;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (!state_->inbox[side_].empty()) {
                const std::size_t n =
                    state_->inbox[side_].pop(data, size);
                outcome = recv_outcome{recv_status::bytes, n};
                complete_now = true;
            } else if (state_->closed[1 - side_]) {
                outcome = recv_outcome{recv_status::closed, 0};
                complete_now = true;
            } else {
                state_->pending[side_].buf = data;
                state_->pending[side_].size = size;
                state_->pending[side_].done = std::forward<F>(done);
                state_->pending[side_].active = true;
            }
        }
        if (complete_now) done(outcome);
    }

    void abort() {
        if (!state_) return;
        std::function<void(recv_outcome)> fire;
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->pending[side_].active) {
                fire = std::move(state_->pending[side_].done);
                state_->pending[side_].active = false;
            }
        }
        if (fire) fire(recv_outcome{recv_status::closed, 0});
    }

    void close() {
        if (!state_) return;
        std::function<void(recv_outcome)> fire;
        recv_outcome outcome{recv_status::closed, 0};
        {
            std::lock_guard<std::mutex> lock(state_->mutex);
            if (state_->closed[side_]) return;
            state_->closed[side_] = true;
            if (state_->inbox[1 - side_].empty()) {
                fire = take_pending_locked(1 - side_, outcome);
            }
        }
        if (fire) fire(outcome);
    }

private:
    struct pending_recv {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(recv_outcome)> done;
        bool active = false;
    };

    struct state {
        std::mutex mutex;
        detail::byte_queue inbox[2];
        bool closed[2] = {false, false};
        pending_recv pending[2];
    };

    // Delivers queued bytes (or closed) to side's pending
    // receive; returns its completion to run unlocked.
    std::function<void(recv_outcome)> take_pending_locked(
        int side, recv_outcome& outcome) {
        pending_recv& p = state_->pending[side];
        if (!p.active) return nullptr;
        if (!state_->inbox[side].empty()) {
            const std::size_t n = state_->inbox[side].pop(p.buf, p.size);
            outcome = recv_outcome{recv_status::bytes, n};
        } else if (state_->closed[1 - side]) {
            outcome = recv_outcome{recv_status::closed, 0};
        } else {
            return nullptr;
        }
        p.active = false;
        return std::move(p.done);
    }

    async_memory_transport(std::shared_ptr<state> s, int side)
        : state_(std::move(s)), side_(side) {}

    std::shared_ptr<state> state_;
    int side_ = 0;

    friend std::pair<async_memory_transport, async_memory_transport>
    make_async_memory_pair();
};

inline std::pair<async_memory_transport, async_memory_transport>
make_async_memory_pair() {
    auto s = std::make_shared<async_memory_transport::state>();
    return {async_memory_transport(s, 0), async_memory_transport(s, 1)};
}

// A connected pair of dual async endpoints over
// async_memory_transport: the dual endpoint first, then
// the endpoint for P.
template <class P>
auto async_memory_pair()
    -> std::pair<async_endpoint<dual_t<P>, async_memory_transport>,
                 async_endpoint<P, async_memory_transport>> {
    auto transports = make_async_memory_pair();
    return {async_endpoint<dual_t<P>, async_memory_transport>(
                std::move(transports.first)),
            async_endpoint<P, async_memory_transport>(
                std::move(transports.second))};
}

template <class R, class F>
struct co_loop_body;

namespace detail {

// --- co_match -------------------------------------------------
//
// Handler returns unify on awaited types: a handler may
// return task<U> or a plain U, where U follows the
// synchronous match rules (uniform type, result<U>
// flattening, loop-outcome unification).
// flattening, loop-outcome unification).

template <class Visitor, class P, class T, std::size_t MaxFrame, class... B>
struct async_match_traits;

template <class Visitor, class P, class T, std::size_t MaxFrame, class B0,
          class... Rest>
struct async_match_traits<Visitor, P, T, MaxFrame, B0, Rest...> {
    using first_alt = offered<typename B0::label,
                              async_endpoint<typename B0::cont, T, MaxFrame>>;
    using return_type =
        awaited_t<safe_invoke_result_t<Visitor&, first_alt&&>>;

    using unify = loop_unify<
        return_type,
        awaited_t<safe_invoke_result_t<
            Visitor&,
            offered<typename Rest::label,
                    async_endpoint<typename Rest::cont, T, MaxFrame>>&&>>...>;
    static constexpr bool loop_unified =
        unify::all_shaped && unify::has_ep && unify::has_r &&
        !unify::ep_conflict && !unify::r_conflict;
    static constexpr bool loop_conflict =
        unify::all_shaped && !unify::ep_conflict && unify::r_conflict;
    using loop_ep = std::conditional_t<unify::has_ep,
                                       typename unify::ep_type,
                                       async_endpoint<P, T, MaxFrame>>;
    using loop_r = typename unify::r_type;

    using value_type = std::conditional_t<
        loop_unified || loop_conflict, loop_outcome<loop_ep, loop_r>,
        typename result_value<return_type>::type>;
    static constexpr bool flatten =
        loop_unified || result_value<return_type>::is_result;

    static constexpr bool all_invocable =
        std::is_invocable_v<Visitor&, first_alt&&> &&
        (std::is_invocable_v<
             Visitor&,
             offered<typename Rest::label,
                     async_endpoint<typename Rest::cont, T, MaxFrame>>&&> &&
         ...);

    static constexpr bool uniform_return =
        !all_invocable ||
        (std::is_same_v<
             return_type,
             awaited_t<safe_invoke_result_t<
                 Visitor&,
                 offered<typename Rest::label,
                         async_endpoint<typename Rest::cont, T,
                                        MaxFrame>>&&>>> &&
         ...);
};

template <class Visitor, class P, class Head, class T, std::size_t MaxFrame>
struct async_match_return {
    using return_type = void;
    using value_type = void;
    static constexpr bool flatten = false;
    static constexpr bool all_invocable = false;
    static constexpr bool uniform_return = true;
    static constexpr bool loop_unified = false;
    static constexpr bool loop_conflict = false;
    using loop_ep = async_endpoint<P, T, MaxFrame>;
    using loop_r = void;
};

template <class Visitor, class P, class... B, class T, std::size_t MaxFrame>
struct async_match_return<Visitor, P, offer<B...>, T, MaxFrame>
    : async_match_traits<Visitor, P, T, MaxFrame, B...> {};

template <class P, class T, std::size_t MaxFrame, class Visitor>
auto co_match_impl(async_endpoint<P, T, MaxFrame> ep, Visitor visitor,
                   cancellation_token token)
    -> task<result<typename async_match_return<std::decay_t<Visitor>, P,
                                               head_t<P>, T,
                                               MaxFrame>::value_type>> {
    using traits = async_match_return<std::decay_t<Visitor>, P, head_t<P>, T,
                                      MaxFrame>;
    using value_type = typename traits::value_type;
    static_assert(traits::all_invocable,
                  "parley: offer handler missing: the visitor must be "
                  "callable with every branch of this offer");
    static_assert(!traits::loop_conflict,
                  "parley: loop outcome handlers disagree on the "
                  "loop result type");
    static_assert(traits::uniform_return || traits::loop_unified ||
                      traits::loop_conflict,
                  "parley: offer handlers must all return the same "
                  "type");
    auto offered_r = co_await std::move(ep).co_offer(std::move(token));
    if (!offered_r) co_return offered_r.error_info();
    if constexpr (traits::all_invocable &&
                  (traits::uniform_return || traits::loop_unified) &&
                  !traits::loop_conflict &&
                  head_kind_v<P> == head_kind::offer) {
        auto variant = std::move(offered_r).value();
        co_return co_await std::visit(
            [&](auto&& alt) -> task<result<value_type>> {
                if constexpr (std::is_void_v<typename traits::return_type>) {
                    co_await run_handler_void(visitor, std::move(alt));
                    co_return result<value_type>{};
                } else {
                    auto u = visitor(std::move(alt));
                    auto awaited = co_await await_or_value(
                        std::move(u),
                        is_task<std::decay_t<decltype(u)>>{});
                    if constexpr (traits::loop_unified) {
                        co_return to_loop_result<typename traits::loop_ep,
                                                 typename traits::loop_r>(
                            std::move(awaited));
                    } else if constexpr (traits::flatten) {
                        if (!awaited) co_return awaited.error_info();
                        if constexpr (std::is_void_v<value_type>) {
                            co_return result<value_type>{};
                        } else {
                            co_return std::move(awaited).value();
                        }
                    } else {
                        co_return std::move(awaited);
                    }
                }
            },
            std::move(variant));
    } else {
        co_return error::invalid_state;
    }
}

// --- co_loop ---------------------------------------------------

// R is read from co_body<R>'s template argument when the
// body is a co_loop_body, so the recommended path never
// probes the user's lambda in an unevaluated context.
// Other bodies deduce R from the body call's awaited
// return type.
template <class EP, class Body>
struct co_loop_result {
    using type = typename loop_shape<awaited_t<call_result_t<
        std::decay_t<Body>&, std::decay_t<EP>&&>>>::r_type;
};

template <class EP, class R, class F>
struct co_loop_result<EP, co_loop_body<R, F>> {
    using type = R;
};

template <class EP, class Body>
using co_loop_result_t =
    typename co_loop_result<EP, std::decay_t<Body>>::type;

template <class EP, class Body>
auto co_loop_impl(EP current, Body body)
    -> task<result<co_loop_result_t<EP, Body>>> {
    while (true) {
        auto r = co_await body(std::move(current));
        using outcome = typename std::decay_t<decltype(r)>::value_type;
        using R = typename outcome::result_type;
        static_assert(
            std::is_same_v<typename outcome::endpoint_type, EP>,
            "parley: loop body must return loop_outcome<EP, R> with EP "
            "the endpoint type passed to co_loop()");
        if (!r) co_return r.error_info();
        outcome o = std::move(r).value();
        if (o.is_done()) {
            if constexpr (std::is_void_v<R>) {
                co_return result<R>{};
            } else {
                co_return result<R>(std::move(o).value());
            }
        }
        current = std::move(o).endpoint();
    }
}

}  // namespace detail

template <class P, class T, std::size_t MaxFrame>
template <class Visitor>
auto async_endpoint<P, T, MaxFrame>::co_match(Visitor&& visitor,
                                              cancellation_token token) && {
    detail::assert_offer_head<P>();
    return detail::co_match_impl<P, T, MaxFrame>(
        std::move(*this), std::forward<Visitor>(visitor), std::move(token));
}

// Drives an async loop body: body(endpoint) returns
// task<result<loop_outcome<EP, R>>> (or a co_body<R>
// wrapper). Returns task<result<R>>. Iteration is a
// single while loop over co_await; stack use does not
// grow with the iteration count.
template <class EP, class Body>
auto co_loop(EP&& ep, Body&& body)
    -> task<result<detail::co_loop_result_t<EP, Body>>> {
    return detail::co_loop_impl(std::decay_t<EP>(std::move(ep)),
                                std::decay_t<Body>(
                                    std::forward<Body>(body)));
}

// Wraps an async loop body lambda so it needs no
// trailing result<loop_outcome<...>> spelling:
// co_body<R>([](auto&& ep) -> task<...> { ... })
// converts again(...), done(...), error, and
// result<loop_outcome<EP, R>> returns (awaited when the
// lambda returns a task) to result<loop_outcome<EP, R>>.
template <class R, class F>
struct co_loop_body {
    F f;

    template <class EP>
    auto operator()(EP ep) -> task<result<loop_outcome<EP, R>>> {
        auto raw = f(std::move(ep));
        auto u = co_await detail::await_or_value(
            std::move(raw), detail::is_task<std::decay_t<decltype(raw)>>{});
        co_return detail::to_loop_result<EP, R>(std::move(u));
    }
};

template <class R, class F>
co_loop_body<R, std::decay_t<F>> co_body(F&& f) {
    return co_loop_body<R, std::decay_t<F>>{std::forward<F>(f)};
}

// --- multiparty async endpoints ------------------------------
//
// async_mp_endpoint<G, Role, T> mirrors mp_endpoint with
// awaitable operations over a role-addressed async
// transport (async_send_to/async_recv_from; see the
// transport contract at the top of this header).
// Selection frames go to every recipient role, in
// roles-list order, as in the synchronous endpoint.

namespace detail {

template <class Roles, class Recipients>
struct recipient_indices;

template <class Roles, class... Rs>
struct recipient_indices<Roles, roles<Rs...>> {
    static std::vector<std::size_t> get() {
        return {role_index_v<Rs, Roles>...};
    }
};

// Offer variant construction for async multiparty
// endpoints, mirroring the synchronous mp machinery.
template <class Head, class G, class Role, class T, std::size_t MaxFrame>
struct async_mp_offer_variant {
    using type = std::variant<std::monostate>;
};

}  // namespace detail

class async_mp_channel;

template <class G, class Role, class T = async_mp_channel,
          std::size_t MaxFrame = default_max_frame,
          class Local = project_t<G, Role>>
class async_mp_endpoint;

namespace detail {

template <class From, class... B, class G, class Role, class T,
          std::size_t MaxFrame>
struct async_mp_offer_variant<loffer<From, B...>, G, Role, T, MaxFrame> {
    using type = std::variant<mp_offered<
        typename B::label,
        async_mp_endpoint<G, Role, T, MaxFrame, typename B::cont>>...>;
};

template <class P, class G, class Role, class T, std::size_t MaxFrame>
using async_mp_offer_variant_t =
    typename async_mp_offer_variant<lhead_t<P>, G, Role, T, MaxFrame>::type;

template <class Variant, class G, class Role, class T, std::size_t MaxFrame,
          class... B>
struct async_mp_offer_maker;

template <class Variant, class G, class Role, class T, std::size_t MaxFrame,
          class B0, class... Rest>
struct async_mp_offer_maker<Variant, G, Role, T, MaxFrame, B0, Rest...> {
    static Variant make(std::size_t index, mp_channel_adapter<T>&& channel) {
        if (index == 0) {
            return Variant{mp_offered<
                typename B0::label,
                async_mp_endpoint<G, Role, T, MaxFrame, typename B0::cont>>{
                async_mp_endpoint<G, Role, T, MaxFrame,
                                  typename B0::cont>::adopt(
                    std::move(channel))}};
        }
        return async_mp_offer_maker<Variant, G, Role, T, MaxFrame,
                                    Rest...>::make(index - 1,
                                                   std::move(channel));
    }
};

template <class Variant, class G, class Role, class T, std::size_t MaxFrame>
struct async_mp_offer_maker<Variant, G, Role, T, MaxFrame> {
    static Variant make(std::size_t, mp_channel_adapter<T>&&) {
        // Unreachable: co_offer validates the index first.
        std::abort();
    }
};

template <class Head, class G, class Role, class T, std::size_t MaxFrame>
struct async_make_mp_offered {
    using variant_type = std::variant<std::monostate>;
    static variant_type make(std::size_t, mp_channel_adapter<T>&&) {
        // Unreachable: co_offer asserts the head is an offer.
        std::abort();
    }
};

template <class From, class... B, class G, class Role, class T,
          std::size_t MaxFrame>
struct async_make_mp_offered<loffer<From, B...>, G, Role, T, MaxFrame> {
    using variant_type =
        async_mp_offer_variant_t<loffer<From, B...>, G, Role, T, MaxFrame>;
    static variant_type make(std::size_t index,
                             mp_channel_adapter<T>&& channel) {
        return async_mp_offer_maker<variant_type, G, Role, T, MaxFrame,
                                    B...>::make(index, std::move(channel));
    }
};

// co_match traits for multiparty offers, mirroring the
// binary async traits on awaited handler returns.
template <class Visitor, class G, class Role, class T, std::size_t MaxFrame,
          class Local, class... B>
struct async_mp_match_traits {
    using first_branch = typename first_of<B...>::type;
    using first_alt = mp_offered<
        typename first_branch::label,
        async_mp_endpoint<G, Role, T, MaxFrame, typename first_branch::cont>>;
    using return_type =
        awaited_t<safe_invoke_result_t<Visitor&, first_alt&&>>;

    using unify = loop_unify<awaited_t<safe_invoke_result_t<
        Visitor&,
        mp_offered<typename B::label,
                   async_mp_endpoint<G, Role, T, MaxFrame,
                                     typename B::cont>>&&>>...>;
    static constexpr bool loop_unified =
        unify::all_shaped && unify::has_ep && unify::has_r &&
        !unify::ep_conflict && !unify::r_conflict;
    static constexpr bool loop_conflict =
        unify::all_shaped && !unify::ep_conflict && unify::r_conflict;
    using loop_ep =
        std::conditional_t<unify::has_ep, typename unify::ep_type,
                           async_mp_endpoint<G, Role, T, MaxFrame, Local>>;
    using loop_r = typename unify::r_type;

    using value_type = std::conditional_t<
        loop_unified || loop_conflict, loop_outcome<loop_ep, loop_r>,
        typename result_value<return_type>::type>;
    static constexpr bool flatten =
        loop_unified || result_value<return_type>::is_result;

    static constexpr bool all_invocable =
        (std::is_invocable_v<
             Visitor&,
             mp_offered<typename B::label,
                        async_mp_endpoint<G, Role, T, MaxFrame,
                                          typename B::cont>>&&> &&
         ...);

    static constexpr bool uniform_return =
        !all_invocable ||
        (std::is_same_v<
             return_type,
             awaited_t<safe_invoke_result_t<
                 Visitor&,
                 mp_offered<typename B::label,
                            async_mp_endpoint<G, Role, T, MaxFrame,
                                              typename B::cont>>&&>>> &&
         ...);
};

template <class Visitor, class Head, class G, class Role, class T,
          std::size_t MaxFrame, class Local>
struct async_mp_match_return {
    using return_type = void;
    using value_type = void;
    static constexpr bool flatten = false;
    static constexpr bool all_invocable = true;
    static constexpr bool uniform_return = true;
    static constexpr bool loop_unified = false;
    static constexpr bool loop_conflict = false;
    using loop_ep = async_mp_endpoint<G, Role, T, MaxFrame, Local>;
    using loop_r = void;
};

template <class Visitor, class From, class... B, class G, class Role,
          class T, std::size_t MaxFrame, class Local>
struct async_mp_match_return<Visitor, loffer<From, B...>, G, Role, T,
                             MaxFrame, Local>
    : async_mp_match_traits<Visitor, G, Role, T, MaxFrame, Local, B...> {};

template <class G, class Role, class T, std::size_t MaxFrame, class Local,
          class Visitor>
auto co_mp_match_impl(async_mp_endpoint<G, Role, T, MaxFrame, Local> ep,
                      Visitor visitor, cancellation_token token)
    -> task<result<typename async_mp_match_return<
        std::decay_t<Visitor>, lhead_t<Local>, G, Role, T, MaxFrame,
        Local>::value_type>> {
    using traits = async_mp_match_return<std::decay_t<Visitor>,
                                         lhead_t<Local>, G, Role, T,
                                         MaxFrame, Local>;
    using value_type = typename traits::value_type;
    static_assert(traits::all_invocable,
                  "parley: offer handler missing: the visitor must "
                  "be callable with every branch of this offer");
    static_assert(!traits::loop_conflict,
                  "parley: loop outcome handlers disagree on the "
                  "loop result type");
    static_assert(traits::uniform_return || traits::loop_unified ||
                      traits::loop_conflict,
                  "parley: offer handlers must all return the same "
                  "type");
    auto offered_r = co_await std::move(ep).co_offer(std::move(token));
    if (!offered_r) co_return offered_r.error_info();
    if constexpr (traits::all_invocable &&
                  (traits::uniform_return || traits::loop_unified) &&
                  !traits::loop_conflict &&
                  lhead_kind_v<Local> == lhead_kind::offer) {
        auto variant = std::move(offered_r).value();
        co_return co_await std::visit(
            [&](auto&& alt) -> task<result<value_type>> {
                if constexpr (std::is_void_v<typename traits::return_type>) {
                    co_await run_handler_void(visitor, std::move(alt));
                    co_return result<value_type>{};
                } else {
                    auto u = visitor(std::move(alt));
                    auto awaited = co_await await_or_value(
                        std::move(u),
                        is_task<std::decay_t<decltype(u)>>{});
                    if constexpr (traits::loop_unified) {
                        co_return to_loop_result<typename traits::loop_ep,
                                                 typename traits::loop_r>(
                            std::move(awaited));
                    } else if constexpr (traits::flatten) {
                        if (!awaited) co_return awaited.error_info();
                        if constexpr (std::is_void_v<value_type>) {
                            co_return result<value_type>{};
                        } else {
                            co_return std::move(awaited).value();
                        }
                    } else {
                        co_return std::move(awaited);
                    }
                }
            },
            std::move(variant));
    } else {
        co_return error::invalid_state;
    }
}

}  // namespace detail

template <class G, class Role, class T, std::size_t MaxFrame, class Local>
class async_mp_endpoint {
    static_assert(detail::is_local_protocol_v<Local>,
                  "parley: local protocol is not built from parley "
                  "local combinators");
    static_assert(detail::lvars_bound_v<Local>,
                  "parley: lvar<...> used outside its lrec<...>");
    static_assert(detail::lchoices_distinct_v<Local>,
                  "parley: duplicate branch label in lselect/loffer");
    static_assert(detail::async_mp_transport_shape_v<T>,
                  "parley: async multiparty transport must provide "
                  "async_send_to(std::size_t, const std::uint8_t*, "
                  "std::size_t, completion) and "
                  "async_recv_from(std::size_t, std::uint8_t*, "
                  "std::size_t, completion)");
    static_assert(sizeof(detail::lhead_t<Local>) > 0,
                  "parley: invalid local protocol");

    using roles_list = typename G::roles_list;
    using channel_type = detail::mp_channel_adapter<T>;
    using state_type = detail::async_op_state<channel_type>;

public:
    using global_protocol = G;
    using role = Role;
    using local_protocol = Local;
    using transport_type = T;
    static constexpr std::size_t role_index =
        detail::role_index_v<Role, roles_list>;
    static constexpr std::size_t max_frame = MaxFrame;

    async_mp_endpoint() = default;

    explicit async_mp_endpoint(T channel)
        : channel_(channel_type{std::move(channel)}) {}

    async_mp_endpoint(async_mp_endpoint&& other) noexcept(
        std::is_nothrow_move_constructible_v<T>)
        : channel_(std::move(other.channel_)), alive_(other.alive_) {
        other.alive_ = false;
    }

    async_mp_endpoint& operator=(async_mp_endpoint&& other) noexcept(
        std::is_nothrow_move_assignable_v<T>) {
        if (this != &other) {
            channel_ = std::move(other.channel_);
            alive_ = other.alive_;
            other.alive_ = false;
        }
        return *this;
    }

    async_mp_endpoint(const async_mp_endpoint&) = delete;
    async_mp_endpoint& operator=(const async_mp_endpoint&) = delete;
    ~async_mp_endpoint() = default;

    static async_mp_endpoint adopt(channel_type&& channel) {
        return async_mp_endpoint(std::move(channel), adopt_tag{});
    }

    bool alive() const noexcept { return alive_; }

    template <class To, class Msg>
    [[nodiscard]] auto co_send_to(To, Msg&& msg,
                                  cancellation_token token = {}) && {
        return std::move(*this).template co_send_to<std::decay_t<To>>(
            std::forward<Msg>(msg), std::move(token));
    }

    template <class To, class Msg>
    [[nodiscard]] auto co_send_to(Msg&& msg,
                                  cancellation_token token = {}) && {
        detail::assert_lsend_head<Local>();
        static_assert(
            detail::lhead_kind_v<Local> != detail::lhead_kind::send ||
                std::is_same_v<To, detail::lhead_role_t<Local>>,
            "parley: protocol expects send to a different role here");
        static_assert(
            detail::lhead_kind_v<Local> != detail::lhead_kind::send ||
                !std::is_same_v<To, detail::lhead_role_t<Local>> ||
                std::is_constructible_v<detail::lhead_msg_t<Local>, Msg&&>,
            "parley: wrong message type for send_to; the protocol's "
            "next send to this role carries a different type");
        detail::assert_message_codec<detail::lhead_msg_t<Local>>();
        auto st = make_state();
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (detail::has_codec_v<
                                 detail::lhead_msg_t<Local>> &&
                             std::is_same_v<To,
                                            detail::lhead_role_t<Local>> &&
                             std::is_constructible_v<
                                 detail::lhead_msg_t<Local>, Msg&&>) {
            encode_frame(st, std::forward<Msg>(msg));
            st->send_peers = {detail::role_index_v<To, roles_list>};
        }
        alive_ = false;
        using next =
            async_mp_endpoint<G, Role, T, MaxFrame, detail::lnext_t<Local>>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class From>
    [[nodiscard]] auto co_recv_from(From,
                                    cancellation_token token = {}) && {
        return std::move(*this).template co_recv_from<std::decay_t<From>>(
            std::move(token));
    }

    template <class From>
    [[nodiscard]] auto co_recv_from(cancellation_token token = {}) && {
        detail::assert_lrecv_head<Local>();
        static_assert(
            detail::lhead_kind_v<Local> != detail::lhead_kind::recv ||
                std::is_same_v<From, detail::lhead_role_t<Local>>,
            "parley: protocol expects recv from a different role here");
        detail::assert_message_codec<detail::lhead_msg_t<Local>>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        st->peer = detail::role_index_v<From, roles_list>;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else if constexpr (!detail::has_codec_v<
                                 detail::lhead_msg_t<Local>> ||
                             !std::is_same_v<
                                 From, detail::lhead_role_t<Local>>) {
            st->finish(error_info{error::decode_failed, 0, 0});
        }
        alive_ = false;
        using msg_type = std::conditional_t<
            detail::lhead_kind_v<Local> == detail::lhead_kind::recv,
            detail::lhead_msg_t<Local>, std::monostate>;
        using next =
            async_mp_endpoint<G, Role, T, MaxFrame, detail::lnext_t<Local>>;
        auto build = [](channel_type&& ch,
                        std::vector<std::uint8_t>&& payload)
            -> result<received<msg_type, next>> {
            if constexpr (detail::has_codec_v<msg_type>) {
                auto decoded =
                    codec<msg_type>::decode(payload.data(), payload.size());
                if (!decoded) {
                    error_info info = decoded.error_info();
                    if (info.observed == 0) {
                        info.observed = detail::context_u32(payload.size());
                    }
                    return info;
                }
                return received<msg_type, next>{
                    std::move(decoded).value(), next::adopt(std::move(ch))};
            } else {
                return error_info{error::decode_failed, 0, 0};
            }
        };
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Label>
    [[nodiscard]] auto co_select(Label,
                                 cancellation_token token = {}) && {
        return std::move(*this).template co_select<std::decay_t<Label>>(
            std::move(token));
    }

    template <class Label>
    [[nodiscard]] auto co_select(cancellation_token token = {}) && {
        detail::assert_lselect_head<Local>();
        static_assert(detail::lhead_kind_v<Local> !=
                              detail::lhead_kind::select ||
                          detail::lbranch_index_v<Local, Label> !=
                              static_cast<std::size_t>(-1),
                      "parley: select label is not a branch of this "
                      "protocol choice");
        auto st = make_state();
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        } else {
            st->frame.resize(8);
            detail::store_le32(st->frame.data(), 4);
            detail::store_le32(
                st->frame.data() + 4,
                static_cast<std::uint32_t>(
                    detail::lbranch_index_v<Local, Label>));
            st->send_peers = detail::recipient_indices<
                roles_list, detail::lselect_recipients_t<Local>>::get();
        }
        alive_ = false;
        using next = async_mp_endpoint<G, Role, T, MaxFrame,
                                       detail::lbranch_cont_t<Local, Label>>;
        auto build = [](channel_type&& ch) -> result<next> {
            return next::adopt(std::move(ch));
        };
        return detail::send_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    [[nodiscard]] auto co_offer(cancellation_token token = {}) && {
        detail::assert_loffer_head<Local>();
        auto st = make_state();
        st->max_frame = MaxFrame;
        using peer_role = std::conditional_t<
            detail::lhead_kind_v<Local> == detail::lhead_kind::offer,
            detail::lhead_role_t<Local>, detail::first_role_t<roles_list>>;
        st->peer = detail::role_index_v<peer_role, roles_list>;
        if (!alive_) {
            st->finish(error_info{error::invalid_state, 0, 0});
        }
        alive_ = false;
        using variant = detail::async_mp_offer_variant_t<Local, G, Role, T,
                                                         MaxFrame>;
        auto build = [](channel_type&& ch,
                        std::vector<std::uint8_t>&& payload)
            -> result<variant> {
            if (payload.size() != 4) {
                return error_info{error::protocol_violation, 4,
                                  detail::context_u32(payload.size())};
            }
            const std::uint32_t index =
                detail::load_le32(payload.data());
            constexpr std::size_t count = detail::lbranch_count_v<Local>;
            if (index >= count) {
                return error_info{error::protocol_violation,
                                  detail::context_u32(count), index};
            }
            return detail::async_make_mp_offered<detail::lhead_t<Local>, G,
                                                 Role, T, MaxFrame>::make(
                index, std::move(ch));
        };
        return detail::recv_awaitable<channel_type, decltype(build)>{
            st, std::move(token), build};
    }

    template <class Visitor>
    [[nodiscard]] auto co_match(Visitor&& visitor,
                                cancellation_token token = {}) && {
        detail::assert_loffer_head<Local>();
        return detail::co_mp_match_impl<G, Role, T, MaxFrame, Local>(
            std::move(*this), std::forward<Visitor>(visitor),
            std::move(token));
    }

    template <class... Hs,
              std::enable_if_t<
                  std::conjunction_v<detail::is_tagged_handler<
                      std::decay_t<Hs>>...>,
                  int> = 0>
    [[nodiscard]] auto co_match(Hs&&... hs) && {
        return std::move(*this).co_match(
            detail::make_overload_set(std::forward<Hs>(hs)...));
    }

private:
    struct adopt_tag {};

    async_mp_endpoint(channel_type&& channel, adopt_tag)
        : channel_(std::move(channel)) {}

    template <class, class, class, std::size_t, class>
    friend class async_mp_endpoint;

    std::shared_ptr<state_type> make_state() {
        return std::make_shared<state_type>(std::move(channel_));
    }

    template <class Msg>
    void encode_frame(std::shared_ptr<state_type>& st, Msg&& msg) {
        using msg_type = detail::lhead_msg_t<Local>;
        st->frame.resize(4);
        if constexpr (std::is_same_v<std::decay_t<Msg>, msg_type>) {
            detail::encode_into<msg_type>(msg, st->frame);
        } else {
            msg_type converted(std::forward<Msg>(msg));
            detail::encode_into<msg_type>(converted, st->frame);
        }
        const std::size_t payload = st->frame.size() - 4;
        if (payload > MaxFrame) {
            st->finish(error_info{error::frame_too_large,
                                  detail::context_u32(MaxFrame),
                                  detail::context_u32(payload)});
            return;
        }
        detail::store_le32(st->frame.data(),
                           static_cast<std::uint32_t>(payload));
    }

    channel_type channel_;
    bool alive_ = true;
};

// --- in-memory async multiparty hub ---------------------------
//
// Role-addressed channels over per-pair byte queues with
// inline completions, mirroring async_memory_transport:
// sends deliver to the peer pair queue and complete a
// pending receive synchronously; receives complete
// synchronously when bytes are available and stay
// pending otherwise. close() (or destruction) completes
// pending receives from this role with closed; abort()
// completes this channel's pending receives with closed.
// Thread-safe: hub state is mutex-guarded and
// completions run outside the lock.

namespace detail {

struct async_mp_hub_state {
    std::mutex mutex;
    std::vector<std::vector<byte_queue>> queues;  // [from][to]
    std::vector<bool> closed;
    struct pending {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(recv_outcome)> done;
        bool active = false;
    };
    std::vector<std::vector<pending>> pend;  // [to][from]
};

}  // namespace detail

class async_mp_channel {
public:
    async_mp_channel() = default;

    async_mp_channel(const async_mp_channel&) = delete;
    async_mp_channel& operator=(const async_mp_channel&) = delete;

    async_mp_channel(async_mp_channel&& other) noexcept
        : hub_(std::move(other.hub_)), self_(other.self_) {}

    async_mp_channel& operator=(async_mp_channel&& other) noexcept {
        if (this != &other) {
            close();
            hub_ = std::move(other.hub_);
            self_ = other.self_;
        }
        return *this;
    }

    ~async_mp_channel() { close(); }

    template <class F>
    void async_send_to(std::size_t role, const std::uint8_t* data,
                       std::size_t size, F&& done) {
        if (!hub_ || role >= hub_->queues.size()) {
            done(false);
            return;
        }
        std::function<void(recv_outcome)> fire;
        recv_outcome outcome{recv_status::error, 0};
        bool sent = false;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (!hub_->closed[self_]) {
                sent = true;
                hub_->queues[self_][role].push(data, size);
                fire = take_pending_locked(role, self_, outcome);
            }
        }
        done(sent);
        if (fire) fire(outcome);
    }

    template <class F>
    void async_recv_from(std::size_t role, std::uint8_t* data,
                         std::size_t size, F&& done) {
        if (!hub_ || role >= hub_->queues.size() || size == 0) {
            done(recv_outcome{recv_status::closed, 0});
            return;
        }
        recv_outcome outcome{recv_status::error, 0};
        bool complete_now = false;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (!hub_->queues[role][self_].empty()) {
                const std::size_t n =
                    hub_->queues[role][self_].pop(data, size);
                outcome = recv_outcome{recv_status::bytes, n};
                complete_now = true;
            } else if (hub_->closed[role]) {
                outcome = recv_outcome{recv_status::closed, 0};
                complete_now = true;
            } else {
                auto& p = hub_->pend[self_][role];
                p.buf = data;
                p.size = size;
                p.done = std::forward<F>(done);
                p.active = true;
            }
        }
        if (complete_now) done(outcome);
    }

    void abort() {
        if (!hub_) return;
        std::vector<std::function<void(recv_outcome)>> fires;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            for (auto& p : hub_->pend[self_]) {
                if (p.active) {
                    fires.push_back(std::move(p.done));
                    p.active = false;
                }
            }
        }
        for (auto& fire : fires) {
            fire(recv_outcome{recv_status::closed, 0});
        }
    }

    void close() {
        if (!hub_) return;
        std::vector<std::function<void(recv_outcome)>> fires;
        {
            std::lock_guard<std::mutex> lock(hub_->mutex);
            if (hub_->closed[self_]) return;
            hub_->closed[self_] = true;
            for (std::size_t to = 0; to < hub_->pend.size(); ++to) {
                auto& p = hub_->pend[to][self_];
                if (p.active && hub_->queues[self_][to].empty()) {
                    fires.push_back(std::move(p.done));
                    p.active = false;
                }
            }
        }
        for (auto& fire : fires) {
            fire(recv_outcome{recv_status::closed, 0});
        }
    }

    std::size_t role() const noexcept { return self_; }

private:
    friend class async_mp_memory_hub;

    async_mp_channel(std::shared_ptr<detail::async_mp_hub_state> hub,
                     std::size_t self)
        : hub_(std::move(hub)), self_(self) {}

    // Delivers queued bytes (or closed) to the pending
    // receive of `to` from `from`; returns its completion
    // to run unlocked.
    std::function<void(recv_outcome)> take_pending_locked(
        std::size_t to, std::size_t from, recv_outcome& outcome) {
        auto& p = hub_->pend[to][from];
        if (!p.active) return nullptr;
        if (!hub_->queues[from][to].empty()) {
            const std::size_t n = hub_->queues[from][to].pop(p.buf, p.size);
            outcome = recv_outcome{recv_status::bytes, n};
        } else if (hub_->closed[from]) {
            outcome = recv_outcome{recv_status::closed, 0};
        } else {
            return nullptr;
        }
        p.active = false;
        return std::move(p.done);
    }

    std::shared_ptr<detail::async_mp_hub_state> hub_;
    std::size_t self_ = 0;
};

class async_mp_memory_hub {
public:
    explicit async_mp_memory_hub(std::size_t role_count)
        : state_(std::make_shared<detail::async_mp_hub_state>()) {
        state_->queues.assign(role_count,
                              std::vector<detail::byte_queue>(role_count));
        state_->closed.assign(role_count, false);
        state_->pend.assign(
            role_count,
            std::vector<detail::async_mp_hub_state::pending>(role_count));
    }

    async_mp_channel channel(std::size_t role) {
        return async_mp_channel(state_, role);
    }

    std::size_t role_count() const { return state_->queues.size(); }

private:
    std::shared_ptr<detail::async_mp_hub_state> state_;
};

namespace detail {

template <class G, class... Rs>
auto make_async_mp_session_impl(roles<Rs...>) {
    async_mp_memory_hub hub(sizeof...(Rs));
    auto make_one = [&](auto role_tag) {
        using R = typename decltype(role_tag)::type;
        return async_mp_endpoint<G, R, async_mp_channel>(
            hub.channel(role_index_v<R, roles<Rs...>>));
    };
    return std::tuple<async_mp_endpoint<G, Rs, async_mp_channel>...>{
        make_one(type_tag<Rs>{})...};
}

}  // namespace detail

// A session over an in-memory async hub: one endpoint
// per role, in roles-list order.
template <class G>
auto make_async_mp_session() {
    return detail::make_async_mp_session_impl<G>(typename G::roles_list{});
}

}  // namespace parley

#endif  // __cpp_lib_coroutine
