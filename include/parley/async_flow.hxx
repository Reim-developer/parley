#pragma once

// Async flow chains: sequential async endpoint
// operations written as one expression. A chain carries
// the result of the operations so far; each step awaits
// the previous result and runs its operation only on
// success, so the first failure short-circuits the rest
// of the chain without touching the transport.
//
//   auto r = co_await parley::co_flow(std::move(ep))
//                .send(Ask{1})
//                .recv();
//
// Awaiting a chain yields the result of its last step:
// send/select steps yield the next endpoint, and the
// terminal steps recv/offer/match yield their operation
// values. Steps consume the endpoint exactly like the
// raw operations, and protocol misuse produces the
// same compile-time diagnostics.
//
// Each step is a coroutine frame awaiting the previous
// step, in addition to the operation state the raw
// operations already allocate. Chains trade that frame
// per step for the sequential syntax; the raw operations
// remain available where allocation matters.

#include <type_traits>
#include <utility>
#include <variant>

#include <parley/async_endpoint.hxx>
#include <parley/async_loop.hxx>
#include <parley/async_mp_endpoint.hxx>
#include <parley/async_task.hxx>
#include <parley/result.hxx>

#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

template <class EP>
class co_flow_chain;

namespace detail {

// The endpoint type a chain step produces, computed
// from the protocol head exactly as the raw operations
// compute theirs.
template <class EP>
using co_flow_next_ep = async_endpoint<next_t<typename EP::protocol>,
                                       typename EP::transport_type,
                                       EP::max_frame>;

template <class EP, class Label>
using co_flow_branch_ep =
    async_endpoint<branch_cont_t<typename EP::protocol, Label>,
                   typename EP::transport_type, EP::max_frame>;

template <class EP>
using co_flow_received = received<
    std::conditional_t<head_kind_v<typename EP::protocol> == head_kind::recv,
                       head_msg_t<typename EP::protocol>,
                       std::monostate>,
    co_flow_next_ep<EP>>;

template <class EP>
using co_flow_offer_variant = async_offer_variant_t<
    head_t<typename EP::protocol>, typename EP::transport_type,
    EP::max_frame>;

template <class EP>
task<result<EP>> co_flow_value(EP ep) {
    co_return result<EP>(std::move(ep));
}

template <class EP, class Msg>
task<result<co_flow_next_ep<EP>>> co_flow_send_step(
    task<result<EP>> prev, Msg msg, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_send(std::move(msg),
                                                    std::move(token));
}

template <class EP, class Label>
task<result<co_flow_branch_ep<EP, Label>>> co_flow_select_step(
    task<result<EP>> prev, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_select(Label{},
                                                      std::move(token));
}

template <class EP>
task<result<co_flow_received<EP>>> co_flow_recv_step(
    task<result<EP>> prev, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_recv(std::move(token));
}

template <class EP>
task<result<co_flow_offer_variant<EP>>> co_flow_offer_step(
    task<result<EP>> prev, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_offer(std::move(token));
}

template <class EP, class Visitor>
auto co_flow_match_step(task<result<EP>> prev, Visitor visitor,
                        cancellation_token token)
    -> task<result<typename async_match_return<
        std::decay_t<Visitor>, typename EP::protocol,
        head_t<typename EP::protocol>, typename EP::transport_type,
        EP::max_frame>::value_type>> {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_match(
        std::move(visitor), std::move(token));
}

// recv_then continuations return result<EP>,
// task<result<EP>>, or co_flow_chain<EP>; all three
// normalize to the next endpoint type.
template <class T>
struct is_task_impl : std::false_type {};
template <class T>
struct is_task_impl<task<T>> : std::true_type {};
template <class T>
inline constexpr bool is_task_v = is_task_impl<std::decay_t<T>>::value;

template <class T>
struct is_co_flow_chain_impl : std::false_type {};
template <class EP>
struct is_co_flow_chain_impl<co_flow_chain<EP>> : std::true_type {};
template <class T>
inline constexpr bool is_co_flow_chain_v =
    is_co_flow_chain_impl<std::decay_t<T>>::value;

template <class U>
struct co_flow_cont_ep {
    using type = typename result_value<awaited_t<U>>::type;
};

template <class EP>
struct co_flow_cont_ep<co_flow_chain<EP>> {
    using type = EP;
};

template <class EP, class F>
auto co_flow_recv_then_step(task<result<EP>> prev, F f,
                            cancellation_token token)
    -> task<result<typename co_flow_cont_ep<std::decay_t<
        call_result_t<F&, co_flow_received<EP>&&>>>::type>> {
    using next_ep = typename co_flow_cont_ep<std::decay_t<
        call_result_t<F&, co_flow_received<EP>&&>>>::type;
    static_assert(!std::is_void_v<next_ep>,
                  "parley: co_flow recv_then continuation must return "
                  "result<endpoint>, task<result<endpoint>>, or a "
                  "co_flow chain");
    auto rec = co_await co_flow_recv_step<EP>(std::move(prev), token);
    if (!rec) co_return rec.error_info();
    auto out = f(std::move(rec).value());
    using out_t = std::decay_t<decltype(out)>;
    if constexpr (is_co_flow_chain_v<out_t>) {
        co_return co_await std::move(out);
    } else if constexpr (is_task_v<out_t>) {
        co_return co_await std::move(out);
    } else {
        co_return std::move(out);
    }
}

}  // namespace detail

// A sequential chain of async endpoint operations. The
// chain is itself awaitable: awaiting it yields the
// result of the operations added so far (the next
// endpoint for send/select steps). recv, offer, and
// match are terminal steps returning the operation's
// task; recv_then continues the chain from a received
// message.
template <class EP>
class co_flow_chain {
public:
    using endpoint_type = EP;

    co_flow_chain(task<result<EP>> state, cancellation_token token)
        : state_(std::move(state)), token_(std::move(token)) {}

    co_flow_chain(co_flow_chain&&) = default;
    co_flow_chain& operator=(co_flow_chain&&) = default;
    co_flow_chain(const co_flow_chain&) = delete;
    co_flow_chain& operator=(const co_flow_chain&) = delete;

    // Sends msg. The message is stored by decayed value
    // in the step until it runs.
    template <class Msg>
    auto send(Msg&& msg) && {
        return co_flow_chain<detail::co_flow_next_ep<EP>>(
            detail::co_flow_send_step<EP>(
                std::move(state_),
                std::decay_t<Msg>(std::forward<Msg>(msg)), token_),
            token_);
    }

    template <class Label>
    auto select(Label) && {
        return co_flow_chain<detail::co_flow_branch_ep<EP, Label>>(
            detail::co_flow_select_step<EP, Label>(std::move(state_),
                                                   token_),
            token_);
    }

    template <class Label>
    auto select() && {
        return std::move(*this).select(Label{});
    }

    // Terminal: receives the head message.
    auto recv() && {
        return detail::co_flow_recv_step<EP>(std::move(state_), token_);
    }

    // Terminal: receives a branch selection.
    auto offer() && {
        return detail::co_flow_offer_step<EP>(std::move(state_), token_);
    }

    // Terminal: receives a branch selection and applies
    // the visitor (or the tagged handlers) to the
    // offered alternative, as co_match does.
    template <class Visitor>
    auto match(Visitor&& visitor) && {
        return detail::co_flow_match_step<EP>(
            std::move(state_),
            std::decay_t<Visitor>(std::forward<Visitor>(visitor)),
            token_);
    }

    template <class... Handlers,
              std::enable_if_t<std::conjunction_v<detail::is_tagged_handler<
                                   std::decay_t<Handlers>>...>,
                               int> = 0>
    auto match(Handlers&&... handlers) && {
        return std::move(*this).match(
            detail::make_overload_set(std::forward<Handlers>(handlers)...));
    }

    // Receives the head message and continues the chain
    // from the continuation's result. The continuation
    // receives the received<Msg, NextEP> by value and
    // returns result<EP>, task<result<EP>>, or a
    // co_flow_chain<EP>.
    template <class F>
    auto recv_then(F&& f) && {
        using next_ep = typename detail::co_flow_cont_ep<std::decay_t<
            detail::call_result_t<F&, detail::co_flow_received<EP>&&>>>::type;
        return co_flow_chain<next_ep>(
            detail::co_flow_recv_then_step<EP>(
                std::move(state_),
                std::decay_t<F>(std::forward<F>(f)), token_),
            token_);
    }

    bool await_ready() const noexcept { return state_.await_ready(); }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> h) noexcept {
        return state_.await_suspend(h);
    }

    result<EP> await_resume() { return state_.await_resume(); }

private:
    task<result<EP>> state_;
    cancellation_token token_;
};

// Starts an async flow chain on ep. The cancellation
// token, when given, applies to every step.
template <class EP>
auto co_flow(EP&& ep) {
    using ep_t = std::decay_t<EP>;
    return co_flow_chain<ep_t>(
        detail::co_flow_value<ep_t>(std::forward<EP>(ep)),
        cancellation_token{});
}

template <class EP>
auto co_flow(EP&& ep, cancellation_token token) {
    using ep_t = std::decay_t<EP>;
    return co_flow_chain<ep_t>(
        detail::co_flow_value<ep_t>(std::forward<EP>(ep)),
        std::move(token));
}

// --- multiparty chains -------------------------------------

template <class EP>
class co_mp_flow_chain;

namespace detail {

template <class EP>
using co_mp_flow_next_ep = async_mp_endpoint<
    typename EP::global_protocol, typename EP::role,
    typename EP::transport_type, EP::max_frame,
    lnext_t<typename EP::local_protocol>>;

template <class EP, class Label>
using co_mp_flow_branch_ep = async_mp_endpoint<
    typename EP::global_protocol, typename EP::role,
    typename EP::transport_type, EP::max_frame,
    lbranch_cont_t<typename EP::local_protocol, Label>>;

template <class EP>
using co_mp_flow_received = received<
    std::conditional_t<lhead_kind_v<typename EP::local_protocol> ==
                           lhead_kind::recv,
                       lhead_msg_t<typename EP::local_protocol>,
                       std::monostate>,
    co_mp_flow_next_ep<EP>>;

template <class EP>
using co_mp_flow_offer_variant = async_mp_offer_variant_t<
    lhead_t<typename EP::local_protocol>, typename EP::global_protocol,
    typename EP::role, typename EP::transport_type, EP::max_frame>;

template <class EP, class To, class Msg>
task<result<co_mp_flow_next_ep<EP>>> co_mp_flow_send_step(
    task<result<EP>> prev, Msg msg, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_send_to(
        To{}, std::move(msg), std::move(token));
}

template <class EP, class Label>
task<result<co_mp_flow_branch_ep<EP, Label>>> co_mp_flow_select_step(
    task<result<EP>> prev, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_select(Label{},
                                                      std::move(token));
}

template <class EP, class From>
task<result<co_mp_flow_received<EP>>> co_mp_flow_recv_step(
    task<result<EP>> prev, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_recv_from(
        From{}, std::move(token));
}

template <class EP>
task<result<co_mp_flow_offer_variant<EP>>> co_mp_flow_offer_step(
    task<result<EP>> prev, cancellation_token token) {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_offer(std::move(token));
}

template <class EP, class Visitor>
auto co_mp_flow_match_step(task<result<EP>> prev, Visitor visitor,
                           cancellation_token token)
    -> task<result<typename async_mp_match_return<
        std::decay_t<Visitor>, lhead_t<typename EP::local_protocol>,
        typename EP::global_protocol, typename EP::role,
        typename EP::transport_type, EP::max_frame,
        typename EP::local_protocol>::value_type>> {
    auto r = co_await std::move(prev);
    if (!r) co_return r.error_info();
    co_return co_await std::move(r).value().co_match(
        std::move(visitor), std::move(token));
}

template <class U>
struct co_mp_flow_cont_ep {
    using type = typename result_value<awaited_t<U>>::type;
};

template <class EP>
struct co_mp_flow_cont_ep<co_mp_flow_chain<EP>> {
    using type = EP;
};

template <class T>
struct is_co_mp_flow_chain_impl : std::false_type {};
template <class EP>
struct is_co_mp_flow_chain_impl<co_mp_flow_chain<EP>> : std::true_type {};
template <class T>
inline constexpr bool is_co_mp_flow_chain_v =
    is_co_mp_flow_chain_impl<std::decay_t<T>>::value;

template <class EP, class From, class F>
auto co_mp_flow_recv_then_step(task<result<EP>> prev, F f,
                               cancellation_token token)
    -> task<result<typename co_mp_flow_cont_ep<std::decay_t<
        call_result_t<F&, co_mp_flow_received<EP>&&>>>::type>> {
    using next_ep = typename co_mp_flow_cont_ep<std::decay_t<
        call_result_t<F&, co_mp_flow_received<EP>&&>>>::type;
    static_assert(!std::is_void_v<next_ep>,
                  "parley: co_mp_flow recv_then continuation must return "
                  "result<endpoint>, task<result<endpoint>>, or a "
                  "co_mp_flow chain");
    auto rec =
        co_await co_mp_flow_recv_step<EP, From>(std::move(prev), token);
    if (!rec) co_return rec.error_info();
    auto out = f(std::move(rec).value());
    using out_t = std::decay_t<decltype(out)>;
    if constexpr (is_co_mp_flow_chain_v<out_t>) {
        co_return co_await std::move(out);
    } else if constexpr (is_task_v<out_t>) {
        co_return co_await std::move(out);
    } else {
        co_return std::move(out);
    }
}

}  // namespace detail

// A sequential chain of async multiparty endpoint
// operations, with the same semantics as co_flow_chain:
// awaiting yields the last step's result, the first
// failure short-circuits, and recv_from/offer/match are
// terminal steps.
template <class EP>
class co_mp_flow_chain {
public:
    using endpoint_type = EP;

    co_mp_flow_chain(task<result<EP>> state, cancellation_token token)
        : state_(std::move(state)), token_(std::move(token)) {}

    co_mp_flow_chain(co_mp_flow_chain&&) = default;
    co_mp_flow_chain& operator=(co_mp_flow_chain&&) = default;
    co_mp_flow_chain(const co_mp_flow_chain&) = delete;
    co_mp_flow_chain& operator=(const co_mp_flow_chain&) = delete;

    template <class To, class Msg>
    auto send_to(To, Msg&& msg) && {
        return co_mp_flow_chain<detail::co_mp_flow_next_ep<EP>>(
            detail::co_mp_flow_send_step<EP, std::decay_t<To>>(
                std::move(state_),
                std::decay_t<Msg>(std::forward<Msg>(msg)), token_),
            token_);
    }

    template <class To, class Msg>
    auto send_to(Msg&& msg) && {
        return std::move(*this).send_to(To{}, std::forward<Msg>(msg));
    }

    template <class Label>
    auto select(Label) && {
        return co_mp_flow_chain<detail::co_mp_flow_branch_ep<EP, Label>>(
            detail::co_mp_flow_select_step<EP, Label>(std::move(state_),
                                                      token_),
            token_);
    }

    template <class Label>
    auto select() && {
        return std::move(*this).select(Label{});
    }

    // Terminal: receives the head message from From.
    template <class From>
    auto recv_from(From) && {
        return detail::co_mp_flow_recv_step<EP, std::decay_t<From>>(
            std::move(state_), token_);
    }

    template <class From>
    auto recv_from() && {
        return std::move(*this).recv_from(From{});
    }

    // Terminal: receives a branch selection.
    auto offer() && {
        return detail::co_mp_flow_offer_step<EP>(std::move(state_),
                                                 token_);
    }

    // Terminal: receives a branch selection and applies
    // the visitor (or the tagged handlers), as co_match
    // does.
    template <class Visitor>
    auto match(Visitor&& visitor) && {
        return detail::co_mp_flow_match_step<EP>(
            std::move(state_),
            std::decay_t<Visitor>(std::forward<Visitor>(visitor)),
            token_);
    }

    template <class... Handlers,
              std::enable_if_t<std::conjunction_v<detail::is_tagged_handler<
                                   std::decay_t<Handlers>>...>,
                               int> = 0>
    auto match(Handlers&&... handlers) && {
        return std::move(*this).match(
            detail::make_overload_set(std::forward<Handlers>(handlers)...));
    }

    // Receives the head message from From and continues
    // the chain from the continuation's result, as
    // co_flow_chain::recv_then does.
    template <class From, class F>
    auto recv_then(From, F&& f) && {
        using next_ep = typename detail::co_mp_flow_cont_ep<std::decay_t<
            detail::call_result_t<
                F&, detail::co_mp_flow_received<EP>&&>>>::type;
        return co_mp_flow_chain<next_ep>(
            detail::co_mp_flow_recv_then_step<EP, std::decay_t<From>>(
                std::move(state_),
                std::decay_t<F>(std::forward<F>(f)), token_),
            token_);
    }

    template <class From, class F>
    auto recv_then(F&& f) && {
        return std::move(*this).recv_then(From{}, std::forward<F>(f));
    }

    bool await_ready() const noexcept { return state_.await_ready(); }

    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> h) noexcept {
        return state_.await_suspend(h);
    }

    result<EP> await_resume() { return state_.await_resume(); }

private:
    task<result<EP>> state_;
    cancellation_token token_;
};

// Starts an async multiparty flow chain on ep. The
// cancellation token, when given, applies to every step.
template <class EP>
auto co_mp_flow(EP&& ep) {
    using ep_t = std::decay_t<EP>;
    return co_mp_flow_chain<ep_t>(
        detail::co_flow_value<ep_t>(std::forward<EP>(ep)),
        cancellation_token{});
}

template <class EP>
auto co_mp_flow(EP&& ep, cancellation_token token) {
    using ep_t = std::decay_t<EP>;
    return co_mp_flow_chain<ep_t>(
        detail::co_flow_value<ep_t>(std::forward<EP>(ep)),
        std::move(token));
}

}  // namespace parley

#endif
