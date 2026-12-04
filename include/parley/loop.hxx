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

#include <parley/result.hxx>

namespace parley {

// Returned by again(): continue the loop with this endpoint.
template <class EP>
struct again_outcome {
    EP endpoint;
};

// Returned by done(): exit the loop with this value.
template <class R>
struct done_outcome {
    R value;
};

template <>
struct done_outcome<void> {};

template <class EP>
again_outcome<std::decay_t<EP>> again(EP&& ep) {
    return again_outcome<std::decay_t<EP>>{std::forward<EP>(ep)};
}

template <class R>
done_outcome<std::decay_t<R>> done(R&& value) {
    return done_outcome<std::decay_t<R>>{std::forward<R>(value)};
}

inline done_outcome<void> done() { return {}; }

// The unified return type of a loop body: either the loop
// endpoint (again) or the exit value (done).
template <class EP, class R>
class loop_outcome {
public:
    using endpoint_type = EP;
    using result_type = R;

    loop_outcome(again_outcome<EP>&& a)
        : state_(std::in_place_index<0>, std::move(a.endpoint)) {}

    loop_outcome(done_outcome<R>&& d)
        : state_(std::in_place_index<1>, stored_from(std::move(d))) {}

    bool is_done() const noexcept { return state_.index() == 1; }

    // Precondition: !is_done().
    EP endpoint() && {
        return std::move(std::get<0>(state_));
    }

    // Precondition: is_done().
    R value() && {
        if constexpr (std::is_void_v<R>) {
            return;
        } else {
            return std::move(std::get<1>(state_));
        }
    }

private:
    using stored = std::conditional_t<std::is_void_v<R>, std::monostate, R>;

    static stored stored_from(done_outcome<R>&& d) {
        if constexpr (std::is_void_v<R>) {
            (void)d;
            return std::monostate{};
        } else {
            return std::move(d.value);
        }
    }

    std::variant<EP, stored> state_;
};

namespace detail {

// Deduces a loop body's outcome types without invoking the
// body in a decltype: MSVC rejects decltype(body(...)) for
// generic-lambda bodies (C2064) and, under a deduced return
// type, instantiates the discarded if-constexpr branch
// (C2512/C3487). std::invoke_result_t plus an explicit
// trailing return type avoid both.
template <class EP, class Body>
struct loop_traits {
    using outcome_result =
        std::decay_t<std::invoke_result_t<Body&, std::decay_t<EP>&&>>;
    using outcome = typename outcome_result::value_type;
    using type = typename outcome::result_type;
};

}  // namespace detail

// Drives `body` until it returns done(value) or an error.
// `body` is called as body(std::move(endpoint)) and must
// return result<loop_outcome<EP, R>> where EP is the
// endpoint's type. Returns result<R>.
template <class EP, class Body>
auto loop(EP&& ep, Body&& body)
    -> result<typename detail::loop_traits<EP, Body>::type> {
    using traits = detail::loop_traits<EP, Body>;
    using outcome_result = typename traits::outcome_result;
    using outcome = typename traits::outcome;
    using R = typename traits::type;
    static_assert(
        std::is_same_v<typename outcome::endpoint_type, std::decay_t<EP>>,
        "parley: loop body must return loop_outcome<EP, R> with EP "
        "the endpoint type passed to loop()");
    std::decay_t<EP> current = std::move(ep);
    while (true) {
        outcome_result r = body(std::move(current));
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

}  // namespace parley
