#pragma once

// Message codecs: how a message value becomes frame payload
// bytes and back.
//
// parley::codec<T> is the customization point. Specialize it
// for your message types when the defaults do not fit:
//
//     template <>
//     struct parley::codec<MyMessage> {
//         static std::vector<std::uint8_t> encode(const MyMessage& m);
//         static parley::result<MyMessage> decode(
//             const std::uint8_t* data, std::size_t size);
//     };
//
// Built-in codecs:
//   - Arithmetic types (integers, bool, float, double) use a
//     fixed-width little-endian encoding: the value's bit
//     pattern in little-endian byte order. This is portable
//     across architectures and endianness. long double has
//     no portable encoding and is rejected.
//   - std::string and std::vector<std::uint8_t> encode as
//     their raw bytes; the frame's length prefix delimits
//     them, so no inner length is stored.
//   - Composite codecs (struct_codec and the container
//     codecs) frame every field as a 4-byte little-endian
//     length prefix followed by the field's payload, so
//     variable-length fields compose in any position.
//     Decoders validate every length before reading.
// A message type with no codec is rejected at send/recv.
// parley::memcpy_codec<T> is an explicit opt-in base for
// same-architecture links: it encodes the object
// representation, including any padding bytes, and assumes
// both peers share endianness and layout. Padding bytes are
// part of the encoding, so equal values with different
// padding encode differently; prefer struct_codec unless
// the object representation is exactly what must cross.
//
// decode() must reject malformed input by returning
// error::decode_failed; it must never read past `size`.
// The built-in composite codecs also reject payloads
// nested deeper than 128 composite levels (see the
// decode depth budget below), so recursive message
// types cannot overflow the stack on hostile input.
//
// Two optional members let the endpoint avoid allocating on
// the send path:
//
//   static void encode_into(const T& value,
//                           std::vector<std::uint8_t>& out);
//       Appends the encoding to `out` instead of returning
//       a fresh vector. The endpoint reuses one buffer, so
//       steady-state sends do not allocate.
//
//   static constexpr std::size_t encoded_size = N;
//   static void encode_fixed(const T& value,
//                            std::uint8_t* out);
//       For fixed-size encodings: writes exactly
//       encoded_size bytes to `out`. Small fixed encodings
//       are written to a stack buffer.
//
// A specialization providing only encode()/decode() keeps
// working; the endpoint falls back to encode().

#include <array>
#include <cstdint>
#include <cstring>
#include <memory>
#include <new>
#include <optional>
#include <stdexcept>
#include <string>
#include <tuple>
#include <type_traits>
#include <utility>
#include <vector>

#include <parley/result.hxx>

namespace parley {

template <class T, class Enable = void>
struct codec;

namespace detail {

inline void append_le(std::vector<std::uint8_t>& out, std::uint64_t bits,
                      std::size_t width) {
    const std::size_t old = out.size();
    out.resize(old + width);
    for (std::size_t i = 0; i < width; ++i) {
        out[old + i] =
            static_cast<std::uint8_t>((bits >> (8 * i)) & 0xff);
    }
}

inline void store_le(std::uint8_t* out, std::uint64_t bits,
                     std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) {
        out[i] = static_cast<std::uint8_t>((bits >> (8 * i)) & 0xff);
    }
}

inline std::uint64_t read_le(const std::uint8_t* data, std::size_t width) {
    std::uint64_t bits = 0;
    for (std::size_t i = 0; i < width; ++i) {
        bits |= static_cast<std::uint64_t>(data[i]) << (8 * i);
    }
    return bits;
}

// --- decode depth budget --------------------------------------------
//
// Composite decoders recurse once per payload nesting
// level for recursive message types, so an unbounded
// payload could overflow the stack instead of failing
// cleanly. Built-in composite codecs therefore count
// decode nesting depth and reject payloads nested
// deeper than max_decode_depth composite levels with
// error::decode_failed. The bound also caps the
// nesting of any accepted value, so recursive
// destruction of an accepted value stays shallow.

inline constexpr std::size_t max_decode_depth = 128;

inline std::size_t& decode_depth_counter() {
    thread_local std::size_t depth = 0;
    return depth;
}

struct decode_depth_guard {
    bool entered = false;

    decode_depth_guard() {
        std::size_t& depth = decode_depth_counter();
        if (depth < max_decode_depth) {
            ++depth;
            entered = true;
        }
    }

    ~decode_depth_guard() {
        if (entered) --decode_depth_counter();
    }

    decode_depth_guard(const decode_depth_guard&) = delete;
    decode_depth_guard& operator=(const decode_depth_guard&) = delete;

    bool ok() const { return entered; }
};

// --- codec capability detection -----------------------------------

template <class T, class = void>
struct has_encode_into : std::false_type {};

template <class T>
struct has_encode_into<
    T, std::void_t<decltype(codec<T>::encode_into(
           std::declval<const T&>(),
           std::declval<std::vector<std::uint8_t>&>()))>> : std::true_type {};

template <class T>
inline constexpr bool has_encode_into_v = has_encode_into<T>::value;

template <class T, class = void>
struct codec_fixed_size {
    static constexpr bool is_fixed = false;
    static constexpr std::size_t value = 0;
};

template <class T>
struct codec_fixed_size<
    T, std::void_t<decltype(codec<T>::encode_fixed(
                       std::declval<const T&>(),
                       std::declval<std::uint8_t*>())),
                   decltype(codec<T>::encoded_size)>> {
    static constexpr bool is_fixed = true;
    static constexpr std::size_t value = codec<T>::encoded_size;
};

template <class T>
inline constexpr bool codec_is_fixed_v = codec_fixed_size<T>::is_fixed;

template <class T>
inline constexpr std::size_t codec_fixed_size_v =
    codec_fixed_size<T>::value;

// Appends the encoding of `value` to `out`, using
// encode_into when the codec provides it.
template <class T>
void encode_into(const T& value, std::vector<std::uint8_t>& out) {
    if constexpr (has_encode_into_v<T>) {
        codec<T>::encode_into(value, out);
    } else {
        const auto bytes = codec<T>::encode(value);
        const std::size_t old = out.size();
        out.resize(old + bytes.size());
        if (!bytes.empty()) {
            std::memcpy(out.data() + old, bytes.data(), bytes.size());
        }
    }
}

// --- field framing --------------------------------------------------
//
// Composite codecs frame every field as a 4-byte little-endian
// length prefix followed by the field's payload. Variable-length
// fields therefore compose in any position.

template <class T>
void encode_field(const T& value, std::vector<std::uint8_t>& out) {
    if constexpr (codec_is_fixed_v<T>) {
        append_le(out, codec_fixed_size_v<T>, 4);
        const std::size_t at = out.size();
        out.resize(at + codec_fixed_size_v<T>);
        codec<T>::encode_fixed(value, out.data() + at);
    } else {
        const std::size_t at = out.size();
        out.resize(at + 4);
        encode_into<T>(value, out);
        store_le(out.data() + at, out.size() - at - 4, 4);
    }
}

// Reads one field at `pos`. On success `field` points into `data`,
// `field_size` is the field length, and `pos` advances past the
// field. Returns false when the length prefix or the field would
// run past `size`.
inline bool read_field(const std::uint8_t* data, std::size_t size,
                       std::size_t& pos, const std::uint8_t*& field,
                       std::size_t& field_size) {
    if (pos > size || size - pos < 4) return false;
    const std::uint32_t length =
        static_cast<std::uint32_t>(read_le(data + pos, 4));
    pos += 4;
    if (size - pos < length) return false;
    field = data + pos;
    field_size = length;
    pos += length;
    return true;
}

// Decodes one value, mapping allocation failure to
// decode_failed: a value that cannot be represented in
// available memory is undecodable, and the failure must
// not escape as an exception on a receive path. This
// also covers user codecs whose decode allocates.
template <class T>
result<T> decode_value(const std::uint8_t* data, std::size_t size) {
    try {
        return codec<T>::decode(data, size);
    } catch (const std::bad_alloc&) {
        return error::decode_failed;
    } catch (const std::length_error&) {
        return error::decode_failed;
    }
}

template <class T>
bool decode_field_into(const std::uint8_t* data, std::size_t size,
                       std::size_t& pos, T& out) {
    const std::uint8_t* field = nullptr;
    std::size_t field_size = 0;
    if (!read_field(data, size, pos, field, field_size)) return false;
    auto decoded = decode_value<T>(field, field_size);
    if (!decoded) return false;
    out = std::move(decoded).value();
    return true;
}

template <class M>
struct member_type;

template <class C, class F>
struct member_type<F C::*> {
    using type = F;
};

template <class M>
using member_type_t = typename member_type<M>::type;

// Fixed-size members for struct_codec when every field codec is
// fixed-size.
template <class T, bool AllFixed, auto... Fields>
struct struct_fixed;

template <class T, auto... Fields>
struct struct_fixed<T, true, Fields...> {
    static constexpr std::size_t encoded_size =
        ((4 + codec_fixed_size_v<member_type_t<decltype(Fields)>>) + ... +
         std::size_t{0});

    static void encode_fixed(const T& value, std::uint8_t* out) {
        std::size_t at = 0;
        [[maybe_unused]] auto one = [&](auto field) {
            using F = member_type_t<decltype(field)>;
            store_le(out + at, codec_fixed_size_v<F>, 4);
            at += 4;
            codec<F>::encode_fixed(value.*field, out + at);
            at += codec_fixed_size_v<F>;
        };
        (one(Fields), ...);
    }
};

template <class T, auto... Fields>
struct struct_fixed<T, false, Fields...> {};

// Fixed-size members for the optional codec when the inner
// codec is fixed-size.
template <class T, bool Fixed>
struct optional_fixed;

template <class T>
struct optional_fixed<T, true> {
    static constexpr std::size_t encoded_size =
        1 + codec_fixed_size_v<T>;

    static void encode_fixed(const std::optional<T>& value,
                             std::uint8_t* out) {
        out[0] = value ? std::uint8_t{1} : std::uint8_t{0};
        if (value) {
            codec<T>::encode_fixed(*value, out + 1);
        } else {
            std::memset(out + 1, 0, codec_fixed_size_v<T>);
        }
    }
};

template <class T>
struct optional_fixed<T, false> {};

// Fixed-size members for the array codec when the element
// codec is fixed-size.
template <class T, std::size_t N, bool Fixed>
struct array_fixed;

template <class T, std::size_t N>
struct array_fixed<T, N, true> {
    static constexpr std::size_t encoded_size =
        N * (4 + codec_fixed_size_v<T>);

    static void encode_fixed(const std::array<T, N>& value,
                             std::uint8_t* out) {
        std::size_t at = 0;
        for (const T& element : value) {
            store_le(out + at, codec_fixed_size_v<T>, 4);
            at += 4;
            codec<T>::encode_fixed(element, out + at);
            at += codec_fixed_size_v<T>;
        }
    }
};

template <class T, std::size_t N>
struct array_fixed<T, N, false> {};

// Fixed-size members for pair/tuple codecs.
template <class A, class B, bool Fixed>
struct pair_fixed;

template <class A, class B>
struct pair_fixed<A, B, true> {
    static constexpr std::size_t encoded_size =
        4 + codec_fixed_size_v<A> + 4 + codec_fixed_size_v<B>;

    static void encode_fixed(const std::pair<A, B>& value,
                             std::uint8_t* out) {
        store_le(out, codec_fixed_size_v<A>, 4);
        codec<A>::encode_fixed(value.first, out + 4);
        store_le(out + 4 + codec_fixed_size_v<A>,
                 codec_fixed_size_v<B>, 4);
        codec<B>::encode_fixed(value.second,
                               out + 8 + codec_fixed_size_v<A>);
    }
};

template <class A, class B>
struct pair_fixed<A, B, false> {};

template <bool Fixed, class... Ts>
struct tuple_fixed;

template <class... Ts>
struct tuple_fixed<true, Ts...> {
    static constexpr std::size_t encoded_size =
        ((4 + codec_fixed_size_v<Ts>) + ... + std::size_t{0});

    static void encode_fixed(const std::tuple<Ts...>& value,
                             std::uint8_t* out) {
        std::size_t at = 0;
        auto one = [&](const auto& element) {
            using E = std::decay_t<decltype(element)>;
            store_le(out + at, codec_fixed_size_v<E>, 4);
            at += 4;
            codec<E>::encode_fixed(element, out + at);
            at += codec_fixed_size_v<E>;
        };
        std::apply([&](const Ts&... elements) { (one(elements), ...); },
                   value);
    }
};

template <class... Ts>
struct tuple_fixed<false, Ts...> {};

// --- built-in codec implementations -------------------------------

template <class T>
struct arithmetic_codec {
    static constexpr std::size_t encoded_size = sizeof(T);

    static void encode_fixed(const T& value, std::uint8_t* out) {
        if constexpr (std::is_floating_point_v<T>) {
            using Bits = std::conditional_t<sizeof(T) == 4, std::uint32_t,
                                            std::uint64_t>;
            Bits bits = 0;
            std::memcpy(&bits, &value, sizeof(T));
            store_le(out, bits, sizeof(T));
        } else if constexpr (std::is_same_v<T, bool>) {
            out[0] = value ? std::uint8_t{1} : std::uint8_t{0};
        } else {
            using Unsigned = std::make_unsigned_t<T>;
            store_le(out, static_cast<Unsigned>(value), sizeof(T));
        }
    }

    static void encode_into(const T& value,
                            std::vector<std::uint8_t>& out) {
        const std::size_t at = out.size();
        out.resize(at + sizeof(T));
        encode_fixed(value, out.data() + at);
    }

    static std::vector<std::uint8_t> encode(const T& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<T> decode(const std::uint8_t* data, std::size_t size) {
        if (size != sizeof(T)) return error::decode_failed;
        if constexpr (std::is_floating_point_v<T>) {
            using Bits = std::conditional_t<sizeof(T) == 4, std::uint32_t,
                                            std::uint64_t>;
            const Bits bits = static_cast<Bits>(read_le(data, sizeof(T)));
            T value{};
            std::memcpy(&value, &bits, sizeof(T));
            return value;
        } else if constexpr (std::is_same_v<T, bool>) {
            if (data[0] > 1) return error::decode_failed;
            return data[0] == 1;
        } else {
            using Unsigned = std::make_unsigned_t<T>;
            const Unsigned bits =
                static_cast<Unsigned>(read_le(data, sizeof(T)));
            T value{};
            std::memcpy(&value, &bits, sizeof(T));
            return value;
        }
    }
};

}  // namespace detail

// Explicit opt-in codec encoding the object representation of
// T. Use as a base:
//
//     template <>
//     struct parley::codec<Raw> : parley::memcpy_codec<Raw> {};
//
// The encoding includes padding bytes and assumes both peers
// share endianness and layout. T must be trivially copyable.
template <class T>
struct memcpy_codec {
    static_assert(std::is_trivially_copyable_v<T>,
                  "parley: memcpy_codec requires a trivially copyable type");
    static constexpr std::size_t encoded_size = sizeof(T);

    static void encode_fixed(const T& value, std::uint8_t* out) {
        std::memcpy(out, &value, sizeof(T));
    }

    static void encode_into(const T& value,
                            std::vector<std::uint8_t>& out) {
        const std::size_t at = out.size();
        out.resize(at + sizeof(T));
        encode_fixed(value, out.data() + at);
    }

    static std::vector<std::uint8_t> encode(const T& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<T> decode(const std::uint8_t* data, std::size_t size) {
        if (size != sizeof(T)) return error::decode_failed;
        T value{};
        std::memcpy(&value, data, sizeof(T));
        return value;
    }
};

// Enumerations encode as their underlying type. Decoding
// accepts any underlying value: enumerator validity is not
// portably checkable in C++17, so a value outside the
// enumerator set decodes to an unnamed enumerator value.
// Validate after decoding when the peer is untrusted and
// the value drives a switch.
template <class T>
struct codec<T, std::enable_if_t<std::is_enum_v<T>>> {
    using underlying = std::underlying_type_t<T>;

    static constexpr std::size_t encoded_size = sizeof(underlying);

    static void encode_fixed(const T& value, std::uint8_t* out) {
        codec<underlying>::encode_fixed(
            static_cast<underlying>(value), out);
    }

    static void encode_into(const T& value,
                            std::vector<std::uint8_t>& out) {
        codec<underlying>::encode_into(
            static_cast<underlying>(value), out);
    }

    static std::vector<std::uint8_t> encode(const T& value) {
        return codec<underlying>::encode(
            static_cast<underlying>(value));
    }

    static result<T> decode(const std::uint8_t* data, std::size_t size) {
        auto inner = codec<underlying>::decode(data, size);
        if (!inner) return inner.error_info();
        return static_cast<T>(inner.value());
    }
};

// long double is excluded from the arithmetic codec: the x87
// 80-bit format carries indeterminate padding bits, so no portable
// encoding exists. It is rejected at send/recv with a curated
// diagnostic; a user specialization remains available.
template <class T>
struct codec<T, std::enable_if_t<std::is_arithmetic_v<T> &&
                                 !std::is_same_v<T, long double>>>
    : detail::arithmetic_codec<T> {};

template <>
struct codec<std::string> {
    static void encode_into(const std::string& value,
                            std::vector<std::uint8_t>& out) {
        const std::size_t old = out.size();
        out.resize(old + value.size());
        if (!value.empty()) {
            std::memcpy(out.data() + old, value.data(), value.size());
        }
    }
    static std::vector<std::uint8_t> encode(const std::string& value) {
        return {value.begin(), value.end()};
    }
    static result<std::string> decode(const std::uint8_t* data,
                                      std::size_t size) {
        if (size == 0) return std::string{};
        try {
            return std::string(reinterpret_cast<const char*>(data),
                               size);
        } catch (const std::bad_alloc&) {
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
    }
};

template <>
struct codec<std::vector<std::uint8_t>> {
    static void encode_into(const std::vector<std::uint8_t>& value,
                            std::vector<std::uint8_t>& out) {
        const std::size_t old = out.size();
        out.resize(old + value.size());
        if (!value.empty()) {
            std::memcpy(out.data() + old, value.data(), value.size());
        }
    }
    static std::vector<std::uint8_t> encode(
        const std::vector<std::uint8_t>& value) {
        return value;
    }
    static result<std::vector<std::uint8_t>> decode(
        const std::uint8_t* data, std::size_t size) {
        if (size == 0) return std::vector<std::uint8_t>{};
        try {
            return std::vector<std::uint8_t>(data, data + size);
        } catch (const std::bad_alloc&) {
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
    }
};

// std::vector<T>: a 4-byte little-endian element count,
// then each element as a framed field. Decoding rejects a
// count whose fields cannot fit, any truncated field, and
// trailing bytes. (std::vector<std::uint8_t> above encodes
// as raw bytes instead.)
template <class T>
struct codec<std::vector<T>> {
    static void encode_into(const std::vector<T>& value,
                            std::vector<std::uint8_t>& out) {
        detail::append_le(out, value.size(), 4);
        for (const T& element : value) {
            detail::encode_field(element, out);
        }
    }

    static std::vector<std::uint8_t> encode(const std::vector<T>& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<std::vector<T>> decode(const std::uint8_t* data,
                                         std::size_t size) {
        detail::decode_depth_guard guard;
        if (!guard.ok()) return error::decode_failed;
        if (size < 4) return error::decode_failed;
        const std::uint32_t count =
            static_cast<std::uint32_t>(detail::read_le(data, 4));
        // Every field carries its 4-byte prefix plus its
        // payload; for a fixed-size element codec the
        // payload length is known, so the count is
        // bounded by the full field size. The bound runs
        // before any allocation sized by the count, so a
        // hostile count cannot amplify a small payload
        // into a huge reservation.
        const std::size_t field_min =
            detail::codec_is_fixed_v<T>
                ? 4 + detail::codec_fixed_size_v<T>
                : 4;
        if (count > (size - 4) / field_min) return error::decode_failed;
        std::vector<T> value;
        try {
            value.reserve(count);
            std::size_t pos = 4;
            for (std::uint32_t i = 0; i < count; ++i) {
                // Heap-allocate the element slot: a stack
                // slot would size this frame by sizeof(T)
                // even on the rejection path.
                auto element = std::make_unique<T>();
                if (!detail::decode_field_into(data, size, pos,
                                               *element)) {
                    return error::decode_failed;
                }
                value.push_back(std::move(*element));
            }
            if (pos != size) return error::decode_failed;
        } catch (const std::bad_alloc&) {
            // The decoded value cannot be represented in
            // available memory; the payload is rejected
            // as undecodable rather than propagating the
            // allocation failure to the caller.
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
        return value;
    }
};

// std::optional<T>: a tag byte (0 = nullopt, 1 = value)
// followed by the value's encoding when present. When T's
// codec is fixed-size, the encoding is always 1 + size
// bytes (nullopt writes zero payload bytes), so the
// optional codec is fixed-size too. Any other tag is
// rejected.
template <class T>
struct codec<std::optional<T>>
    : detail::optional_fixed<T, detail::codec_is_fixed_v<T>> {
    static void encode_into(const std::optional<T>& value,
                            std::vector<std::uint8_t>& out) {
        out.push_back(value ? std::uint8_t{1} : std::uint8_t{0});
        if constexpr (detail::codec_is_fixed_v<T>) {
            const std::size_t at = out.size();
            out.resize(at + detail::codec_fixed_size_v<T>, 0);
            if (value) {
                codec<T>::encode_fixed(*value, out.data() + at);
            }
        } else if (value) {
            detail::encode_into<T>(*value, out);
        }
    }

    static std::vector<std::uint8_t> encode(
        const std::optional<T>& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<std::optional<T>> decode(const std::uint8_t* data,
                                           std::size_t size) {
        detail::decode_depth_guard guard;
        if (!guard.ok()) return error::decode_failed;
        if (size < 1) return error::decode_failed;
        if (data[0] > 1) return error::decode_failed;
        if constexpr (detail::codec_is_fixed_v<T>) {
            if (size != 1 + detail::codec_fixed_size_v<T>) {
                return error::decode_failed;
            }
        }
        if (data[0] == 0) {
            if constexpr (!detail::codec_is_fixed_v<T>) {
                if (size != 1) return error::decode_failed;
            }
            return std::optional<T>{};
        }
        auto inner = detail::decode_value<T>(data + 1, size - 1);
        if (!inner) return inner.error_info();
        try {
            return std::optional<T>{std::move(inner).value()};
        } catch (const std::bad_alloc&) {
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
    }
};

// std::array<T, N>: N framed fields in order. Decoding
// requires exactly N fields and exact consumption. Fixed-
// size when the element codec is.
template <class T, std::size_t N>
struct codec<std::array<T, N>>
    : detail::array_fixed<T, N, detail::codec_is_fixed_v<T>> {
    static void encode_into(const std::array<T, N>& value,
                            std::vector<std::uint8_t>& out) {
        for (const T& element : value) {
            detail::encode_field(element, out);
        }
    }

    static std::vector<std::uint8_t> encode(
        const std::array<T, N>& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<std::array<T, N>> decode(const std::uint8_t* data,
                                           std::size_t size) {
        detail::decode_depth_guard guard;
        if (!guard.ok()) return error::decode_failed;
        try {
            std::array<T, N> value{};
            std::size_t pos = 0;
            for (T& element : value) {
                if (!detail::decode_field_into(data, size, pos, element)) {
                    return error::decode_failed;
                }
            }
            if (pos != size) return error::decode_failed;
            return value;
        } catch (const std::bad_alloc&) {
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
    }
};

// std::pair<A, B>: field(A) followed by field(B).
// Fixed-size when both element codecs are.
template <class A, class B>
struct codec<std::pair<A, B>>
    : detail::pair_fixed<A, B, detail::codec_is_fixed_v<A> &&
                                   detail::codec_is_fixed_v<B>> {
    static void encode_into(const std::pair<A, B>& value,
                            std::vector<std::uint8_t>& out) {
        detail::encode_field(value.first, out);
        detail::encode_field(value.second, out);
    }

    static std::vector<std::uint8_t> encode(
        const std::pair<A, B>& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<std::pair<A, B>> decode(const std::uint8_t* data,
                                          std::size_t size) {
        detail::decode_depth_guard guard;
        if (!guard.ok()) return error::decode_failed;
        try {
            std::pair<A, B> value{};
            std::size_t pos = 0;
            if (!detail::decode_field_into(data, size, pos, value.first)) {
                return error::decode_failed;
            }
            if (!detail::decode_field_into(data, size, pos, value.second)) {
                return error::decode_failed;
            }
            if (pos != size) return error::decode_failed;
            return value;
        } catch (const std::bad_alloc&) {
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
    }
};

// std::tuple<Ts...>: one framed field per element, in
// order. Fixed-size when every element codec is.
template <class... Ts>
struct codec<std::tuple<Ts...>>
    : detail::tuple_fixed<(detail::codec_is_fixed_v<Ts> && ...), Ts...> {
    static void encode_into(const std::tuple<Ts...>& value,
                            std::vector<std::uint8_t>& out) {
        std::apply(
            [&](const Ts&... elements) {
                (detail::encode_field(elements, out), ...);
            },
            value);
    }

    static std::vector<std::uint8_t> encode(
        const std::tuple<Ts...>& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<std::tuple<Ts...>> decode(const std::uint8_t* data,
                                            std::size_t size) {
        detail::decode_depth_guard guard;
        if (!guard.ok()) return error::decode_failed;
        try {
            std::tuple<Ts...> value{};
            std::size_t pos = 0;
            static_cast<void>(data);
            const bool ok = std::apply(
                [&](Ts&... elements) {
                    return (detail::decode_field_into(data, size, pos,
                                                      elements) &&
                            ...);
                },
                value);
            if (!ok || pos != size) return error::decode_failed;
            return value;
        } catch (const std::bad_alloc&) {
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
    }
};

// A codec for a struct, generated from member pointers:
//
//     template <>
//     struct parley::codec<Auth>
//         : parley::struct_codec<Auth, &Auth::user> {};
//
// Each field is framed as a 4-byte little-endian length prefix
// followed by the field's payload, in the order listed. Fields
// must have codecs; T must be default-constructible and its
// fields assignable. When every field codec is fixed-size, the
// struct codec is fixed-size as well. Decoding requires the
// input to be consumed exactly.
template <class T, auto... Fields>
struct struct_codec
    : detail::struct_fixed<
          T,
          (detail::codec_is_fixed_v<
               detail::member_type_t<decltype(Fields)>> &&
           ...),
          Fields...> {
    // Field types in declaration order; fingerprint.hxx
    // derives the payload tag from this list when no
    // explicit payload_tag<T> specialization exists.
    using parley_field_types =
        std::tuple<detail::member_type_t<decltype(Fields)>...>;

    static void encode_into(const T& value,
                            std::vector<std::uint8_t>& out) {
        (detail::encode_field(value.*Fields, out), ...);
    }

    static std::vector<std::uint8_t> encode(const T& value) {
        std::vector<std::uint8_t> out;
        encode_into(value, out);
        return out;
    }

    static result<T> decode(const std::uint8_t* data, std::size_t size) {
        detail::decode_depth_guard guard;
        if (!guard.ok()) return error::decode_failed;
        try {
            T value{};
            std::size_t pos = 0;
            // Referenced for the empty-field case.
            static_cast<void>(data);
            const bool ok =
                (detail::decode_field_into(data, size, pos,
                                           value.*Fields) &&
                 ...);
            if (!ok || pos != size) return error::decode_failed;
            return value;
        } catch (const std::bad_alloc&) {
            return error::decode_failed;
        } catch (const std::length_error&) {
            return error::decode_failed;
        }
    }
};

namespace detail {

// True when codec<T> provides encode/decode. A type with no codec
// leaves codec<T> incomplete and this trait false.
template <class T, class = void>
struct has_codec : std::false_type {};

template <class T>
struct has_codec<
    T, std::void_t<decltype(codec<T>::encode(std::declval<const T&>())),
                   decltype(codec<T>::decode(
                       std::declval<const std::uint8_t*>(),
                       std::declval<std::size_t>()))>> : std::true_type {};

template <class T>
inline constexpr bool has_codec_v = has_codec<T>::value;

// Curated rejection of message types with no usable codec.
// long double is named specifically: it is arithmetic, so a
// built-in encoding is reasonably expected, and none exists.
// void is the head message of non-send/recv heads, where the
// head-kind diagnostic carries the error instead.
template <class T>
constexpr void assert_message_codec() {
    static_assert(!std::is_same_v<T, long double> || has_codec_v<T>,
                  "parley: no portable encoding for long double; "
                  "specialize parley::codec<T>");
    static_assert(std::is_same_v<T, void> ||
                      std::is_same_v<T, long double> || has_codec_v<T>,
                  "parley: no codec for message type; specialize "
                  "parley::codec<T> or derive from parley::struct_codec");
}

}  // namespace detail

}  // namespace parley
