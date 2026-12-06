#pragma once

// Async flow chains: sequential async endpoint
// operations written as one expression. A chain records
// its steps; awaiting the chain drives them in order
// from a single coroutine frame, and the first failure
// short-circuits the rest without touching the
// transport.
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
// Allocation: one coroutine frame drives a whole
// chain, plus the operation state the raw operations
// already allocate. recv_then continuations and match
// handlers run in their own coroutine frames, as they
// may await.

#include <cstddef>
#include <optional>
#include <tuple>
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

template <class EP, class Steps = std::tuple<>, class OrigEP = EP>
class co_flow_chain;

template <class EP, class Steps = std::tuple<>, class OrigEP = EP>
class co_mp_flow_chain;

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

// A minimal coroutine type for chain drivers: one
// frame, symmetric transfer to the awaiting coroutine,
// no shared state. Chains store chain_task directly
// (a null handle marks the not-started state) rather
// than in std::optional, whose instantiation over
// this type trips an MSVC internal compiler error
// (observed with MSVC 14.52).
template <class T>
struct chain_task {
    struct promise_type {
        std::optional<T> result;
        std::exception_ptr exception;
        std::coroutine_handle<> continuation{};

        chain_task get_return_object() {
            return chain_task{
                std::coroutine_handle<promise_type>::from_promise(*this)};
        }
        std::suspend_always initial_suspend() noexcept { return {}; }
        struct final_awaiter {
            bool await_ready() const noexcept { return false; }
            std::coroutine_handle<> await_suspend(
                std::coroutine_handle<promise_type> h) const noexcept {
                auto c = h.promise().continuation;
                return c ? c : std::noop_coroutine();
            }
            void await_resume() const noexcept {}
        };
        final_awaiter final_suspend() noexcept { return {}; }
        void return_value(T value) { result.emplace(std::move(value)); }
        void unhandled_exception() {
            exception = std::current_exception();
        }
    };

    std::coroutine_handle<promise_type> handle{};

    chain_task() = default;
    explicit chain_task(std::coroutine_handle<promise_type> h)
        : handle(h) {}
    chain_task(chain_task&& other) noexcept : handle(other.handle) {
        other.handle = {};
    }
    chain_task& operator=(chain_task&& other) noexcept {
        if (this != &other) {
            if (handle) handle.destroy();
            handle = other.handle;
            other.handle = {};
        }
        return *this;
    }
    chain_task(const chain_task&) = delete;
    chain_task& operator=(const chain_task&) = delete;
    ~chain_task() {
        if (handle) handle.destroy();
    }

    bool await_ready() const noexcept {
        return !handle || handle.done();
    }
    std::coroutine_handle<> await_suspend(
        std::coroutine_handle<> h) noexcept {
        handle.promise().continuation = h;
        return handle;
    }
    T await_resume() {
        if (handle.promise().exception) {
            std::rethrow_exception(handle.promise().exception);
        }
        return std::move(*handle.promise().result);
    }
};

// recv_then continuations return result<EP>,
// task<result<EP>>, or a chain; all three normalize to
// the next endpoint type.
template <class T>
struct is_task_impl : std::false_type {};
template <class T>
struct is_task_impl<task<T>> : std::true_type {};
template <class T>
inline constexpr bool is_task_v = is_task_impl<std::decay_t<T>>::value;

template <class T>
struct is_co_flow_chain_impl : std::false_type {};
template <class EP, class Steps, class OrigEP>
struct is_co_flow_chain_impl<co_flow_chain<EP, Steps, OrigEP>>
    : std::true_type {};
template <class T>
inline constexpr bool is_co_flow_chain_v =
    is_co_flow_chain_impl<std::decay_t<T>>::value;

template <class T>
struct is_co_mp_flow_chain_impl : std::false_type {};
template <class EP, class Steps, class OrigEP>
struct is_co_mp_flow_chain_impl<co_mp_flow_chain<EP, Steps, OrigEP>>
    : std::true_type {};
template <class T>
inline constexpr bool is_co_mp_flow_chain_v =
    is_co_mp_flow_chain_impl<std::decay_t<T>>::value;

template <class U>
struct co_flow_cont_ep {
    static_assert(
        result_value<awaited_t<U>>::is_result,
        "parley: co_flow recv_then continuation must return "
        "result<endpoint>, task<result<endpoint>>, or a "
        "co_flow chain");
    using type = typename result_value<awaited_t<U>>::type;
};

template <class EP, class Steps, class OrigEP>
struct co_flow_cont_ep<co_flow_chain<EP, Steps, OrigEP>> {
    using type = EP;
};

template <class U>
struct co_mp_flow_cont_ep {
    static_assert(
        result_value<awaited_t<U>>::is_result,
        "parley: co_mp_flow recv_then continuation must "
        "return result<endpoint>, task<result<endpoint>>, "
        "or a co_mp_flow chain");
    using type = typename result_value<awaited_t<U>>::type;
};

template <class EP, class Steps, class OrigEP>
struct co_mp_flow_cont_ep<co_mp_flow_chain<EP, Steps, OrigEP>> {
    using type = EP;
};

// --- step descriptors --------------------------------------
//
// A step descriptor records one operation and its
// arguments. step_next_ep computes the endpoint type
// after the step; step_op computes the operation
// awaitable type (instantiating it runs the raw
// operation's compile-time diagnostics at chain
// construction); make_op creates the awaitable.

template <class Msg>
struct flow_send_step {
    Msg msg;
    template <class EP>
    using next_ep = co_flow_next_ep<EP>;
    template <class EP>
    using op = decltype(std::declval<EP&&>().co_send(
        std::declval<Msg>(), std::declval<cancellation_token>()));
    template <class EP>
    op<EP> make_op(EP&& ep, cancellation_token token) {
        return std::move(ep).co_send(std::move(msg), std::move(token));
    }
};

template <class Label>
struct flow_select_step {
    template <class EP>
    using next_ep = co_flow_branch_ep<EP, Label>;
    template <class EP>
    using op = decltype(std::declval<EP&&>().co_select(
        Label{}, std::declval<cancellation_token>()));
    template <class EP>
    op<EP> make_op(EP&& ep, cancellation_token token) {
        return std::move(ep).co_select(Label{}, std::move(token));
    }
};

template <class F>
struct flow_recv_then_step {
    F fn;
    template <class EP>
    using next_ep = typename co_flow_cont_ep<std::decay_t<
        call_result_t<F&, co_flow_received<EP>&&>>>::type;
};

template <class To, class Msg>
struct mp_flow_send_step {
    Msg msg;
    template <class EP>
    using next_ep = co_mp_flow_next_ep<EP>;
    template <class EP>
    using op = decltype(std::declval<EP&&>().co_send_to(
        To{}, std::declval<Msg>(), std::declval<cancellation_token>()));
    template <class EP>
    op<EP> make_op(EP&& ep, cancellation_token token) {
        return std::move(ep).co_send_to(To{}, std::move(msg),
                                        std::move(token));
    }
};

template <class Label>
struct mp_flow_select_step {
    template <class EP>
    using next_ep = co_mp_flow_branch_ep<EP, Label>;
    template <class EP>
    using op = decltype(std::declval<EP&&>().co_select(
        Label{}, std::declval<cancellation_token>()));
    template <class EP>
    op<EP> make_op(EP&& ep, cancellation_token token) {
        return std::move(ep).co_select(Label{}, std::move(token));
    }
};

template <class From, class F>
struct mp_flow_recv_then_step {
    using from = From;
    F fn;
    template <class EP>
    using next_ep = typename co_mp_flow_cont_ep<std::decay_t<
        call_result_t<F&, co_mp_flow_received<EP>&&>>>::type;
};

// The endpoint types a chain passes through:
// variant<EP0, EP1, ..., EPn>.
template <class EP, class Steps>
struct chain_state_variant;

template <class EP>
struct chain_state_variant<EP, std::tuple<>> {
    using type = std::variant<EP>;
};

template <class EP, class Step, class... Rest>
struct chain_state_variant<EP, std::tuple<Step, Rest...>> {
    using tail = typename chain_state_variant<
        typename Step::template next_ep<EP>, std::tuple<Rest...>>::type;
    using type = typename decltype([]<class... Ts>(std::variant<Ts...>*) {
        return std::type_identity<std::variant<EP, Ts...>>{};
    }(static_cast<tail*>(nullptr)))::type;
};

// --- step awaitables ---------------------------------------
//
// Frame-less awaitables driving one step from the
// chain driver's frame. The step consumes the endpoint
// at its state index and stores the next endpoint (or
// the failure) back into the driver state.

template <class State, class Step, std::size_t I>
struct flow_step_awaitable {
    State& state;
    std::optional<error_info>& err;
    Step& step;
    cancellation_token token;

    using ep_type = std::variant_alternative_t<I, State>;
    using op_type = typename Step::template op<ep_type>;

    // Manual storage: std::optional over these operation
    // types trips an MSVC internal compiler error
    // (observed with MSVC 14.52).
    alignas(op_type) unsigned char op_buf_[sizeof(op_type)]{};
    bool op_engaged_ = false;

    op_type* op_ptr() { return reinterpret_cast<op_type*>(op_buf_); }

    ~flow_step_awaitable() {
        if (op_engaged_) op_ptr()->~op_type();
    }

    bool await_ready() {
        if (err) return true;
        new (op_buf_) op_type(step.make_op(std::move(std::get<I>(state)),
                                           std::move(token)));
        op_engaged_ = true;
        return op_ptr()->await_ready();
    }

    bool await_suspend(std::coroutine_handle<> h) {
        return op_ptr()->await_suspend(h);
    }

    void await_resume() {
        if (err) return;
        auto r = op_ptr()->await_resume();
        if (!r) {
            err = r.error_info();
            return;
        }
        state.template emplace<I + 1>(std::move(r).value());
    }
};

template <class EP, class F>
auto flow_recv_then_run(EP ep, F fn, cancellation_token token)
    -> task<result<typename flow_recv_then_step<F>::template next_ep<EP>>> {
    using next_ep = typename flow_recv_then_step<F>::template next_ep<EP>;
    static_assert(!std::is_void_v<next_ep>,
                  "parley: co_flow recv_then continuation must return "
                  "result<endpoint>, task<result<endpoint>>, or a "
                  "co_flow chain");
    auto rec = co_await std::move(ep).co_recv(token);
    if (!rec) co_return rec.error_info();
    auto out = fn(std::move(rec).value());
    using out_t = std::decay_t<decltype(out)>;
    if constexpr (is_co_flow_chain_v<out_t>) {
        co_return co_await std::move(out);
    } else if constexpr (is_task_v<out_t>) {
        co_return co_await std::move(out);
    } else {
        co_return std::move(out);
    }
}

template <class EP, class From, class F>
auto mp_flow_recv_then_run(EP ep, F fn, cancellation_token token)
    -> task<result<
        typename mp_flow_recv_then_step<From, F>::template next_ep<EP>>> {
    using next_ep =
        typename mp_flow_recv_then_step<From, F>::template next_ep<EP>;
    static_assert(!std::is_void_v<next_ep>,
                  "parley: co_mp_flow recv_then continuation must return "
                  "result<endpoint>, task<result<endpoint>>, or a "
                  "co_mp_flow chain");
    auto rec = co_await std::move(ep).co_recv_from(From{}, token);
    if (!rec) co_return rec.error_info();
    auto out = fn(std::move(rec).value());
    using out_t = std::decay_t<decltype(out)>;
    if constexpr (is_co_mp_flow_chain_v<out_t>) {
        co_return co_await std::move(out);
    } else if constexpr (is_task_v<out_t>) {
        co_return co_await std::move(out);
    } else {
        co_return std::move(out);
    }
}

template <class State, class Step, std::size_t I>
struct flow_recv_then_awaitable {
    State& state;
    std::optional<error_info>& err;
    Step& step;
    cancellation_token token;

    using ep_type = std::variant_alternative_t<I, State>;
    using next_ep = typename Step::template next_ep<ep_type>;
    // Stored directly, not in std::optional: see the
    // chain_task note above.
    task<result<next_ep>> sub_{};
    bool started_ = false;

    bool await_ready() {
        if (err) return true;
        if (!started_) {
            started_ = true;
            sub_ = flow_recv_then_run<ep_type>(
                std::move(std::get<I>(state)), std::move(step.fn),
                std::move(token));
        }
        return sub_.await_ready();
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> h) {
        return sub_.await_suspend(h);
    }

    void await_resume() {
        if (err) return;
        auto r = sub_.await_resume();
        if (!r) {
            err = r.error_info();
            return;
        }
        state.template emplace<I + 1>(std::move(r).value());
    }
};

template <class State, class Step, std::size_t I>
struct mp_flow_recv_then_awaitable {
    State& state;
    std::optional<error_info>& err;
    Step& step;
    cancellation_token token;

    using ep_type = std::variant_alternative_t<I, State>;
    using next_ep = typename Step::template next_ep<ep_type>;
    task<result<next_ep>> sub_{};
    bool started_ = false;

    bool await_ready() {
        if (err) return true;
        if (!started_) {
            started_ = true;
            sub_ = mp_flow_recv_then_run<ep_type, typename Step::from>(
                std::move(std::get<I>(state)), std::move(step.fn),
                std::move(token));
        }
        return sub_.await_ready();
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> h) {
        return sub_.await_suspend(h);
    }

    void await_resume() {
        if (err) return;
        auto r = sub_.await_resume();
        if (!r) {
            err = r.error_info();
            return;
        }
        state.template emplace<I + 1>(std::move(r).value());
    }
};

// Step dispatch: recv_then steps run a sub-coroutine,
// other steps drive their operation awaitable.
template <class Step>
struct step_is_recv_then : std::false_type {};
template <class F>
struct step_is_recv_then<flow_recv_then_step<F>> : std::true_type {};
template <class From, class F>
struct step_is_recv_then<mp_flow_recv_then_step<From, F>>
    : std::true_type {};

template <class State, class Step, std::size_t I>
auto make_step_awaitable(State& state, std::optional<error_info>& err,
                         Step& step, cancellation_token token) {
    if constexpr (step_is_recv_then<Step>::value) {
        if constexpr (requires { typename Step::from; }) {
            return mp_flow_recv_then_awaitable<State, Step, I>{
                state, err, step, std::move(token)};
        } else {
            return flow_recv_then_awaitable<State, Step, I>{
                state, err, step, std::move(token)};
        }
    } else {
        return flow_step_awaitable<State, Step, I>{state, err, step,
                                                   std::move(token)};
    }
}

// --- terminals ---------------------------------------------

struct flow_terminal_none {
    template <class EP>
    using value_type = EP;
};

struct flow_terminal_recv {
    template <class EP>
    using value_type = co_flow_received<EP>;
    template <class EP>
    static auto run(EP&& ep, cancellation_token token) {
        return std::move(ep).co_recv(std::move(token));
    }
};

struct flow_terminal_offer {
    template <class EP>
    using value_type = co_flow_offer_variant<EP>;
    template <class EP>
    static auto run(EP&& ep, cancellation_token token) {
        return std::move(ep).co_offer(std::move(token));
    }
};

template <class Visitor>
struct flow_terminal_match {
    Visitor visitor;
    template <class EP>
    using value_type = typename async_match_return<
        std::decay_t<Visitor>, typename EP::protocol,
        head_t<typename EP::protocol>, typename EP::transport_type,
        EP::max_frame>::value_type;
    template <class EP>
    auto run(EP&& ep, cancellation_token token) {
        return std::move(ep).co_match(std::move(visitor),
                                      std::move(token));
    }
};

template <class From>
struct mp_flow_terminal_recv {
    template <class EP>
    using value_type = co_mp_flow_received<EP>;
    template <class EP>
    static auto run(EP&& ep, cancellation_token token) {
        return std::move(ep).co_recv_from(From{}, std::move(token));
    }
};

struct mp_flow_terminal_offer {
    template <class EP>
    using value_type = co_mp_flow_offer_variant<EP>;
    template <class EP>
    static auto run(EP&& ep, cancellation_token token) {
        return std::move(ep).co_offer(std::move(token));
    }
};

template <class Visitor>
struct mp_flow_terminal_match {
    Visitor visitor;
    template <class EP>
    using value_type = typename async_mp_match_return<
        std::decay_t<Visitor>, lhead_t<typename EP::local_protocol>,
        typename EP::global_protocol, typename EP::role,
        typename EP::transport_type, EP::max_frame,
        typename EP::local_protocol>::value_type;
    template <class EP>
    auto run(EP&& ep, cancellation_token token) {
        return std::move(ep).co_match(std::move(visitor),
                                      std::move(token));
    }
};

// --- chain driver ------------------------------------------
//
// One coroutine frame drives every step: the fold
// co_awaits each step's frame-less awaitable in order,
// then the terminal.

template <class EP, class Steps, class Terminal, std::size_t... Is>
auto chain_drive_impl(EP ep, Steps steps, Terminal terminal,
                      cancellation_token token,
                      std::index_sequence<Is...>)
    -> chain_task<result<typename Terminal::template value_type<
        std::variant_alternative_t<sizeof...(Is),
                                   typename chain_state_variant<
                                       EP, Steps>::type>>>> {
    using state_type = typename chain_state_variant<EP, Steps>::type;
    constexpr std::size_t count = sizeof...(Is);
    using final_ep = std::variant_alternative_t<count, state_type>;
    state_type state{std::in_place_index<0>, std::move(ep)};
    std::optional<error_info> err;
    (co_await make_step_awaitable<state_type,
                                  std::tuple_element_t<Is, Steps>, Is>(
         state, err, std::get<Is>(steps), token),
     ...);
    if (err) co_return *err;
    if constexpr (std::is_same_v<Terminal, flow_terminal_none>) {
        co_return result<final_ep>(std::move(std::get<count>(state)));
    } else {
        co_return co_await terminal.run(std::move(std::get<count>(state)),
                                        std::move(token));
    }
}

template <class EP, class Steps, class Terminal>
auto chain_drive(EP ep, Steps steps, Terminal terminal,
                 cancellation_token token) {
    return chain_drive_impl<EP, Steps, Terminal>(
        std::move(ep), std::move(steps), std::move(terminal),
        std::move(token),
        std::make_index_sequence<std::tuple_size_v<Steps>>{});
}

}  // namespace detail

// A sequential chain of async endpoint operations. The
// chain is itself awaitable: awaiting it yields the
// result of the operations added so far (the next
// endpoint for send/select steps). recv, offer, and
// match are terminal steps returning an awaitable task;
// recv_then continues the chain from a received
// message.
template <class EP, class Steps, class OrigEP>
class co_flow_chain {
public:
    using endpoint_type = EP;

    co_flow_chain(OrigEP ep, Steps steps, cancellation_token token)
        : ep_(std::move(ep)),
          steps_(std::move(steps)),
          token_(std::move(token)) {}

    co_flow_chain(co_flow_chain&&) = default;
    co_flow_chain& operator=(co_flow_chain&&) = default;
    co_flow_chain(const co_flow_chain&) = delete;
    co_flow_chain& operator=(const co_flow_chain&) = delete;

    // Sends msg. The message is stored by decayed value
    // in the step until the chain runs.
    template <class Msg>
    auto send(Msg&& msg) && {
        using step = detail::flow_send_step<std::decay_t<Msg>>;
        // Instantiating the operation type runs the raw
        // operation's diagnostics at chain construction.
        using op = typename step::template op<EP>;
        (void)sizeof(op);
        return co_flow_chain<typename step::template next_ep<EP>,
                             decltype(std::tuple_cat(
                                 std::declval<Steps>(),
                                 std::declval<std::tuple<step>>())), OrigEP>(
            std::move(ep_),
            std::tuple_cat(std::move(steps_),
                           std::tuple<step>{step{std::decay_t<Msg>(
                               std::forward<Msg>(msg))}}),
            token_);
    }

    template <class Label>
    auto select(Label) && {
        using step = detail::flow_select_step<Label>;
        using op = typename step::template op<EP>;
        (void)sizeof(op);
        return co_flow_chain<typename step::template next_ep<EP>,
                             decltype(std::tuple_cat(
                                 std::declval<Steps>(),
                                 std::declval<std::tuple<step>>())), OrigEP>(
            std::move(ep_),
            std::tuple_cat(std::move(steps_), std::tuple<step>{step{}}),
            token_);
    }

    template <class Label>
    auto select() && {
        return std::move(*this).select(Label{});
    }

    // Terminal: receives the head message.
    auto recv() && {
        return detail::chain_drive(std::move(ep_), std::move(steps_),
                                   detail::flow_terminal_recv{}, token_);
    }

    // Terminal: receives a branch selection.
    auto offer() && {
        return detail::chain_drive(std::move(ep_), std::move(steps_),
                                   detail::flow_terminal_offer{}, token_);
    }

    // Terminal: receives a branch selection and applies
    // the visitor (or the tagged handlers) to the
    // offered alternative, as co_match does.
    template <class Visitor>
    auto match(Visitor&& visitor) && {
        return detail::chain_drive(
            std::move(ep_), std::move(steps_),
            detail::flow_terminal_match<std::decay_t<Visitor>>{
                std::decay_t<Visitor>(std::forward<Visitor>(visitor))},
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
        using step = detail::flow_recv_then_step<std::decay_t<F>>;
        return co_flow_chain<typename step::template next_ep<EP>,
                             decltype(std::tuple_cat(
                                 std::declval<Steps>(),
                                 std::declval<std::tuple<step>>())), OrigEP>(
            std::move(ep_),
            std::tuple_cat(
                std::move(steps_),
                std::tuple<step>{step{std::decay_t<F>(
                    std::forward<F>(f))}}),
            token_);
    }

    bool await_ready() {
        ensure_driver();
        return driver_.await_ready();
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> h) {
        ensure_driver();
        return driver_.await_suspend(h);
    }

    result<EP> await_resume() {
        ensure_driver();
        return driver_.await_resume();
    }

private:
    void ensure_driver() {
        if (!driver_.handle) {
            driver_ = detail::chain_drive(
                std::move(ep_), std::move(steps_),
                detail::flow_terminal_none{}, token_);
        }
    }

    OrigEP ep_;
    Steps steps_;
    cancellation_token token_;
    detail::chain_task<result<EP>> driver_;
};

// Starts an async flow chain on ep. The cancellation
// token, when given, applies to every step.
template <class EP>
auto co_flow(EP&& ep) {
    using ep_t = std::decay_t<EP>;
    return co_flow_chain<ep_t, std::tuple<>>(
        std::forward<EP>(ep), std::tuple<>{}, cancellation_token{});
}

template <class EP>
auto co_flow(EP&& ep, cancellation_token token) {
    using ep_t = std::decay_t<EP>;
    return co_flow_chain<ep_t, std::tuple<>>(
        std::forward<EP>(ep), std::tuple<>{}, std::move(token));
}

// --- multiparty chains -------------------------------------

template <class EP, class Steps, class OrigEP>
class co_mp_flow_chain {
public:
    using endpoint_type = EP;

    co_mp_flow_chain(OrigEP ep, Steps steps, cancellation_token token)
        : ep_(std::move(ep)),
          steps_(std::move(steps)),
          token_(std::move(token)) {}

    co_mp_flow_chain(co_mp_flow_chain&&) = default;
    co_mp_flow_chain& operator=(co_mp_flow_chain&&) = default;
    co_mp_flow_chain(const co_mp_flow_chain&) = delete;
    co_mp_flow_chain& operator=(const co_mp_flow_chain&) = delete;

    template <class To, class Msg>
    auto send_to(To, Msg&& msg) && {
        using step =
            detail::mp_flow_send_step<std::decay_t<To>, std::decay_t<Msg>>;
        using op = typename step::template op<EP>;
        (void)sizeof(op);
        return co_mp_flow_chain<typename step::template next_ep<EP>,
                                decltype(std::tuple_cat(
                                    std::declval<Steps>(),
                                    std::declval<std::tuple<step>>())), OrigEP>(
            std::move(ep_),
            std::tuple_cat(std::move(steps_),
                           std::tuple<step>{step{std::decay_t<Msg>(
                               std::forward<Msg>(msg))}}),
            token_);
    }

    template <class To, class Msg>
    auto send_to(Msg&& msg) && {
        return std::move(*this).send_to(To{}, std::forward<Msg>(msg));
    }

    template <class Label>
    auto select(Label) && {
        using step = detail::mp_flow_select_step<Label>;
        using op = typename step::template op<EP>;
        (void)sizeof(op);
        return co_mp_flow_chain<typename step::template next_ep<EP>,
                                decltype(std::tuple_cat(
                                    std::declval<Steps>(),
                                    std::declval<std::tuple<step>>())), OrigEP>(
            std::move(ep_),
            std::tuple_cat(std::move(steps_), std::tuple<step>{step{}}),
            token_);
    }

    template <class Label>
    auto select() && {
        return std::move(*this).select(Label{});
    }

    // Terminal: receives the head message from From.
    template <class From>
    auto recv_from(From) && {
        return detail::chain_drive(
            std::move(ep_), std::move(steps_),
            detail::mp_flow_terminal_recv<std::decay_t<From>>{}, token_);
    }

    template <class From>
    auto recv_from() && {
        return std::move(*this).recv_from(From{});
    }

    // Terminal: receives a branch selection.
    auto offer() && {
        return detail::chain_drive(std::move(ep_), std::move(steps_),
                                   detail::mp_flow_terminal_offer{},
                                   token_);
    }

    // Terminal: receives a branch selection and applies
    // the visitor (or the tagged handlers), as co_match
    // does.
    template <class Visitor>
    auto match(Visitor&& visitor) && {
        return detail::chain_drive(
            std::move(ep_), std::move(steps_),
            detail::mp_flow_terminal_match<std::decay_t<Visitor>>{
                std::decay_t<Visitor>(std::forward<Visitor>(visitor))},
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
        using step = detail::mp_flow_recv_then_step<std::decay_t<From>,
                                                    std::decay_t<F>>;
        return co_mp_flow_chain<typename step::template next_ep<EP>,
                                decltype(std::tuple_cat(
                                    std::declval<Steps>(),
                                    std::declval<std::tuple<step>>())), OrigEP>(
            std::move(ep_),
            std::tuple_cat(
                std::move(steps_),
                std::tuple<step>{step{std::decay_t<F>(
                    std::forward<F>(f))}}),
            token_);
    }

    template <class From, class F>
    auto recv_then(F&& f) && {
        return std::move(*this).recv_then(From{}, std::forward<F>(f));
    }

    bool await_ready() {
        ensure_driver();
        return driver_.await_ready();
    }

    std::coroutine_handle<> await_suspend(std::coroutine_handle<> h) {
        ensure_driver();
        return driver_.await_suspend(h);
    }

    result<EP> await_resume() {
        ensure_driver();
        return driver_.await_resume();
    }

private:
    void ensure_driver() {
        if (!driver_.handle) {
            driver_ = detail::chain_drive(
                std::move(ep_), std::move(steps_),
                detail::flow_terminal_none{}, token_);
        }
    }

    OrigEP ep_;
    Steps steps_;
    cancellation_token token_;
    detail::chain_task<result<EP>> driver_;
};

// Starts an async multiparty flow chain on ep. The
// cancellation token, when given, applies to every step.
template <class EP>
auto co_mp_flow(EP&& ep) {
    using ep_t = std::decay_t<EP>;
    return co_mp_flow_chain<ep_t, std::tuple<>>(
        std::forward<EP>(ep), std::tuple<>{}, cancellation_token{});
}

template <class EP>
auto co_mp_flow(EP&& ep, cancellation_token token) {
    using ep_t = std::decay_t<EP>;
    return co_mp_flow_chain<ep_t, std::tuple<>>(
        std::forward<EP>(ep), std::tuple<>{}, std::move(token));
}

}  // namespace parley

#endif
