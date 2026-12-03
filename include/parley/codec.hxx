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
//     across architectures and endianness.
//   - std::string and std::vector<std::uint8_t> encode as
//     their raw bytes; the frame's length prefix delimits
//     them, so no inner length is stored.
//   - Other trivially copyable types encode by memcpy of
//     their object representation. That is NOT portable: it
//     assumes both peers share endianness, alignment, and
//     padding layout. It exists for same-architecture links
//     (in-process, shared memory); specialize codec<T> for
//     anything crossing a machine boundary.
//
// decode() must reject malformed input by returning
// error::decode_failed; it must never read past `size`.

#include <cstdint>
#include <cstring>
#include <string>
#include <type_traits>
#include <vector>

#include <parley/result.hxx>

namespace parley {

template <class T, class Enable = void>
struct codec;

namespace detail {

inline void append_le(std::vector<std::uint8_t>& out, std::uint64_t bits,
                      std::size_t width) {
    for (std::size_t i = 0; i < width; ++i) {
        out.push_back(static_cast<std::uint8_t>((bits >> (8 * i)) & 0xff));
    }
}

inline std::uint64_t read_le(const std::uint8_t* data, std::size_t width) {
    std::uint64_t bits = 0;
    for (std::size_t i = 0; i < width; ++i) {
        bits |= static_cast<std::uint64_t>(data[i]) << (8 * i);
    }
    return bits;
}

template <class T>
struct arithmetic_codec {
    static std::vector<std::uint8_t> encode(const T& value) {
        std::vector<std::uint8_t> out;
        if constexpr (std::is_floating_point_v<T>) {
            using Bits = std::conditional_t<sizeof(T) == 4, std::uint32_t,
                                            std::uint64_t>;
            Bits bits = 0;
            std::memcpy(&bits, &value, sizeof(T));
            append_le(out, bits, sizeof(T));
        } else if constexpr (std::is_same_v<T, bool>) {
            out.push_back(value ? std::uint8_t{1} : std::uint8_t{0});
        } else {
            using Unsigned = std::make_unsigned_t<T>;
            append_le(out, static_cast<Unsigned>(value), sizeof(T));
        }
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

template <class T>
struct memcpy_codec {
    static std::vector<std::uint8_t> encode(const T& value) {
        std::vector<std::uint8_t> out(sizeof(T));
        std::memcpy(out.data(), &value, sizeof(T));
        return out;
    }

    static result<T> decode(const std::uint8_t* data, std::size_t size) {
        if (size != sizeof(T)) return error::decode_failed;
        T value{};
        std::memcpy(&value, data, sizeof(T));
        return value;
    }
};

}  // namespace detail

template <class T>
struct codec<T, std::enable_if_t<std::is_arithmetic_v<T>>>
    : detail::arithmetic_codec<T> {};

template <class T>
struct codec<T, std::enable_if_t<!std::is_arithmetic_v<T> &&
                                 std::is_trivially_copyable_v<T> &&
                                 !std::is_same_v<T, std::string> &&
                                 !std::is_same_v<T, std::vector<std::uint8_t>>>>
    : detail::memcpy_codec<T> {};

template <>
struct codec<std::string> {
    static std::vector<std::uint8_t> encode(const std::string& value) {
        return {value.begin(), value.end()};
    }
    static result<std::string> decode(const std::uint8_t* data,
                                      std::size_t size) {
        return std::string(reinterpret_cast<const char*>(data), size);
    }
};

template <>
struct codec<std::vector<std::uint8_t>> {
    static std::vector<std::uint8_t> encode(
        const std::vector<std::uint8_t>& value) {
        return value;
    }
    static result<std::vector<std::uint8_t>> decode(
        const std::uint8_t* data, std::size_t size) {
        return std::vector<std::uint8_t>(data, data + size);
    }
};

}  // namespace parley
