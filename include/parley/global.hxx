#pragma once

// Global protocols: multiparty session types.
//
// A global protocol describes a conversation among named
// roles from above:
//
//     struct Client {}; struct Server {}; struct Logger {};
//
//     using auth_log = parley::global<
//         parley::roles<Client, Server, Logger>,
//         parley::gseq<
//             parley::gmsg<Client, Server, Auth>,
//             parley::gmsg<Server, Client, Welcome>,
//             parley::grec<Loop, parley::gchoice<Client,
//                 parley::gbranch<Query, parley::gseq<
//                     parley::gmsg<Client, Server, Request>,
//                     parley::gmsg<Server, Logger, LogEntry>,
//                     parley::gmsg<Server, Client, Response>,
//                     parley::gvar<Loop>>>,
//                 parley::gbranch<Quit, parley::gend>>>>>;
//
// Combinators:
//   gmsg<From, To, T, Cont>   From sends a T to To
//   gchoice<From, B...>       From selects a branch;
//                             B is gbranch<Label, Cont>
//   grec<L, Body>             recursive protocol
//   gvar<L>                   recursion variable (tail only)
//   gend                      protocol finished
//   gseq<G...>                left-to-right composition
//
// project_t<G, Role> (projection.hxx) derives each role's
// local protocol. Well-formedness is checked when the
// global protocol is instantiated: roles are distinct and
// nonempty, every message goes between listed roles (never
// to self), every selector is a listed role, branch labels
// are distinct, every gvar is bound and guarded.

#include <cstddef>
#include <type_traits>

#include <parley/protocol.hxx>

namespace parley {

template <class... R>
struct roles {};

struct gend {};

template <class From, class To, class T, class Cont = gend>
struct gmsg {};

template <class Label, class Cont = gend>
struct gbranch {
    using label = Label;
    using cont = Cont;
};

template <class From, class... Branches>
struct gchoice {};

template <class Label, class Body>
struct grec {};

template <class Label>
struct gvar {};

namespace detail {

// --- gseq composition ------------------------------------------------

template <class A, class B>
struct gappend {
    static_assert(always_false<A>::value,
                  "parley: gseq element is not built from "
                  "gmsg/gchoice/grec/gvar/gend");
    using type = gend;
};

template <class B>
struct gappend<gend, B> {
    using type = B;
};

template <class From, class To, class T, class C, class B>
struct gappend<gmsg<From, To, T, C>, B> {
    using type = gmsg<From, To, T, typename gappend<C, B>::type>;
};

template <class From, class... Br, class B>
struct gappend<gchoice<From, Br...>, B> {
    using type = gchoice<
        From, gbranch<typename Br::label,
                      typename gappend<typename Br::cont, B>::type>...>;
};

template <class L, class Body, class B>
struct gappend<grec<L, Body>, B> {
    static_assert(always_false<L>::value,
                  "parley: grec/gvar may only appear last in gseq");
    using type = gend;
};

template <class L, class B>
struct gappend<gvar<L>, B> {
    static_assert(always_false<L>::value,
                  "parley: grec/gvar may only appear last in gseq");
    using type = gend;
};

template <class... Gs>
struct gseq_impl;

template <>
struct gseq_impl<> {
    using type = gend;
};

template <class G>
struct gseq_impl<G> {
    using type = G;
};

template <class G, class... Rest>
struct gseq_impl<G, Rest...> {
    using type = typename gappend<G, typename gseq_impl<Rest...>::type>::type;
};

template <class... Gs>
using gseq_t = typename gseq_impl<Gs...>::type;

// --- structural validity ----------------------------------------------

template <class P>
struct is_global_body : std::false_type {};

template <>
struct is_global_body<gend> : std::true_type {};

template <class From, class To, class T, class C>
struct is_global_body<gmsg<From, To, T, C>> : is_global_body<C> {};

// A gbranch is valid only as a gchoice alternative.
template <class B>
struct is_gbranch : std::false_type {};

template <class L, class C>
struct is_gbranch<gbranch<L, C>> : is_global_body<C> {};

template <class From, class... B>
struct is_global_body<gchoice<From, B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (is_gbranch<B>::value && ...)> {};

template <class L, class B>
struct is_global_body<grec<L, B>> : is_global_body<B> {};

template <class L>
struct is_global_body<gvar<L>> : std::true_type {};

template <class P>
inline constexpr bool is_global_body_v = is_global_body<P>::value;

// Every gchoice in P declares at least one branch.
template <class P>
struct gchoices_nonempty : std::true_type {};

template <class From, class To, class T, class C>
struct gchoices_nonempty<gmsg<From, To, T, C>> : gchoices_nonempty<C> {};

template <class L, class C>
struct gchoices_nonempty<gbranch<L, C>> : gchoices_nonempty<C> {};

template <class From, class... B>
struct gchoices_nonempty<gchoice<From, B...>>
    : std::bool_constant<(sizeof...(B) > 0) &&
                         (gchoices_nonempty<B>::value && ...)> {};

template <class L, class B>
struct gchoices_nonempty<grec<L, B>> : gchoices_nonempty<B> {};

template <class P>
inline constexpr bool gchoices_nonempty_v = gchoices_nonempty<P>::value;

// --- role membership and index ------------------------------------------

template <class R, class Roles>
struct role_index;

template <class R, class... Rs>
struct role_index<R, roles<Rs...>> {
    static constexpr std::size_t value = [] {
        std::size_t idx = 0;
        std::size_t found = static_cast<std::size_t>(-1);
        ((std::is_same_v<R, Rs> ? (found = idx) : 0, ++idx), ...);
        return found;
    }();
};

template <class R, class Roles>
inline constexpr std::size_t role_index_v = role_index<R, Roles>::value;

template <class R, class Roles>
inline constexpr bool role_in_v =
    role_index_v<R, Roles> != static_cast<std::size_t>(-1);

template <class Roles>
struct roles_nonempty : std::false_type {};

template <class... Rs>
struct roles_nonempty<roles<Rs...>>
    : std::bool_constant<(sizeof...(Rs) > 0)> {};

template <class Roles>
struct roles_distinct : std::false_type {};

template <class... Rs>
struct roles_distinct<roles<Rs...>> : distinct_labels<Rs...> {};

// --- well-formedness traits ---------------------------------------------

template <class P, class... Bound>
struct gvars_bound : std::true_type {};

template <class From, class To, class T, class C, class... Bound>
struct gvars_bound<gmsg<From, To, T, C>, Bound...>
    : gvars_bound<C, Bound...> {};

template <class L, class C, class... Bound>
struct gvars_bound<gbranch<L, C>, Bound...> : gvars_bound<C, Bound...> {};

template <class From, class... B, class... Bound>
struct gvars_bound<gchoice<From, B...>, Bound...>
    : std::bool_constant<(gvars_bound<B, Bound...>::value && ...)> {};

template <class L, class B, class... Bound>
struct gvars_bound<grec<L, B>, Bound...> : gvars_bound<B, L, Bound...> {};

template <class L, class... Bound>
struct gvars_bound<gvar<L>, Bound...>
    : std::bool_constant<label_in_v<L, Bound...>> {};

template <class P>
inline constexpr bool gvars_bound_v = gvars_bound<P>::value;

// Guardedness: every gvar<L> sits under a gmsg/gchoice
// inside its grec<L, ...>.
template <class P, class L, bool Guarded>
struct gguarded_check : std::true_type {};

template <class From, class To, class T, class C, class L, bool Guarded>
struct gguarded_check<gmsg<From, To, T, C>, L, Guarded>
    : gguarded_check<C, L, true> {};

template <class BL, class C, class L, bool Guarded>
struct gguarded_check<gbranch<BL, C>, L, Guarded>
    : gguarded_check<C, L, Guarded> {};

template <class From, class... B, class L, bool Guarded>
struct gguarded_check<gchoice<From, B...>, L, Guarded>
    : std::bool_constant<(gguarded_check<B, L, true>::value && ...)> {};

template <class RL, class B, class L, bool Guarded>
struct gguarded_check<grec<RL, B>, L, Guarded>
    : std::conditional_t<std::is_same_v<RL, L>,
                         gguarded_check<B, L, false>,
                         gguarded_check<B, L, Guarded>> {};

template <class VL, class L, bool Guarded>
struct gguarded_check<gvar<VL>, L, Guarded>
    : std::bool_constant<!std::is_same_v<VL, L> || Guarded> {};

template <class P>
struct gall_guarded : std::true_type {};

template <class From, class To, class T, class C>
struct gall_guarded<gmsg<From, To, T, C>> : gall_guarded<C> {};

template <class L, class C>
struct gall_guarded<gbranch<L, C>> : gall_guarded<C> {};

template <class From, class... B>
struct gall_guarded<gchoice<From, B...>>
    : std::bool_constant<(gall_guarded<B>::value && ...)> {};

template <class L, class B>
struct gall_guarded<grec<L, B>>
    : std::bool_constant<gguarded_check<B, L, false>::value &&
                         gall_guarded<B>::value> {};

template <class P>
inline constexpr bool gall_guarded_v = gall_guarded<P>::value;

// No message from a role to itself.
template <class P>
struct gmsg_not_self : std::true_type {};

template <class From, class To, class T, class C>
struct gmsg_not_self<gmsg<From, To, T, C>>
    : std::bool_constant<!std::is_same_v<From, To> &&
                         gmsg_not_self<C>::value> {};

template <class L, class C>
struct gmsg_not_self<gbranch<L, C>> : gmsg_not_self<C> {};

template <class From, class... B>
struct gmsg_not_self<gchoice<From, B...>>
    : std::bool_constant<(gmsg_not_self<B>::value && ...)> {};

template <class L, class B>
struct gmsg_not_self<grec<L, B>> : gmsg_not_self<B> {};

template <class P>
inline constexpr bool gmsg_not_self_v = gmsg_not_self<P>::value;

// Every message endpoint is a listed role.
template <class P, class Roles>
struct gmsg_roles_ok : std::true_type {};

template <class From, class To, class T, class C, class Roles>
struct gmsg_roles_ok<gmsg<From, To, T, C>, Roles>
    : std::bool_constant<role_in_v<From, Roles> && role_in_v<To, Roles> &&
                         gmsg_roles_ok<C, Roles>::value> {};

template <class L, class C, class Roles>
struct gmsg_roles_ok<gbranch<L, C>, Roles> : gmsg_roles_ok<C, Roles> {};

template <class From, class... B, class Roles>
struct gmsg_roles_ok<gchoice<From, B...>, Roles>
    : std::bool_constant<(gmsg_roles_ok<B, Roles>::value && ...)> {};

template <class L, class B, class Roles>
struct gmsg_roles_ok<grec<L, B>, Roles> : gmsg_roles_ok<B, Roles> {};

// Every choice selector is a listed role.
template <class P, class Roles>
struct gchoice_selectors_ok : std::true_type {};

template <class From, class To, class T, class C, class Roles>
struct gchoice_selectors_ok<gmsg<From, To, T, C>, Roles>
    : gchoice_selectors_ok<C, Roles> {};

template <class L, class C, class Roles>
struct gchoice_selectors_ok<gbranch<L, C>, Roles>
    : gchoice_selectors_ok<C, Roles> {};

template <class From, class... B, class Roles>
struct gchoice_selectors_ok<gchoice<From, B...>, Roles>
    : std::bool_constant<
          role_in_v<From, Roles> &&
          (gchoice_selectors_ok<B, Roles>::value && ...)> {};

template <class L, class B, class Roles>
struct gchoice_selectors_ok<grec<L, B>, Roles>
    : gchoice_selectors_ok<B, Roles> {};

// Branch labels are distinct in every choice.
template <class P>
struct gchoices_distinct : std::true_type {};

template <class From, class To, class T, class C>
struct gchoices_distinct<gmsg<From, To, T, C>> : gchoices_distinct<C> {};

template <class L, class C>
struct gchoices_distinct<gbranch<L, C>> : gchoices_distinct<C> {};

template <class From, class... B>
struct gchoices_distinct<gchoice<From, B...>>
    : std::bool_constant<distinct_labels<typename B::label...>::value &&
                         (gchoices_distinct<B>::value && ...)> {};

template <class L, class B>
struct gchoices_distinct<grec<L, B>> : gchoices_distinct<B> {};

template <class P>
inline constexpr bool gchoices_distinct_v = gchoices_distinct<P>::value;

}  // namespace detail

template <class... Gs>
using gseq = detail::gseq_t<Gs...>;

template <class Roles, class Body>
struct global {
    using roles_list = Roles;
    using body = Body;

    static_assert(detail::roles_nonempty<Roles>::value,
                  "parley: roles list must not be empty");
    static_assert(detail::roles_distinct<Roles>::value,
                  "parley: duplicate role in roles list");
    static_assert(detail::gchoices_nonempty_v<Body>,
                  "parley: gchoice must declare at least one "
                  "branch");
    static_assert(detail::is_global_body_v<Body>,
                  "parley: global protocol body is not built from "
                  "gmsg/gchoice/grec/gvar/gend");
    static_assert(detail::gvars_bound_v<Body>,
                  "parley: gvar<...> used outside its grec<...>");
    static_assert(detail::gall_guarded_v<Body>,
                  "parley: unguarded recursion in global protocol: "
                  "every gvar<...> must sit under a gmsg/gchoice "
                  "inside its grec<...>");
    static_assert(detail::gmsg_not_self_v<Body>,
                  "parley: global message from a role to itself is "
                  "not allowed");
    static_assert(detail::gmsg_roles_ok<Body, Roles>::value,
                  "parley: role is not in the global protocol's "
                  "roles list");
    static_assert(detail::gchoice_selectors_ok<Body, Roles>::value,
                  "parley: choice selector is not a role in the "
                  "roles list");
    static_assert(detail::gchoices_distinct_v<Body>,
                  "parley: duplicate branch label in global choice");
};

}  // namespace parley
