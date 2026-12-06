#pragma once

// Loop outcomes: the return vocabulary of a loop body and
// of match() handlers inside one.
//
// again(endpoint) continues a loop with the endpoint back
// in the loop state; done(value) exits with a value.
// loop_outcome<EP, R> is the unified type. Handlers and
// loop bodies may return again_outcome, done_outcome,
// loop_outcome, result<loop_outcome>, error, or error_info;
// detail::to_loop_result converts each to
// result<loop_outcome<EP, R>>.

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
    EP endpoint() && { return std::move(std::get<0>(state_)); }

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

template <class T>
struct loop_always_false : std::false_type {};

// The loop_outcome type named by a result<loop_outcome>
// return, or a dummy outcome for any other return type
// so the shape diagnostic is the error reported instead
// of a member-access failure.
template <class Raw, class EP>
struct loop_outcome_of {
    using type = loop_outcome<EP, void>;
    static constexpr bool shaped = false;
};

template <class E, class R, class EP>
struct loop_outcome_of<result<loop_outcome<E, R>>, EP> {
    using type = loop_outcome<E, R>;
    static constexpr bool shaped = true;
};

// True for flow_step<...> (specialized in flow.hxx).
template <class T>
struct is_flow_step : std::false_type {};

template <class T>
inline constexpr bool is_flow_step_v = is_flow_step<T>::value;

// Converts a loop-shaped return to result<loop_outcome<EP, R>>.
template <class EP, class R, class U>
result<loop_outcome<EP, R>> to_loop_result(U&& u) {
    using D = std::decay_t<U>;
    if constexpr (std::is_same_v<D, result<loop_outcome<EP, R>>>) {
        return std::forward<U>(u);
    } else if constexpr (std::is_same_v<D, loop_outcome<EP, R>>) {
        return result<loop_outcome<EP, R>>{std::forward<U>(u)};
    } else if constexpr (std::is_same_v<D, again_outcome<EP>>) {
        return result<loop_outcome<EP, R>>{
            loop_outcome<EP, R>{std::forward<U>(u)}};
    } else if constexpr (std::is_same_v<D, done_outcome<R>>) {
        return result<loop_outcome<EP, R>>{
            loop_outcome<EP, R>{std::forward<U>(u)}};
    } else if constexpr (std::is_same_v<D, error_info>) {
        return result<loop_outcome<EP, R>>{u};
    } else if constexpr (std::is_same_v<D, error>) {
        return result<loop_outcome<EP, R>>{u};
    } else if constexpr (is_flow_step_v<D>) {
        // A retryable step converts to the would_block
        // error, which ends the loop; bodies that want to
        // retry handle retryable() themselves.
        if (u.retryable()) {
            return result<loop_outcome<EP, R>>{error::would_block};
        }
        if (!u) return result<loop_outcome<EP, R>>{u.error_info()};
        return to_loop_result<EP, R>(std::move(u).value());
    } else {
        static_assert(loop_always_false<D>::value,
                      "parley: loop body and loop match handlers must "
                      "return again(...), done(...), an error, or "
                      "result<loop_outcome<EP, R>>");
        return result<loop_outcome<EP, R>>{error::invalid_state};
    }
}

// Classification of one handler return type U: whether it
// is loop-shaped, and the loop endpoint type and result
// type it names, if any. The loop endpoint type is deduced
// from the handlers (again_outcome and loop_outcome name
// it), because match() may be called on an endpoint whose
// protocol type is the unfolded offer rather than the rec.
template <class U, class = void>
struct loop_shape {
    static constexpr bool shaped = false;
    static constexpr bool has_ep = false;
    static constexpr bool has_r = false;
    using ep_type = void;
    using r_type = void;
};

// A flow_step carrying a loop-shaped value is itself
// loop-shaped, so match handlers and loop bodies can
// return chain results directly.
template <class U>
struct loop_shape<U, std::enable_if_t<is_flow_step_v<U>>> {
    using inner = loop_shape<typename U::value_type>;
    static constexpr bool shaped = inner::shaped;
    static constexpr bool has_ep = inner::has_ep;
    static constexpr bool has_r = inner::has_r;
    using ep_type = typename inner::ep_type;
    using r_type = typename inner::r_type;
};

template <class EP>
struct loop_shape<again_outcome<EP>> {
    static constexpr bool shaped = true;
    static constexpr bool has_ep = true;
    static constexpr bool has_r = false;
    using ep_type = EP;
    using r_type = void;
};

template <class R>
struct loop_shape<done_outcome<R>> {
    static constexpr bool shaped = true;
    static constexpr bool has_ep = false;
    static constexpr bool has_r = true;
    using ep_type = void;
    using r_type = R;
};

template <class EP, class R>
struct loop_shape<loop_outcome<EP, R>> {
    static constexpr bool shaped = true;
    static constexpr bool has_ep = true;
    static constexpr bool has_r = true;
    using ep_type = EP;
    using r_type = R;
};

template <class EP, class R>
struct loop_shape<result<loop_outcome<EP, R>>> {
    static constexpr bool shaped = true;
    static constexpr bool has_ep = true;
    static constexpr bool has_r = true;
    using ep_type = EP;
    using r_type = R;
};

template <>
struct loop_shape<error_info> {
    static constexpr bool shaped = true;
    static constexpr bool has_ep = false;
    static constexpr bool has_r = false;
    using ep_type = void;
    using r_type = void;
};

template <>
struct loop_shape<error> {
    static constexpr bool shaped = true;
    static constexpr bool has_ep = false;
    static constexpr bool has_r = false;
    using ep_type = void;
    using r_type = void;
};

struct loop_no_r {};

// Unification over a pack of handler return types: unified
// when every return is loop-shaped, at least one names the
// loop endpoint type, at least one names R, and every named
// endpoint type and R agrees. r_conflict when every return
// is loop-shaped, the endpoint type is named and agrees,
// but named R types disagree.
template <class... Us>
struct loop_unify;

template <>
struct loop_unify<> {
    static constexpr bool all_shaped = true;
    static constexpr bool has_ep = false;
    static constexpr bool has_r = false;
    static constexpr bool ep_conflict = false;
    static constexpr bool r_conflict = false;
    using ep_type = void;
    using r_type = loop_no_r;
};

template <class U, class... Rest>
struct loop_unify<U, Rest...> {
    using shape = loop_shape<std::decay_t<U>>;
    using rest = loop_unify<Rest...>;
    static constexpr bool all_shaped = shape::shaped && rest::all_shaped;
    static constexpr bool has_ep = shape::has_ep || rest::has_ep;
    static constexpr bool has_r = shape::has_r || rest::has_r;
    static constexpr bool ep_conflict =
        rest::ep_conflict ||
        (shape::has_ep && rest::has_ep &&
         !std::is_same_v<typename shape::ep_type, typename rest::ep_type>);
    static constexpr bool r_conflict =
        rest::r_conflict ||
        (shape::has_r && rest::has_r &&
         !std::is_same_v<typename shape::r_type, typename rest::r_type>);
    using ep_type = std::conditional_t<shape::has_ep, typename shape::ep_type,
                                       typename rest::ep_type>;
    using r_type = std::conditional_t<shape::has_r, typename shape::r_type,
                                      typename rest::r_type>;
};

template <class... Us>
inline constexpr bool loop_unified_v =
    loop_unify<Us...>::all_shaped && loop_unify<Us...>::has_ep &&
    loop_unify<Us...>::has_r && !loop_unify<Us...>::ep_conflict &&
    !loop_unify<Us...>::r_conflict;

template <class... Us>
inline constexpr bool loop_conflict_v =
    loop_unify<Us...>::all_shaped && loop_unify<Us...>::has_ep &&
    !loop_unify<Us...>::ep_conflict && loop_unify<Us...>::r_conflict;

template <class... Us>
using loop_unified_ep_t = typename loop_unify<Us...>::ep_type;

template <class... Us>
using loop_unified_r_t = typename loop_unify<Us...>::r_type;

}  // namespace detail
}  // namespace parley
