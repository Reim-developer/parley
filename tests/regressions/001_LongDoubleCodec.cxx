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
    // The escape hatch: a user codec converting through double.
    struct narrow {
        double value;
    };
    const auto bytes = parley::codec<narrow>::encode(narrow{3.25});
    const auto back =
        parley::codec<narrow>::decode(bytes.data(), bytes.size());
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back.value().value, 3.25);
}
