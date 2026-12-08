#pragma once

// Protocol fingerprints.
//
// protocol_fingerprint_v<P> is a 64-bit FNV-1a hash over a
// canonical structural encoding of P:
//
//   end            0x00
//   send<T, C>     0x01, payload_tag<T> as u64 LE, enc(C)
//   recv<T, C>     0x02, payload_tag<T> as u64 LE, enc(C)
//   select<B...>   0x03, count u32 LE, then per branch
//                  label_id<L> as u64 LE, enc(continuation)
//   offer<B...>    0x04, as select
//   rec<L, B>      0x05, enc(B) with L bound
//   var<L>         0x06, de Bruijn index of L u32 LE
//
// The encoding uses no compiler-specific type names, so
// the value is identical across compilers and platforms
// for the same protocol, payload tags, and label ids.
// Fingerprints are directional: send and recv encode
// differently, so the peer check compares against
// protocol_fingerprint_v<dual_t<Local>>. rec label names
// do not contribute (de Bruijn indices), so alpha-renamed
// protocols fingerprint equally. seq<...> participates
// through its expansion.
//
// Customization points:
//
//   label_id<L>::value     distinguishes branch labels.
//                          Every branch label in a
//                          fingerprinted protocol must
//                          have an explicit
//                          specialization with an id
//                          distinct from the protocol's
//                          other labels; fingerprinting
//                          a protocol with an
//                          unassigned or duplicated
//                          label id is a compile-time
//                          error. Protocols that are
//                          never fingerprinted (for
//                          example in-memory sessions
//                          from make_pair) need no
//                          label ids.
//   payload_tag<T>::value  identifies a payload type by
//                          its wire encoding. Built in
//                          for arithmetic types (kind and
//                          width), enums (underlying tag
//                          mixed with 0xe0), std::string,
//                          std::vector<T>, std::optional<T>,
//                          std::array<T, N>, std::pair,
//                          std::tuple. Two distinct
//                          enums with the same underlying
//                          type share a tag by default.
//                          Struct payloads have no
//                          default tag: specialize
//                          payload_tag, or derive one
//                          from the field tags with
//                          field_tags<Fields...>.
//
// The fingerprint encoding is part of parley's wire
// compatibility surface: two parley versions compute the
// same fingerprint for the same protocol and tags. The
// 64-bit hash detects version skew and misconfiguration;
// it is not authentication, and collisions are possible
// in principle.

#include <array>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <parley/codec.hxx>
#include <parley/protocol.hxx>

namespace parley {

template <class L>
struct label_id : std::integral_constant<std::uint64_t, 0> {
    // Present only on the primary template: fingerprint
    // encoding rejects labels whose label_id still
    // carries this marker (no explicit specialization).
    static constexpr bool parley_label_id_unassigned = true;
};

template <class L>
inline constexpr std::uint64_t label_id_v = label_id<L>::value;

namespace detail {

template <class L, class = void>
struct label_id_unassigned : std::false_type {};

template <class L>
struct label_id_unassigned<
    L, std::void_t<decltype(label_id<L>::parley_label_id_unassigned)>>
    : std::true_type {};

template <class L>
inline constexpr bool label_id_assigned_v =
    !label_id_unassigned<L>::value;

}  // namespace detail

namespace detail {

constexpr std::uint64_t fnv_offset = 14695981039346656037ull;
constexpr std::uint64_t fnv_prime = 1099511628211ull;

constexpr std::uint64_t fnv_mix_byte(std::uint64_t h, std::uint8_t b) {
    return (h ^ b) * fnv_prime;
}

constexpr std::uint64_t fnv_mix_u64(std::uint64_t h, std::uint64_t v) {
    for (int i = 0; i < 8; ++i) {
        h = fnv_mix_byte(h, static_cast<std::uint8_t>(v & 0xff));
        v >>= 8;
    }
    return h;
}

constexpr std::uint64_t fnv_mix_u32(std::uint64_t h, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        h = fnv_mix_byte(h, static_cast<std::uint8_t>(v & 0xff));
        v >>= 8;
    }
    return h;
}

constexpr std::uint64_t tag_mix(std::uint64_t seed, std::uint64_t v) {
    return fnv_mix_u64(seed, v);
}

// Kind codes are identity-based, never signedness-based:
// char signedness differs across platforms, and the tag
// must not. Width is sizeof(T), the wire width; where a
// platform gives a type a different width (long), the
// fingerprint reflects the encoding difference.
template <class T>
constexpr std::uint64_t arithmetic_tag() {
    std::uint64_t kind = 0;
    if constexpr (std::is_same_v<T, bool>) {
        kind = 1;
    } else if constexpr (std::is_same_v<T, char> ||
                         std::is_same_v<T, signed char> ||
                         std::is_same_v<T, unsigned char>) {
        kind = 5;
    } else if constexpr (std::is_integral_v<T> && std::is_signed_v<T>) {
        kind = 2;
    } else if constexpr (std::is_integral_v<T>) {
        kind = 3;
    } else if constexpr (std::is_floating_point_v<T> &&
                         !std::is_same_v<T, long double>) {
        kind = 4;
    }
    return kind == 0 ? 0 : (kind * 256 + sizeof(T));
}

}  // namespace detail

template <class T, class Enable = void>
struct payload_tag {
    static_assert(
        detail::always_false<T>::value,
        "parley: no payload_tag for this payload type; "
        "specialize parley::payload_tag<T>, or derive "
        "codec<T> from parley::struct_codec to derive "
        "the tag from the field types");
};

template <class T>
struct payload_tag<T, std::enable_if_t<detail::arithmetic_tag<T>() != 0>>
    : std::integral_constant<std::uint64_t, detail::arithmetic_tag<T>()> {};

template <class E>
struct payload_tag<E, std::enable_if_t<std::is_enum_v<E>>>
    : std::integral_constant<std::uint64_t,
                             detail::tag_mix(0xe0,
                                             payload_tag<
                                                 std::underlying_type_t<E>>::
                                                 value)> {};

template <>
struct payload_tag<std::string>
    : std::integral_constant<std::uint64_t,
                             detail::tag_mix(0x737472ull, 0)> {};

// std::vector<std::uint8_t> encodes as raw bytes, unlike
// the generic vector codec (count plus framed elements),
// so it carries a distinct tag: the arithmetic tag of
// uint8_t equals char's, and the generic vector tag
// would collide with vector<char> although the wire
// encodings differ.
template <>
struct payload_tag<std::vector<std::uint8_t>>
    : std::integral_constant<std::uint64_t,
                             detail::tag_mix(0x62797465ull, 0)> {};

template <class T>
struct payload_tag<std::vector<T>>
    : std::integral_constant<std::uint64_t,
                             detail::tag_mix(0x766563ull,
                                             payload_tag<T>::value)> {};

template <class T>
struct payload_tag<std::optional<T>>
    : std::integral_constant<std::uint64_t,
                             detail::tag_mix(0x6f7074ull,
                                             payload_tag<T>::value)> {};

template <class T, std::size_t N>
struct payload_tag<std::array<T, N>>
    : std::integral_constant<std::uint64_t,
                             detail::tag_mix(detail::tag_mix(0x617272ull,
                                                            payload_tag<T>::
                                                                value),
                                             static_cast<std::uint64_t>(N))> {
};

template <class A, class B>
struct payload_tag<std::pair<A, B>>
    : std::integral_constant<std::uint64_t,
                             detail::tag_mix(detail::tag_mix(0x70616972ull,
                                                            payload_tag<A>::
                                                                value),
                                             payload_tag<B>::value)> {};

namespace detail {

template <class... Ts>
struct tuple_tag;

template <>
struct tuple_tag<> : std::integral_constant<std::uint64_t, 0x7475706cull> {};

template <class H, class... Rest>
struct tuple_tag<H, Rest...>
    : std::integral_constant<std::uint64_t,
                             tag_mix(tuple_tag<Rest...>::value,
                                     payload_tag<H>::value)> {};

template <class... Fs>
struct fields_tag;

template <>
struct fields_tag<> : std::integral_constant<std::uint64_t, 0x666c64ull> {};

template <class H, class... Rest>
struct fields_tag<H, Rest...>
    : std::integral_constant<std::uint64_t,
                             tag_mix(fields_tag<Rest...>::value,
                                     payload_tag<H>::value)> {};

// Payload tag derived from a struct_codec field list:
// when codec<T> derives from struct_codec<T, Fields...>
// and no explicit payload_tag<T> specialization exists,
// the tag is the fields_tag of the field types, in
// declaration order. An explicit specialization always
// takes precedence.
template <class List>
struct fields_tag_of;

template <class... Fs>
struct fields_tag_of<std::tuple<Fs...>> : fields_tag<Fs...> {};

template <class T, class = void>
struct struct_payload_tag : std::false_type {
    static constexpr bool derived = false;
};

template <class T>
struct struct_payload_tag<
    T, std::void_t<typename codec<T>::parley_field_types>>
    : std::true_type {
    static constexpr bool derived = true;
    static constexpr std::uint64_t value =
        fields_tag_of<typename codec<T>::parley_field_types>::value;
};

}  // namespace detail

template <class T>
struct payload_tag<
    T, std::enable_if_t<detail::struct_payload_tag<T>::derived>>
    : std::integral_constant<std::uint64_t,
                             detail::struct_payload_tag<T>::value> {};

template <class... Ts>
struct payload_tag<std::tuple<Ts...>>
    : std::integral_constant<std::uint64_t,
                             detail::tuple_tag<Ts...>::value> {};

// Derives a struct payload tag from its field types, in
// declaration order:
//   template <>
//   struct parley::payload_tag<Point>
//       : parley::field_tags<double, double> {};
template <class... Fields>
using field_tags = detail::fields_tag<Fields...>;

template <class T>
inline constexpr std::uint64_t payload_tag_v = payload_tag<T>::value;

namespace detail {

template <class... Labels>
struct binder_list {};

template <class L, class List>
struct binder_index;

template <class A, class B>
struct label_list_concat;

template <class... As, class... Bs>
struct label_list_concat<binder_list<As...>, binder_list<Bs...>> {
    using type = binder_list<As..., Bs...>;
};

// Branch labels occurring in a protocol, in walk order
// (a label type may occur more than once).
template <class P>
struct fp_labels;

template <class... Ps>
struct fp_labels_concat;

template <>
struct fp_labels_concat<> {
    using type = binder_list<>;
};

template <class H, class... Rest>
struct fp_labels_concat<H, Rest...> {
    using type = typename label_list_concat<
        typename fp_labels<H>::type,
        typename fp_labels_concat<Rest...>::type>::type;
};

template <>
struct fp_labels<end> {
    using type = binder_list<>;
};

template <class T, class C>
struct fp_labels<send<T, C>> {
    using type = typename fp_labels<C>::type;
};

template <class T, class C>
struct fp_labels<recv<T, C>> {
    using type = typename fp_labels<C>::type;
};

template <class L, class C>
struct fp_labels<branch<L, C>> {
    using type = typename label_list_concat<
        binder_list<L>, typename fp_labels<C>::type>::type;
};

template <class... B>
struct fp_labels<select<B...>> {
    using type = typename fp_labels_concat<B...>::type;
};

template <class... B>
struct fp_labels<offer<B...>> {
    using type = typename fp_labels_concat<B...>::type;
};

template <class L, class B>
struct fp_labels<rec<L, B>> {
    using type = typename fp_labels<B>::type;
};

template <class L>
struct fp_labels<var<L>> {
    using type = binder_list<>;
};

// Distinct label types must carry distinct ids.
// Unassigned labels are left to the per-branch
// diagnostic so a missing specialization reports once,
// as missing, rather than also as a duplicate of the
// default 0.
template <class L, class List>
struct label_id_unique_in;

template <class L>
struct label_id_unique_in<L, binder_list<>> : std::true_type {};

template <class L, class H, class... Rest>
struct label_id_unique_in<L, binder_list<H, Rest...>>
    : std::bool_constant<
          (!label_id_assigned_v<L> || !label_id_assigned_v<H> ||
           std::is_same_v<L, H> || label_id_v<L> != label_id_v<H>) &&
          label_id_unique_in<L, binder_list<Rest...>>::value> {};

template <class List>
struct label_ids_distinct;

template <>
struct label_ids_distinct<binder_list<>> : std::true_type {};

template <class H, class... Rest>
struct label_ids_distinct<binder_list<H, Rest...>>
    : std::bool_constant<
          label_id_unique_in<H, binder_list<Rest...>>::value &&
          label_ids_distinct<binder_list<Rest...>>::value> {};

template <class List>
inline constexpr bool label_ids_distinct_v =
    label_ids_distinct<List>::value;

template <class L>
struct binder_index<L, binder_list<>>
    : std::integral_constant<std::uint32_t, 0xffffffffu> {};

template <class L, class... Rest>
struct binder_index<L, binder_list<L, Rest...>>
    : std::integral_constant<std::uint32_t, 0> {};

template <class L, class H, class... Rest>
struct binder_index<L, binder_list<H, Rest...>>
    : std::integral_constant<std::uint32_t,
                             binder_index<L, binder_list<Rest...>>::value ==
                                     0xffffffffu
                                 ? 0xffffffffu
                                 : binder_index<L, binder_list<Rest...>>::
                                           value +
                                       1> {};

template <class P, class Binders>
struct fingerprint_impl;

template <class Binders>
struct fingerprint_impl<end, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return fnv_mix_byte(h, 0x00);
    }
};

template <class T, class C, class Binders>
struct fingerprint_impl<send<T, C>, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return fingerprint_impl<C, Binders>::value(
            fnv_mix_u64(fnv_mix_byte(h, 0x01), payload_tag_v<T>));
    }
};

template <class T, class C, class Binders>
struct fingerprint_impl<recv<T, C>, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return fingerprint_impl<C, Binders>::value(
            fnv_mix_u64(fnv_mix_byte(h, 0x02), payload_tag_v<T>));
    }
};

template <class Binders, class... B>
struct branches_fp;

template <class Binders>
struct branches_fp<Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) { return h; }
};

template <class Binders, class L, class C, class... Rest>
struct branches_fp<Binders, branch<L, C>, Rest...> {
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
        return branches_fp<Binders, Rest...>::value(
            fingerprint_impl<C, Binders>::value(
                fnv_mix_u64(h, label_id_v<L>)));
    }
};

template <class... B, class Binders>
struct fingerprint_impl<select<B...>, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return branches_fp<Binders, B...>::value(
            fnv_mix_u32(fnv_mix_byte(h, 0x03),
                        static_cast<std::uint32_t>(sizeof...(B))));
    }
};

template <class... B, class Binders>
struct fingerprint_impl<offer<B...>, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return branches_fp<Binders, B...>::value(
            fnv_mix_u32(fnv_mix_byte(h, 0x04),
                        static_cast<std::uint32_t>(sizeof...(B))));
    }
};

template <class L, class B, class Binders>
struct fingerprint_impl<rec<L, B>, Binders>;

template <class L, class B, class... Ls>
struct fingerprint_impl<rec<L, B>, binder_list<Ls...>> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return fingerprint_impl<B, binder_list<L, Ls...>>::value(
            fnv_mix_byte(h, 0x05));
    }
};

template <class L, class Binders>
struct fingerprint_impl<var<L>, Binders> {
    static constexpr std::uint64_t value(std::uint64_t h) {
        return fnv_mix_u32(fnv_mix_byte(h, 0x06),
                           binder_index<L, Binders>::value);
    }
};

}  // namespace detail

template <class P>
struct protocol_fingerprint
    : std::integral_constant<
          std::uint64_t,
          detail::fingerprint_impl<P, detail::binder_list<>>::value(
              detail::fnv_offset)> {
    static_assert(
        detail::label_ids_distinct_v<
            typename detail::fp_labels<P>::type>,
        "parley: duplicate label_id in this protocol; "
        "distinct branch labels must have distinct "
        "label_id values — assign a unique id to each "
        "label");
};

template <class P>
inline constexpr std::uint64_t protocol_fingerprint_v =
    protocol_fingerprint<P>::value;

}  // namespace parley
