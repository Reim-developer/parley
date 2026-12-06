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

template <class Visitor, class P, class Head, class T, std::size_t MaxFrame>
struct async_match_return
    : match_fallback<async_endpoint<P, T, MaxFrame>, false> {};

template <class Visitor, class P, class... B, class T, std::size_t MaxFrame>
struct async_match_return<Visitor, P, offer<B...>, T, MaxFrame>
    : match_traits_of<
          Visitor, awaited_return, async_endpoint<P, T, MaxFrame>,
          offered<typename B::label,
                  async_endpoint<typename B::cont, T, MaxFrame>>...> {};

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
        using outcome_of =
            loop_outcome_of<std::decay_t<decltype(r)>, EP>;
        static_assert(
            outcome_of::shaped,
            "parley: loop body and loop match handlers must "
            "return again(...), done(...), an error, or "
            "result<loop_outcome<EP, R>>");
        using outcome = typename outcome_of::type;
        using R = typename outcome::result_type;
        static_assert(
            std::is_same_v<typename outcome::endpoint_type, EP>,
            "parley: loop body must return loop_outcome<EP, R> with EP "
            "the endpoint type passed to co_loop()");
        if constexpr (!outcome_of::shaped ||
                      !std::is_same_v<typename outcome::endpoint_type,
                                      EP>) {
            co_return result<R>{error::invalid_state};
        } else {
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
}

}  // namespace detail

template <class P, class T, std::size_t MaxFrame>
template <class Visitor>
auto async_endpoint<P, T, MaxFrame>::co_match(Visitor&& visitor,
                                              cancellation_token token) && {
    detail::assert_offer_head<P>();
    using traits = detail::async_match_return<std::decay_t<Visitor>, P,
                                              detail::head_t<P>, T,
                                              MaxFrame>;
    return detail::co_match_run<traits>(
        std::move(*this).co_offer(std::move(token)),
        std::forward<Visitor>(visitor));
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
