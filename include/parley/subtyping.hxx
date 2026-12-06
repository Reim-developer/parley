#pragma once

// Protocol subtyping.
//
// is_subtype_v<P, Q> holds when an endpoint of protocol P
// can be used where protocol Q is expected: P simulates Q
// against a peer behaving as dual_t<Q>. The rules are the
// Gay-Hole session subtyping rules adapted to parley's
// algebra and wire:
//
//   end <: end
//   send<T, C> <: send<U, D>
//       iff payload_subtype<T, U> and C <: D
//   recv<T, C> <: recv<U, D>
//       iff payload_subtype<U, T> and C <: D
//   select<PB...> <: select<QB...>
//       iff labels(P) is a subset of labels(Q) and
//           cont_P(L) <: cont_Q(L) for L in P
//   offer<PB...> <: offer<QB...>
//       iff labels(Q) is a subset of labels(P) and
//           cont_P(L) <: cont_Q(L) for L in Q
//   rec / var: coinductive. rec<L, B> is checked through
//       its unfolding; a state pair already under check is
//       assumed to hold.
//
// Internal choice narrows (the subtype chooses among fewer
// labels; the peer's offer handles all of them); external
// choice widens (the subtype handles every label the peer
// may choose). seq<...> participates through its expansion.
//
// payload_subtype<T, U> is a wire relation: every encoding
// of T decodes successfully as U. The default is type
// identity. Built-in wire-safe pairs:
//
//   bool -> uint8_t              bool encodes as 0/1 and
//                                uint8_t decodes any byte
//   enum E -> underlying_type_t<E>
//                                identical encoding
//   underlying_type_t<E> -> enum E
//                                the enum codec accepts
//                                any underlying value, so
//                                every underlying encoding
//                                decodes as E
//
// Encodings that are bit-identical but reinterpret values
// (int32_t/uint32_t) and encodings whose value sets differ
// in intent (std::string / std::vector<uint8_t>) are not
// wire subtypes by default. A user specialization of
// payload_subtype asserts the wire property for a pair;
// the library cannot verify user specializations.
//
// wire_compatible_v<P, Q> strengthens is_subtype_v with
// branch index alignment. Branch selections travel as
// positional indices, so traffic already produced under P
// is interpretable as Q traffic only when shared labels
// carry the same index in both choices. Mid-protocol
// coercion (endpoint::coerce) requires wire_compatible;
// session-start coercion through the handshake requires
// only is_subtype, because every index on the wire is
// then Q's.
//
// assert_subtype<P, Q>() and assert_wire_compatible<P, Q>()
// turn a failed check into one curated static_assert per
// failure class; the failing subterms and label appear in
// the instantiation context. subtype_result_t<P, Q>
// exposes the failure record (kind, subterms, label) for
// programmatic use.

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <parley/protocol.hxx>

namespace parley {

// --- payload wire-subtyping ----------------------------------------

template <class T, class U, class Enable = void>
struct payload_subtype : std::is_same<T, U> {};

template <>
struct payload_subtype<bool, std::uint8_t> : std::true_type {};

template <class E>
struct payload_subtype<
    E, std::underlying_type_t<E>,
    std::enable_if_t<std::is_enum_v<E> &&
                     !std::is_same_v<E, std::underlying_type_t<E>>>>
    : std::true_type {};

// The enum codec accepts any underlying value on decode,
// so the reverse direction holds as well: an enum and
// its underlying type are mutual wire subtypes.
template <class E>
struct payload_subtype<
    std::underlying_type_t<E>, E,
    std::enable_if_t<std::is_enum_v<E> &&
                     !std::is_same_v<E, std::underlying_type_t<E>>>>
    : std::true_type {};

template <class T, class U>
inline constexpr bool payload_subtype_v = payload_subtype<T, U>::value;

// --- subtype check records ----------------------------------------
//
// subtype_result_t<P, Q> (below) yields subtype_success
// when the check holds, or subtype_failure<Kind, P, Q,
// Label> naming the failure class, the failing
// subterms, and the branch label involved where one
// applies.

enum class subtype_fail_kind {
    none,
    head_mismatch,
    payload_mismatch,
    select_extra_label,
    offer_missing_label,
    index_mismatch,
    depth_exceeded,
};

struct subtype_success {
    static constexpr subtype_fail_kind kind = subtype_fail_kind::none;
};

template <subtype_fail_kind Kind, class P, class Q, class Label = void>
struct subtype_failure {
    static constexpr subtype_fail_kind kind = Kind;
    using lhs = P;
    using rhs = Q;
    using label = Label;
};

namespace detail {

// --- small type-list helpers (struct recursion only) ---------------

template <class... Ts>
struct subtype_list {};

template <class P, class Q>
struct subtype_pair {};

template <class Pair, class List>
struct list_contains;

template <class Pair>
struct list_contains<Pair, subtype_list<>> : std::false_type {};

template <class Pair, class H, class... Rest>
struct list_contains<Pair, subtype_list<H, Rest...>>
    : std::bool_constant<std::is_same_v<Pair, H> ||
                         list_contains<Pair, subtype_list<Rest...>>::value> {};

template <class List>
struct list_size;

template <class... Ts>
struct list_size<subtype_list<Ts...>>
    : std::integral_constant<std::size_t, sizeof...(Ts)> {};

template <class H, class List>
struct list_cons;

template <class H, class... Ts>
struct list_cons<H, subtype_list<Ts...>> {
    using type = subtype_list<H, Ts...>;
};

template <class R>
inline constexpr bool subtype_ok_v = R::kind == subtype_fail_kind::none;

// --- the check -------------------------------------------------------
//
// All recursion goes through dispatch structs specialized on
// the guard condition. std::conditional_t names (and
// therefore instantiates) the recursive branch even when the
// guard selects the other side, which defeats the coinductive
// assumption check and recurses past the template-depth
// limit.

template <class P, class Q, class Assumed, bool Wire>
struct subtype_impl;

template <bool PayloadOk, class C, class D, class P, class Q,
          class Assumed, bool Wire>
struct send_step;

template <class C, class D, class P, class Q, class Assumed, bool Wire>
struct send_step<true, C, D, P, Q, Assumed, Wire> {
    using type = typename subtype_impl<C, D, Assumed, Wire>::type;
};

template <class C, class D, class P, class Q, class Assumed, bool Wire>
struct send_step<false, C, D, P, Q, Assumed, Wire> {
    using type = subtype_failure<subtype_fail_kind::payload_mismatch, P, Q>;
};

template <class PH, class QH, class P, class Q, class Assumed, bool Wire>
struct subtype_heads {
    using type = subtype_failure<subtype_fail_kind::head_mismatch, P, Q>;
};

template <class P, class Q, class Assumed, bool Wire>
struct subtype_heads<end, end, P, Q, Assumed, Wire> {
    using type = subtype_success;
};

template <class T, class C, class U, class D, class P, class Q,
          class Assumed, bool Wire>
struct subtype_heads<send<T, C>, send<U, D>, P, Q, Assumed, Wire> {
    using type = typename send_step<payload_subtype_v<T, U>, C, D, P, Q,
                                    Assumed, Wire>::type;
};

template <class T, class C, class U, class D, class P, class Q,
          class Assumed, bool Wire>
struct subtype_heads<recv<T, C>, recv<U, D>, P, Q, Assumed, Wire> {
    using type = typename send_step<payload_subtype_v<U, T>, C, D, P, Q,
                                    Assumed, Wire>::type;
};

// select: every P branch must exist in Q (same index under
// Wire), continuations pairwise subtypes.
template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... PB>
struct select_check {
    using type = subtype_success;
};

template <bool Present, bool IndexOk, class PHead, class QHead, class P,
          class Q, class Assumed, bool Wire, class L, class C,
          class... Rest>
struct select_branch_step;

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct select_branch_step<false, true, PHead, QHead, P, Q, Assumed, Wire,
                          L, C, Rest...> {
    using type =
        subtype_failure<subtype_fail_kind::select_extra_label, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct select_branch_step<false, false, PHead, QHead, P, Q, Assumed, Wire,
                          L, C, Rest...> {
    using type =
        subtype_failure<subtype_fail_kind::select_extra_label, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct select_branch_step<true, false, PHead, QHead, P, Q, Assumed, Wire,
                          L, C, Rest...> {
    using type =
        subtype_failure<subtype_fail_kind::index_mismatch, P, Q, L>;
};

template <bool ContOk, class ContResult, class PHead, class QHead,
          class P, class Q, class Assumed, bool Wire, class... Rest>
struct select_rest_step;

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct select_rest_step<true, ContResult, PHead, QHead, P, Q, Assumed,
                        Wire, Rest...> {
    using type = typename select_check<PHead, QHead, P, Q, Assumed, Wire,
                                       Rest...>::type;
};

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct select_rest_step<false, ContResult, PHead, QHead, P, Q, Assumed,
                        Wire, Rest...> {
    using type = ContResult;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct select_branch_step<true, true, PHead, QHead, P, Q, Assumed, Wire,
                          L, C, Rest...> {
    using cont_result = typename subtype_impl<
        C, typename branch_cont_of<QHead, L>::type, Assumed, Wire>::type;
    using type = typename select_rest_step<subtype_ok_v<cont_result>,
                                           cont_result, PHead, QHead, P, Q,
                                           Assumed, Wire, Rest...>::type;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct select_check<PHead, QHead, P, Q, Assumed, Wire, branch<L, C>,
                    Rest...> {
    static constexpr std::size_t q_index = branch_index<QHead, L>::value;
    static constexpr std::size_t p_index = branch_index<PHead, L>::value;
    static constexpr bool present = q_index != static_cast<std::size_t>(-1);
    static constexpr bool index_ok = !Wire || p_index == q_index;

    using type = typename select_branch_step<present, index_ok, PHead,
                                             QHead, P, Q, Assumed, Wire, L,
                                             C, Rest...>::type;
};

template <class... PB, class... QB, class P, class Q, class Assumed,
          bool Wire>
struct subtype_heads<select<PB...>, select<QB...>, P, Q, Assumed, Wire> {
    using type = typename select_check<select<PB...>, select<QB...>, P, Q,
                                       Assumed, Wire, PB...>::type;
};

// offer: every Q branch must exist in P (same index under
// Wire), continuations pairwise subtypes.
template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... QB>
struct offer_check {
    using type = subtype_success;
};

template <bool Present, bool IndexOk, class PHead, class QHead, class P,
          class Q, class Assumed, bool Wire, class L, class C,
          class... Rest>
struct offer_branch_step;

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct offer_branch_step<false, true, PHead, QHead, P, Q, Assumed, Wire,
                         L, C, Rest...> {
    using type =
        subtype_failure<subtype_fail_kind::offer_missing_label, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct offer_branch_step<false, false, PHead, QHead, P, Q, Assumed, Wire,
                         L, C, Rest...> {
    using type =
        subtype_failure<subtype_fail_kind::offer_missing_label, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct offer_branch_step<true, false, PHead, QHead, P, Q, Assumed, Wire,
                         L, C, Rest...> {
    using type =
        subtype_failure<subtype_fail_kind::index_mismatch, P, Q, L>;
};

template <bool ContOk, class ContResult, class PHead, class QHead, class P,
          class Q, class Assumed, bool Wire, class... Rest>
struct offer_rest_step;

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct offer_rest_step<true, ContResult, PHead, QHead, P, Q, Assumed, Wire,
                       Rest...> {
    using type = typename offer_check<PHead, QHead, P, Q, Assumed, Wire,
                                      Rest...>::type;
};

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct offer_rest_step<false, ContResult, PHead, QHead, P, Q, Assumed,
                       Wire, Rest...> {
    using type = ContResult;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct offer_branch_step<true, true, PHead, QHead, P, Q, Assumed, Wire,
                         L, C, Rest...> {
    using cont_result = typename subtype_impl<
        typename branch_cont_of<PHead, L>::type, C, Assumed, Wire>::type;
    using type = typename offer_rest_step<subtype_ok_v<cont_result>,
                                          cont_result, PHead, QHead, P, Q,
                                          Assumed, Wire, Rest...>::type;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct offer_check<PHead, QHead, P, Q, Assumed, Wire, branch<L, C>,
                   Rest...> {
    static constexpr std::size_t p_index = branch_index<PHead, L>::value;
    static constexpr std::size_t q_index = branch_index<QHead, L>::value;
    static constexpr bool present = p_index != static_cast<std::size_t>(-1);
    static constexpr bool index_ok = !Wire || p_index == q_index;

    using type = typename offer_branch_step<present, index_ok, PHead,
                                            QHead, P, Q, Assumed, Wire, L,
                                            C, Rest...>::type;
};

template <class... PB, class... QB, class P, class Q, class Assumed,
          bool Wire>
struct subtype_heads<offer<PB...>, offer<QB...>, P, Q, Assumed, Wire> {
    using type = typename offer_check<offer<PB...>, offer<QB...>, P, Q,
                                      Assumed, Wire, QB...>::type;
};

template <bool AssumedHit, bool TooDeep, class P, class Q, class Assumed,
          bool Wire>
struct subtype_step;

template <class P, class Q, class Assumed, bool Wire>
struct subtype_step<true, true, P, Q, Assumed, Wire> {
    using type = subtype_success;
};

template <class P, class Q, class Assumed, bool Wire>
struct subtype_step<true, false, P, Q, Assumed, Wire> {
    using type = subtype_success;
};

template <class P, class Q, class Assumed, bool Wire>
struct subtype_step<false, true, P, Q, Assumed, Wire> {
    using type = subtype_failure<subtype_fail_kind::depth_exceeded, P, Q>;
};

template <class P, class Q, class Assumed, bool Wire>
struct subtype_step<false, false, P, Q, Assumed, Wire> {
    using assumed_next = typename list_cons<subtype_pair<P, Q>, Assumed>::type;
    using type = typename subtype_heads<head_t<P>, head_t<Q>, P, Q,
                                        assumed_next, Wire>::type;
};

template <class P, class Q, class Assumed, bool Wire>
struct subtype_impl {
    static constexpr bool assumed =
        list_contains<subtype_pair<P, Q>, Assumed>::value;
    // The budget bounds assumed state pairs. It sits
    // below typical compiler template-depth limits so
    // an over-deep check reports this diagnostic
    // instead of a compiler instantiation-depth error.
    static constexpr bool too_deep = list_size<Assumed>::value > 128;
    using type =
        typename subtype_step<assumed, too_deep, P, Q, Assumed, Wire>::type;
};

}  // namespace detail

template <class P, class Q>
struct is_subtype
    : std::bool_constant<detail::subtype_ok_v<
          typename detail::subtype_impl<P, Q, detail::subtype_list<>,
                                        false>::type>> {};

template <class P, class Q>
inline constexpr bool is_subtype_v = is_subtype<P, Q>::value;

// The failure record of the subtype check: subtype_success
// when is_subtype_v<P, Q> holds, otherwise a
// subtype_failure naming the failure class, the
// failing subterms, and the branch label where applicable.
template <class P, class Q>
using subtype_result_t =
    typename detail::subtype_impl<P, Q, detail::subtype_list<>, false>::type;

template <class P, class Q>
struct wire_compatible
    : std::bool_constant<detail::subtype_ok_v<
          typename detail::subtype_impl<P, Q, detail::subtype_list<>,
                                        true>::type>> {};

template <class P, class Q>
inline constexpr bool wire_compatible_v = wire_compatible<P, Q>::value;

// Curated diagnostics: exactly one assert fires per failure
// class; the failing subterms and label appear in the
// instantiation context of subtype_result_t<P, Q>.
template <class P, class Q>
constexpr void assert_subtype() {
    using R = subtype_result_t<P, Q>;
    static_assert(
        R::kind != subtype_fail_kind::head_mismatch,
        "parley: protocol is not a subtype: operation mismatch "
        "(the protocols expect different operations here: "
        "send/recv/select/offer/end)");
    static_assert(
        R::kind != subtype_fail_kind::payload_mismatch,
        "parley: protocol is not a subtype: message payload types "
        "are not wire-compatible (payload_subtype does not hold)");
    static_assert(
        R::kind != subtype_fail_kind::select_extra_label,
        "parley: protocol is not a subtype: a select branch label "
        "is not offered by the supertype (select may only narrow); "
        "adding a branch to the choosing side is a generation "
        "change: serve both generations with "
        "negotiated_handshake");
    static_assert(
        R::kind != subtype_fail_kind::offer_missing_label,
        "parley: protocol is not a subtype: an offer branch "
        "required by the supertype is missing (offer may only "
        "widen); removing a branch from the offering side is a "
        "generation change: serve both generations with "
        "negotiated_handshake");
    static_assert(
        R::kind != subtype_fail_kind::depth_exceeded,
        "parley: subtype check exceeded its depth budget; the "
        "protocol recursion may be unguarded");
}

template <class P, class Q>
constexpr void assert_wire_compatible() {
    assert_subtype<P, Q>();
    using R =
        typename detail::subtype_impl<P, Q, detail::subtype_list<>, true>::type;
    static_assert(
        R::kind != subtype_fail_kind::index_mismatch,
        "parley: protocols are subtypes but not wire-compatible: "
        "a shared branch label carries different positional "
        "indices; coerce at session start (handshake) instead of "
        "mid-protocol");
}

#if defined(__cpp_concepts) && __cpp_concepts >= 201907L
// C++20 enhancement layer, mirroring the traits above.
template <class P, class Q>
concept subtype_of = is_subtype_v<P, Q>;

template <class P, class Q>
concept wire_compatible_with = wire_compatible_v<P, Q>;
#endif

}  // namespace parley
