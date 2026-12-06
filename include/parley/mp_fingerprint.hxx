#pragma once

// Multiparty protocol fingerprints.
//
// local_fingerprint_v<P, Roles> is a 64-bit FNV-1a hash
// over a canonical structural encoding of a local
// protocol:
//
//   lend               0x00
//   lsend<To, T, C>    0x11, role index of To (u32 LE),
//                      payload_tag<T> (u64 LE), enc(C)
//   lrecv<From, T, C>  0x12, as lsend
//   lselect<Rc, B...>  0x13, recipients bitmask (u64 LE,
//                      bit i set iff role i is a
//                      recipient), count (u32 LE), per
//                      branch label_id (u64 LE), enc(cont)
//   loffer<F, B...>    0x14, role index of F (u32 LE),
//                      count, branches as lselect
//   lrec<L, B>         0x15, enc(B) with L bound
//   lvar<L>            0x16, de Bruijn index (u32 LE)
//
// Role identity is positional: a role contributes its
// index in the roles list. Two global protocols that
// differ only in role type names fingerprint equally;
// two that differ in role order do not.
//
// global_fingerprint_v<G> mixes the role count and the
// per-role local fingerprints in roles-list order. The
// interaction mapping is implied by the local encodings
// (every send, recv, and select names its peer by
// index). Values are identical across compilers for the
// same protocol, payload tags, and label ids; the
// customization points and identity limits of
// fingerprint.hxx apply unchanged.

#include <cstddef>
#include <cstdint>
#include <type_traits>

#include <parley/fingerprint.hxx>
#include <parley/global.hxx>
#include <parley/local.hxx>
#include <parley/projection.hxx>

namespace parley {

namespace detail {

template <class P, class Roles, class Binders>
struct local_fp_impl;

template <class Roles, class Binders>
struct local_fp_impl<lend, Roles, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return fnv_mix_byte(h, 0x00);
    }
};

template <class To, class T, class C, class Roles, class Binders>
struct local_fp_impl<lsend<To, T, C>, Roles, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return local_fp_impl<C, Roles, Binders>::value(fnv_mix_u64(
            fnv_mix_u32(fnv_mix_byte(h, 0x11),
                        static_cast<std::uint32_t>(
                            role_index_v<To, Roles>)),
            payload_tag_v<T>));
    }
};

template <class From, class T, class C, class Roles, class Binders>
struct local_fp_impl<lrecv<From, T, C>, Roles, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return local_fp_impl<C, Roles, Binders>::value(fnv_mix_u64(
            fnv_mix_u32(fnv_mix_byte(h, 0x12),
                        static_cast<std::uint32_t>(
                            role_index_v<From, Roles>)),
            payload_tag_v<T>));
    }
};

template <class Roles, class Binders, class... B>
struct lbranches_fp;

template <class Roles, class Binders>
struct lbranches_fp<Roles, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) { return h; }
};

template <class Roles, class Binders, class L, class C, class... Rest>
struct lbranches_fp<Roles, Binders, lbranch<L, C>, Rest...> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        static_assert(
            label_id_assigned_v<L>,
            "parley: no label_id for this branch label; "
            "fingerprinted protocols require an explicit "
            "id per branch label — specialize "
            "parley::label_id<L> with an id distinct from "
            "the protocol's other labels (e.g. template "
            "<> struct parley::label_id<MyLabel> : "
            "std::integral_constant<std::uint64_t, 1> {})");
        return lbranches_fp<Roles, Binders, Rest...>::value(
            local_fp_impl<C, Roles, Binders>::value(
                fnv_mix_u64(h, label_id_v<L>)));
    }
};

// Branch labels occurring in a local protocol, in walk
// order (a label type may occur more than once).
template <class P>
struct lfp_labels;

template <class... Ps>
struct lfp_labels_concat;

template <>
struct lfp_labels_concat<> {
    using type = binder_list<>;
};

template <class H, class... Rest>
struct lfp_labels_concat<H, Rest...> {
    using type = typename label_list_concat<
        typename lfp_labels<H>::type,
        typename lfp_labels_concat<Rest...>::type>::type;
};

template <>
struct lfp_labels<lend> {
    using type = binder_list<>;
};

template <class To, class T, class C>
struct lfp_labels<lsend<To, T, C>> {
    using type = typename lfp_labels<C>::type;
};

template <class From, class T, class C>
struct lfp_labels<lrecv<From, T, C>> {
    using type = typename lfp_labels<C>::type;
};

template <class L, class C>
struct lfp_labels<lbranch<L, C>> {
    using type = typename label_list_concat<
        binder_list<L>, typename lfp_labels<C>::type>::type;
};

template <class Rc, class... B>
struct lfp_labels<lselect<Rc, B...>> {
    using type = typename lfp_labels_concat<B...>::type;
};

template <class F, class... B>
struct lfp_labels<loffer<F, B...>> {
    using type = typename lfp_labels_concat<B...>::type;
};

template <class L, class B>
struct lfp_labels<lrec<L, B>> {
    using type = typename lfp_labels<B>::type;
};

template <class L>
struct lfp_labels<lvar<L>> {
    using type = binder_list<>;
};

// Branch labels of a global protocol: the union over
// all roles' projections.
template <class G, class... Rs>
struct global_fp_labels;

template <class G>
struct global_fp_labels<G> {
    using type = binder_list<>;
};

template <class G, class R, class... Rest>
struct global_fp_labels<G, R, Rest...> {
    using type = typename label_list_concat<
        typename lfp_labels<project_t<G, R>>::type,
        typename global_fp_labels<G, Rest...>::type>::type;
};

template <class G, class Roles>
struct global_fp_labels_of;

template <class G, class... Rs>
struct global_fp_labels_of<G, roles<Rs...>> {
    using type = typename global_fp_labels<G, Rs...>::type;
};

template <class Rc, class Roles>
struct recipients_mask;

template <class... Rs, class Roles>
struct recipients_mask<roles<Rs...>, Roles> {
    static constexpr std::uint64_t value =
        ((std::uint64_t{1} << role_index_v<Rs, Roles>) | ... |
         std::uint64_t{0});
};

template <class Rc, class... B, class Roles, class Binders>
struct local_fp_impl<lselect<Rc, B...>, Roles, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return lbranches_fp<Roles, Binders, B...>::value(fnv_mix_u32(
            fnv_mix_u64(fnv_mix_byte(h, 0x13),
                        recipients_mask<Rc, Roles>::value),
            static_cast<std::uint32_t>(sizeof...(B))));
    }
};

template <class F, class... B, class Roles, class Binders>
struct local_fp_impl<loffer<F, B...>, Roles, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return lbranches_fp<Roles, Binders, B...>::value(fnv_mix_u32(
            fnv_mix_u32(fnv_mix_byte(h, 0x14),
                        static_cast<std::uint32_t>(
                            role_index_v<F, Roles>)),
            static_cast<std::uint32_t>(sizeof...(B))));
    }
};

template <class L, class B, class Roles, class... Ls>
struct local_fp_impl<lrec<L, B>, Roles, binder_list<Ls...>> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return local_fp_impl<B, Roles, binder_list<L, Ls...>>::value(
            fnv_mix_byte(h, 0x15));
    }
};

template <class L, class Roles, class Binders>
struct local_fp_impl<lvar<L>, Roles, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return fnv_mix_u32(fnv_mix_byte(h, 0x16),
                           binder_index<L, Binders>::value);
    }
};

template <class G, class... Rs>
struct global_fp_impl;

template <class G>
struct global_fp_impl<G> {
    static constexpr std::uint64_t value(std::uint64_t h) { return h; }
};

template <class G, class R, class... Rest>
struct global_fp_impl<G, R, Rest...> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return global_fp_impl<G, Rest...>::value(fnv_mix_u64(
            h, local_fp_impl<project_t<G, R>, typename G::roles_list,
                             binder_list<>>::value(fnv_offset)));
    }
};

template <class G, class Roles>
struct global_fp_of;

template <class G, class... Rs>
struct global_fp_of<G, roles<Rs...>> {
    static constexpr std::uint64_t value =
        global_fp_impl<G, Rs...>::value(fnv_mix_u32(
            fnv_mix_byte(fnv_offset, 0x47),
            static_cast<std::uint32_t>(sizeof...(Rs))));
};

}  // namespace detail

template <class P, class Roles>
struct local_fingerprint
    : std::integral_constant<
          std::uint64_t,
          detail::local_fp_impl<P, Roles, detail::binder_list<>>::value(
              detail::fnv_offset)> {
    static_assert(
        detail::label_ids_distinct_v<
            typename detail::lfp_labels<P>::type>,
        "parley: duplicate label_id in this protocol; "
        "distinct branch labels must have distinct "
        "label_id values — assign a unique id to each "
        "label");
};

template <class P, class Roles>
inline constexpr std::uint64_t local_fingerprint_v =
    local_fingerprint<P, Roles>::value;

template <class G>
struct global_fingerprint
    : std::integral_constant<
          std::uint64_t,
          detail::global_fp_of<G, typename G::roles_list>::value> {
    static_assert(
        detail::label_ids_distinct_v<typename detail::global_fp_labels_of<
            G, typename G::roles_list>::type>,
        "parley: duplicate label_id in this protocol; "
        "distinct branch labels must have distinct "
        "label_id values — assign a unique id to each "
        "label");
};

template <class G>
inline constexpr std::uint64_t global_fingerprint_v =
    global_fingerprint<G>::value;

}  // namespace parley
