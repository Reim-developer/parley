// Regression 001: codec<long double> overflowed an 8-byte stack
// buffer with a 16-byte memcpy (x86-64 long double), corrupting
// the stack on encode and decode. Fix: long double is excluded
// from the arithmetic codec and rejected at send/recv with a
// curated diagnostic. A user specialization remains available.
#include <gtest/gtest.h>
#include <parley/parley.hxx>

#include <cstdint>

static_assert(!parley::detail::has_codec_v<long double>,
              "long double must not have a built-in codec");
static_assert(parley::detail::has_codec_v<double>);
static_assert(parley::detail::has_codec_v<float>);

namespace {

struct Narrow {
    double value;
};

}  // namespace

template <>
struct parley::codec<Narrow>
    : parley::struct_codec<Narrow, &Narrow::value> {};

TEST(Regression001, FloatAndDoubleStillRoundTrip) {
    const auto d = parley::codec<double>::encode(2.5);
    const auto dv = parley::codec<double>::decode(d.data(), d.size());
    ASSERT_TRUE(dv.has_value());
    EXPECT_EQ(dv.value(), 2.5);

    const auto f = parley::codec<float>::encode(1.5f);
    const auto fv = parley::codec<float>::decode(f.data(), f.size());
    ASSERT_TRUE(fv.has_value());
    EXPECT_EQ(fv.value(), 1.5f);
}

TEST(Regression001, LongDoubleViaUserSpecialization) {
    // The escape hatch: carry the value as a double field.
    const auto bytes = parley::codec<Narrow>::encode(Narrow{3.25});
    const auto back =
        parley::codec<Narrow>::decode(bytes.data(), bytes.size());
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back.value().value, 3.25);
}
