// Codec round-trips and rejection of malformed payloads.

#include <parley/parley.hxx>

#include <cstdint>
#include <cstring>
#include <limits>
#include <string>
#include <vector>

#include <gtest/gtest.h>

namespace {

template <class T>
T round_trip(const T& value) {
    const auto bytes = parley::codec<T>::encode(value);
    auto decoded = parley::codec<T>::decode(bytes.data(), bytes.size());
    EXPECT_TRUE(decoded);
    return std::move(decoded).value();
}

TEST(Codec, IntegersAreLittleEndianFixedWidth) {
    const auto bytes = parley::codec<std::uint32_t>::encode(0x01020304u);
    ASSERT_EQ(bytes.size(), 4u);
    EXPECT_EQ(bytes[0], 0x04);
    EXPECT_EQ(bytes[1], 0x03);
    EXPECT_EQ(bytes[2], 0x02);
    EXPECT_EQ(bytes[3], 0x01);
    EXPECT_EQ(round_trip<std::uint32_t>(0xdeadbeefu), 0xdeadbeefu);
    EXPECT_EQ(round_trip<std::int64_t>(-1234567890123ll), -1234567890123ll);
    EXPECT_EQ(round_trip<std::int16_t>(-2), -2);
    EXPECT_EQ(round_trip<std::uint8_t>(255), 255);
}

TEST(Codec, FloatsAreBitExact) {
    EXPECT_EQ(round_trip<float>(1.5f), 1.5f);
    EXPECT_EQ(round_trip<double>(-0.25), -0.25);
    const double inf = std::numeric_limits<double>::infinity();
    EXPECT_EQ(round_trip<double>(inf), inf);
    const double nan = std::numeric_limits<double>::quiet_NaN();
    const double back = round_trip<double>(nan);
    std::uint64_t a = 0, b = 0;
    std::memcpy(&a, &nan, 8);
    std::memcpy(&b, &back, 8);
    EXPECT_EQ(a, b);
}

TEST(Codec, BoolRejectsNonBooleanBytes) {
    EXPECT_TRUE(round_trip<bool>(true));
    EXPECT_FALSE(round_trip<bool>(false));
    const std::uint8_t bad = 7;
    auto decoded = parley::codec<bool>::decode(&bad, 1);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error(), parley::error::decode_failed);
}

TEST(Codec, WrongSizeIsDecodeFailure) {
    const std::uint8_t two[2] = {1, 2};
    auto decoded = parley::codec<std::uint32_t>::decode(two, 2);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error(), parley::error::decode_failed);
    auto empty = parley::codec<std::uint32_t>::decode(two, 0);
    ASSERT_FALSE(empty);
}

TEST(Codec, StringsAndBytesAreRaw) {
    EXPECT_EQ(round_trip<std::string>("hello"), "hello");
    EXPECT_EQ(round_trip<std::string>(""), "");
    const std::vector<std::uint8_t> blob = {0, 1, 2, 250, 255};
    EXPECT_EQ(round_trip<std::vector<std::uint8_t>>(blob), blob);
}

struct Point {
    std::int32_t x;
    std::int32_t y;
};

}  // namespace

template <>
struct parley::codec<Point>
    : parley::struct_codec<Point, &Point::x, &Point::y> {};

namespace {

TEST(Codec, StructPointRoundTrips) {
    const Point p = round_trip<Point>(Point{3, -4});
    EXPECT_EQ(p.x, 3);
    EXPECT_EQ(p.y, -4);
    const std::uint8_t short_buf[3] = {0, 0, 0};
    auto decoded = parley::codec<Point>::decode(short_buf, 3);
    ASSERT_FALSE(decoded);
    EXPECT_EQ(decoded.error(), parley::error::decode_failed);
}

struct Raw {
    std::uint32_t a;
    std::uint16_t b;
};

}  // namespace

template <>
struct parley::codec<Raw> : parley::memcpy_codec<Raw> {};

namespace {

TEST(Codec, MemcpyOptInRoundTrips) {
    const Raw in{0x01020304u, 0x0506u};
    const auto bytes = parley::codec<Raw>::encode(in);
    EXPECT_EQ(bytes.size(), sizeof(Raw));
    const auto out = parley::codec<Raw>::decode(bytes.data(), bytes.size());
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(out.value().a, in.a);
    EXPECT_EQ(out.value().b, in.b);
    const auto short_out =
        parley::codec<Raw>::decode(bytes.data(), bytes.size() - 1);
    EXPECT_FALSE(short_out.has_value());
}

struct Custom {
    std::uint32_t id;
    std::string name;
};

}  // namespace

template <>
struct parley::codec<Custom> {
    static std::vector<std::uint8_t> encode(const Custom& c) {
        auto out = parley::codec<std::uint32_t>::encode(c.id);
        const auto name = parley::codec<std::string>::encode(c.name);
        out.insert(out.end(), name.begin(), name.end());
        return out;
    }
    static parley::result<Custom> decode(const std::uint8_t* data,
                                         std::size_t size) {
        if (size < 4) return parley::error::decode_failed;
        auto id = parley::codec<std::uint32_t>::decode(data, 4);
        if (!id) return id.error();
        auto name = parley::codec<std::string>::decode(data + 4, size - 4);
        if (!name) return name.error();
        return Custom{std::move(id).value(), std::move(name).value()};
    }
};

namespace {

TEST(Codec, UserSpecialization) {
    const Custom back = round_trip<Custom>(Custom{9, "parley"});
    EXPECT_EQ(back.id, 9u);
    EXPECT_EQ(back.name, "parley");
}

TEST(Codec, EncodeIntoMatchesEncode) {
    std::vector<std::uint8_t> buf = {0xee};
    parley::detail::encode_into<std::uint32_t>(0x01020304u, buf);
    ASSERT_EQ(buf.size(), 5u);
    EXPECT_EQ(buf[0], 0xee);  // appended, not overwritten
    EXPECT_EQ(std::vector<std::uint8_t>(buf.begin() + 1, buf.end()),
              parley::codec<std::uint32_t>::encode(0x01020304u));

    std::vector<std::uint8_t> sbuf;
    parley::detail::encode_into<std::string>("abc", sbuf);
    EXPECT_EQ(sbuf, parley::codec<std::string>::encode("abc"));
}

TEST(Codec, EncodeIntoFallsBackToEncode) {
    // Custom provides only encode()/decode(); the endpoint
    // helper must still work through encode().
    static_assert(!parley::detail::has_encode_into_v<Custom>);
    static_assert(parley::detail::has_encode_into_v<std::uint32_t>);
    std::vector<std::uint8_t> buf;
    parley::detail::encode_into<Custom>(Custom{9, "parley"}, buf);
    EXPECT_EQ(buf, parley::codec<Custom>::encode(Custom{9, "parley"}));
}

TEST(Codec, FixedSizeTraits) {
    static_assert(parley::detail::codec_is_fixed_v<std::uint32_t>);
    static_assert(parley::detail::codec_fixed_size_v<std::uint32_t> == 4);
    static_assert(parley::detail::codec_is_fixed_v<double>);
    static_assert(parley::detail::codec_fixed_size_v<double> == 8);
    static_assert(parley::detail::codec_is_fixed_v<Point>);
    // Two framed int32 fields: (4 + 4) + (4 + 4).
    static_assert(parley::detail::codec_fixed_size_v<Point> == 16);
    static_assert(!parley::detail::codec_is_fixed_v<std::string>);
    static_assert(!parley::detail::codec_is_fixed_v<Custom>);

    std::uint8_t out[4] = {};
    parley::codec<std::uint32_t>::encode_fixed(0x01020304u, out);
    EXPECT_EQ(out[0], 0x04);
    EXPECT_EQ(out[3], 0x01);
}

TEST(Result, ValueAndErrorAccess) {
    parley::result<int> ok = 5;
    ASSERT_TRUE(ok);
    EXPECT_EQ(ok.value(), 5);
    parley::result<int> bad = parley::error::decode_failed;
    ASSERT_FALSE(bad);
    EXPECT_EQ(bad.error(), parley::error::decode_failed);
    EXPECT_EQ(parley::to_string(bad.error()), std::string("decode_failed"));
}

TEST(Result, AndThenChangesType) {
    parley::result<int> ok = 5;
    auto chained = std::move(ok).and_then([](int v) {
        return parley::result<std::string>(std::to_string(v * 2));
    });
    ASSERT_TRUE(chained);
    EXPECT_EQ(chained.value(), "10");
}

TEST(Result, AndThenPropagatesErrorWithoutCalling) {
    parley::result<int> bad = parley::error_info{
        parley::error::frame_too_large, 8, 100};
    bool called = false;
    auto chained = std::move(bad).and_then([&](int v) {
        called = true;
        return parley::result<std::string>(std::to_string(v));
    });
    EXPECT_FALSE(called);
    ASSERT_FALSE(chained);
    EXPECT_EQ(chained.error(), parley::error::frame_too_large);
    EXPECT_EQ(chained.error_info().expected, 8u);
    EXPECT_EQ(chained.error_info().observed, 100u);
}

TEST(Result, TransformWrapsValue) {
    parley::result<int> ok = 3;
    auto t = std::move(ok).transform([](int v) { return v + 4; });
    ASSERT_TRUE(t);
    EXPECT_EQ(t.value(), 7);

    parley::result<int> bad = parley::error::peer_closed;
    auto t2 = std::move(bad).transform([](int v) { return v + 4; });
    ASSERT_FALSE(t2);
    EXPECT_EQ(t2.error(), parley::error::peer_closed);
}

TEST(Result, VoidChaining) {
    parley::result<void> ok;
    auto t = std::move(ok).transform([] { return 42; });
    ASSERT_TRUE(t);
    EXPECT_EQ(t.value(), 42);

    auto chained = parley::result<void>{}.and_then(
        [] { return parley::result<int>(1); });
    ASSERT_TRUE(chained);
    EXPECT_EQ(chained.value(), 1);

    auto bad = parley::result<void>{parley::error::transport_error}
                   .and_then([] { return parley::result<int>(1); });
    ASSERT_FALSE(bad);
    EXPECT_EQ(bad.error(), parley::error::transport_error);
}

TEST(Result, OrElseRecovers) {
    parley::result<int> bad = parley::error_info{
        parley::error::frame_too_large, 8, 100};
    auto recovered = std::move(bad).or_else([](parley::error_info info) {
        EXPECT_EQ(info.code, parley::error::frame_too_large);
        EXPECT_EQ(info.observed, 100u);
        return parley::result<int>(7);
    });
    ASSERT_TRUE(recovered);
    EXPECT_EQ(recovered.value(), 7);
}

TEST(Result, OrElseReplacesFailure) {
    parley::result<int> bad = parley::error::peer_closed;
    auto replaced = std::move(bad).or_else([](parley::error_info) {
        return parley::result<int>(parley::error::transport_error);
    });
    ASSERT_FALSE(replaced);
    EXPECT_EQ(replaced.error(), parley::error::transport_error);
}

TEST(Result, OrElseSkipsOnSuccess) {
    bool called = false;
    parley::result<int> ok = 5;
    auto kept = std::move(ok).or_else([&](parley::error_info) {
        called = true;
        return parley::result<int>(9);
    });
    EXPECT_FALSE(called);
    ASSERT_TRUE(kept);
    EXPECT_EQ(kept.value(), 5);
}

TEST(Result, MapErrorTransformsInfo) {
    parley::result<int> bad = parley::error_info{
        parley::error::frame_too_large, 8, 100};
    auto mapped = std::move(bad).map_error([](parley::error_info info) {
        info.code = parley::error::protocol_violation;
        return info;
    });
    ASSERT_FALSE(mapped);
    EXPECT_EQ(mapped.error_info().code,
              parley::error::protocol_violation);
    EXPECT_EQ(mapped.error_info().expected, 8u);
    EXPECT_EQ(mapped.error_info().observed, 100u);
}

TEST(Result, MapErrorSkipsOnSuccess) {
    bool called = false;
    parley::result<int> ok = 5;
    auto kept = std::move(ok).map_error([&](parley::error_info info) {
        called = true;
        return info;
    });
    EXPECT_FALSE(called);
    ASSERT_TRUE(kept);
    EXPECT_EQ(kept.value(), 5);
}

TEST(Result, VoidOrElseAndMapError) {
    auto recovered = parley::result<void>{parley::error::peer_closed}
                         .or_else([](parley::error_info) {
                             return parley::result<void>{};
                         });
    EXPECT_TRUE(recovered);

    bool called = false;
    auto kept = parley::result<void>{}.or_else([&](parley::error_info) {
        called = true;
        return parley::result<void>{};
    });
    EXPECT_FALSE(called);
    EXPECT_TRUE(kept);

    auto mapped = parley::result<void>{parley::error_info{
                      parley::error::truncated_frame, 4, 2}}
                      .map_error([](parley::error_info info) {
                          info.code = parley::error::peer_closed;
                          return info;
                      });
    ASSERT_FALSE(mapped);
    EXPECT_EQ(mapped.error_info().code, parley::error::peer_closed);
    EXPECT_EQ(mapped.error_info().observed, 2u);

    auto ok_mapped = parley::result<void>{}.map_error(
        [](parley::error_info info) { return info; });
    EXPECT_TRUE(ok_mapped);
}

struct TwoStrings {
    std::string first;
    std::string second;
    std::uint32_t n = 0;
    bool operator==(const TwoStrings& o) const {
        return first == o.first && second == o.second && n == o.n;
    }
};

struct FixedPair {
    std::uint32_t a = 0;
    std::uint16_t b = 0;
    bool operator==(const FixedPair& o) const {
        return a == o.a && b == o.b;
    }
};

struct Empty {};

}  // namespace

template <>
struct parley::codec<TwoStrings>
    : parley::struct_codec<TwoStrings, &TwoStrings::first,
                           &TwoStrings::second, &TwoStrings::n> {};

template <>
struct parley::codec<FixedPair>
    : parley::struct_codec<FixedPair, &FixedPair::a, &FixedPair::b> {};

template <>
struct parley::codec<Empty> : parley::struct_codec<Empty> {};

namespace {

TEST(StructCodec, TwoVariableLengthFieldsRoundTrip) {
    const TwoStrings in{"alpha", "beta gamma", 7};
    const auto bytes = parley::codec<TwoStrings>::encode(in);
    const auto out =
        parley::codec<TwoStrings>::decode(bytes.data(), bytes.size());
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(out.value(), in);

    const TwoStrings empty{"", "", 0};
    const auto ebytes = parley::codec<TwoStrings>::encode(empty);
    const auto eout =
        parley::codec<TwoStrings>::decode(ebytes.data(), ebytes.size());
    ASSERT_TRUE(eout.has_value());
    EXPECT_EQ(eout.value(), empty);
}

TEST(StructCodec, HostileInputRejected) {
    const TwoStrings in{"alpha", "beta", 7};
    const auto bytes = parley::codec<TwoStrings>::encode(in);

    // Truncated inside the second field.
    const auto truncated = parley::codec<TwoStrings>::decode(
        bytes.data(), bytes.size() - 1);
    EXPECT_FALSE(truncated.has_value());
    EXPECT_EQ(truncated.error(), parley::error::decode_failed);

    // First field length claims more than remains.
    auto oversized = bytes;
    oversized[0] = 0xff;
    oversized[1] = 0xff;
    const auto over =
        parley::codec<TwoStrings>::decode(oversized.data(), oversized.size());
    EXPECT_FALSE(over.has_value());

    // Trailing byte after the last field.
    auto trailing = bytes;
    trailing.push_back(0);
    const auto trail =
        parley::codec<TwoStrings>::decode(trailing.data(), trailing.size());
    EXPECT_FALSE(trail.has_value());

    // Empty input for a non-empty struct.
    const auto none = parley::codec<TwoStrings>::decode(bytes.data(), 0);
    EXPECT_FALSE(none.has_value());
}

TEST(StructCodec, FixedSizeWhenAllFieldsFixed) {
    static_assert(parley::detail::codec_is_fixed_v<FixedPair>);
    // Two framed fields: (4 + 4) + (4 + 2).
    static_assert(parley::detail::codec_fixed_size_v<FixedPair> == 14);
    static_assert(!parley::detail::codec_is_fixed_v<TwoStrings>);

    const FixedPair in{0x01020304u, 0x0506u};
    std::uint8_t fixed[14] = {};
    parley::codec<FixedPair>::encode_fixed(in, fixed);
    const auto bytes = parley::codec<FixedPair>::encode(in);
    ASSERT_EQ(bytes.size(), 14u);
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), fixed));

    const auto out = parley::codec<FixedPair>::decode(fixed, 14);
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(out.value(), in);
}

TEST(StructCodec, EmptyStructRoundTrips) {
    const auto bytes = parley::codec<Empty>::encode(Empty{});
    EXPECT_TRUE(bytes.empty());
    const auto out = parley::codec<Empty>::decode(bytes.data(), 0);
    EXPECT_TRUE(out.has_value());
    const std::uint8_t one = 0;
    const auto bad = parley::codec<Empty>::decode(&one, 1);
    EXPECT_FALSE(bad.has_value());
}

TEST(VectorCodec, RoundTrips) {
    using V = std::vector<std::uint32_t>;
    EXPECT_EQ(round_trip<V>(V{}), V{});
    EXPECT_EQ(round_trip<V>(V{1}), (V{1}));
    EXPECT_EQ(round_trip<V>(V{1, 2, 3, 4000000000u}),
              (V{1, 2, 3, 4000000000u}));

    using VS = std::vector<std::string>;
    EXPECT_EQ(round_trip<VS>(VS{"a", "", "gamma"}),
              (VS{"a", "", "gamma"}));

    // Nested vectors compose through field framing.
    using VV = std::vector<std::vector<std::uint16_t>>;
    EXPECT_EQ(round_trip<VV>(VV{{1, 2}, {}, {3}}), (VV{{1, 2}, {}, {3}}));
}

TEST(VectorCodec, HostileInputRejected) {
    using V = std::vector<std::uint32_t>;
    const auto bytes = parley::codec<V>::encode(V{1, 2, 3});

    // Truncated last field.
    EXPECT_FALSE(
        parley::codec<V>::decode(bytes.data(), bytes.size() - 1));
    // Count larger than the fields present.
    auto big_count = bytes;
    big_count[0] = 200;
    EXPECT_FALSE(
        parley::codec<V>::decode(big_count.data(), big_count.size()));
    // Count that cannot fit in the remaining bytes at all.
    std::vector<std::uint8_t> huge(4, 0xff);
    EXPECT_FALSE(parley::codec<V>::decode(huge.data(), huge.size()));
    // Trailing byte.
    auto trailing = bytes;
    trailing.push_back(0);
    EXPECT_FALSE(
        parley::codec<V>::decode(trailing.data(), trailing.size()));
    // Shorter than the count prefix.
    EXPECT_FALSE(parley::codec<V>::decode(bytes.data(), 3));
    // Element field length overruns the buffer.
    auto bad_field = bytes;
    bad_field[4] = 0xff;
    EXPECT_FALSE(
        parley::codec<V>::decode(bad_field.data(), bad_field.size()));
}

TEST(VectorCodec, ByteVectorStaysRaw) {
    // vector<uint8_t> keeps its raw-bytes encoding: no count.
    const std::vector<std::uint8_t> in{9, 8, 7};
    EXPECT_EQ(parley::codec<std::vector<std::uint8_t>>::encode(in), in);
}

TEST(OptionalCodec, RoundTrips) {
    using O = std::optional<std::uint32_t>;
    EXPECT_EQ(round_trip<O>(O{}), O{});
    EXPECT_EQ(round_trip<O>(O{42}), O{42});

    using OS = std::optional<std::string>;
    EXPECT_EQ(round_trip<OS>(OS{}), OS{});
    EXPECT_EQ(round_trip<OS>(OS{"text"}), OS{"text"});
    EXPECT_EQ(round_trip<OS>(OS{""}), OS{""});
}

TEST(OptionalCodec, FixedSizeWhenInnerFixed) {
    using O = std::optional<std::uint32_t>;
    static_assert(parley::detail::codec_is_fixed_v<O>);
    static_assert(parley::detail::codec_fixed_size_v<O> == 5);
    static_assert(!parley::detail::codec_is_fixed_v<
                  std::optional<std::string>>);

    // nullopt encodes as tag 0 plus zero payload bytes.
    const auto bytes = parley::codec<O>::encode(O{});
    ASSERT_EQ(bytes.size(), 5u);
    EXPECT_EQ(bytes[0], 0);
    EXPECT_EQ(bytes[1], 0);

    std::uint8_t fixed[5] = {};
    parley::codec<O>::encode_fixed(O{7}, fixed);
    EXPECT_EQ(fixed[0], 1);
    const auto out = parley::codec<O>::decode(fixed, 5);
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(out.value(), O{7});
}

TEST(OptionalCodec, HostileInputRejected) {
    using O = std::optional<std::uint32_t>;
    const std::uint8_t bad_tag[5] = {2, 0, 0, 0, 0};
    EXPECT_FALSE(parley::codec<O>::decode(bad_tag, 5));
    const std::uint8_t short_buf[3] = {1, 0, 0};
    EXPECT_FALSE(parley::codec<O>::decode(short_buf, 3));
    EXPECT_FALSE(parley::codec<O>::decode(short_buf, 0));

    using OS = std::optional<std::string>;
    // nullopt tag with trailing bytes.
    const std::uint8_t trailing[2] = {0, 9};
    EXPECT_FALSE(parley::codec<OS>::decode(trailing, 2));
    const std::uint8_t bad_tag_s[1] = {7};
    EXPECT_FALSE(parley::codec<OS>::decode(bad_tag_s, 1));
}

TEST(ArrayCodec, RoundTrips) {
    using A = std::array<std::uint16_t, 3>;
    EXPECT_EQ(round_trip<A>(A{1, 2, 3}), (A{1, 2, 3}));

    using AS = std::array<std::string, 2>;
    EXPECT_EQ(round_trip<AS>(AS{"x", "yy"}), (AS{"x", "yy"}));

    using A0 = std::array<std::uint32_t, 0>;
    EXPECT_EQ(round_trip<A0>(A0{}), A0{});
}

TEST(ArrayCodec, FixedSizeWhenElementFixed) {
    using A = std::array<std::uint16_t, 3>;
    static_assert(parley::detail::codec_is_fixed_v<A>);
    static_assert(parley::detail::codec_fixed_size_v<A> == 18);
    static_assert(!parley::detail::codec_is_fixed_v<
                  std::array<std::string, 2>>);

    const A in{5, 6, 7};
    std::uint8_t fixed[18] = {};
    parley::codec<A>::encode_fixed(in, fixed);
    const auto bytes = parley::codec<A>::encode(in);
    ASSERT_EQ(bytes.size(), 18u);
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), fixed));
}

TEST(ArrayCodec, HostileInputRejected) {
    using A = std::array<std::uint16_t, 3>;
    const auto bytes = parley::codec<A>::encode(A{1, 2, 3});
    // Missing last field.
    EXPECT_FALSE(parley::codec<A>::decode(bytes.data(), 12));
    // Extra field appended.
    auto extra = bytes;
    extra.insert(extra.end(), bytes.begin(), bytes.begin() + 6);
    EXPECT_FALSE(parley::codec<A>::decode(extra.data(), extra.size()));
    // Field length overrun.
    auto bad = bytes;
    bad[0] = 0xff;
    EXPECT_FALSE(parley::codec<A>::decode(bad.data(), bad.size()));
}

enum class Color : std::uint8_t { red = 1, green = 2, blue = 3 };
enum class Big : std::int32_t { neg = -5, zero = 0, pos = 7 };
enum Plain { plain_a = 3, plain_b = 4 };

TEST(EnumCodec, RoundTrips) {
    EXPECT_EQ(round_trip<Color>(Color::green), Color::green);
    EXPECT_EQ(round_trip<Big>(Big::neg), Big::neg);
    EXPECT_EQ(round_trip<Plain>(plain_b), plain_b);
    static_assert(parley::detail::codec_is_fixed_v<Color>);
    static_assert(parley::detail::codec_fixed_size_v<Color> == 1);
    static_assert(parley::detail::codec_fixed_size_v<Big> == 4);
}

TEST(EnumCodec, HostileInputRejected) {
    const std::uint8_t two[2] = {1, 0};
    EXPECT_FALSE(parley::codec<Color>::decode(two, 2));
    EXPECT_FALSE(parley::codec<Color>::decode(two, 0));
    // An unnamed underlying value decodes (documented):
    // validity is the caller's check.
    const std::uint8_t unnamed[1] = {99};
    const auto out = parley::codec<Color>::decode(unnamed, 1);
    ASSERT_TRUE(out.has_value());
    EXPECT_EQ(static_cast<std::uint8_t>(out.value()), 99);
}

TEST(PairCodec, RoundTrips) {
    using P = std::pair<std::string, std::uint32_t>;
    EXPECT_EQ(round_trip<P>(P{"key", 9}), (P{"key", 9}));

    using P2 = std::pair<std::vector<std::uint8_t>, std::string>;
    EXPECT_EQ(round_trip<P2>(P2{{1, 2}, "v"}), (P2{{1, 2}, "v"}));
}

TEST(PairCodec, FixedSizeWhenBothFixed) {
    using P = std::pair<std::uint32_t, std::uint16_t>;
    static_assert(parley::detail::codec_is_fixed_v<P>);
    static_assert(parley::detail::codec_fixed_size_v<P> == 14);
    static_assert(!parley::detail::codec_is_fixed_v<
                  std::pair<std::string, int>>);

    const P in{3, 4};
    std::uint8_t fixed[14] = {};
    parley::codec<P>::encode_fixed(in, fixed);
    const auto bytes = parley::codec<P>::encode(in);
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), fixed));
}

TEST(PairCodec, HostileInputRejected) {
    using P = std::pair<std::string, std::uint32_t>;
    const auto bytes = parley::codec<P>::encode(P{"key", 9});
    EXPECT_FALSE(parley::codec<P>::decode(bytes.data(), bytes.size() - 1));
    auto trailing = bytes;
    trailing.push_back(0);
    EXPECT_FALSE(
        parley::codec<P>::decode(trailing.data(), trailing.size()));
    auto bad = bytes;
    bad[0] = 0xff;
    EXPECT_FALSE(parley::codec<P>::decode(bad.data(), bad.size()));
}

TEST(TupleCodec, RoundTrips) {
    using T = std::tuple<std::uint32_t, std::string, double>;
    EXPECT_EQ(round_trip<T>(T{7, "seven", 0.5}), (T{7, "seven", 0.5}));

    using T0 = std::tuple<>;
    EXPECT_EQ(round_trip<T0>(T0{}), T0{});

    using T1 = std::tuple<std::vector<std::uint16_t>>;
    EXPECT_EQ(round_trip<T1>(T1{{4, 5}}), (T1{{4, 5}}));
}

TEST(TupleCodec, FixedSizeWhenAllFixed) {
    using T = std::tuple<std::uint32_t, std::uint8_t, bool>;
    static_assert(parley::detail::codec_is_fixed_v<T>);
    static_assert(parley::detail::codec_fixed_size_v<T> == 18);
    static_assert(!parley::detail::codec_is_fixed_v<
                  std::tuple<int, std::string>>);

    const T in{9, 3, true};
    std::uint8_t fixed[18] = {};
    parley::codec<T>::encode_fixed(in, fixed);
    const auto bytes = parley::codec<T>::encode(in);
    EXPECT_TRUE(std::equal(bytes.begin(), bytes.end(), fixed));
}

TEST(TupleCodec, HostileInputRejected) {
    using T = std::tuple<std::uint32_t, std::string>;
    const auto bytes = parley::codec<T>::encode(T{1, "x"});
    EXPECT_FALSE(parley::codec<T>::decode(bytes.data(), bytes.size() - 1));
    auto trailing = bytes;
    trailing.push_back(0);
    EXPECT_FALSE(
        parley::codec<T>::decode(trailing.data(), trailing.size()));
    auto bad = bytes;
    bad[8] = 0xff;  // second field's length prefix
    EXPECT_FALSE(parley::codec<T>::decode(bad.data(), bad.size()));
}

}  // namespace
