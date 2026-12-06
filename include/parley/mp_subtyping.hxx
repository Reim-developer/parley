#pragma once

// Multiparty protocol subtyping.
//
// mp_is_subtype_v<G2, G> holds when G2 refines G: an
// endpoint running G2 can take the place of a G endpoint
// in a session whose other roles behave as G prescribes.
// The relation requires:
//
//   - identical roles lists (same roles, same order);
//   - identical interaction mapping: the set of
//     (sender, receiver) message pairs and the set of
//     (selector, label) choice pairs agree;
//   - for every role R, the local projection of G2 is a
//     local subtype of the projection of G:
//     lis_subtype_v<project_t<G2, R>, project_t<G, R>>.
//
// Local subtyping extends the binary Gay-Hole rules with
// role-checked heads:
//
//   lend <: lend
//   lsend<To, T, C> <: lsend<To, U, D>
//       iff payload_subtype<T, U> and C <: D
//   lrecv<From, T, C> <: lrecv<From, U, D>
//       iff payload_subtype<U, T> and C <: D
//   lselect<Rc, B...> <: lselect<Rc, B'...>
//       iff labels(B) is a subset of labels(B'),
//           continuations are pairwise subtypes, and the
//           Recipients lists are identical
//   loffer<F, B...> <: loffer<F, B'...>
//       iff labels(B') is a subset of labels(B) and
//           continuations are pairwise subtypes
//   lrec / lvar: coinductive, as in the binary check.
//
// The Recipients equality condition is required for
// soundness: a selection frame must reach exactly the
// roles whose local protocol branches on it. Notifying a
// role with no offer at that point delivers the frame
// into a message slot; failing to notify a role waiting
// on an offer deadlocks the session.
//
// Boundary of the relation: branch width changes at an
// observed choice point are not refinements. Adding a
// branch to a global choice widens the selector's
// lselect at the same time as it widens every
// recipient's loffer; removing a branch narrows the
// recipients' offers. Every branch of a global choice is
// observed by its selector, so no width change satisfies
// the per-role condition. Expressible refinements are
// wire-equivalent payload refinements (a gmsg payload is
// shared by both projections, so payload evolution
// requires payload_subtype in both directions),
// continuation refinements inside branches, recursion
// refinements, and changes that projection merge absorbs
// identically for every role. Width evolution is served
// by negotiated generations (mp_handshake.hxx), not by
// this relation.
//
// mp_wire_compatible_v<G2, G> strengthens the check with
// branch index alignment at every lselect/loffer, as in
// the binary wire_compatible. Native mixed-generation
// sessions (a G2 endpoint running its own local protocol
// against G peers) require wire compatibility, because
// selection indices cross generations on the wire.
// Session-start coercion (mp_endpoint::coerce) requires
// only mp_is_subtype: after coercion every index on the
// wire is G's.
//
// mp_subtype_result<G2, G> exposes the failure record:
// kind, the first failing role, and that role's local
// failure record. assert_mp_subtype<G2, G>() and
// assert_mp_wire_compatible<G2, G>() turn a failed check
// into curated static_asserts; the interaction mapping
// is reported first, then per-role failures with the
// role and the local failure record in the instantiation
// context. The checks are total: non-global arguments,
// unprojectable protocols, and malformed local protocols
// produce failure records, not instantiation errors.

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <parley/global.hxx>
#include <parley/local.hxx>
#include <parley/projection.hxx>
#include <parley/subtyping.hxx>

namespace parley {

// --- local subtype records -------------------------------------------

enum class lsubtype_fail_kind {
    none,
    head_mismatch,
    role_mismatch,
    payload_mismatch,
    select_width_mismatch,
    offer_width_mismatch,
    recipients_mismatch,
    index_mismatch,
    var_mismatch,
    depth_exceeded,
};

struct lsubtype_success {
    static constexpr lsubtype_fail_kind kind = lsubtype_fail_kind::none;
};

template <lsubtype_fail_kind Kind, class P, class Q, class Label = void>
struct lsubtype_failure {
    static constexpr lsubtype_fail_kind kind = Kind;
    using lhs = P;
    using rhs = Q;
    using label = Label;
};

namespace detail {

template <class R>
inline constexpr bool lsubtype_ok_v = R::kind == lsubtype_fail_kind::none;

template <class P, class Q, class Assumed, bool Wire>
struct lsubtype_impl;

template <bool PayloadOk, class C, class D, class P, class Q,
          class Assumed, bool Wire>
struct lsend_step;

template <class C, class D, class P, class Q, class Assumed, bool Wire>
struct lsend_step<true, C, D, P, Q, Assumed, Wire> {
    using type = typename lsubtype_impl<C, D, Assumed, Wire>::type;
};

template <class C, class D, class P, class Q, class Assumed, bool Wire>
struct lsend_step<false, C, D, P, Q, Assumed, Wire> {
    using type =
        lsubtype_failure<lsubtype_fail_kind::payload_mismatch, P, Q>;
};

template <bool RoleOk, class T, class C, class U, class D, class P,
          class Q, class Assumed, bool Wire, bool IsSend>
struct lmsg_step;

template <class T, class C, class U, class D, class P, class Q,
          class Assumed, bool Wire>
struct lmsg_step<true, T, C, U, D, P, Q, Assumed, Wire, true> {
    using type = typename lsend_step<payload_subtype_v<T, U>, C, D, P, Q,
                                     Assumed, Wire>::type;
};

template <class T, class C, class U, class D, class P, class Q,
          class Assumed, bool Wire>
struct lmsg_step<true, T, C, U, D, P, Q, Assumed, Wire, false> {
    using type = typename lsend_step<payload_subtype_v<U, T>, C, D, P, Q,
                                     Assumed, Wire>::type;
};

template <class T, class C, class U, class D, class P, class Q,
          class Assumed, bool Wire, bool IsSend>
struct lmsg_step<false, T, C, U, D, P, Q, Assumed, Wire, IsSend> {
    using type =
        lsubtype_failure<lsubtype_fail_kind::role_mismatch, P, Q>;
};

template <class PH, class QH, class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads {
    using type = lsubtype_failure<lsubtype_fail_kind::head_mismatch, P, Q>;
};

template <class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads<lend, lend, P, Q, Assumed, Wire> {
    using type = lsubtype_success;
};

// A bare lvar head reaches the check only through an
// invalid local protocol (a bound variable is substituted
// by unfolding). Identical variables match; any other
// pairing is a variable mismatch.
template <class L, class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads<lvar<L>, lvar<L>, P, Q, Assumed, Wire> {
    using type = lsubtype_success;
};

template <class L1, class L2, class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads<lvar<L1>, lvar<L2>, P, Q, Assumed, Wire> {
    using type = lsubtype_failure<lsubtype_fail_kind::var_mismatch, P, Q>;
};

template <class L, class QH, class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads<lvar<L>, QH, P, Q, Assumed, Wire> {
    using type = lsubtype_failure<lsubtype_fail_kind::var_mismatch, P, Q>;
};

template <class PH, class L, class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads<PH, lvar<L>, P, Q, Assumed, Wire> {
    using type = lsubtype_failure<lsubtype_fail_kind::var_mismatch, P, Q>;
};

template <class To, class T, class C, class To2, class U, class D,
          class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads<lsend<To, T, C>, lsend<To2, U, D>, P, Q, Assumed,
                      Wire> {
    using type = typename lmsg_step<std::is_same_v<To, To2>, T, C, U, D, P,
                                    Q, Assumed, Wire, true>::type;
};

template <class From, class T, class C, class From2, class U, class D,
          class P, class Q, class Assumed, bool Wire>
struct lsubtype_heads<lrecv<From, T, C>, lrecv<From2, U, D>, P, Q,
                      Assumed, Wire> {
    using type = typename lmsg_step<std::is_same_v<From, From2>, T, C, U,
                                    D, P, Q, Assumed, Wire, false>::type;
};

// lselect: recipients identical, every P branch in Q
// (same index under Wire), continuations pairwise.
template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... PB>
struct lselect_check {
    using type = lsubtype_success;
};

template <bool Present, bool IndexOk, class PHead, class QHead, class P,
          class Q, class Assumed, bool Wire, class L, class C,
          class... Rest>
struct lselect_branch_step;

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct lselect_branch_step<false, true, PHead, QHead, P, Q, Assumed, Wire,
                           L, C, Rest...> {
    using type = lsubtype_failure<
        lsubtype_fail_kind::select_width_mismatch, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct lselect_branch_step<false, false, PHead, QHead, P, Q, Assumed,
                           Wire, L, C, Rest...> {
    using type = lsubtype_failure<
        lsubtype_fail_kind::select_width_mismatch, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct lselect_branch_step<true, false, PHead, QHead, P, Q, Assumed,
                           Wire, L, C, Rest...> {
    using type =
        lsubtype_failure<lsubtype_fail_kind::index_mismatch, P, Q, L>;
};

template <bool ContOk, class ContResult, class PHead, class QHead,
          class P, class Q, class Assumed, bool Wire, class... Rest>
struct lselect_rest_step;

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct lselect_rest_step<true, ContResult, PHead, QHead, P, Q, Assumed,
                         Wire, Rest...> {
    using type = typename lselect_check<PHead, QHead, P, Q, Assumed, Wire,
                                        Rest...>::type;
};

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct lselect_rest_step<false, ContResult, PHead, QHead, P, Q, Assumed,
                         Wire, Rest...> {
    using type = ContResult;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct lselect_branch_step<true, true, PHead, QHead, P, Q, Assumed, Wire,
                           L, C, Rest...> {
    using cont_result = typename lsubtype_impl<
        C, typename lbranch_cont<QHead, L>::type, Assumed, Wire>::type;
    using type = typename lselect_rest_step<lsubtype_ok_v<cont_result>,
                                            cont_result, PHead, QHead, P,
                                            Q, Assumed, Wire,
                                            Rest...>::type;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct lselect_check<PHead, QHead, P, Q, Assumed, Wire, lbranch<L, C>,
                     Rest...> {
    static constexpr std::size_t q_index =
        lbranch_index<QHead, L>::value;
    static constexpr std::size_t p_index =
        lbranch_index<PHead, L>::value;
    static constexpr bool present = q_index != static_cast<std::size_t>(-1);
    static constexpr bool index_ok = !Wire || p_index == q_index;

    using type = typename lselect_branch_step<present, index_ok, PHead,
                                              QHead, P, Q, Assumed, Wire,
                                              L, C, Rest...>::type;
};

template <bool RecipientsOk, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... PB>
struct lselect_recipients_step;

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... PB>
struct lselect_recipients_step<true, PHead, QHead, P, Q, Assumed, Wire,
                               PB...> {
    using type = typename lselect_check<PHead, QHead, P, Q, Assumed, Wire,
                                        PB...>::type;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... PB>
struct lselect_recipients_step<false, PHead, QHead, P, Q, Assumed, Wire,
                               PB...> {
    using type =
        lsubtype_failure<lsubtype_fail_kind::recipients_mismatch, P, Q>;
};

template <class Rc, class... PB, class Rc2, class... QB, class P, class Q,
          class Assumed, bool Wire>
struct lsubtype_heads<lselect<Rc, PB...>, lselect<Rc2, QB...>, P, Q,
                      Assumed, Wire> {
    using type = typename lselect_recipients_step<
        std::is_same_v<Rc, Rc2>, lselect<Rc, PB...>, lselect<Rc2, QB...>,
        P, Q, Assumed, Wire, PB...>::type;
};

// loffer: selector identical, every Q branch in P (same
// index under Wire), continuations pairwise.
template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... QB>
struct loffer_check {
    using type = lsubtype_success;
};

template <bool Present, bool IndexOk, class PHead, class QHead, class P,
          class Q, class Assumed, bool Wire, class L, class C,
          class... Rest>
struct loffer_branch_step;

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct loffer_branch_step<false, true, PHead, QHead, P, Q, Assumed, Wire,
                          L, C, Rest...> {
    using type = lsubtype_failure<
        lsubtype_fail_kind::offer_width_mismatch, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct loffer_branch_step<false, false, PHead, QHead, P, Q, Assumed,
                          Wire, L, C, Rest...> {
    using type = lsubtype_failure<
        lsubtype_fail_kind::offer_width_mismatch, P, Q, L>;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct loffer_branch_step<true, false, PHead, QHead, P, Q, Assumed, Wire,
                          L, C, Rest...> {
    using type =
        lsubtype_failure<lsubtype_fail_kind::index_mismatch, P, Q, L>;
};

template <bool ContOk, class ContResult, class PHead, class QHead,
          class P, class Q, class Assumed, bool Wire, class... Rest>
struct loffer_rest_step;

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct loffer_rest_step<true, ContResult, PHead, QHead, P, Q, Assumed,
                        Wire, Rest...> {
    using type = typename loffer_check<PHead, QHead, P, Q, Assumed, Wire,
                                       Rest...>::type;
};

template <class ContResult, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... Rest>
struct loffer_rest_step<false, ContResult, PHead, QHead, P, Q, Assumed,
                        Wire, Rest...> {
    using type = ContResult;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct loffer_branch_step<true, true, PHead, QHead, P, Q, Assumed, Wire,
                          L, C, Rest...> {
    using cont_result = typename lsubtype_impl<
        typename lbranch_cont<PHead, L>::type, C, Assumed, Wire>::type;
    using type = typename loffer_rest_step<lsubtype_ok_v<cont_result>,
                                           cont_result, PHead, QHead, P,
                                           Q, Assumed, Wire,
                                           Rest...>::type;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class L, class C, class... Rest>
struct loffer_check<PHead, QHead, P, Q, Assumed, Wire, lbranch<L, C>,
                    Rest...> {
    static constexpr std::size_t p_index =
        lbranch_index<PHead, L>::value;
    static constexpr std::size_t q_index =
        lbranch_index<QHead, L>::value;
    static constexpr bool present = p_index != static_cast<std::size_t>(-1);
    static constexpr bool index_ok = !Wire || p_index == q_index;

    using type = typename loffer_branch_step<present, index_ok, PHead,
                                             QHead, P, Q, Assumed, Wire, L,
                                             C, Rest...>::type;
};

template <bool SelectorOk, class PHead, class QHead, class P, class Q,
          class Assumed, bool Wire, class... QB>
struct loffer_selector_step;

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... QB>
struct loffer_selector_step<true, PHead, QHead, P, Q, Assumed, Wire,
                            QB...> {
    using type = typename loffer_check<PHead, QHead, P, Q, Assumed, Wire,
                                       QB...>::type;
};

template <class PHead, class QHead, class P, class Q, class Assumed,
          bool Wire, class... QB>
struct loffer_selector_step<false, PHead, QHead, P, Q, Assumed, Wire,
                            QB...> {
    using type =
        lsubtype_failure<lsubtype_fail_kind::role_mismatch, P, Q>;
};

template <class F, class... PB, class F2, class... QB, class P, class Q,
          class Assumed, bool Wire>
struct lsubtype_heads<loffer<F, PB...>, loffer<F2, QB...>, P, Q, Assumed,
                      Wire> {
    using type = typename loffer_selector_step<
        std::is_same_v<F, F2>, loffer<F, PB...>, loffer<F2, QB...>, P, Q,
        Assumed, Wire, QB...>::type;
};

template <bool AssumedHit, bool TooDeep, class P, class Q, class Assumed,
          bool Wire>
struct lsubtype_step;

template <class P, class Q, class Assumed, bool Wire>
struct lsubtype_step<true, true, P, Q, Assumed, Wire> {
    using type = lsubtype_success;
};

template <class P, class Q, class Assumed, bool Wire>
struct lsubtype_step<true, false, P, Q, Assumed, Wire> {
    using type = lsubtype_success;
};

template <class P, class Q, class Assumed, bool Wire>
struct lsubtype_step<false, true, P, Q, Assumed, Wire> {
    using type =
        lsubtype_failure<lsubtype_fail_kind::depth_exceeded, P, Q>;
};

template <class P, class Q, class Assumed, bool Wire>
struct lsubtype_step<false, false, P, Q, Assumed, Wire> {
    using assumed_next =
        typename list_cons<subtype_pair<P, Q>, Assumed>::type;
    using type = typename lsubtype_heads<lhead_t<P>, lhead_t<Q>, P, Q,
                                         assumed_next, Wire>::type;
};

template <class P, class Q, class Assumed, bool Wire>
struct lsubtype_impl {
    static constexpr bool assumed =
        list_contains<subtype_pair<P, Q>, Assumed>::value;
    // The budget bounds assumed state pairs, as in the
    // binary check.
    static constexpr bool too_deep = list_size<Assumed>::value > 128;
    using type =
        typename lsubtype_step<assumed, too_deep, P, Q, Assumed, Wire>::type;
};

}  // namespace detail

template <class P, class Q>
struct lis_subtype
    : std::bool_constant<detail::lsubtype_ok_v<
          typename detail::lsubtype_impl<P, Q, detail::subtype_list<>,
                                         false>::type>> {};

template <class P, class Q>
inline constexpr bool lis_subtype_v = lis_subtype<P, Q>::value;

// The failure record of the local subtype check:
// lsubtype_success when lis_subtype_v<P, Q> holds,
// otherwise an lsubtype_failure naming the failure
// class, the failing subterms, and the branch label
// where applicable.
template <class P, class Q>
using lsubtype_result_t =
    typename detail::lsubtype_impl<P, Q, detail::subtype_list<>,
                                   false>::type;

template <class P, class Q>
struct lwire_compatible
    : std::bool_constant<detail::lsubtype_ok_v<
          typename detail::lsubtype_impl<P, Q, detail::subtype_list<>,
                                         true>::type>> {};

template <class P, class Q>
inline constexpr bool lwire_compatible_v = lwire_compatible<P, Q>::value;

// Curated diagnostics: exactly one assert fires per
// failure class; the failing subterms and label appear
// in the instantiation context of lsubtype_result_t<P, Q>.
template <class P, class Q>
constexpr void assert_lsubtype() {
    using R = lsubtype_result_t<P, Q>;
    static_assert(
        R::kind != lsubtype_fail_kind::head_mismatch,
        "parley: local protocol is not a subtype: operation "
        "mismatch (the protocols expect different operations "
        "here: lsend/lrecv/lselect/loffer/lend)");
    static_assert(
        R::kind != lsubtype_fail_kind::role_mismatch,
        "parley: local protocol is not a subtype: the peer "
        "role differs (a refinement must preserve who "
        "interacts with whom)");
    static_assert(
        R::kind != lsubtype_fail_kind::payload_mismatch,
        "parley: local protocol is not a subtype: message "
        "payload types are not wire-compatible "
        "(payload_subtype does not hold)");
    static_assert(
        R::kind != lsubtype_fail_kind::select_width_mismatch,
        "parley: local protocol is not a subtype: a select "
        "branch label is not offered by the supertype "
        "(select may only narrow); changing branch width "
        "at an observed choice point is a generation "
        "change: serve both generations with "
        "mp_negotiated_handshake");
    static_assert(
        R::kind != lsubtype_fail_kind::offer_width_mismatch,
        "parley: local protocol is not a subtype: an offer "
        "branch required by the supertype is missing "
        "(offer may only widen); changing branch width "
        "at an observed choice point is a generation "
        "change: serve both generations with "
        "mp_negotiated_handshake");
    static_assert(
        R::kind != lsubtype_fail_kind::recipients_mismatch,
        "parley: local protocol is not a subtype: the "
        "selection recipients differ (a refinement must "
        "notify exactly the roles the supertype notifies)");
    static_assert(
        R::kind != lsubtype_fail_kind::var_mismatch,
        "parley: local protocol is not a subtype: recursion "
        "variables do not correspond (the recursions are "
        "not aligned)");
    static_assert(
        R::kind != lsubtype_fail_kind::depth_exceeded,
        "parley: subtype check exceeded its depth budget; "
        "the protocol recursion may be unguarded");
}

template <class P, class Q>
constexpr void assert_lwire_compatible() {
    assert_lsubtype<P, Q>();
    using R = typename detail::lsubtype_impl<P, Q, detail::subtype_list<>,
                                             true>::type;
    static_assert(
        R::kind != lsubtype_fail_kind::index_mismatch,
        "parley: local protocols are subtypes but not "
        "wire-compatible: a shared branch label carries "
        "different positional indices on its channel; "
        "coerce at session start instead of running mixed "
        "generations natively");
}

// --- interaction mapping ---------------------------------------------
//
// The mapping of a global protocol is the set of
// (sender, receiver) message pairs and the set of
// (selector, label) choice pairs occurring in its body.
// Sets, not sequences: the relative order of interactions
// on disjoint channels is unobservable under per-pair
// FIFO, so reordering independent interactions preserves
// the mapping.

namespace detail {

template <class A, class B>
struct interaction_pair {};

template <class P>
struct msg_pairs {
    using type = subtype_list<>;
};

template <class From, class To, class T, class C>
struct msg_pairs<gmsg<From, To, T, C>> {
    using type = typename list_cons<
        interaction_pair<From, To>, typename msg_pairs<C>::type>::type;
};

template <class L, class C>
struct msg_pairs<gbranch<L, C>> : msg_pairs<C> {};

template <class... Lists>
struct concat_pairs;

template <>
struct concat_pairs<> {
    using type = subtype_list<>;
};

template <class... As, class... Rest>
struct concat_pairs<subtype_list<As...>, Rest...> {
private:
    template <class Acc, class... Ts>
    struct append_all;

    template <class Acc>
    struct append_all<Acc> {
        using type = Acc;
    };

    template <class... Acc, class T, class... Ts>
    struct append_all<subtype_list<Acc...>, T, Ts...> {
        using type =
            typename append_all<subtype_list<Acc..., T>, Ts...>::type;
    };

public:
    using type =
        typename append_all<typename concat_pairs<Rest...>::type,
                            As...>::type;
};

template <class From, class... B>
struct msg_pairs<gchoice<From, B...>> {
    using type =
        typename concat_pairs<typename msg_pairs<B>::type...>::type;
};

template <class L, class B>
struct msg_pairs<grec<L, B>> : msg_pairs<B> {};

template <class P>
struct choice_pairs {
    using type = subtype_list<>;
};

template <class From, class To, class T, class C>
struct choice_pairs<gmsg<From, To, T, C>> : choice_pairs<C> {};

template <class L, class C>
struct choice_pairs<gbranch<L, C>> : choice_pairs<C> {};

template <class From, class... B>
struct choice_pairs<gchoice<From, B...>> {
    using type = typename concat_pairs<
        subtype_list<interaction_pair<From, typename B::label>...>,
        typename choice_pairs<B>::type...>::type;
};

template <class L, class B>
struct choice_pairs<grec<L, B>> : choice_pairs<B> {};

template <class A, class B>
struct set_subset;

template <class B>
struct set_subset<subtype_list<>, B> : std::true_type {};

template <class H, class... Rest, class B>
struct set_subset<subtype_list<H, Rest...>, B>
    : std::bool_constant<list_contains<H, B>::value &&
                         set_subset<subtype_list<Rest...>, B>::value> {};

template <class A, class B>
struct set_equal
    : std::bool_constant<set_subset<A, B>::value &&
                         set_subset<B, A>::value> {};

template <class G2, class G>
struct mapping_equal
    : std::bool_constant<
          set_equal<typename msg_pairs<typename G2::body>::type,
                    typename msg_pairs<typename G::body>::type>::value &&
          set_equal<typename choice_pairs<typename G2::body>::type,
                    typename choice_pairs<typename G::body>::type>::value> {
};

// A type has global shape when it names a roles list
// and a body, as parley::global does.
template <class G, class = void>
struct has_global_shape : std::false_type {};

template <class G>
struct has_global_shape<
    G, std::void_t<typename G::roles_list, typename G::body>>
    : std::true_type {};

template <class G>
inline constexpr bool has_global_shape_v = has_global_shape<G>::value;

// Projection without the project_t static_asserts: the
// subtype check reports unprojectable protocols as
// failure records instead of instantiation errors.
template <class G, class R>
struct mp_projection {
    using impl = project_impl<typename G::body, R, typename G::roles_list>;
    static constexpr bool ok =
        impl::ok && role_in_v<R, typename G::roles_list>;
    using type = typename impl::type;
};

template <class G2, class G, bool ShapeOk>
struct mapping_equal_guarded;

template <class G2, class G>
struct mapping_equal_guarded<G2, G, true> : mapping_equal<G2, G> {};

template <class G2, class G>
struct mapping_equal_guarded<G2, G, false> : std::false_type {};

}  // namespace detail

template <class G2, class G>
inline constexpr bool interaction_mapping_equal_v =
    detail::mapping_equal_guarded<
        G2, G,
        detail::has_global_shape_v<G2> &&
            detail::has_global_shape_v<G>>::value;

// --- multiparty subtype ----------------------------------------------

enum class mp_subtype_fail_kind {
    none,
    invalid_global,
    roles_mismatch,
    mapping_mismatch,
    projection_failed,
    role_subtype_failed,
};

namespace detail {

template <class G2, class G, bool Wire, class R, bool Projectable>
struct mp_local_of;

template <class G2, class G, bool Wire, class R>
struct mp_local_of<G2, G, Wire, R, true> {
    using type = typename lsubtype_impl<
        typename mp_projection<G2, R>::type,
        typename mp_projection<G, R>::type, subtype_list<>, Wire>::type;
};

template <class G2, class G, bool Wire, class R>
struct mp_local_of<G2, G, Wire, R, false> {
    using type = lsubtype_success;
};

template <class G2, class G, bool Wire, class R>
struct mp_role_check {
    using p2 = mp_projection<G2, R>;
    using p1 = mp_projection<G, R>;
    static constexpr bool projectable = p2::ok && p1::ok;
    using local_result =
        typename mp_local_of<G2, G, Wire, R, projectable>::type;
    static constexpr bool ok = projectable && lsubtype_ok_v<local_result>;
};

template <class G2, class G, bool Wire, class... Rs>
struct mp_roles_check;

template <class G2, class G, bool Wire>
struct mp_roles_check<G2, G, Wire> {
    static constexpr mp_subtype_fail_kind kind = mp_subtype_fail_kind::none;
    using failed_role = void;
    using local_result = lsubtype_success;
};

template <bool Ok, bool Projectable, class G2, class G, bool Wire, class R,
          class... Rest>
struct mp_role_step;

template <class G2, class G, bool Wire, class R, class... Rest>
struct mp_role_step<true, true, G2, G, Wire, R, Rest...> {
    using next = mp_roles_check<G2, G, Wire, Rest...>;
    static constexpr mp_subtype_fail_kind kind = next::kind;
    using failed_role = typename next::failed_role;
    using local_result = typename next::local_result;
};

template <bool Projectable, class G2, class G, bool Wire, class R,
          class... Rest>
struct mp_role_step<false, Projectable, G2, G, Wire, R, Rest...> {
    using check = mp_role_check<G2, G, Wire, R>;
    static constexpr mp_subtype_fail_kind kind =
        Projectable ? mp_subtype_fail_kind::role_subtype_failed
                    : mp_subtype_fail_kind::projection_failed;
    using failed_role = R;
    using local_result = typename check::local_result;
};

template <class G2, class G, bool Wire, class R, class... Rest>
struct mp_roles_check<G2, G, Wire, R, Rest...> {
private:
    using check = mp_role_check<G2, G, Wire, R>;
    using step = mp_role_step<check::ok, check::projectable, G2, G, Wire, R,
                              Rest...>;

public:
    static constexpr mp_subtype_fail_kind kind = step::kind;
    using failed_role = typename step::failed_role;
    using local_result = typename step::local_result;
};

template <bool ShapeOk, bool RolesOk, bool MappingOk, class G2, class G,
          bool Wire>
struct mp_check_step;

template <bool RolesOk, bool MappingOk, class G2, class G, bool Wire>
struct mp_check_step<false, RolesOk, MappingOk, G2, G, Wire> {
    static constexpr mp_subtype_fail_kind kind =
        mp_subtype_fail_kind::invalid_global;
    using failed_role = void;
    using local_result = lsubtype_success;
};

template <bool MappingOk, class G2, class G, bool Wire>
struct mp_check_step<true, false, MappingOk, G2, G, Wire> {
    static constexpr mp_subtype_fail_kind kind =
        mp_subtype_fail_kind::roles_mismatch;
    using failed_role = void;
    using local_result = lsubtype_success;
};

template <class G2, class G, bool Wire>
struct mp_check_step<true, true, false, G2, G, Wire> {
    static constexpr mp_subtype_fail_kind kind =
        mp_subtype_fail_kind::mapping_mismatch;
    using failed_role = void;
    using local_result = lsubtype_success;
};

template <class G2, class G, bool Wire>
struct mp_check_step<true, true, true, G2, G, Wire> {
private:
    template <class Roles>
    struct check_list;

    template <class... Rs>
    struct check_list<roles<Rs...>> : mp_roles_check<G2, G, Wire, Rs...> {};

    using check = check_list<typename G::roles_list>;

public:
    static constexpr mp_subtype_fail_kind kind = check::kind;
    using failed_role = typename check::failed_role;
    using local_result = typename check::local_result;
};

}  // namespace detail

namespace detail {

template <class G2, class G, bool ShapeOk>
struct mp_roles_same;

template <class G2, class G>
struct mp_roles_same<G2, G, true>
    : std::bool_constant<std::is_same_v<typename G2::roles_list,
                                        typename G::roles_list>> {};

template <class G2, class G>
struct mp_roles_same<G2, G, false> : std::false_type {};

}  // namespace detail

// The multiparty subtype failure record: kind, the first
// failing role (void for shape, roles, and mapping
// failures), and that role's local failure record.
template <class G2, class G, bool Wire = false>
struct mp_subtype_result {
private:
    using step = detail::mp_check_step<
        detail::has_global_shape_v<G2> && detail::has_global_shape_v<G>,
        detail::mp_roles_same<G2, G,
                              detail::has_global_shape_v<G2> &&
                                  detail::has_global_shape_v<G>>::value,
        interaction_mapping_equal_v<G2, G>, G2, G, Wire>;

public:
    static constexpr mp_subtype_fail_kind kind = step::kind;
    using failed_role = typename step::failed_role;
    using local_result = typename step::local_result;
};

template <class G2, class G>
using mp_subtype_result_t = mp_subtype_result<G2, G, false>;

template <class G2, class G>
struct mp_is_subtype
    : std::bool_constant<mp_subtype_result<G2, G, false>::kind ==
                         mp_subtype_fail_kind::none> {};

template <class G2, class G>
inline constexpr bool mp_is_subtype_v = mp_is_subtype<G2, G>::value;

template <class G2, class G>
struct mp_wire_compatible
    : std::bool_constant<mp_subtype_result<G2, G, true>::kind ==
                         mp_subtype_fail_kind::none> {};

template <class G2, class G>
inline constexpr bool mp_wire_compatible_v =
    mp_wire_compatible<G2, G>::value;

namespace detail {

// Per-role diagnostics: the role type and the local
// failure record appear in the instantiation context.
// project_t carries the projection diagnostics for
// unprojectable protocols.
template <class G2, class G, class Role>
constexpr void assert_role_subtype() {
    assert_lsubtype<project_t<G2, Role>, project_t<G, Role>>();
}

template <class G2, class G, class... Rs>
constexpr void assert_all_roles_subtype(roles<Rs...>) {
    (assert_role_subtype<G2, G, Rs>(), ...);
}

template <class G2, class G, class Role>
constexpr void assert_role_wire_compatible() {
    assert_lwire_compatible<project_t<G2, Role>, project_t<G, Role>>();
}

template <class G2, class G, class... Rs>
constexpr void assert_all_roles_wire_compatible(roles<Rs...>) {
    (assert_role_wire_compatible<G2, G, Rs>(), ...);
}

// Role-list dispatch for the assert functions: the
// per-role checks run only for global-shaped arguments
// with identical roles lists, so the shape and roles
// diagnostics above remain the reported failure.
template <class G2, class G, bool RunRoles>
struct assert_mp_roles;

template <class G2, class G>
struct assert_mp_roles<G2, G, true> {
    static constexpr void subtype() {
        assert_all_roles_subtype<G2, G>(typename G::roles_list{});
    }
    static constexpr void wire_compatible() {
        assert_all_roles_wire_compatible<G2, G>(typename G::roles_list{});
    }
};

template <class G2, class G>
struct assert_mp_roles<G2, G, false> {
    static constexpr void subtype() {}
    static constexpr void wire_compatible() {}
};

template <class G2, class G>
inline constexpr bool assert_mp_roles_v =
    mp_subtype_result<G2, G>::kind !=
        mp_subtype_fail_kind::invalid_global &&
    mp_subtype_result<G2, G>::kind !=
        mp_subtype_fail_kind::roles_mismatch;

}  // namespace detail

template <class G2, class G>
constexpr void assert_mp_subtype() {
    static_assert(
        detail::has_global_shape_v<G2> && detail::has_global_shape_v<G>,
        "parley: multiparty subtyping requires global "
        "protocol types (parley::global<roles<...>, Body>)");
    static_assert(
        mp_subtype_result<G2, G>::kind !=
            mp_subtype_fail_kind::roles_mismatch,
        "parley: multiparty protocols declare different roles "
        "lists; a refinement must preserve the role set and "
        "its order");
    static_assert(
        mp_subtype_result<G2, G>::kind !=
            mp_subtype_fail_kind::mapping_mismatch,
        "parley: multiparty protocols are not subtypes: the "
        "interaction mapping differs (a refinement must "
        "preserve which roles exchange messages and which "
        "role selects each label)");
    static_assert(
        mp_subtype_result<G2, G>::kind !=
            mp_subtype_fail_kind::projection_failed,
        "parley: global choice is not projectable: a role "
        "cannot learn the choice");
    detail::assert_mp_roles<G2, G,
                            detail::assert_mp_roles_v<G2, G>>::subtype();
}

template <class G2, class G>
constexpr void assert_mp_wire_compatible() {
    assert_mp_subtype<G2, G>();
    detail::assert_mp_roles<G2, G,
                            detail::assert_mp_roles_v<G2, G>>::
        wire_compatible();
}

#if defined(__cpp_concepts) && __cpp_concepts >= 201907L
// C++20 enhancement layer, mirroring the traits above.
template <class G2, class G>
concept mp_subtype_of = mp_is_subtype_v<G2, G>;

template <class G2, class G>
concept mp_wire_compatible_with = mp_wire_compatible_v<G2, G>;
#endif

}  // namespace parley
