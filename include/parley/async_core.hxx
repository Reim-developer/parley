#pragma once

// Async transport shape detection, channels, and the
// shared operation state machine behind every async
// operation. See async.hxx for the transport contract.

#include <atomic>
#include <cstddef>
#include <cstdint>
#include <functional>
#include <memory>
#include <new>
#include <stdexcept>
#include <type_traits>
#include <utility>
#include <vector>
#include <parley/async_cancellation.hxx>
#include <parley/async_task.hxx>
#include <parley/codec.hxx>
#include <parley/endpoint.hxx>
#include <parley/framing.hxx>
#include <parley/match_machinery.hxx>
#include <parley/result.hxx>
#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

namespace detail {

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

    void finish(error e) { finish(error_info{e, 0, 0}); }

    void cancel() {
        cancelled.store(true, std::memory_order_release);
        finish(error::cancelled);
        try {
            channel.abort();
        } catch (...) {
            // abort() is best-effort teardown; a throwing
            // abort must not escape into the cancelling
            // thread.
        }
    }

    // Outcome handoff: 0 = empty, 1 = a completion is
    // writing, 2 = ready, 3 = the driver is reading.
    // The first completion claims the slot; duplicate
    // or late completions are dropped, so the outcome
    // value is never overwritten while the driver
    // consumes it.
    std::atomic<int> outcome_state{0};

    bool claim_outcome_slot() {
        int expected = 0;
        return outcome_state.compare_exchange_strong(
            expected, 1, std::memory_order_seq_cst);
    }

    void publish_outcome() {
        outcome_state.store(2, std::memory_order_seq_cst);
    }

    bool outcome_ready() const {
        return outcome_state.load(std::memory_order_seq_cst) == 2;
    }

    // --- send driver ---

    void kick_send() { drive_send(); }

    void on_send_outcome(bool ok) {
        if (!claim_outcome_slot()) return;
        send_ok = ok;
        publish_outcome();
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
            if (outcome_ready()) {
                int state = 2;
                if (outcome_state.compare_exchange_strong(
                        state, 3, std::memory_order_seq_cst)) {
                    const bool ok = send_ok;
                    outcome_state.store(0, std::memory_order_seq_cst);
                    if (!ok) {
                        finish(error::transport_error);
                        break;
                    }
                    ++send_step;
                    if (send_step >= send_peers.size()) {
                        finish(error::ok);
                        break;
                    }
                }
                continue;
            }
            if (send_step >= send_peers.size()) {
                // No recipients remain (an empty set is
                // legitimate: projection yields roles<>
                // when no role needs notification).
                finish(error::ok);
                break;
            }
            auto self = this->shared_from_this();
            try {
                channel.send(send_peers[send_step], frame.data(),
                             frame.size(),
                             [self](bool ok) { self->on_send_outcome(ok); });
            } catch (...) {
                finish(error::transport_error);
                break;
            }
            if (!outcome_ready()) break;
        }
        driving.store(false, std::memory_order_seq_cst);
        if (outcome_ready() &&
            !finished.load(std::memory_order_seq_cst)) {
            drive_send();
        }
    }

    // --- receive driver ---

    void kick_recv() { drive_recv(); }

    void on_recv_outcome(recv_outcome o) {
        if (!claim_outcome_slot()) return;
        recv_oc = o;
        publish_outcome();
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
            if (outcome_ready()) {
                int state = 2;
                if (outcome_state.compare_exchange_strong(
                        state, 3, std::memory_order_seq_cst)) {
                    const recv_outcome o = recv_oc;
                    outcome_state.store(0, std::memory_order_seq_cst);
                    if (!process_recv_outcome(o)) break;
                }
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
            try {
                channel.recv(peer, buf, n, [self](recv_outcome o) {
                    self->on_recv_outcome(o);
                });
            } catch (...) {
                finish(error::transport_error);
                break;
            }
            if (!outcome_ready()) break;
        }
        driving.store(false, std::memory_order_seq_cst);
        if (outcome_ready() &&
            !finished.load(std::memory_order_seq_cst)) {
            drive_recv();
        }
    }

    // Consumes one receive outcome. Returns false when
    // the operation finished. Validation goes through
    // the shared frame helpers in framing.hxx, so error
    // mapping matches the synchronous frame reader
    // exactly.
    bool process_recv_outcome(recv_outcome o) {
        switch (o.status) {
            case recv_status::bytes: {
                if (!valid_byte_count(o.bytes, requested)) {
                    finish(error::transport_error);
                    return false;
                }
                if (!have_header) {
                    header_got += o.bytes;
                    if (header_got == 4) {
                        length = load_le32(header);
                        if (auto r = check_frame_length(length,
                                                        max_frame);
                            !r) {
                            finish(r.error_info());
                            return false;
                        }
                        try {
                            payload.resize(length);
                        } catch (const std::bad_alloc&) {
                            finish(error::transport_error);
                            return false;
                        } catch (const std::length_error&) {
                            finish(error::transport_error);
                            return false;
                        }
                        have_header = true;
                        if (length == 0) {
                            finish(error::ok);
                            return false;
                        }
                    }
                } else {
                    payload_got += o.bytes;
                    if (payload_got == length) {
                        finish(error::ok);
                        return false;
                    }
                }
                return true;
            }
            case recv_status::closed:
                finish(closed_frame_info(!have_header,
                                         have_header ? length : 4,
                                         have_header ? payload_got
                                                     : header_got));
                return false;
            case recv_status::would_block:
            case recv_status::error:
                finish(error::transport_error);
                return false;
        }
        finish(error::transport_error);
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
        // A moved-from awaitable has no operation state;
        // it resumes immediately with invalid_state.
        return !st || st->finished.load(std::memory_order_acquire);
    }

    bool await_suspend(std::coroutine_handle<> h) {
        if (!st) return false;
        st->handle = h;
        if (token.cancelled()) {
            st->finish(error::cancelled);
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
        if (!this->st) {
            return result_type(
                error_info{error::invalid_state, 0, 0});
        }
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
        if (!this->st) {
            return result_type(
                error_info{error::invalid_state, 0, 0});
        }
        if (this->st->err.code != error::ok) {
            return result_type(this->st->err);
        }
        return build(std::move(this->st->channel),
                     std::move(this->st->payload));
    }
};

// Handler return-type policy for async match traits:
// a handler may return task<U> or a plain U; the
// traits see the awaited type U.
struct awaited_return {
    template <class V, class A>
    using type = awaited_t<safe_invoke_result_t<V&, A&&>>;
};

// Async match dispatch: awaits the offer, checks the
// traits, then visits the offered variant. Handler
// returns are awaited when they are tasks and unified
// like the synchronous match.
template <class Traits, class OfferAwaitable, class Visitor>
auto co_match_run(OfferAwaitable offer_awaitable, Visitor visitor)
    -> task<result<typename Traits::value_type>> {
    using value_type = typename Traits::value_type;
    static_assert(Traits::all_invocable,
                  "parley: offer handler missing: the visitor must be "
                  "callable with every branch of this offer");
    static_assert(!Traits::loop_conflict,
                  "parley: loop outcome handlers disagree on the "
                  "loop result type");
    static_assert(Traits::uniform_return || Traits::loop_unified ||
                      Traits::loop_conflict,
                  "parley: offer handlers must all return the same "
                  "type");
    auto offered_r = co_await std::move(offer_awaitable);
    if (!offered_r) co_return offered_r.error_info();
    if constexpr (Traits::all_invocable &&
                  (Traits::uniform_return || Traits::loop_unified) &&
                  !Traits::loop_conflict && Traits::is_offer) {
        auto variant = std::move(offered_r).value();
        co_return co_await std::visit(
            [&](auto&& alt) -> task<result<value_type>> {
                if constexpr (std::is_void_v<typename Traits::return_type>) {
                    co_await run_handler_void(visitor, std::move(alt));
                    co_return result<value_type>{};
                } else {
                    auto u = visitor(std::move(alt));
                    auto awaited = co_await await_or_value(
                        std::move(u),
                        is_task<std::decay_t<decltype(u)>>{});
                    if constexpr (Traits::loop_unified) {
                        co_return to_loop_result<typename Traits::loop_ep,
                                                 typename Traits::loop_r>(
                            std::move(awaited));
                    } else if constexpr (Traits::flatten) {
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


// One direction of an in-memory async channel: a byte
// queue plus at most one pending receive. The owning
// transport holds the mutex; mailbox methods run under
// it and return completions for the caller to run
// unlocked. Completions fire exactly once.
struct async_mailbox {
    byte_queue queue;
    bool sender_closed = false;

    struct pending {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(recv_outcome)> done;
        bool active = false;
    };
    pending pend;

    // Receiver side: completes from queued bytes or
    // sender closure, else registers the pending
    // receive (taking ownership of done). Returns true
    // when outcome is complete.
    template <class F>
    bool recv(std::uint8_t* data, std::size_t size, F&& done,
              recv_outcome& outcome) {
        if (!queue.empty()) {
            outcome =
                recv_outcome{recv_status::bytes, queue.pop(data, size)};
            return true;
        }
        if (sender_closed) {
            outcome = recv_outcome{recv_status::closed, 0};
            return true;
        }
        pend.buf = data;
        pend.size = size;
        pend.done = std::forward<F>(done);
        pend.active = true;
        return false;
    }

    // Sender side: queues bytes and delivers them to a
    // pending receive when one waits. Returns the
    // completion to run unlocked, or nullptr.
    std::function<void(recv_outcome)> deliver(const std::uint8_t* data,
                                              std::size_t size,
                                              recv_outcome& outcome) {
        queue.push(data, size);
        return take_pending(outcome);
    }

    // Sender closure: a pending receive completes with
    // closed once the queue is drained.
    std::function<void(recv_outcome)> close_sender(
        recv_outcome& outcome) {
        sender_closed = true;
        return take_pending(outcome);
    }

    // Receiver abort: returns the pending completion,
    // to run with closed.
    std::function<void(recv_outcome)> abort_pending() {
        if (!pend.active) return nullptr;
        pend.active = false;
        return std::move(pend.done);
    }

private:
    // Delivers queued bytes (or closed) to the pending
    // receive; returns its completion to run unlocked.
    std::function<void(recv_outcome)> take_pending(
        recv_outcome& outcome) {
        if (!pend.active) return nullptr;
        if (!queue.empty()) {
            outcome = recv_outcome{recv_status::bytes,
                                   queue.pop(pend.buf, pend.size)};
        } else if (sender_closed) {
            outcome = recv_outcome{recv_status::closed, 0};
        } else {
            return nullptr;
        }
        pend.active = false;
        return std::move(pend.done);
    }
};


// --- endpoint operation helpers ---------------------------
//
// The binary and multiparty async endpoints build their
// operations from these shared pieces: operation state
// creation, frame encoding, and the result builders the
// awaitables run on success.

// Creates the operation state over the endpoint's
// channel. A consumed endpoint finishes the operation
// with invalid_state before any transport use.
template <class Channel>
std::shared_ptr<async_op_state<Channel>> begin_op(Channel&& channel,
                                                 bool alive) {
    auto st = std::make_shared<async_op_state<Channel>>(
        std::forward<Channel>(channel));
    if (!alive) {
        st->finish(error::invalid_state);
    }
    return st;
}

// Encodes msg as one frame into the operation state:
// a 4-byte length header plus the codec payload.
// Finishes the operation with frame_too_large when the
// payload exceeds MaxFrame.
template <class MsgType, std::size_t MaxFrame, class Channel, class Msg>
void encode_frame_into(async_op_state<Channel>& st, Msg&& msg) {
    st.frame.resize(4);
    if constexpr (std::is_same_v<std::decay_t<Msg>, MsgType>) {
        encode_into<MsgType>(msg, st.frame);
    } else {
        MsgType converted(std::forward<Msg>(msg));
        encode_into<MsgType>(converted, st.frame);
    }
    const std::size_t payload = st.frame.size() - 4;
    if (auto r = check_frame_length(payload, MaxFrame); !r) {
        st.finish(r.error_info());
        return;
    }
    store_le32(st.frame.data(), static_cast<std::uint32_t>(payload));
}

// Encodes a branch-index frame (select) into the
// operation state.
template <class Channel>
void encode_index_frame(async_op_state<Channel>& st, std::uint32_t index) {
    st.frame.resize(8);
    store_le32(st.frame.data(), 4);
    store_le32(st.frame.data() + 4, index);
}

// Result builder for send operations: the next
// endpoint adopting the operation's channel.
template <class NextEP>
auto adopt_builder() {
    return [](auto&& ch) -> result<NextEP> {
        return NextEP::adopt(std::move(ch));
    };
}

// Result builder for receive operations: decodes the
// frame payload into received<Msg, NextEP>.
template <class Msg, class NextEP>
auto decode_builder() {
    return [](auto&& ch, std::vector<std::uint8_t>&& payload)
               -> result<received<Msg, NextEP>> {
        if constexpr (has_codec_v<Msg>) {
            auto decoded =
                decode_value<Msg>(payload.data(), payload.size());
            if (!decoded) {
                return decode_failed_info(decoded.error_info(),
                                          payload.size());
            }
            return received<Msg, NextEP>{
                std::move(decoded).value(), NextEP::adopt(std::move(ch))};
        } else {
            return error::decode_failed;
        }
    };
}

// Result builder for offer operations: validates the
// branch-index frame and builds the offered
// alternative through MakeOffered.
template <class Variant, class MakeOffered, std::size_t Count>
auto offer_builder() {
    return [](auto&& ch, std::vector<std::uint8_t>&& payload)
               -> result<Variant> {
        auto index = validate_index_frame(payload.data(), payload.size(),
                                          Count);
        if (!index) return index.error_info();
        return MakeOffered::make(index.value(), std::move(ch));
    };
}

}  // namespace detail

}  // namespace parley

#endif  // PARLEY_DETAIL_ASYNC_AVAILABLE
