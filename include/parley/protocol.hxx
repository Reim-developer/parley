#pragma once

// Protocol combinators: a session protocol written as a type.
//
// A protocol describes one side of a conversation:
//
//     using auth_query = parley::rec<Loop,
//         parley::recv<Auth,
//         parley::offer<
//             parley::branch<Query, parley::recv<Request,
//                                   parley::send<Response,
//                                   parley::var<Loop>>>>,
//             parley::branch<Quit, parley::end>>>>;
//
// Combinators:
//   send<T, Cont>    send a T, then continue as Cont
//   recv<T, Cont>    receive a T, then continue as Cont
//   select<B...>     this side chooses a branch (internal choice)
//   offer<B...>      the peer chooses; this side handles every
//                    branch (external choice)
//   branch<L, Cont>  one labeled branch of a choice
//   rec<L, Body>     recursive protocol; var<L> jumps back
//   var<L>           recursion variable (tail position only)
//   end              protocol finished
//
// Continuations default to end, and seq<...> composes steps
// left-to-right as sugar over the same core:
//
//     using p = parley::seq<parley::send<Auth>,
//                           parley::recv<Welcome>,
//                           parley::end>;
//
// dual_t<P> is the peer's view of P: send and recv swap,
// select and offer swap, labels and recursion structure are
// preserved. dual is an involution: dual_t<dual_t<P>> is P.
//
// Recursion must be guarded: a var<L> must sit under a
// send/recv/select/offer inside its rec<L, ...>, so every
// loop iteration performs at least one communication step.
// Unguarded recursion is a compile-time error.

#include <cstddef>
#include <type_traits>
#include <variant>

namespace parley {

struct end {};

template <class T, class Cont = end>
struct send {};

template <class T, class Cont = end>
struct recv {};

template <class Label, class Cont = end>
struct branch {
    using label = Label;
    using cont = Cont;
};

template <class... Branches>
struct select {};

template <class... Branches>
struct offer {};

template <class Label, class Body>
struct rec {};

template <class Label>
struct var {};

namespace detail {

template <class T>
struct always_false : std::false_type {};

// --- shape checks -------------------------------------------------

template <class P>
struct is_protocol : std::false_type {};

template <>
struct is_protocol<end> : std::true_type {};

template <class T, class C>
struct is_protocol<send<T, C>> : is_protocol<C> {};

template <class T, class C>
struct is_protocol<recv<T, C>> : is_protocol<C> {};

// A branch is valid only as a select/offer alternative:
// branch<L, C> alone is not a protocol.
template <class B>
struct is_branch : std::false_type {};

template <class L, class C>
struct is_branch<branch<L, C>> : is_protocol<C> {};

template <class... B>
struct is_protocol<select<B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (is_branch<B>::value && ...)> {};

template <class... B>
struct is_protocol<offer<B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (is_branch<B>::value && ...)> {};

template <class L, class B>
struct is_protocol<rec<L, B>> : is_protocol<B> {};

template <class L>
struct is_protocol<var<L>> : std::true_type {};

template <class P>
inline constexpr bool is_protocol_v = is_protocol<P>::value;

// Every select/offer in P declares at least one branch.
template <class P>
struct choices_nonempty : std::true_type {};

template <class T, class C>
struct choices_nonempty<send<T, C>> : choices_nonempty<C> {};

template <class T, class C>
struct choices_nonempty<recv<T, C>> : choices_nonempty<C> {};

template <class L, class C>
struct choices_nonempty<branch<L, C>> : choices_nonempty<C> {};

template <class... B>
struct choices_nonempty<select<B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (choices_nonempty<B>::value && ...)> {};

template <class... B>
struct choices_nonempty<offer<B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (choices_nonempty<B>::value && ...)> {};

template <class L, class B>
struct choices_nonempty<rec<L, B>> : choices_nonempty<B> {};

template <class P>
inline constexpr bool choices_nonempty_v = choices_nonempty<P>::value;

// --- label helpers ------------------------------------------------

template <class L, class... Ls>
inline constexpr bool label_in_v = (std::is_same_v<L, Ls> || ...);

template <class... Ls>
struct distinct_labels;

template <>
struct distinct_labels<> : std::true_type {};

template <class L, class... Ls>
struct distinct_labels<L, Ls...>
    : std::bool_constant<!label_in_v<L, Ls...> &&
                         distinct_labels<Ls...>::value> {};

// Every choice in P has distinct branch labels.
template <class P>
struct choices_distinct : std::true_type {};

template <class T, class C>
struct choices_distinct<send<T, C>> : choices_distinct<C> {};

template <class T, class C>
struct choices_distinct<recv<T, C>> : choices_distinct<C> {};

template <class L, class C>
struct choices_distinct<branch<L, C>> : choices_distinct<C> {};

template <class... B>
struct choices_distinct<select<B...>>
    : std::bool_constant<
          distinct_labels<typename B::label...>::value &&
          (choices_distinct<B>::value && ...)> {};

template <class... B>
struct choices_distinct<offer<B...>>
    : std::bool_constant<
          distinct_labels<typename B::label...>::value &&
          (choices_distinct<B>::value && ...)> {};

template <class L, class B>
struct choices_distinct<rec<L, B>> : choices_distinct<B> {};

template <class P>
inline constexpr bool choices_distinct_v = choices_distinct<P>::value;

// Every var<L> in P is bound by an enclosing rec<L, ...>.
template <class P, class... Bound>
struct vars_bound : std::true_type {};

template <class T, class C, class... Bound>
struct vars_bound<send<T, C>, Bound...> : vars_bound<C, Bound...> {};

template <class T, class C, class... Bound>
struct vars_bound<recv<T, C>, Bound...> : vars_bound<C, Bound...> {};

template <class L, class C, class... Bound>
struct vars_bound<branch<L, C>, Bound...> : vars_bound<C, Bound...> {};

template <class... B, class... Bound>
struct vars_bound<select<B...>, Bound...>
    : std::bool_constant<(vars_bound<B, Bound...>::value && ...)> {};

template <class... B, class... Bound>
struct vars_bound<offer<B...>, Bound...>
    : std::bool_constant<(vars_bound<B, Bound...>::value && ...)> {};

template <class L, class B, class... Bound>
struct vars_bound<rec<L, B>, Bound...> : vars_bound<B, L, Bound...> {};

template <class L, class... Bound>
struct vars_bound<var<L>, Bound...>
    : std::bool_constant<label_in_v<L, Bound...>> {};

template <class P>
inline constexpr bool vars_bound_v = vars_bound<P>::value;

// --- duality ------------------------------------------------------

template <class P>
struct dual;

template <>
struct dual<end> {
    using type = end;
};

template <class T, class C>
struct dual<send<T, C>> {
    using type = recv<T, typename dual<C>::type>;
};

template <class T, class C>
struct dual<recv<T, C>> {
    using type = send<T, typename dual<C>::type>;
};

template <class L, class C>
struct dual<branch<L, C>> {
    using type = branch<L, typename dual<C>::type>;
};

template <class... B>
struct dual<select<B...>> {
    using type = offer<typename dual<B>::type...>;
};

template <class... B>
struct dual<offer<B...>> {
    using type = select<typename dual<B>::type...>;
};

template <class L, class B>
struct dual<rec<L, B>> {
    using type = rec<L, typename dual<B>::type>;
};

template <class L>
struct dual<var<L>> {
    using type = var<L>;
};

}  // namespace detail

template <class P>
using dual_t = typename detail::dual<P>::type;

namespace detail {

// --- substitution and unfolding -----------------------------------
//
// subst<P, L, R> replaces var<L> in P with R. An inner
// rec<L, ...> shadows the outer binding and stops the
// substitution below it.

template <class P, class L, class R>
struct subst {
    using type = P;
};

template <class T, class C, class L, class R>
struct subst<send<T, C>, L, R> {
    using type = send<T, typename subst<C, L, R>::type>;
};

template <class T, class C, class L, class R>
struct subst<recv<T, C>, L, R> {
    using type = recv<T, typename subst<C, L, R>::type>;
};

template <class BL, class C, class L, class R>
struct subst<branch<BL, C>, L, R> {
    using type = branch<BL, typename subst<C, L, R>::type>;
};

template <class... B, class L, class R>
struct subst<select<B...>, L, R> {
    using type = select<typename subst<B, L, R>::type...>;
};

template <class... B, class L, class R>
struct subst<offer<B...>, L, R> {
    using type = offer<typename subst<B, L, R>::type...>;
};

template <class RL, class B, class L, class R>
struct subst<rec<RL, B>, L, R> {
    using type = std::conditional_t<std::is_same_v<RL, L>, rec<RL, B>,
                                    rec<RL, typename subst<B, L, R>::type>>;
};

template <class VL, class L, class R>
struct subst<var<VL>, L, R> {
    using type = std::conditional_t<std::is_same_v<VL, L>, R, var<VL>>;
};

template <class P, class L, class R>
using subst_t = typename subst<P, L, R>::type;

// unfold<P> exposes the head action of P: rec bodies are
// unfolded (var replaced by the whole rec) until the head
// is send/recv/select/offer/end. The depth budget turns
// unguarded recursion (rec<L, var<L>> and friends) into a
// readable compile-time error instead of an infinite
// instantiation.

template <class P, std::size_t Depth>
struct unfold_impl {
    using type = P;
};

template <class L, class B, std::size_t Depth>
struct unfold_impl<rec<L, B>, Depth> {
    static_assert(Depth > 0,
                  "parley: unguarded recursion in protocol: every "
                  "var<...> must sit under a send/recv/select/offer "
                  "inside its rec<...>");
    using type =
        typename unfold_impl<subst_t<B, L, rec<L, B>>, Depth - 1>::type;
};

template <class L, class B>
struct unfold_impl<rec<L, B>, 0> {
    static_assert(always_false<L>::value,
                  "parley: unguarded recursion in protocol: every "
                  "var<...> must sit under a send/recv/select/offer "
                  "inside its rec<...>");
    using type = end;
};

template <class P>
using unfold_t = typename unfold_impl<P, 64>::type;

// --- head analysis --------------------------------------------------

enum class head_kind { send, recv, select, offer, end };

template <class P>
struct head_of {
    using type = unfold_t<P>;
};

template <class P>
using head_t = typename head_of<P>::type;

// Total: a non-action head reports end so that head
// analysis never hard-errors on invalid protocols; the
// curated protocol-validity static_asserts remain the
// diagnostic for those types.
template <class H>
struct head_kind_of : std::integral_constant<head_kind, head_kind::end> {};

template <>
struct head_kind_of<end> : std::integral_constant<head_kind, head_kind::end> {
};

template <class T, class C>
struct head_kind_of<send<T, C>>
    : std::integral_constant<head_kind, head_kind::send> {};

template <class T, class C>
struct head_kind_of<recv<T, C>>
    : std::integral_constant<head_kind, head_kind::recv> {};

template <class... B>
struct head_kind_of<select<B...>>
    : std::integral_constant<head_kind, head_kind::select> {};

template <class... B>
struct head_kind_of<offer<B...>>
    : std::integral_constant<head_kind, head_kind::offer> {};

template <class P>
inline constexpr head_kind head_kind_v = head_kind_of<head_t<P>>::value;

// The unfolded head is an action (send/recv/select/
// offer/end), not a bare branch or another non-action.
template <class H>
struct head_is_action : std::false_type {};

template <>
struct head_is_action<end> : std::true_type {};

template <class T, class C>
struct head_is_action<send<T, C>> : std::true_type {};

template <class T, class C>
struct head_is_action<recv<T, C>> : std::true_type {};

template <class... B>
struct head_is_action<select<B...>> : std::true_type {};

template <class... B>
struct head_is_action<offer<B...>> : std::true_type {};

template <class P>
inline constexpr bool head_is_action_v =
    head_is_action<head_t<P>>::value;

// True when the unfolded head is a bare branch, which
// is only meaningful inside select/offer.
template <class H>
struct head_is_branch : std::false_type {};

template <class L, class C>
struct head_is_branch<branch<L, C>> : std::true_type {};

template <class P>
inline constexpr bool head_is_branch_v =
    head_is_branch<head_t<P>>::value;

// Message type of a send/recv head; monostate for other heads
// so that diagnostics static_asserts can fire in order.
template <class H>
struct head_msg {
    using type = std::monostate;
};

template <class T, class C>
struct head_msg<send<T, C>> {
    using type = T;
};

template <class T, class C>
struct head_msg<recv<T, C>> {
    using type = T;
};

template <class P>
using head_msg_t = typename head_msg<head_t<P>>::type;

// Continuation after a send/recv head; P itself as a harmless
// fallback for other heads.
template <class H>
struct head_cont {
    using type = H;
};

template <class T, class C>
struct head_cont<send<T, C>> {
    using type = C;
};

template <class T, class C>
struct head_cont<recv<T, C>> {
    using type = C;
};

template <class P>
using next_t = typename head_cont<head_t<P>>::type;

// Branch lookup on a select/offer head.
template <class H, class Label>
struct branch_index {
    static constexpr std::size_t value = static_cast<std::size_t>(-1);
};

template <class... B, class Label>
struct branch_index<select<B...>, Label> {
    static constexpr std::size_t value = [] {
        std::size_t idx = 0;
        std::size_t found = static_cast<std::size_t>(-1);
        ((std::is_same_v<typename B::label, Label> ? (found = idx) : 0,
          ++idx),
         ...);
        return found;
    }();
};

template <class... B, class Label>
struct branch_index<offer<B...>, Label> {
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
inline constexpr std::size_t branch_index_v =
    branch_index<head_t<P>, Label>::value;

template <class Label, class... B>
struct find_cont {
    using type = end;  // fallback; membership is asserted separately
};

template <class Label, class B0, class... Rest>
struct find_cont<Label, B0, Rest...> {
    using type = std::conditional_t<
        std::is_same_v<typename B0::label, Label>, typename B0::cont,
        typename find_cont<Label, Rest...>::type>;
};

template <class H, class Label>
struct branch_cont_of {
    using type = end;
};

template <class... B, class Label>
struct branch_cont_of<select<B...>, Label> {
    using type = typename find_cont<Label, B...>::type;
};

template <class... B, class Label>
struct branch_cont_of<offer<B...>, Label> {
    using type = typename find_cont<Label, B...>::type;
};

template <class P, class Label>
using branch_cont_t = typename branch_cont_of<head_t<P>, Label>::type;

template <class H>
struct branch_count : std::integral_constant<std::size_t, 0> {};

template <class... B>
struct branch_count<select<B...>>
    : std::integral_constant<std::size_t, sizeof...(B)> {};

template <class... B>
struct branch_count<offer<B...>>
    : std::integral_constant<std::size_t, sizeof...(B)> {};

template <class P>
inline constexpr std::size_t branch_count_v = branch_count<head_t<P>>::value;

// --- seq sugar ------------------------------------------------------
//
// append<First, Rest> splices Rest after First: into the
// continuation of send/recv, and into every branch of a
// choice. rec/var may only appear last (Rest must be end).

template <class First, class Rest>
struct append;

template <class Rest>
struct append<end, Rest> {
    using type = Rest;
};

template <class T, class C, class Rest>
struct append<send<T, C>, Rest> {
    using type = send<T, typename append<C, Rest>::type>;
};

template <class T, class C, class Rest>
struct append<recv<T, C>, Rest> {
    using type = recv<T, typename append<C, Rest>::type>;
};

template <class L, class C, class Rest>
struct append<branch<L, C>, Rest> {
    using type = branch<L, typename append<C, Rest>::type>;
};

template <class... B, class Rest>
struct append<select<B...>, Rest> {
    using type = select<typename append<B, Rest>::type...>;
};

template <class... B, class Rest>
struct append<offer<B...>, Rest> {
    using type = offer<typename append<B, Rest>::type...>;
};

template <class L, class B, class Rest>
struct append<rec<L, B>, Rest> {
    static_assert(std::is_same_v<Rest, end>,
                  "parley: rec<...> must be the last element of "
                  "seq<...>; write the continuation inside the rec "
                  "body instead");
    using type = rec<L, B>;
};

template <class L, class Rest>
struct append<var<L>, Rest> {
    static_assert(std::is_same_v<Rest, end>,
                  "parley: var<...> must be the last element of "
                  "seq<...>; a recursion jump is a tail position");
    using type = var<L>;
};

template <class First, class Rest>
using append_t = typename append<First, Rest>::type;

template <class... Steps>
struct seq_impl;

template <>
struct seq_impl<> {
    using type = end;
};

template <class P>
struct seq_impl<P> {
    using type = P;
};

template <class P, class... Rest>
struct seq_impl<P, Rest...> {
    using type = append_t<P, typename seq_impl<Rest...>::type>;
};

}  // namespace detail

// seq<Steps...> is the protocol itself: steps composed
// left-to-right over the continuation core.
template <class... Steps>
using seq = typename detail::seq_impl<Steps...>::type;

}  // namespace parley
