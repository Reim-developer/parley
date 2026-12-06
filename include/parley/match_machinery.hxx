#pragma once

// Shared offer and match machinery for the synchronous
// and asynchronous endpoints: construction of offer
// variants from a branch pack, and the match traits
// that check handler coverage and unify handler
// returns. The machinery is generic over the endpoint
// family through small policy types, so the binary,
// multiparty, and async endpoints share one
// implementation.

#include <cstddef>
#include <cstdlib>
#include <type_traits>
#include <variant>

#include <parley/outcome.hxx>
#include <parley/result.hxx>

namespace parley {

namespace detail {

template <class T0, class... Rest>
struct first_of {
    using type = T0;
};

// Offer variant construction, generic over the
// alternative policy AltOf: AltOf::type<B> is the
// alternative type for branch B, and
// AltOf::make<B>(state) builds that alternative from
// the session state.
template <class AltOf, class... B>
struct offer_variant_of {
    using type = std::variant<typename AltOf::template type<B>...>;
};

template <class AltOf, class Variant, class State, class... B>
struct offer_maker_of;

template <class AltOf, class Variant, class State, class B0,
          class... Rest>
struct offer_maker_of<AltOf, Variant, State, B0, Rest...> {
    static Variant make(std::size_t index, State&& state) {
        if (index == 0) {
            return Variant{AltOf::template make<B0>(std::move(state))};
        }
        return offer_maker_of<AltOf, Variant, State, Rest...>::make(
            index - 1, std::move(state));
    }
};

template <class AltOf, class Variant, class State>
struct offer_maker_of<AltOf, Variant, State> {
    static Variant make(std::size_t, State&&) {
        // Unreachable: offer() validates the index first.
        std::abort();
    }
};


// match() support: every branch must be handled, all
// handlers must agree on the return type.
// invoke_result_t on a non-callable branch is a hard
// error on some compilers, which would bury the curated
// static_asserts in match(); safe_invoke_result yields
// void instead so the asserts are the diagnostic.
template <class V, class A, class = void>
struct safe_invoke_result {
    using type = void;
};

template <class V, class A>
struct safe_invoke_result<V, A, std::void_t<detail::call_result_t<V, A>>> {
    using type = detail::call_result_t<V, A>;
};

template <class V, class A>
using safe_invoke_result_t = typename safe_invoke_result<V, A>::type;

// match() flattens handlers returning result<U>: the
// match itself returns result<U> and handler errors
// propagate.
template <class T>
struct result_value {
    using type = T;
    static constexpr bool is_result = false;
};

template <class U>
struct result_value<result<U>> {
    using type = U;
    static constexpr bool is_result = true;
};

// Handler return-type policies for match_traits_of:
// ReturnOf::type<V, A> is the return type of calling
// the visitor with alternative A, after any transform
// the endpoint family applies (the async endpoints
// unwrap task<U> to U).
struct invoke_return {
    template <class V, class A>
    using type = safe_invoke_result_t<V&, A&&>;
};

// Match traits for a non-offer head: harmless constants
// so the head-kind static_assert is the diagnostic.
template <class DefaultEP, bool AllInvocable>
struct match_fallback {
    using return_type = void;
    using value_type = void;
    static constexpr bool flatten = false;
    static constexpr bool all_invocable = AllInvocable;
    static constexpr bool uniform_return = true;
    static constexpr bool loop_unified = false;
    static constexpr bool loop_conflict = false;
    using loop_ep = DefaultEP;
    using loop_r = void;
    static constexpr bool is_offer = false;
};

// Match traits over a pack of offer alternatives:
// handler coverage, return-type uniformity, and
// loop-outcome unification. When every handler returns
// a loop-shaped value (again/done/loop_outcome/result
// of one/error) and the named result types agree,
// match returns result<loop_outcome<EP, R>>.
template <class Visitor, class ReturnOf, class DefaultEP, class... Alt>
struct match_traits_of {
    using first_alt = typename first_of<Alt...>::type;
    using return_type =
        typename ReturnOf::template type<Visitor, first_alt>;

    using unify = loop_unify<typename ReturnOf::template type<Visitor,
                                                               Alt>...>;
    static constexpr bool loop_unified =
        unify::all_shaped && unify::has_ep && unify::has_r &&
        !unify::ep_conflict && !unify::r_conflict;
    static constexpr bool loop_conflict =
        unify::all_shaped && !unify::ep_conflict && unify::r_conflict;
    using loop_ep = std::conditional_t<unify::has_ep,
                                       typename unify::ep_type, DefaultEP>;
    using loop_r = typename unify::r_type;

    static constexpr bool all_invocable =
        (std::is_invocable_v<Visitor&, Alt&&> && ...);

    // When coverage fails but the handlers present are
    // loop-shaped, keep the loop_outcome return shape so
    // the coverage diagnostic is not buried under a
    // loop-shape cascade from an enclosing loop().
    static constexpr bool coverage_fallback =
        !all_invocable && loop_shape<return_type>::shaped;

    using value_type = std::conditional_t<
        loop_unified || loop_conflict || coverage_fallback,
        loop_outcome<loop_ep, loop_r>,
        typename result_value<return_type>::type>;
    static constexpr bool flatten =
        loop_unified || result_value<return_type>::is_result;

    static constexpr bool uniform_return =
        !all_invocable ||
        (std::is_same_v<return_type,
                        typename ReturnOf::template type<Visitor, Alt>> &&
         ...);

    static constexpr bool is_offer = true;
};

template <class Visitor, class ReturnOf, class DefaultEP>
struct match_traits_of<Visitor, ReturnOf, DefaultEP>
    : match_fallback<DefaultEP, false> {};

// Synchronous match dispatch: checks the traits, then
// visits the offered variant. Guarded so a missing or
// non-uniform handler reports only the curated asserts
// above, without cascading into std::visit
// instantiation errors.
template <class Traits, class Variant, class Visitor>
result<typename Traits::value_type> match_run(
    result<Variant>&& offered_r, Visitor& visitor) {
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
    if (!offered_r) return offered_r.error_info();
    if constexpr (Traits::all_invocable &&
                  (Traits::uniform_return || Traits::loop_unified) &&
                  !Traits::loop_conflict && Traits::is_offer) {
        if constexpr (Traits::loop_unified) {
            return std::visit(
                [&](auto&& alt) {
                    return to_loop_result<typename Traits::loop_ep,
                                          typename Traits::loop_r>(
                        visitor(std::move(alt)));
                },
                std::move(offered_r).value());
        } else if constexpr (std::is_void_v<typename Traits::return_type>) {
            std::visit([&](auto&& alt) { visitor(std::move(alt)); },
                       std::move(offered_r).value());
            return {};
        } else if constexpr (Traits::flatten) {
            auto inner = std::visit(
                [&](auto&& alt) { return visitor(std::move(alt)); },
                std::move(offered_r).value());
            if (!inner) return inner.error_info();
            if constexpr (std::is_void_v<typename Traits::value_type>) {
                return {};
            } else {
                return std::move(inner).value();
            }
        } else {
            return std::visit(
                [&](auto&& alt) { return visitor(std::move(alt)); },
                std::move(offered_r).value());
        }
    } else {
        return error::invalid_state;
    }
}

}  // namespace detail

}  // namespace parley
