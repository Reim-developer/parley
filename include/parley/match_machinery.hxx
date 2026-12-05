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

}  // namespace detail

}  // namespace parley
