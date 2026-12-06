#pragma once

// Local protocols: one role's view of a multiparty session,
// produced by projecting a global protocol (projection.hxx)
// and executed by mp_endpoint (mp_endpoint.hxx).
//
//   lsend<To, T, Cont>        send a T to role To
//   lrecv<From, T, Cont>      receive a T from role From
//   lselect<Recipients, B...> this role selects a branch;
//                             the selection frame is sent to
//                             every role in Recipients
//   loffer<From, B...>        role From selects; this role
//                             handles every branch
//   lbranch<Label, Cont>      one labeled branch
//   lrec<L, Body> / lvar<L>   recursion
//   lend                      protocol finished
//   lseq<L...>                left-to-right composition

#include <cstddef>
#include <type_traits>

#include <parley/global.hxx>
#include <parley/protocol.hxx>

namespace parley {

struct lend {};

template <class To, class T, class Cont = lend>
struct lsend {};

template <class From, class T, class Cont = lend>
struct lrecv {};

template <class Label, class Cont = lend>
struct lbranch {
    using label = Label;
    using cont = Cont;
};

template <class Recipients, class... Branches>
struct lselect {};

template <class From, class... Branches>
struct loffer {};

template <class Label, class Body>
struct lrec {};

template <class Label>
struct lvar {};

namespace detail {

// --- lseq composition ---------------------------------------------------

template <class A, class B>
struct lappend {
    static_assert(always_false<A>::value,
                  "parley: lseq element is not built from "
                  "lsend/lrecv/lselect/loffer/lrec/lvar/lend");
    using type = lend;
};

template <class B>
struct lappend<lend, B> {
    using type = B;
};

template <class To, class T, class C, class B>
struct lappend<lsend<To, T, C>, B> {
    using type = lsend<To, T, typename lappend<C, B>::type>;
};

template <class From, class T, class C, class B>
struct lappend<lrecv<From, T, C>, B> {
    using type = lrecv<From, T, typename lappend<C, B>::type>;
};

template <class Recipients, class... Br, class B>
struct lappend<lselect<Recipients, Br...>, B> {
    using type = lselect<
        Recipients,
        lbranch<typename Br::label,
                typename lappend<typename Br::cont, B>::type>...>;
};

template <class From, class... Br, class B>
struct lappend<loffer<From, Br...>, B> {
    using type = loffer<
        From, lbranch<typename Br::label,
                      typename lappend<typename Br::cont, B>::type>...>;
};

template <class L, class Body, class B>
struct lappend<lrec<L, Body>, B> {
    static_assert(always_false<L>::value,
                  "parley: lrec/lvar may only appear last in lseq");
    using type = lend;
};

template <class L, class B>
struct lappend<lvar<L>, B> {
    static_assert(always_false<L>::value,
                  "parley: lrec/lvar may only appear last in lseq");
    using type = lend;
};

template <class... Ls>
struct lseq_impl;

template <>
struct lseq_impl<> {
    using type = lend;
};

template <class L>
struct lseq_impl<L> {
    using type = L;
};

template <class L, class... Rest>
struct lseq_impl<L, Rest...> {
    using type = typename lappend<L, typename lseq_impl<Rest...>::type>::type;
};

template <class... Ls>
using lseq_t = typename lseq_impl<Ls...>::type;

// --- structural validity --------------------------------------------------

template <class P>
struct is_local_protocol : std::false_type {};

template <>
struct is_local_protocol<lend> : std::true_type {};

template <class To, class T, class C>
struct is_local_protocol<lsend<To, T, C>> : is_local_protocol<C> {};

template <class From, class T, class C>
struct is_local_protocol<lrecv<From, T, C>> : is_local_protocol<C> {};

// An lbranch is valid only as an lselect/loffer
// alternative.
template <class B>
struct is_lbranch : std::false_type {};

template <class L, class C>
struct is_lbranch<lbranch<L, C>> : is_local_protocol<C> {};

template <class Recipients, class... B>
struct is_local_protocol<lselect<Recipients, B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (is_lbranch<B>::value && ...)> {};

template <class From, class... B>
struct is_local_protocol<loffer<From, B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (is_lbranch<B>::value && ...)> {};

template <class L, class B>
struct is_local_protocol<lrec<L, B>> : is_local_protocol<B> {};

template <class L>
struct is_local_protocol<lvar<L>> : std::true_type {};

template <class P>
inline constexpr bool is_local_protocol_v = is_local_protocol<P>::value;

// Every lselect/loffer in P declares at least one
// branch.
template <class P>
struct lchoices_nonempty : std::true_type {};

template <class To, class T, class C>
struct lchoices_nonempty<lsend<To, T, C>> : lchoices_nonempty<C> {};

template <class From, class T, class C>
struct lchoices_nonempty<lrecv<From, T, C>> : lchoices_nonempty<C> {};

template <class L, class C>
struct lchoices_nonempty<lbranch<L, C>> : lchoices_nonempty<C> {};

template <class Recipients, class... B>
struct lchoices_nonempty<lselect<Recipients, B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (lchoices_nonempty<B>::value && ...)> {};

template <class From, class... B>
struct lchoices_nonempty<loffer<From, B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (lchoices_nonempty<B>::value && ...)> {};

template <class L, class B>
struct lchoices_nonempty<lrec<L, B>> : lchoices_nonempty<B> {};

template <class P>
inline constexpr bool lchoices_nonempty_v = lchoices_nonempty<P>::value;

template <class P, class... Bound>
struct lvars_bound : std::true_type {};

template <class To, class T, class C, class... Bound>
struct lvars_bound<lsend<To, T, C>, Bound...> : lvars_bound<C, Bound...> {};

template <class From, class T, class C, class... Bound>
struct lvars_bound<lrecv<From, T, C>, Bound...>
    : lvars_bound<C, Bound...> {};

template <class L, class C, class... Bound>
struct lvars_bound<lbranch<L, C>, Bound...> : lvars_bound<C, Bound...> {};

template <class Recipients, class... B, class... Bound>
struct lvars_bound<lselect<Recipients, B...>, Bound...>
    : std::bool_constant<(lvars_bound<B, Bound...>::value && ...)> {};

template <class From, class... B, class... Bound>
struct lvars_bound<loffer<From, B...>, Bound...>
    : std::bool_constant<(lvars_bound<B, Bound...>::value && ...)> {};

template <class L, class B, class... Bound>
struct lvars_bound<lrec<L, B>, Bound...> : lvars_bound<B, L, Bound...> {};

template <class L, class... Bound>
struct lvars_bound<lvar<L>, Bound...>
    : std::bool_constant<label_in_v<L, Bound...>> {};

template <class P>
inline constexpr bool lvars_bound_v = lvars_bound<P>::value;

template <class P>
struct lchoices_distinct : std::true_type {};

template <class To, class T, class C>
struct lchoices_distinct<lsend<To, T, C>> : lchoices_distinct<C> {};

template <class From, class T, class C>
struct lchoices_distinct<lrecv<From, T, C>> : lchoices_distinct<C> {};

template <class L, class C>
struct lchoices_distinct<lbranch<L, C>> : lchoices_distinct<C> {};

template <class Recipients, class... B>
struct lchoices_distinct<lselect<Recipients, B...>>
    : std::bool_constant<distinct_labels<typename B::label...>::value &&
                         (lchoices_distinct<B>::value && ...)> {};

template <class From, class... B>
struct lchoices_distinct<loffer<From, B...>>
    : std::bool_constant<distinct_labels<typename B::label...>::value &&
                         (lchoices_distinct<B>::value && ...)> {};

template <class L, class B>
struct lchoices_distinct<lrec<L, B>> : lchoices_distinct<B> {};

template <class P>
inline constexpr bool lchoices_distinct_v = lchoices_distinct<P>::value;

// --- substitution and unfolding -------------------------------------------

template <class P, class L, class R>
struct lsubst {
    using type = P;
};

template <class To, class T, class C, class L, class R>
struct lsubst<lsend<To, T, C>, L, R> {
    using type = lsend<To, T, typename lsubst<C, L, R>::type>;
};

template <class From, class T, class C, class L, class R>
struct lsubst<lrecv<From, T, C>, L, R> {
    using type = lrecv<From, T, typename lsubst<C, L, R>::type>;
};

template <class BL, class C, class L, class R>
struct lsubst<lbranch<BL, C>, L, R> {
    using type = lbranch<BL, typename lsubst<C, L, R>::type>;
};

template <class Recipients, class... B, class L, class R>
struct lsubst<lselect<Recipients, B...>, L, R> {
    using type = lselect<Recipients, typename lsubst<B, L, R>::type...>;
};

template <class From, class... B, class L, class R>
struct lsubst<loffer<From, B...>, L, R> {
    using type = loffer<From, typename lsubst<B, L, R>::type...>;
};

template <class RL, class B, class L, class R>
struct lsubst<lrec<RL, B>, L, R> {
    using type = std::conditional_t<std::is_same_v<RL, L>, lrec<RL, B>,
                                    lrec<RL, typename lsubst<B, L, R>::type>>;
};

template <class VL, class L, class R>
struct lsubst<lvar<VL>, L, R> {
    using type = std::conditional_t<std::is_same_v<VL, L>, R, lvar<VL>>;
};

template <class P, class L, class R>
using lsubst_t = typename lsubst<P, L, R>::type;

template <class P, std::size_t Depth>
struct lunfold_impl {
    using type = P;
};

template <class L, class B, std::size_t Depth>
struct lunfold_impl<lrec<L, B>, Depth> {
    static_assert(Depth > 0,
                  "parley: unguarded recursion in local protocol: "
                  "every lvar<...> must sit under an action inside "
                  "its lrec<...>");
    using type =
        typename lunfold_impl<lsubst_t<B, L, lrec<L, B>>, Depth - 1>::type;
};

template <class L, class B>
struct lunfold_impl<lrec<L, B>, 0> {
    static_assert(always_false<L>::value,
                  "parley: unguarded recursion in local protocol: "
                  "every lvar<...> must sit under an action inside "
                  "its lrec<...>");
    using type = lend;
};

template <class P>
using lunfold_t = typename lunfold_impl<P, 64>::type;

// --- head analysis ----------------------------------------------------------

enum class lhead_kind { send, recv, select, offer, end };

template <class P>
using lhead_t = lunfold_t<P>;

// Total: a non-action head reports end so that head
// analysis never hard-errors on invalid local
// protocols; the curated validity static_asserts
// remain the diagnostic for those types.
template <class H>
struct lhead_kind_of : std::integral_constant<lhead_kind, lhead_kind::end> {};

template <>
struct lhead_kind_of<lend>
    : std::integral_constant<lhead_kind, lhead_kind::end> {};

template <class To, class T, class C>
struct lhead_kind_of<lsend<To, T, C>>
    : std::integral_constant<lhead_kind, lhead_kind::send> {};

template <class From, class T, class C>
struct lhead_kind_of<lrecv<From, T, C>>
    : std::integral_constant<lhead_kind, lhead_kind::recv> {};

template <class Recipients, class... B>
struct lhead_kind_of<lselect<Recipients, B...>>
    : std::integral_constant<lhead_kind, lhead_kind::select> {};

template <class From, class... B>
struct lhead_kind_of<loffer<From, B...>>
    : std::integral_constant<lhead_kind, lhead_kind::offer> {};

template <class P>
inline constexpr lhead_kind lhead_kind_v = lhead_kind_of<lhead_t<P>>::value;

// The unfolded local head is an action, not a bare
// lbranch.
template <class H>
struct lhead_is_action : std::false_type {};

template <>
struct lhead_is_action<lend> : std::true_type {};

template <class To, class T, class C>
struct lhead_is_action<lsend<To, T, C>> : std::true_type {};

template <class From, class T, class C>
struct lhead_is_action<lrecv<From, T, C>> : std::true_type {};

template <class Recipients, class... B>
struct lhead_is_action<lselect<Recipients, B...>> : std::true_type {};

template <class From, class... B>
struct lhead_is_action<loffer<From, B...>> : std::true_type {};

template <class P>
inline constexpr bool lhead_is_action_v =
    lhead_is_action<lhead_t<P>>::value;

// True when the unfolded head is a bare lbranch,
// which is only meaningful inside lselect/loffer.
template <class H>
struct lhead_is_branch : std::false_type {};

template <class L, class C>
struct lhead_is_branch<lbranch<L, C>> : std::true_type {};

template <class P>
inline constexpr bool lhead_is_branch_v =
    lhead_is_branch<lhead_t<P>>::value;

// Peer role of a send/recv/offer head; void otherwise.
template <class H>
struct lhead_role {
    using type = void;
};

template <class To, class T, class C>
struct lhead_role<lsend<To, T, C>> {
    using type = To;
};

template <class From, class T, class C>
struct lhead_role<lrecv<From, T, C>> {
    using type = From;
};

template <class From, class... B>
struct lhead_role<loffer<From, B...>> {
    using type = From;
};

template <class P>
using lhead_role_t = typename lhead_role<lhead_t<P>>::type;

// Message type of a send/recv head; void otherwise.
template <class H>
struct lhead_msg {
    using type = void;
};

template <class To, class T, class C>
struct lhead_msg<lsend<To, T, C>> {
    using type = T;
};

template <class From, class T, class C>
struct lhead_msg<lrecv<From, T, C>> {
    using type = T;
};

template <class P>
using lhead_msg_t = typename lhead_msg<lhead_t<P>>::type;

// Continuation after a send/recv head; the head itself as a
// harmless fallback for other heads.
template <class H>
struct lhead_cont {
    using type = H;
};

template <class To, class T, class C>
struct lhead_cont<lsend<To, T, C>> {
    using type = C;
};

template <class From, class T, class C>
struct lhead_cont<lrecv<From, T, C>> {
    using type = C;
};

template <class P>
using lnext_t = typename lhead_cont<lhead_t<P>>::type;

// Recipients of a select head; roles<> otherwise.
template <class H>
struct lselect_recipients {
    using type = roles<>;
};

template <class Recipients, class... B>
struct lselect_recipients<lselect<Recipients, B...>> {
    using type = Recipients;
};

template <class P>
using lselect_recipients_t = typename lselect_recipients<lhead_t<P>>::type;

// Branch lookup on a select/offer head.
template <class H, class Label>
struct lbranch_index {
    static constexpr std::size_t value = static_cast<std::size_t>(-1);
};

template <class Recipients, class... B, class Label>
struct lbranch_index<lselect<Recipients, B...>, Label> {
    static constexpr std::size_t value = [] {
        std::size_t idx = 0;
        std::size_t found = static_cast<std::size_t>(-1);
        ((std::is_same_v<typename B::label, Label> ? (found = idx) : 0,
          ++idx),
         ...);
        return found;
    }();
};

template <class From, class... B, class Label>
struct lbranch_index<loffer<From, B...>, Label> {
    static constexpr std::size_t value = [] {
        std::size_t idx = 0;
        std::size_t found = static_cast<std::size_t>(-1);
        ((std::is_same_v<typename B::label, Label> ? (found = idx) : 0,
          ++idx),
         ...);
        return found;
    }();
};

template <class P, class Label>
inline constexpr std::size_t lbranch_index_v =
    lbranch_index<lhead_t<P>, Label>::value;

template <class H>
struct lbranch_count {
    static constexpr std::size_t value = 0;
};

template <class Recipients, class... B>
struct lbranch_count<lselect<Recipients, B...>> {
    static constexpr std::size_t value = sizeof...(B);
};

template <class From, class... B>
struct lbranch_count<loffer<From, B...>> {
    static constexpr std::size_t value = sizeof...(B);
};

template <class P>
inline constexpr std::size_t lbranch_count_v =
    lbranch_count<lhead_t<P>>::value;

// Continuation of the branch with Label; lend as a harmless
// fallback when the label is absent (diagnostics fire first).
template <class Label, class... B>
struct lfind_cont {
    using type = lend;
};

template <class Label, class B0, class... Rest>
struct lfind_cont<Label, B0, Rest...> {
    using type = std::conditional_t<
        std::is_same_v<typename B0::label, Label>, typename B0::cont,
        typename lfind_cont<Label, Rest...>::type>;
};

template <class H, class Label>
struct lbranch_cont {
    using type = lend;
};

template <class Recipients, class... B, class Label>
struct lbranch_cont<lselect<Recipients, B...>, Label> {
    using type = typename lfind_cont<Label, B...>::type;
};

template <class From, class... B, class Label>
struct lbranch_cont<loffer<From, B...>, Label> {
    using type = typename lfind_cont<Label, B...>::type;
};

template <class P, class Label>
using lbranch_cont_t = typename lbranch_cont<lhead_t<P>, Label>::type;

}  // namespace detail

template <class... Ls>
using lseq = detail::lseq_t<Ls...>;

}  // namespace parley
