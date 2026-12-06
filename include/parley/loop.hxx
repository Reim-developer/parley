#pragma once

// Loop driver: run a recursive protocol state in O(1) stack.
//
// A loop body performs one iteration on the loop-state
// endpoint and returns a loop_outcome: again(next) continues
// with the endpoint back in the loop state, done(value)
// exits with a value. parley::loop drives the body with a
// single while loop, so iteration count does not grow the
// stack:
//
//     auto r = parley::loop(std::move(ep), [](auto&& ep)
//         -> parley::result<parley::loop_outcome<
//                std::decay_t<decltype(ep)>, int>> {
//         auto offered = std::move(ep).offer();
//         if (!offered) return offered.error_info();
//         return std::visit(overloaded{
//             [](parley::offered<Query, auto>&& o) { ... },
//             [](parley::offered<Quit, auto>&& o) {
//                 return parley::done(0);
//             }}, std::move(offered).value());
//     });
//
// The body's endpoint type must be the loop state: the type
// it receives and the type again() returns. Runtime failures
// inside the body are returned from the body as result
// errors and propagate out of loop(). A body polling a
// non-blocking transport handles error::would_block itself
// (typically by returning again(ep) after other work) or
// propagates it, which ends the loop with that error.

#include <type_traits>
#include <utility>
#include <variant>

#include <parley/outcome.hxx>
#include <parley/result.hxx>

namespace parley {

// Drives `body` until it returns done(value) or an error.
// `body` is called as body(std::move(endpoint)) and must
// return result<loop_outcome<EP, R>> where EP is the
// endpoint's type. Returns result<R>.
//
// The return type is deduced from the body call inside
// this function rather than through a traits alias:
// deducing a generic-lambda body's return type in an
// unevaluated context makes MSVC instantiate the lambda
// body there, including discarded if-constexpr branches
// in nested match handlers (C2672 under C++20). Calling
// the body here keeps every instantiation in evaluated
// context, where discarded branches are respected.
template <class EP, class Body>
auto loop(EP&& ep, Body&& body) {
    std::decay_t<EP> current = std::move(ep);
    while (true) {
        auto r = body(std::move(current));
        using outcome_of =
            detail::loop_outcome_of<std::decay_t<decltype(r)>,
                                    std::decay_t<EP>>;
        static_assert(
            outcome_of::shaped,
            "parley: loop body and loop match handlers must "
            "return again(...), done(...), an error, or "
            "result<loop_outcome<EP, R>>");
        using outcome = typename outcome_of::type;
        using R = typename outcome::result_type;
        static_assert(
            std::is_same_v<typename outcome::endpoint_type,
                           std::decay_t<EP>>,
            "parley: loop body must return loop_outcome<EP, R> with EP "
            "the endpoint type passed to loop()");
        if constexpr (!outcome_of::shaped ||
                      !std::is_same_v<typename outcome::endpoint_type,
                                      std::decay_t<EP>>) {
            return result<R>{error::invalid_state};
        } else {
            if (!r) return result<R>(r.error_info());
            outcome o = std::move(r).value();
            if (o.is_done()) {
                if constexpr (std::is_void_v<R>) {
                    return result<R>{};
                } else {
                    return result<R>(std::move(o).value());
                }
            }
            current = std::move(o).endpoint();
        }
    }
}

// Wraps a loop body lambda so it needs no trailing return
// type: body<R>([](auto&& ep) { ... }) deduces the
// endpoint type and converts again(...), done(...), error,
// and result<loop_outcome<EP, R>> returns to the loop's
// result<loop_outcome<EP, R>>.
template <class R, class F>
struct loop_body {
    F f;

    template <class EP>
    auto operator()(EP&& ep)
        -> result<loop_outcome<std::decay_t<EP>, R>> {
        return detail::to_loop_result<std::decay_t<EP>, R>(
            f(std::forward<EP>(ep)));
    }
};

template <class R, class F>
loop_body<R, std::decay_t<F>> body(F&& f) {
    return loop_body<R, std::decay_t<F>>{std::forward<F>(f)};
}

}  // namespace parley
