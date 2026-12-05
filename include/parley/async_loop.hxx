#pragma once

// co_match, co_loop, and co_body: offer dispatch and
// loop driving for async endpoints.

#include <type_traits>
#include <utility>
#include <variant>
#include <parley/async_endpoint.hxx>
#include <parley/outcome.hxx>
#include <parley/result.hxx>
#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace parley {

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

}  // namespace parley

#endif  // PARLEY_DETAIL_ASYNC_AVAILABLE
