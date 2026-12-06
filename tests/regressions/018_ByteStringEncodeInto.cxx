// Regression 018: byte-string encode_into appended
// element-wise.
//
// Wart: codec<std::string>::encode_into,
// codec<std::vector<std::uint8_t>>::encode_into, and
// the encode_into fallback for codecs providing only
// encode() appended through vector::insert(range),
// which GCC compiles to a per-element copy loop for
// char -> uint8_t ranges. A 4 KiB payload cost
// roughly 30x the memcpy time on the send path
// (measured by the 0.8.0 benchmark calibration).
// Fix: append by resize + memcpy. The encoding is
// unchanged; these cases pin the append semantics of
// the new path (prefix preservation, empty payloads,
// large payloads, round-trip) so the fast path cannot
// silently corrupt frames.
#include <parley/parley.hxx>

#include <cstdint>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

std::vector<std::uint8_t> pattern(std::size_t n) {
    std::vector<std::uint8_t> out(n);
    for (std::size_t i = 0; i < n; ++i) {
        out[i] = static_cast<std::uint8_t>(i * 31 + 7);
    }
    return out;
}

}  // namespace

TEST(Regression018, StringEncodeIntoAppends) {
    const std::string value(4096, 'x');
    std::vector<std::uint8_t> out = {1, 2, 3};
    parley::codec<std::string>::encode_into(value, out);
    ASSERT_EQ(out.size(), 3 + value.size());
    EXPECT_EQ(out[0], 1);
    EXPECT_EQ(out[2], 3);
    EXPECT_EQ(out[3], static_cast<std::uint8_t>('x'));
    EXPECT_EQ(out.back(), static_cast<std::uint8_t>('x'));
    auto decoded = parley::codec<std::string>::decode(
        out.data() + 3, value.size());
    ASSERT_TRUE(decoded.has_value());
    EXPECT_EQ(decoded.value(), value);
}

TEST(Regression018, ByteVectorEncodeIntoAppends) {
    const auto value = pattern(65536);
    std::vector<std::uint8_t> out = {9};
    parley::codec<std::vector<std::uint8_t>>::encode_into(value, out);
    ASSERT_EQ(out.size(), 1 + value.size());
    EXPECT_EQ(out[0], 9);
    EXPECT_EQ(std::vector<std::uint8_t>(out.begin() + 1, out.end()),
              value);
}

TEST(Regression018, EmptyPayloadsAppendNothing) {
    std::vector<std::uint8_t> out = {5, 6};
    parley::codec<std::string>::encode_into(std::string{}, out);
    parley::codec<std::vector<std::uint8_t>>::encode_into(std::vector<std::uint8_t>{}, out);
    EXPECT_EQ(out, (std::vector<std::uint8_t>{5, 6}));
}

TEST(Regression018, LargeStringRoundTripsOverSession) {
    auto [a, b] = parley::make_pair<parley::send<std::string>>();
    const std::string value(100000, 'y');
    auto sent = std::move(a).send(value);
    ASSERT_TRUE(sent.has_value());
    auto got = std::move(b).recv();
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got.value().msg, value);
}
