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

    explicit task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}

    task(task&& other) noexcept : h_(std::exchange(other.h_, {})) {}

    task& operator=(task&& other) noexcept {
        if (this != &other) {
            if (h_) h_.destroy();
            h_ = std::exchange(other.h_, {});
        }
        return *this;
    }

    task(const task&) = delete;
    task& operator=(const task&) = delete;

    ~task() {
        if (h_) h_.destroy();
    }

    bool done() const noexcept { return !h_ || h_.done(); }

    // Starts the coroutine if it has not run yet.
    void start() {
        if (h_ && !h_.done()) h_.resume();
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

    explicit task(std::coroutine_handle<promise_type> h) noexcept : h_(h) {}

    task(task&& other) noexcept : h_(std::exchange(other.h_, {})) {}

    task& operator=(task&& other) noexcept {
        if (this != &other) {
            if (h_) h_.destroy();
            h_ = std::exchange(other.h_, {});
        }
        return *this;
    }

    task(const task&) = delete;
    task& operator=(const task&) = delete;

    ~task() {
        if (h_) h_.destroy();
    }

    bool done() const noexcept { return !h_ || h_.done(); }

    void start() {
        if (h_ && !h_.done()) h_.resume();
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
};

// Starts the task and blocks the calling thread until it
// completes, returning its value (or rethrowing its
// exception). Completions must be driven inline by the
// task's own operations or by other threads; sync_wait
// itself pumps nothing.
template <class T>
T sync_wait(task<T>&& t) {
    auto sync = std::make_shared<detail::task_sync_state>();
    t.h_.promise().sync = sync;
    t.start();
    {
        std::unique_lock<std::mutex> lock(sync->mutex);
        sync->cv.wait(lock, [&] { return sync->done; });
    }
    return t.await_resume();
}

inline void sync_wait(task<void>&& t) {
    auto sync = std::make_shared<detail::task_sync_state>();
    t.h_.promise().sync = sync;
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

}  // namespace detail

}  // namespace parley

#endif  // __cpp_lib_coroutine
