// Regression 003: the default memcpy codec encoded padding
// bytes, so two logically equal values with different padding
// produced different encodings (and leaked uninitialized
// bytes). Fix: there is no default codec; struct_codec
// encodes field by field, so padding never reaches the wire.
#include <gtest/gtest.h>
#include <parley/parley.hxx>

#include <cstdint>
#include <cstring>

namespace {

struct Padded {
    std::uint8_t a;
    std::uint32_t b;
};

struct Unregistered {
    std::uint8_t a;
    std::uint32_t b;
};

}  // namespace

template <>
struct parley::codec<Padded>
    : parley::struct_codec<Padded, &Padded::a, &Padded::b> {};

static_assert(parley::detail::has_codec_v<Padded>);
static_assert(!parley::detail::has_codec_v<Unregistered>,
              "a padded struct must not acquire a codec by default");

TEST(Regression003, PaddingDoesNotAffectEncoding) {
    Padded x{};
    Padded y{};
    std::memset(&x, 0xaa, sizeof(x));
    std::memset(&y, 0x55, sizeof(y));
    x.a = 1;
    x.b = 2;
    y.a = 1;
    y.b = 2;
    EXPECT_EQ(parley::codec<Padded>::encode(x),
              parley::codec<Padded>::encode(y));

    const auto bytes = parley::codec<Padded>::encode(x);
    const auto back =
        parley::codec<Padded>::decode(bytes.data(), bytes.size());
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back.value().a, 1);
    EXPECT_EQ(back.value().b, 2u);
}
