#pragma once

// Flow chains: linear sequencing over endpoint operations.
//
// parley::flow(ep) wraps an endpoint in a chain. Each chain
// operation performs the corresponding endpoint operation
// and returns the chain in the next protocol state. A
// runtime failure short-circuits the chain: later operations
// do not run, and the failure is reported by done() or by
// the terminal recv(). User code needs no per-step error
// checks and no std::move at each step:
//
//     auto r = parley::flow(std::move(client))
//                  .select(Query{})
//                  .send(Query{...})
//                  .recv();
//
// recv() and recv_then() return a flow_step. On success
// the step carries the received value; on a transport
// would_block the step is retryable: the endpoint was not
// consumed, and retry() returns the chain in the same
// protocol state for another attempt. Any other failure is
// terminal and reported through error()/error_info().
//
//     auto step = parley::flow(std::move(ep)).recv();
//     if (step.retryable()) {
//         auto again = std::move(step).retry().recv();
//         ...
//     }
//
// parley::mp_flow(ep) is the multiparty form, with
// send_to(Role{}, msg), recv_from(Role{}),
// recv_then(Role{}, fn), and select(Label{}).
//
// Chains are built on the endpoint operations, so protocol
// misuse through a chain produces the same compile-time
// diagnostics as misuse of the endpoint directly. A chain
// is move-only and each operation consumes it, exactly like
// an endpoint.

#include <type_traits>
#include <utility>
#include <variant>

#include <parley/endpoint.hxx>
#include <parley/mp_endpoint.hxx>
#include <parley/result.hxx>

namespace parley {

template <class EP>
class flow_chain;
template <class EP>
class mp_flow_chain;

namespace detail {

struct retry_tag {};

// Operation adapters: invoke_result_t over these gives the
// endpoint operation result types without decltype-invoke
// on user callables.
struct flow_send_op {
    template <class EP, class Msg>
    auto operator()(EP&& ep, Msg&& msg) const
        -> decltype(std::forward<EP>(ep).send(std::forward<Msg>(msg))) {
        return std::forward<EP>(ep).send(std::forward<Msg>(msg));
    }
};

struct flow_recv_op {
    template <class EP>
    auto operator()(EP&& ep) const
        -> decltype(std::forward<EP>(ep).recv()) {
        return std::forward<EP>(ep).recv();
    }
};

struct flow_select_op {
    template <class EP, class Label>
    auto operator()(EP&& ep, Label label) const
        -> decltype(std::forward<EP>(ep).select(label)) {
        return std::forward<EP>(ep).select(label);
    }
};

struct flow_match_op {
    template <class EP, class F>
    auto operator()(EP&& ep, F&& f) const
        -> decltype(std::forward<EP>(ep).match(std::forward<F>(f))) {
        return std::forward<EP>(ep).match(std::forward<F>(f));
    }
};

struct mp_flow_send_op {
    template <class EP, class To, class Msg>
    auto operator()(EP&& ep, To to, Msg&& msg) const
        -> decltype(std::forward<EP>(ep).send_to(to,
                                                 std::forward<Msg>(msg))) {
        return std::forward<EP>(ep).send_to(to, std::forward<Msg>(msg));
    }
};

struct mp_flow_recv_op {
    template <class EP, class From>
    auto operator()(EP&& ep, From from) const
        -> decltype(std::forward<EP>(ep).recv_from(from)) {
        return std::forward<EP>(ep).recv_from(from);
    }
};

struct mp_flow_select_op {
    template <class EP, class Label>
    auto operator()(EP&& ep, Label label) const
        -> decltype(std::forward<EP>(ep).select(label)) {
        return std::forward<EP>(ep).select(label);
    }
};

struct mp_flow_match_op {
    template <class EP, class F>
    auto operator()(EP&& ep, F&& f) const
        -> decltype(std::forward<EP>(ep).match(std::forward<F>(f))) {
        return std::forward<EP>(ep).match(std::forward<F>(f));
    }
};

template <class T>
struct is_flow_chain : std::false_type {};
template <class EP>
struct is_flow_chain<flow_chain<EP>> : std::true_type {};
template <class EP>
struct is_flow_chain<mp_flow_chain<EP>> : std::true_type {};

// Normalizes a recv_then continuation return to result<EP2>:
// a chain converts through done(), a result passes through.
template <class U>
auto flow_normalize(U&& u) {
    if constexpr (is_flow_chain<std::decay_t<U>>::value) {
        return std::forward<U>(u).done();
    } else {
        return std::forward<U>(u);
    }
}

}  // namespace detail

// The outcome of a chain recv() or recv_then(): a value, a
// retryable would_block (endpoint retained), or a terminal
// failure.
template <class EP, class T, class Chain>
class flow_step {
public:
    using endpoint_type = EP;
    using value_type = T;

    explicit flow_step(T&& value)
        : state_(std::in_place_index<0>, std::move(value)) {}

    flow_step(detail::retry_tag, EP&& ep)
        : state_(std::in_place_index<1>, std::move(ep)) {}

    explicit flow_step(::parley::error_info info)
        : state_(std::in_place_index<2>, info) {}

    bool has_value() const noexcept { return state_.index() == 0; }
    explicit operator bool() const noexcept { return has_value(); }

    // True when the transport reported would_block: the
    // endpoint was not consumed and retry() resumes the
    // chain in the same protocol state.
    bool retryable() const noexcept { return state_.index() == 1; }

    // Precondition: has_value().
    T value() && { return std::move(std::get<0>(state_)); }

    // Precondition: retryable().
    Chain retry() && {
        return Chain{result<EP>{std::move(std::get<1>(state_))}};
    }

    // The step as a plain result: a retryable step becomes
    // the would_block error (the retained endpoint is
    // dropped; use retry() to keep it).
    ::parley::result<T> to_result() && {
        if (has_value()) {
            return ::parley::result<T>{std::move(std::get<0>(state_))};
        }
        return ::parley::result<T>{error_info()};
    }

    // Maps the value; retryable and failed steps pass
    // through unchanged.
    template <class F>
    auto transform(F&& fn) && {
        using U = std::decay_t<detail::call_result_t<F&, T&&>>;
        using step_t = flow_step<EP, U, Chain>;
        if (retryable()) {
            return step_t{detail::retry_tag{},
                          std::move(std::get<1>(state_))};
        }
        if (!has_value()) return step_t{error_info()};
        return step_t{fn(std::move(std::get<0>(state_)))};
    }

    ::parley::error error() const noexcept {
        return state_.index() == 2 ? std::get<2>(state_).code
                                    : ::parley::error::would_block;
    }

    ::parley::error_info error_info() const noexcept {
        return state_.index() == 2
                   ? std::get<2>(state_)
                   : ::parley::error_info{::parley::error::would_block,
                                          0, 0};
    }

private:
    std::variant<T, EP, ::parley::error_info> state_;
};

// A linear chain over a binary endpoint.
template <class EP>
class flow_chain {
public:
    using endpoint_type = EP;

    explicit flow_chain(result<EP> state) : state_(std::move(state)) {}

    flow_chain(const flow_chain&) = delete;
    flow_chain& operator=(const flow_chain&) = delete;
    flow_chain(flow_chain&&) = default;
    flow_chain& operator=(flow_chain&&) = default;

    template <class Msg>
    [[nodiscard]] auto send(Msg&& msg) && {
        using next_t = typename std::decay_t<detail::call_result_t<
            detail::flow_send_op, EP&&, Msg>>::value_type;
        if (!state_) return flow_chain<next_t>{state_.error_info()};
        return flow_chain<next_t>{
            std::move(state_).value().send(std::forward<Msg>(msg))};
    }

    template <class Label>
    [[nodiscard]] auto select(Label label) && {
        using next_t = typename std::decay_t<detail::call_result_t<
            detail::flow_select_op, EP&&, Label>>::value_type;
        if (!state_) return flow_chain<next_t>{state_.error_info()};
        return flow_chain<next_t>{
            std::move(state_).value().select(label)};
    }

    template <class Label>
    [[nodiscard]] auto select() && {
        return std::move(*this).select(Label{});
    }

    // Terminal receive. The step carries received<Msg, NextEP>
    // on success; on would_block it is retryable.
    [[nodiscard]] auto recv() && {
        using recv_result = std::decay_t<
            detail::call_result_t<detail::flow_recv_op, EP&&>>;
        using received_t = typename recv_result::value_type;
        using step_t = flow_step<EP, received_t, flow_chain<EP>>;
        if (!state_) return step_t{state_.error_info()};
        EP ep = std::move(state_).value();
        auto r = detail::flow_recv_op{}(std::move(ep));
        if (r) return step_t{std::move(r).value()};
        if (r.error() == error::would_block) {
            return step_t{detail::retry_tag{}, std::move(ep)};
        }
        return step_t{r.error_info()};
    }

    // Receive, then continue: fn(received<Msg, NextEP>)
    // returns result<EP2> or a chain in state EP2. The step
    // carries EP2 on success; on would_block it is retryable.
    template <class F>
    [[nodiscard]] auto recv_then(F&& f) && {
        auto step = std::move(*this).recv();
        using received_t = typename decltype(step)::value_type;
        using normalized = std::decay_t<decltype(detail::flow_normalize(
            std::declval<std::decay_t<detail::call_result_t<F&, received_t&&>>>()))>;
        using next_ep = typename normalized::value_type;
        using step_t = flow_step<EP, next_ep, flow_chain<EP>>;
        if (step.retryable()) {
            return step_t{detail::retry_tag{},
                          std::move(step).retry().done().value()};
        }
        if (!step) return step_t{step.error_info()};
        auto out = detail::flow_normalize(f(std::move(step).value()));
        if (!out) return step_t{out.error_info()};
        return step_t{std::move(out).value()};
    }

    // Branch on an offer. Returns the endpoint match()
    // result; on a short-circuited chain the stored failure
    // is returned without running the visitor.
    template <class F>
    [[nodiscard]] auto match(F&& f) && {
        using match_result = std::decay_t<
            detail::call_result_t<detail::flow_match_op, EP&&, F>>;
        if (!state_) return match_result{state_.error_info()};
        return std::move(state_).value().match(std::forward<F>(f));
    }

    // The endpoint in the current protocol state, or the
    // failure that short-circuited the chain.
    [[nodiscard]] result<EP> done() && { return std::move(state_); }

private:
    result<EP> state_;
};

namespace detail {

template <class EP, class T, class Chain>
struct is_flow_step<flow_step<EP, T, Chain>> : std::true_type {};

}  // namespace detail

template <class EP>
[[nodiscard]] flow_chain<std::decay_t<EP>> flow(EP&& ep) {
    return flow_chain<std::decay_t<EP>>{
        result<std::decay_t<EP>>{std::forward<EP>(ep)}};
}

// A linear chain over a multiparty endpoint.
template <class EP>
class mp_flow_chain {
public:
    using endpoint_type = EP;

    explicit mp_flow_chain(result<EP> state) : state_(std::move(state)) {}

    mp_flow_chain(const mp_flow_chain&) = delete;
    mp_flow_chain& operator=(const mp_flow_chain&) = delete;
    mp_flow_chain(mp_flow_chain&&) = default;
    mp_flow_chain& operator=(mp_flow_chain&&) = default;

    template <class To, class Msg>
    [[nodiscard]] auto send_to(To to, Msg&& msg) && {
        using next_t = typename std::decay_t<detail::call_result_t<
            detail::mp_flow_send_op, EP&&, To, Msg>>::value_type;
        if (!state_) return mp_flow_chain<next_t>{state_.error_info()};
        return mp_flow_chain<next_t>{std::move(state_).value().send_to(
            to, std::forward<Msg>(msg))};
    }

    template <class Label>
    [[nodiscard]] auto select(Label label) && {
        using next_t = typename std::decay_t<detail::call_result_t<
            detail::mp_flow_select_op, EP&&, Label>>::value_type;
        if (!state_) return mp_flow_chain<next_t>{state_.error_info()};
        return mp_flow_chain<next_t>{
            std::move(state_).value().select(label)};
    }

    template <class From>
    [[nodiscard]] auto recv_from(From from) && {
        using recv_result = std::decay_t<
            detail::call_result_t<detail::mp_flow_recv_op, EP&&, From>>;
        using received_t = typename recv_result::value_type;
        using step_t = flow_step<EP, received_t, mp_flow_chain<EP>>;
        if (!state_) return step_t{state_.error_info()};
        EP ep = std::move(state_).value();
        auto r = detail::mp_flow_recv_op{}(std::move(ep), from);
        if (r) return step_t{std::move(r).value()};
        if (r.error() == error::would_block) {
            return step_t{detail::retry_tag{}, std::move(ep)};
        }
        return step_t{r.error_info()};
    }

    template <class From, class F>
    [[nodiscard]] auto recv_then(From from, F&& f) && {
        auto step = std::move(*this).recv_from(from);
        using received_t = typename decltype(step)::value_type;
        using normalized = std::decay_t<decltype(detail::flow_normalize(
            std::declval<std::decay_t<detail::call_result_t<F&, received_t&&>>>()))>;
        using next_ep = typename normalized::value_type;
        using step_t = flow_step<EP, next_ep, mp_flow_chain<EP>>;
        if (step.retryable()) {
            return step_t{detail::retry_tag{},
                          std::move(step).retry().done().value()};
        }
        if (!step) return step_t{step.error_info()};
        auto out = detail::flow_normalize(f(std::move(step).value()));
        if (!out) return step_t{out.error_info()};
        return step_t{std::move(out).value()};
    }

    template <class F>
    [[nodiscard]] auto match(F&& f) && {
        using match_result = std::decay_t<
            detail::call_result_t<detail::mp_flow_match_op, EP&&, F>>;
        if (!state_) return match_result{state_.error_info()};
        return std::move(state_).value().match(std::forward<F>(f));
    }

    [[nodiscard]] result<EP> done() && { return std::move(state_); }

private:
    result<EP> state_;
};

template <class EP>
[[nodiscard]] mp_flow_chain<std::decay_t<EP>> mp_flow(EP&& ep) {
    return mp_flow_chain<std::decay_t<EP>>{
        result<std::decay_t<EP>>{std::forward<EP>(ep)}};
}

}  // namespace parley
