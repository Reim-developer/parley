// Regression 008: vector decode allocation amplification.
//
// Bug: codec<std::vector<T>>::decode bounded the
// element count only by the 4-byte field prefix, then
// reserved count elements. For a fixed-size element
// type with a large encoding, a small hostile payload
// could claim a count whose reservation is orders of
// magnitude larger than the payload, throwing
// bad_alloc out of decode instead of returning
// decode_failed.
//
// Failing behavior: decoding the payload below throws
// (or attempts a multi-gigabyte reservation) instead
// of returning an error value.
//
// Fix: for fixed-size element codecs, bound the count
// by the full field size (prefix + fixed payload)
// before reserving, and do not reserve more elements
// than the remaining bytes can hold. The per-element
// slot is heap-allocated so the decode frame is not
// sized by sizeof(T) on the rejection path.
#include <parley/codec.hxx>

#include <array>
#include <cstdint>
#include <vector>

#include <gtest/gtest.h>

TEST(Regression008, HostileCountRejectedWithoutThrowing) {
    using big = std::array<std::uint8_t, 1u << 24>;
    // Count 1023 with only 4092 bytes after the count:
    // within the old prefix-only bound, far beyond the
    // fixed field size bound.
    std::vector<std::uint8_t> payload(4096, 0);
    payload[0] = 0xff;
    payload[1] = 0x03;
    payload[2] = 0x00;
    payload[3] = 0x00;
    parley::result<std::vector<big>> decoded{parley::error::ok};
    ASSERT_NO_THROW(
        decoded = parley::codec<std::vector<big>>::decode(payload.data(),
                                                          payload.size()));
    EXPECT_FALSE(decoded);
    EXPECT_EQ(decoded.error(), parley::error::decode_failed);
}
