#pragma once

// Projection: from a global protocol to each role's local
// protocol.
//
// project_t<G, Role> is Role's local protocol. Messages
// project to lsend/lrecv for the two endpoints and vanish
// for uninvolved roles. A choice by From projects to
// lselect for From; every other role must be able to learn
// which branch was taken:
//
//   - If the role's branch projections merge into one local
//     type (identical types; offers from one selector with
//     identical label sequences merged branch-wise by label;
//     sends/receives to one role merged by continuation),
//     the role needs no notification, except where the merge
//     inserts an offer of From's selection after an action
//     that does not consume it. Offers whose label sequences
//     differ do not merge: selection frames carry positional
//     indices, so a merged offer must preserve the
//     selector's branch order.
//   - Otherwise, if the role is informed by From at its
//     next action (it sends to, receives from, or offers
//     from From, ends, or loops), an offer of From's
//     selection is placed first.
//   - Otherwise the choice is not projectable: the role's
//     behavior depends on a branch it cannot learn.
//
// From's lselect carries exactly the roles that must be
// notified; the selection frame is sent to those roles.

#include <cstddef>
#include <type_traits>

#include <parley/global.hxx>
#include <parley/local.hxx>

namespace parley {

namespace detail {

template <class... Ts>
struct type_list {};

template <class List>
struct list_first;

template <class T, class... Ts>
struct list_first<type_list<T, Ts...>> {
    using type = T;
};

template <class List>
using list_first_t = typename list_first<List>::type;

template <class List>
struct all_same : std::true_type {};

template <class T, class... Ts>
struct all_same<type_list<T, Ts...>>
    : std::bool_constant<(std::is_same_v<T, Ts> && ...)> {};

template <class List>
inline constexpr bool all_same_v = all_same<List>::value;

// --- merge ---------------------------------------------------------------

struct merge_fail {};

template <class T, bool Needs>
struct merge_ok {
    using type = T;
    static constexpr bool needs_selection = Needs;
};

template <class M>
struct merge_is_ok : std::false_type {};

template <class T, bool Needs>
struct merge_is_ok<merge_ok<T, Needs>> : std::true_type {};

template <class M>
inline constexpr bool merge_is_ok_v = merge_is_ok<M>::value;

template <class M>
struct merge_needs : std::false_type {};

template <class T, bool Needs>
struct merge_needs<merge_ok<T, Needs>> : std::bool_constant<Needs> {};

template <class M>
struct merge_type {
    using type = lend;
};

template <class T, bool Needs>
struct merge_type<merge_ok<T, Needs>> {
    using type = T;
};

// Builds loffer<F, lbranch<Label, Cont>...> from parallel
// lists (the selection-insertion offer).
template <class F, class Conts, class Labels>
struct make_offer;

template <class F, class... Cs, class... Ls>
struct make_offer<F, type_list<Cs...>, type_list<Ls...>> {
    using type = loffer<F, lbranch<Ls, Cs>...>;
};

template <class List, class Labels, class F>
struct merge_all;

template <class List, class Labels, class F>
using merge_all_t = typename merge_all<List, Labels, F>::type;

// Merge continuations, inserting an offer of F's selection
// when they do not merge on their own.
template <class Conts, class Labels, class F>
struct merge_or_insert {
    using merged = merge_all_t<Conts, Labels, F>;
    using type = std::conditional_t<
        merge_is_ok_v<merged>, merged,
        merge_ok<typename make_offer<F, Conts, Labels>::type, true>>;
};

template <class Conts, class Labels, class F>
using merge_or_insert_t = typename merge_or_insert<Conts, Labels, F>::type;

// Head-shape traits for merge dispatch.
template <class P>
struct loffer_from {
    using type = void;
};

template <class From, class... B>
struct loffer_from<loffer<From, B...>> {
    using type = From;
};

template <class P>
struct send_shape {
    using role = void;
    using msg = void;
    using cont = lend;
};

template <class To, class T, class C>
struct send_shape<lsend<To, T, C>> {
    using role = To;
    using msg = T;
    using cont = C;
};

template <class P>
struct recv_shape {
    using role = void;
    using msg = void;
    using cont = lend;
};

template <class From, class T, class C>
struct recv_shape<lrecv<From, T, C>> {
    using role = From;
    using msg = T;
    using cont = C;
};

template <class P>
struct select_shape {
    using recipients = void;
    using labels = type_list<>;
};

template <class Recipients, class... B>
struct select_shape<lselect<Recipients, B...>> {
    using recipients = Recipients;
    using labels = type_list<typename B::label...>;
};

template <class P>
struct rec_shape {
    using label = void;
    using body = lend;
};

template <class L, class B>
struct rec_shape<lrec<L, B>> {
    using label = L;
    using body = B;
};

// All elements share a non-void trait value.
template <class List, template <class> class Trait>
struct all_trait_same;

template <template <class> class Trait>
struct all_trait_same<type_list<>, Trait> : std::false_type {};

template <class T, class... Ts, template <class> class Trait>
struct all_trait_same<type_list<T, Ts...>, Trait>
    : std::bool_constant<!std::is_void_v<typename Trait<T>::type> &&
                         (std::is_same_v<typename Trait<T>::type,
                                         typename Trait<Ts>::type> &&
                          ...)> {};

// Continuations of a send/recv list.
template <class List, template <class> class Shape>
struct shape_conts;

template <template <class> class Shape>
struct shape_conts<type_list<>, Shape> {
    using type = type_list<>;
};

template <class T, class... Ts, template <class> class Shape>
struct shape_conts<type_list<T, Ts...>, Shape> {
    using type = type_list<typename Shape<T>::cont,
                           typename Shape<Ts>::cont...>;
};

// Bodies of an lrec list.
template <class List>
struct rec_bodies;

template <class... Ts>
struct rec_bodies<type_list<Ts...>> {
    using type = type_list<typename rec_shape<Ts>::body...>;
};

// Branch labels of one offer/select, as a list.
template <class P>
struct branch_labels {
    using type = type_list<>;
};

template <class From, class... B>
struct branch_labels<loffer<From, B...>> {
    using type = type_list<typename B::label...>;
};

template <class Recipients, class... B>
struct branch_labels<lselect<Recipients, B...>> {
    using type = type_list<typename B::label...>;
};

// Union of label lists, first-seen order.
template <class Label, class List>
struct label_in_list : std::false_type {};

template <class Label, class... Ls>
struct label_in_list<Label, type_list<Ls...>>
    : std::bool_constant<(std::is_same_v<Label, Ls> || ...)> {};

template <class Acc, class List>
struct union_labels_impl;

template <class Acc>
struct union_labels_impl<Acc, type_list<>> {
    using type = Acc;
};

template <class... Acc, class L, class... Ls>
struct union_labels_impl<type_list<Acc...>, type_list<L, Ls...>> {
    using type = typename union_labels_impl<
        std::conditional_t<label_in_list<L, type_list<Acc...>>::value,
                           type_list<Acc...>, type_list<Acc..., L>>,
        type_list<Ls...>>::type;
};

template <class Acc, class... Lists>
struct union_labels_fold;

template <class Acc>
struct union_labels_fold<Acc> {
    using type = Acc;
};

template <class Acc, class List, class... Rest>
struct union_labels_fold<Acc, List, Rest...> {
    using type = typename union_labels_fold<
        typename union_labels_impl<Acc, List>::type, Rest...>::type;
};

template <class List>
struct union_labels;

template <class... Ps>
struct union_labels<type_list<Ps...>> {
    using type = typename union_labels_fold<
        type_list<>, typename branch_labels<Ps>::type...>::type;
};

// Continuation of P's branch Label, or void when absent.
template <class P, class Label>
struct cont_for_label {
    using type = void;
};

template <class From, class... B, class Label>
struct cont_for_label<loffer<From, B...>, Label> {
    using type = typename lfind_cont<Label, B...>::type;
};

template <class Recipients, class... B, class Label>
struct cont_for_label<lselect<Recipients, B...>, Label> {
    using type = typename lfind_cont<Label, B...>::type;
};

template <class P, class Label>
inline constexpr bool has_label_v =
    !std::is_same_v<typename cont_for_label<P, Label>::type, void> &&
    label_in_list<Label, typename branch_labels<P>::type>::value;

// Parallel lists of (continuations, branch labels) over the
// list elements that have Label.
template <class Label, class List, class Labels>
struct conts_for_label;

template <class Label>
struct conts_for_label<Label, type_list<>, type_list<>> {
    using conts = type_list<>;
    using labels = type_list<>;
};

template <class Head, class List>
struct list_prepend;

template <class Head, class... Ts>
struct list_prepend<Head, type_list<Ts...>> {
    using type = type_list<Head, Ts...>;
};

template <class Label, class P, class... Ps, class L, class... Ls>
struct conts_for_label<Label, type_list<P, Ps...>, type_list<L, Ls...>> {
private:
    using rest = conts_for_label<Label, type_list<Ps...>, type_list<Ls...>>;

public:
    using conts = std::conditional_t<
        has_label_v<P, Label>,
        typename list_prepend<typename cont_for_label<P, Label>::type,
                              typename rest::conts>::type,
        typename rest::conts>;
    using labels = std::conditional_t<has_label_v<P, Label>,
                                      typename list_prepend<
                                          L, typename rest::labels>::type,
                                      typename rest::labels>;
};

// Merge one label's continuations across the list; builds
// the merged branch. Fails when the continuations do not
// merge even with selection insertion available only where
// the caller allows it (AllowInsert).
template <class Label, class List, class Labels, class F, bool AllowInsert>
struct merge_label_branch {
    using parts = conts_for_label<Label, List, Labels>;
    using merged = std::conditional_t<
        AllowInsert,
        merge_or_insert_t<typename parts::conts, typename parts::labels, F>,
        merge_all_t<typename parts::conts, typename parts::labels, F>>;
    using type = std::conditional_t<
        merge_is_ok_v<merged>,
        merge_ok<lbranch<Label, typename merge_type<merged>::type>,
                 merge_needs<merged>::value>,
        merge_fail>;
};

// Merge branch-wise over a label list.
template <class LabelList, class List, class Labels, class F,
          bool AllowInsert>
struct merge_branches;

template <class List, class Labels, class F, bool AllowInsert>
struct merge_branches<type_list<>, List, Labels, F, AllowInsert> {
    using type = merge_ok<type_list<>, false>;
};

template <class L, class... Ls, class List, class Labels, class F,
          bool AllowInsert>
struct merge_branches<type_list<L, Ls...>, List, Labels, F, AllowInsert> {
private:
    using first = typename merge_label_branch<L, List, Labels, F,
                                              AllowInsert>::type;
    using rest = typename merge_branches<type_list<Ls...>, List, Labels, F,
                                         AllowInsert>::type;

private:
    template <class Head, class Tail>
    struct prepend;

    template <class Head, class... Ts>
    struct prepend<Head, type_list<Ts...>> {
        using type = type_list<Head, Ts...>;
    };

public:
    using type = std::conditional_t<
        merge_is_ok_v<first> && merge_is_ok_v<rest>,
        merge_ok<typename prepend<typename merge_type<first>::type,
                                  typename merge_type<rest>::type>::type,
                 merge_needs<first>::value || merge_needs<rest>::value>,
        merge_fail>;
};

// Rebuilds loffer<From, Branches...> / lselect<Recipients,
// Branches...> from a merged branch list.
template <class From, class BranchList>
struct build_offer;

template <class From, class... Bs>
struct build_offer<From, type_list<Bs...>> {
    using type = loffer<From, Bs...>;
};

template <class Recipients, class BranchList>
struct build_select;

template <class Recipients, class... Bs>
struct build_select<Recipients, type_list<Bs...>> {
    using type = lselect<Recipients, Bs...>;
};

// Merge dispatch (defined below).
template <class List, class Labels, class F>
struct merge_dispatch;

template <class List, class Labels, class F, bool = all_same_v<List>>
struct merge_all_impl;

template <class List, class Labels, class F>
struct merge_all_impl<List, Labels, F, true> {
    using type = merge_ok<list_first_t<List>, false>;
};

template <class List, class Labels, class F>
struct merge_all_impl<List, Labels, F, false>
    : merge_dispatch<List, Labels, F> {};

template <class List, class Labels, class F>
struct merge_all {
    using type = typename merge_all_impl<List, Labels, F>::type;
};

// All loffer<From2, ...> with one From2: branch-wise
// merge by label. The offers must carry identical label
// sequences: selection frames are positional indices
// into the selector's branch order, so merging offers
// whose label orders differ would misread selections.
// Differing sequences do not merge; the choice then
// requires selection insertion (when the role is
// informed by the outer selector) or is not projectable.
template <class List, class Labels, class F, bool SameSequences>
struct merge_dispatch_offers_impl;

template <class List, class Labels, class F>
struct merge_dispatch_offers_impl<List, Labels, F, false> {
    using type = merge_fail;
};

template <class List, class Labels, class F>
struct merge_dispatch_offers_impl<List, Labels, F, true> {
    using from = typename loffer_from<list_first_t<List>>::type;
    using merged = typename merge_branches<
        typename union_labels<List>::type, List, Labels, F, true>::type;
    using type = std::conditional_t<
        merge_is_ok_v<merged>,
        merge_ok<typename build_offer<
                     from, typename merge_type<merged>::type>::type,
                 merge_needs<merged>::value>,
        merge_fail>;
};

template <class List, class Labels, class F>
struct merge_dispatch_offers
    : merge_dispatch_offers_impl<
          List, Labels, F,
          all_trait_same<List, branch_labels>::value> {};

// All lsend<S, M, ...>: merge continuations with insertion.
template <class List, class Labels, class F>
struct merge_dispatch_sends {
    using shape = send_shape<list_first_t<List>>;
    using merged = merge_or_insert_t<
        typename shape_conts<List, send_shape>::type, Labels, F>;
    using type = merge_ok<
        lsend<typename shape::role, typename shape::msg,
              typename merge_type<merged>::type>,
        merge_needs<merged>::value>;
};

// All lrecv<S, M, ...>.
template <class List, class Labels, class F>
struct merge_dispatch_recvs {
    using shape = recv_shape<list_first_t<List>>;
    using conts = typename shape_conts<List, recv_shape>::type;
    // Receiving from the selector: the selection frame would
    // be consumed as the message, so insertion is not
    // available; continuations must merge unaided.
    using merged = std::conditional_t<
        std::is_same_v<typename shape::role, F>,
        merge_all_t<conts, Labels, F>, merge_or_insert_t<conts, Labels, F>>;
    using type = std::conditional_t<
        merge_is_ok_v<merged> &&
            (!std::is_same_v<typename shape::role, F> ||
             !merge_needs<merged>::value),
        merge_ok<lrecv<typename shape::role, typename shape::msg,
                       typename merge_type<merged>::type>,
                 merge_needs<merged>::value>,
        merge_fail>;
};

// All lselect with one recipient list and label sequence.
template <class List, class Labels, class F>
struct merge_dispatch_selects {
    using shape = select_shape<list_first_t<List>>;
    using merged = typename merge_branches<typename shape::labels, List,
                                           Labels, F, true>::type;
    using type = std::conditional_t<
        merge_is_ok_v<merged>,
        merge_ok<typename build_select<
                     typename shape::recipients,
                     typename merge_type<merged>::type>::type,
                 merge_needs<merged>::value>,
        merge_fail>;
};

// All lrec<L, ...>: merge bodies; selection insertion
// inside a recursion body is not available for a choice
// made outside it.
template <class List, class Labels, class F>
struct merge_dispatch_recs {
    using label = typename rec_shape<list_first_t<List>>::label;
    using merged = merge_all_t<typename rec_bodies<List>::type, Labels, F>;
    using type = std::conditional_t<
        merge_is_ok_v<merged> && !merge_needs<merged>::value,
        merge_ok<lrec<label, typename merge_type<merged>::type>, false>,
        merge_fail>;
};

template <class P>
struct loffer_trait {
    using type = typename loffer_from<P>::type;
};
template <class P>
struct send_role_trait {
    using type = typename send_shape<P>::role;
};
template <class P>
struct send_msg_trait {
    using type = typename send_shape<P>::msg;
};
template <class P>
struct recv_role_trait {
    using type = typename recv_shape<P>::role;
};
template <class P>
struct recv_msg_trait {
    using type = typename recv_shape<P>::msg;
};
template <class P>
struct select_recips_trait {
    using type = typename select_shape<P>::recipients;
};
template <class P>
struct select_labels_trait {
    using type = typename select_shape<P>::labels;
};
template <class P>
struct rec_label_trait {
    using type = typename rec_shape<P>::label;
};

template <class List, class Labels, class F>
struct merge_dispatch {
private:

    static constexpr bool is_offers =
        all_trait_same<List, loffer_trait>::value;
    static constexpr bool is_sends =
        all_trait_same<List, send_role_trait>::value &&
        all_trait_same<List, send_msg_trait>::value;
    static constexpr bool is_recvs =
        all_trait_same<List, recv_role_trait>::value &&
        all_trait_same<List, recv_msg_trait>::value;
    static constexpr bool is_selects =
        all_trait_same<List, select_recips_trait>::value &&
        all_trait_same<List, select_labels_trait>::value;
    static constexpr bool is_recs =
        all_trait_same<List, rec_label_trait>::value;

public:
    using type = std::conditional_t<
        is_offers, typename merge_dispatch_offers<List, Labels, F>::type,
        std::conditional_t<
            is_sends, typename merge_dispatch_sends<List, Labels, F>::type,
            std::conditional_t<
                is_recvs,
                typename merge_dispatch_recvs<List, Labels, F>::type,
                std::conditional_t<
                    is_selects,
                    typename merge_dispatch_selects<List, Labels, F>::type,
                    std::conditional_t<
                        is_recs,
                        typename merge_dispatch_recs<List, Labels, F>::type,
                        merge_fail>>>>>;
};

// --- informed check ---------------------------------------------------------

// True when P's next action involves F (send to, receive
// from, or offer from F), or P ends or loops: an offer of
// F's selection placed before P is consumed correctly.
template <class H, class F>
struct head_informed : std::false_type {};

template <class F, class T, class C>
struct head_informed<lsend<F, T, C>, F> : std::true_type {};

template <class F, class T, class C>
struct head_informed<lrecv<F, T, C>, F> : std::true_type {};

template <class F, class... B>
struct head_informed<loffer<F, B...>, F> : std::true_type {};

template <class F>
struct head_informed<lend, F> : std::true_type {};

template <class L, class F>
struct head_informed<lvar<L>, F> : std::true_type {};

template <class P, class F>
inline constexpr bool informed_v = head_informed<lunfold_t<P>, F>::value;

template <class List, class F>
struct all_informed;

template <class... Ps, class F>
struct all_informed<type_list<Ps...>, F>
    : std::bool_constant<(informed_v<Ps, F> && ...)> {};

// --- role occurrence (vacuous recursion) --------------------------------------

template <class P, class R>
struct role_occurs : std::false_type {};

template <class From, class To, class T, class C, class R>
struct role_occurs<gmsg<From, To, T, C>, R>
    : std::bool_constant<std::is_same_v<From, R> || std::is_same_v<To, R> ||
                         role_occurs<C, R>::value> {};

template <class L, class C, class R>
struct role_occurs<gbranch<L, C>, R> : role_occurs<C, R> {};

template <class From, class... B, class R>
struct role_occurs<gchoice<From, B...>, R>
    : std::bool_constant<std::is_same_v<From, R> ||
                         (role_occurs<B, R>::value || ...)> {};

template <class L, class B, class R>
struct role_occurs<grec<L, B>, R> : role_occurs<B, R> {};

// --- projection -----------------------------------------------------------------

template <class P, class R, class Roles>
struct project_impl;

template <class P, class R, class Roles>
using project_impl_t = typename project_impl<P, R, Roles>::type;

// Projection of one choice for a non-selector role:
// {type, recipient, ok}.
template <class F, class R, class Roles, class... Branches>
struct choice_projection {
    using projections =
        type_list<project_impl_t<typename Branches::cont, R, Roles>...>;
    using labels = type_list<typename Branches::label...>;
    using merged = merge_all_t<projections, labels, F>;

    static constexpr bool ok =
        merge_is_ok_v<merged> || all_informed<projections, F>::value;
    static constexpr bool recipient =
        merge_is_ok_v<merged> ? merge_needs<merged>::value : true;
    using type = std::conditional_t<
        merge_is_ok_v<merged>, typename merge_type<merged>::type,
        typename make_offer<F, projections, labels>::type>;
};

template <class List>
struct build_recipients;

template <class... Rs>
struct build_recipients<type_list<Rs...>> {
    using type = roles<Rs...>;
};

// Recipients of F's selection: roles (other than F) whose
// choice projection must be notified.
template <class F, class Roles, class... Branches>
struct choice_recipients;

template <class A, class B>
struct list_concat;

template <class... As, class... Bs>
struct list_concat<type_list<As...>, type_list<Bs...>> {
    using type = type_list<As..., Bs...>;
};

template <class... Lists>
struct list_concat_all;

template <>
struct list_concat_all<> {
    using type = type_list<>;
};

template <class L, class... Rest>
struct list_concat_all<L, Rest...> {
    using type =
        typename list_concat<L, typename list_concat_all<Rest...>::type>::type;
};

template <class F, class... Rs, class... Branches>
struct choice_recipients<F, roles<Rs...>, Branches...> {
private:
    template <class R>
    struct entry {
        using type = std::conditional_t<
            !std::is_same_v<R, F> &&
                choice_projection<F, R, roles<Rs...>, Branches...>::recipient,
            type_list<R>, type_list<>>;
    };

    using recipients_list =
        typename list_concat_all<typename entry<Rs>::type...>::type;

public:
    using type = typename build_recipients<recipients_list>::type;
};

template <class R, class Roles>
struct project_impl<gend, R, Roles> {
    using type = lend;
    static constexpr bool ok = true;
};

template <class From, class To, class T, class C, class R, class Roles>
struct project_impl<gmsg<From, To, T, C>, R, Roles> {
private:
    using cont = project_impl<C, R, Roles>;

public:
    static constexpr bool ok = cont::ok;
    using type = std::conditional_t<
        std::is_same_v<R, From>, lsend<To, T, typename cont::type>,
        std::conditional_t<std::is_same_v<R, To>,
                           lrecv<From, T, typename cont::type>,
                           typename cont::type>>;
};

template <class L, class R, class Roles>
struct project_impl<gvar<L>, R, Roles> {
    using type = lvar<L>;
    static constexpr bool ok = true;
};

template <class L, class B, class R, class Roles>
struct project_impl<grec<L, B>, R, Roles> {
private:
    using body = project_impl<B, R, Roles>;

public:
    static constexpr bool ok = body::ok;
    using type = std::conditional_t<role_occurs<B, R>::value,
                                    lrec<L, typename body::type>, lend>;
};

template <class From, class... Branches, class R, class Roles>
struct project_impl<gchoice<From, Branches...>, R, Roles> {
private:
    using selector_case = std::conditional_t<
        std::is_same_v<R, From>,
        lselect<typename choice_recipients<From, Roles, Branches...>::type,
                lbranch<typename Branches::label,
                        project_impl_t<typename Branches::cont, R, Roles>>...>,
        typename choice_projection<From, R, Roles, Branches...>::type>;

public:
    static constexpr bool ok =
        std::is_same_v<R, From>
            ? (project_impl<typename Branches::cont, R, Roles>::ok && ...)
            : choice_projection<From, R, Roles, Branches...>::ok;
    using type = selector_case;
};

template <class G, class R>
struct project {
    using roles_list = typename G::roles_list;
    using impl = project_impl<typename G::body, R, roles_list>;

    static_assert(role_in_v<R, roles_list>,
                  "parley: role is not in the global protocol's "
                  "roles list");
    static_assert(impl::ok,
                  "parley: global choice is not projectable: a role "
                  "cannot learn the choice");

    using type = typename impl::type;
};

}  // namespace detail

template <class G, class Role>
using project_t = typename detail::project<G, Role>::type;

}  // namespace parley
