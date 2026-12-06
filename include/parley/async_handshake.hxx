#pragma once

// Async version handshake (C++20).
//
// co_handshake<P>(transport, token) is the async form of
// handshake<P>: it exchanges the 22-byte hello over an
// async transport and returns an async_endpoint<P> on
// success. co_handshake_as<P, Q> is the async form of
// handshake_as. co_negotiated_handshake<P> is the async
// form of negotiated_handshake, returning an
// async_negotiated_endpoint whose co_dispatch hands the
// visitor the negotiated generation's endpoint. The
// hello format, acceptance rule, and error mapping
// match the synchronous handshake, with two differences:
// would_block never surfaces (the async transport
// contract has no would_block completion), and
// cancellation through the token finishes the handshake
// with error::cancelled and aborts the channel.
//
// The exchange runs through one operation state with the
// same exactly-once completion discipline as endpoint
// operations: a send driver for the outgoing hello, then
// a receive loop accumulating the incoming hello.

#include <array>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <type_traits>
#include <utility>
#include <variant>

#include <parley/async_core.hxx>
#include <parley/async_endpoint.hxx>
#include <parley/handshake.hxx>
#include <parley/result.hxx>

#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

namespace detail {

template <class Channel>
struct hello_op_state
    : std::enable_shared_from_this<hello_op_state<Channel>> {
    Channel channel;
    std::array<std::uint8_t, hello_size> out;
    std::array<std::uint8_t, hello_size> in{};
    std::size_t got = 0;
    bool sent = false;

    std::coroutine_handle<> handle{};
    error_info err{error::ok, 0, 0};

    std::atomic<bool> finished{false};
    std::atomic<int> phase{0};
    std::atomic<bool> alive{true};
    std::atomic<bool> cancelled{false};

    std::atomic<bool> driving{false};
    bool send_ok = false;
    recv_outcome recv_oc{recv_status::error, 0};
    std::size_t requested = 0;

    hello_op_state(Channel ch, const hello& mine)
        : channel(std::move(ch)), out(encode_hello(mine)) {}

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
            // Best-effort teardown, as in async_op_state.
        }
    }

    void kick() { drive(); }

    // Outcome handoff, as in async_op_state: the first
    // completion claims the slot and duplicates drop.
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

    void on_send_outcome(bool ok) {
        if (!claim_outcome_slot()) return;
        send_ok = ok;
        publish_outcome();
        drive();
    }

    void on_recv_outcome(recv_outcome o) {
        if (!claim_outcome_slot()) return;
        recv_oc = o;
        publish_outcome();
        drive();
    }

    // Consumes the recorded outcome. Returns false when
    // the operation finished.
    bool process_outcome() {
        if (!sent) {
            if (!send_ok) {
                finish(error::transport_error);
                return false;
            }
            sent = true;
            return true;
        }
        const recv_outcome o = recv_oc;
        switch (o.status) {
            case recv_status::bytes: {
                if (!valid_byte_count(o.bytes, requested)) {
                    finish(error::transport_error);
                    return false;
                }
                got += o.bytes;
                if (got == hello_size) {
                    finish(error::ok);
                    return false;
                }
                return true;
            }
            case recv_status::closed:
                if (got == 0) {
                    finish(error::peer_closed);
                } else {
                    finish(error_info{
                        error::truncated_frame,
                        static_cast<std::uint32_t>(hello_size),
                        static_cast<std::uint32_t>(got)});
                }
                return false;
            case recv_status::would_block:
            case recv_status::error:
                finish(error::transport_error);
                return false;
        }
        finish(error::transport_error);
        return false;
    }

    void drive() {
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
                    outcome_state.store(0, std::memory_order_seq_cst);
                    if (!process_outcome()) break;
                }
                continue;
            }
            auto self = this->shared_from_this();
            try {
                if (!sent) {
                    channel.send(0, out.data(), out.size(),
                                 [self](bool ok) {
                                     self->on_send_outcome(ok);
                                 });
                } else {
                    requested = hello_size - got;
                    channel.recv(0, in.data() + got, requested,
                                 [self](recv_outcome o) {
                                     self->on_recv_outcome(o);
                                 });
                }
            } catch (...) {
                finish(error::transport_error);
                break;
            }
            if (!outcome_ready()) break;
        }
        driving.store(false, std::memory_order_seq_cst);
        if (outcome_ready() &&
            !finished.load(std::memory_order_seq_cst)) {
            drive();
        }
    }
};

template <class Channel, class Build>
struct hello_awaitable {
    std::shared_ptr<hello_op_state<Channel>> st;
    cancellation_token token;
    cancellation_registration registration;
    Build build;

    hello_awaitable(std::shared_ptr<hello_op_state<Channel>> state,
                    cancellation_token tok, Build b)
        : st(std::move(state)), token(std::move(tok)), build(std::move(b)) {}

    hello_awaitable(const hello_awaitable&) = delete;
    hello_awaitable& operator=(const hello_awaitable&) = delete;

    hello_awaitable(hello_awaitable&& other) noexcept
        : st(std::move(other.st)),
          token(std::move(other.token)),
          registration(std::move(other.registration)),
          build(std::move(other.build)) {}

    hello_awaitable& operator=(hello_awaitable&& other) noexcept {
        if (this != &other) {
            if (st) st->alive.store(false, std::memory_order_release);
            st = std::move(other.st);
            token = std::move(other.token);
            registration = std::move(other.registration);
            build = std::move(other.build);
        }
        return *this;
    }

    ~hello_awaitable() {
        if (st) st->alive.store(false, std::memory_order_release);
    }

    bool await_ready() const noexcept {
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
        st->kick();
        int p = 0;
        return st->phase.compare_exchange_strong(
            p, 1, std::memory_order_acq_rel);
    }

    auto await_resume() {
        using result_type = decltype(build(std::move(st->channel), st->in));
        if (!st) {
            return result_type(
                error_info{error::invalid_state, 0, 0});
        }
        if (st->err.code != error::ok) return result_type(st->err);
        return build(std::move(st->channel), st->in);
    }
};

template <class P, class Pred, class T, std::size_t MaxFrame>
struct handshake_builder {
    result<async_endpoint<P, T, MaxFrame>> operator()(
        binary_channel<T>&& channel,
        const std::array<std::uint8_t, hello_size>& in) const {
        auto peer = check_peer_hello<P, Pred>(in);
        if (!peer) return peer.error_info();
        return async_endpoint<P, T, MaxFrame>::adopt(std::move(channel));
    }
};

// Async handshake implementations dispatch on protocol
// validity, as the synchronous handshake does: an
// invalid protocol reaches the co_handshake diagnostic
// without instantiating an async endpoint over the
// invalid type.
template <class P, class T, std::size_t MaxFrame, bool Valid>
struct co_handshake_impl;

template <class P, class T, std::size_t MaxFrame>
struct co_handshake_impl<P, T, MaxFrame, true> {
    using endpoint_type = async_endpoint<P, T, MaxFrame>;

    static task<result<endpoint_type>> run(T transport,
                                           cancellation_token token) {
        check_predecessor<P>();
        using channel_type = binary_channel<T>;
        auto st = std::make_shared<hello_op_state<channel_type>>(
            channel_type{std::move(transport)}, hello_for<P>());
        co_return co_await hello_awaitable<
            channel_type,
            handshake_builder<P, predecessor_t<P>, T, MaxFrame>>{
            std::move(st), std::move(token), {}};
    }
};

template <class P, class T, std::size_t MaxFrame>
struct co_handshake_impl<P, T, MaxFrame, false> {
    static_assert(is_protocol_v<P>,
                  "parley: co_handshake<P> requires a protocol type");
    static_assert(vars_bound_v<P>,
                  "parley: protocol has an unbound var; every var<L> "
                  "must appear inside a rec<L, ...>");

    using endpoint_type = async_endpoint<end, T, MaxFrame>;

    static task<result<endpoint_type>> run(T, cancellation_token) {
        co_return error_info{error::transport_error, 0, 0};
    }
};

template <class P, class Q, class T, std::size_t MaxFrame, bool Valid>
struct co_handshake_as_impl;

template <class P, class Q, class T, std::size_t MaxFrame>
struct co_handshake_as_impl<P, Q, T, MaxFrame, true> {
    using endpoint_type = async_endpoint<Q, T, MaxFrame>;

    static task<result<endpoint_type>> run(T transport,
                                           cancellation_token token) {
        assert_subtype<P, Q>();
        using channel_type = binary_channel<T>;
        hello mine;
        mine.version = protocol_version_v<Q>;
        mine.fingerprint = protocol_fingerprint_v<Q>;
        mine.compat = protocol_fingerprint_v<P>;
        auto st = std::make_shared<hello_op_state<channel_type>>(
            channel_type{std::move(transport)}, mine);
        co_return co_await hello_awaitable<
            channel_type, handshake_builder<Q, void, T, MaxFrame>>{
            std::move(st), std::move(token), {}};
    }
};

template <class P, class Q, class T, std::size_t MaxFrame>
struct co_handshake_as_impl<P, Q, T, MaxFrame, false> {
    static_assert(is_protocol_v<P> && is_protocol_v<Q>,
                  "parley: co_handshake_as<P, Q> requires protocol types");
    static_assert(vars_bound_v<Q>,
                  "parley: protocol has an unbound var; every var<L> "
                  "must appear inside a rec<L, ...>");

    using endpoint_type = async_endpoint<end, T, MaxFrame>;

    static task<result<endpoint_type>> run(T, cancellation_token) {
        co_return error_info{error::transport_error, 0, 0};
    }
};

}  // namespace detail

// The endpoint produced by a negotiated async
// handshake: an async_endpoint of the negotiated
// generation. co_dispatch hands the endpoint to a
// visitor returning task<result<U>> or result<U>; the
// visitor must produce the same U for both generations.
template <class P, class T, std::size_t MaxFrame = default_max_frame>
class async_negotiated_endpoint {
    using pred = predecessor_t<P>;

    static_assert(!std::is_void_v<pred>,
                  "parley: async_negotiated_endpoint requires a "
                  "predecessor declaration; use co_handshake "
                  "for single-generation sessions");

    static constexpr bool usable = !std::is_void_v<pred>;

public:
    using protocol = P;
    using predecessor_protocol = pred;
    using transport_type = T;
    static constexpr std::size_t max_frame = MaxFrame;

    using current_endpoint =
        std::conditional_t<usable, async_endpoint<P, T, MaxFrame>,
                           async_endpoint<end, T, MaxFrame>>;
    using predecessor_endpoint =
        std::conditional_t<usable, async_endpoint<pred, T, MaxFrame>,
                           async_endpoint<end, T, MaxFrame>>;

    explicit async_negotiated_endpoint(current_endpoint ep)
        : state_(std::move(ep)) {}
    explicit async_negotiated_endpoint(predecessor_endpoint ep)
        : state_(std::move(ep)) {}

    async_negotiated_endpoint(async_negotiated_endpoint&&) = default;
    async_negotiated_endpoint& operator=(async_negotiated_endpoint&&) =
        default;
    async_negotiated_endpoint(const async_negotiated_endpoint&) = delete;
    async_negotiated_endpoint& operator=(const async_negotiated_endpoint&) =
        delete;
    ~async_negotiated_endpoint() = default;

    negotiated_generation generation() const noexcept {
        return std::holds_alternative<current_endpoint>(state_)
                   ? negotiated_generation::current
                   : negotiated_generation::predecessor;
    }

    bool alive() const noexcept {
        return std::visit(
            [](const auto& ep) { return ep.alive(); }, state_);
    }

    template <class Visitor>
    auto co_dispatch(Visitor&& visitor) && -> task<
        detail::awaited_t<detail::call_result_t<Visitor&,
                                                current_endpoint&&>>> {
        using current_awaited = detail::awaited_t<
            detail::call_result_t<Visitor&, current_endpoint&&>>;
        using pred_awaited = detail::awaited_t<
            detail::call_result_t<Visitor&, predecessor_endpoint&&>>;
        static_assert(std::is_same_v<current_awaited, pred_awaited>,
                      "parley: negotiated dispatch visitor must "
                      "return the same type for both generations");
        if (std::holds_alternative<current_endpoint>(state_)) {
            auto u = visitor(
                std::move(std::get<current_endpoint>(state_)));
            co_return co_await detail::await_or_value(
                std::move(u), detail::is_task<std::decay_t<decltype(u)>>{});
        }
        auto u = visitor(
            std::move(std::get<predecessor_endpoint>(state_)));
        co_return co_await detail::await_or_value(
            std::move(u), detail::is_task<std::decay_t<decltype(u)>>{});
    }

private:
    std::variant<current_endpoint, predecessor_endpoint> state_;
};

namespace detail {

template <class P, class T, std::size_t MaxFrame>
struct negotiated_builder {
    result<async_negotiated_endpoint<P, T, MaxFrame>> operator()(
        binary_channel<T>&& channel,
        const std::array<std::uint8_t, hello_size>& in) const {
        using endpoint_type = async_negotiated_endpoint<P, T, MaxFrame>;
        using pred = predecessor_t<P>;
        const hello peer = decode_hello(in.data());
        if (!hello_magic_ok(in.data())) return mismatch_info<P>(peer);
        if (peer_speaks<P>(peer)) {
            using current_ep = typename endpoint_type::current_endpoint;
            return endpoint_type(
                current_ep::adopt(std::move(channel)));
        }
        if (peer_speaks<pred>(peer)) {
            using pred_ep = typename endpoint_type::predecessor_endpoint;
            return endpoint_type(pred_ep::adopt(std::move(channel)));
        }
        return mismatch_info<P>(peer);
    }
};

template <class P, class T, std::size_t MaxFrame, bool Valid>
struct co_negotiated_impl;

template <class P, class T, std::size_t MaxFrame>
struct co_negotiated_impl<P, T, MaxFrame, true> {
    using endpoint_type = async_negotiated_endpoint<P, T, MaxFrame>;

    static task<result<endpoint_type>> run(T transport,
                                           cancellation_token token) {
        static_assert(!std::is_void_v<predecessor_t<P>>,
                      "parley: co_negotiated_handshake requires "
                      "a predecessor declaration; use "
                      "co_handshake for single-generation "
                      "sessions");
        using channel_type = binary_channel<T>;
        auto st = std::make_shared<hello_op_state<channel_type>>(
            channel_type{std::move(transport)}, hello_for<P>());
        co_return co_await hello_awaitable<
            channel_type, negotiated_builder<P, T, MaxFrame>>{
            std::move(st), std::move(token), {}};
    }
};

template <class P, class T, std::size_t MaxFrame>
struct co_negotiated_impl<P, T, MaxFrame, false> {
    static_assert(is_protocol_v<P>,
                  "parley: co_negotiated_handshake<P> requires a "
                  "protocol type");
    static_assert(!is_protocol_v<P> || vars_bound_v<P>,
                  "parley: protocol has an unbound var; every var<L> "
                  "must appear inside a rec<L, ...>");
    static_assert(!is_protocol_v<P> ||
                      !std::is_void_v<predecessor_t<P>>,
                  "parley: co_negotiated_handshake requires a "
                  "predecessor declaration; use co_handshake "
                  "for single-generation sessions");

    using endpoint_type = async_endpoint<end, T, MaxFrame>;

    static task<result<endpoint_type>> run(T, cancellation_token) {
        co_return error_info{error::transport_error, 0, 0};
    }
};

}  // namespace detail

template <class P, std::size_t MaxFrame = default_max_frame, class T>
auto co_handshake(T&& transport, cancellation_token token = {})
    -> task<result<typename detail::co_handshake_impl<
        P, std::decay_t<T>, MaxFrame,
        detail::is_protocol_v<P> && detail::vars_bound_v<P>>::endpoint_type>> {
    using impl = detail::co_handshake_impl<
        P, std::decay_t<T>, MaxFrame,
        detail::is_protocol_v<P> && detail::vars_bound_v<P>>;
    return impl::run(std::forward<T>(transport), std::move(token));
}

template <class P, class Q, std::size_t MaxFrame = default_max_frame,
          class T>
auto co_handshake_as(T&& transport, cancellation_token token = {})
    -> task<result<typename detail::co_handshake_as_impl<
        P, Q, std::decay_t<T>, MaxFrame,
        detail::is_protocol_v<P> && detail::is_protocol_v<Q> &&
            detail::vars_bound_v<Q>>::endpoint_type>> {
    using impl = detail::co_handshake_as_impl<
        P, Q, std::decay_t<T>, MaxFrame,
        detail::is_protocol_v<P> && detail::is_protocol_v<Q> &&
            detail::vars_bound_v<Q>>;
    return impl::run(std::forward<T>(transport), std::move(token));
}

template <class P, std::size_t MaxFrame = default_max_frame, class T>
auto co_negotiated_handshake(T&& transport,
                             cancellation_token token = {})
    -> task<result<typename detail::co_negotiated_impl<
        P, std::decay_t<T>, MaxFrame,
        detail::is_protocol_v<P> && detail::vars_bound_v<P> &&
            !std::is_void_v<predecessor_t<P>>>::endpoint_type>> {
    using impl = detail::co_negotiated_impl<
        P, std::decay_t<T>, MaxFrame,
        detail::is_protocol_v<P> && detail::vars_bound_v<P> &&
            !std::is_void_v<predecessor_t<P>>>;
    return impl::run(std::forward<T>(transport), std::move(token));
}

}  // namespace parley

#endif  // PARLEY_DETAIL_ASYNC_AVAILABLE
