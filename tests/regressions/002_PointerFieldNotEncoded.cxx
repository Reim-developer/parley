// Regression 002: the default memcpy codec encoded a struct's
// pointer field onto the wire — the sender's process address
// crossed the link and decoded to a meaningless pointer.
// Fix: there is no default codec; a type without a codec is
// rejected at send/recv, and struct_codec encodes only the
// listed fields.
#include <gtest/gtest.h>
#include <parley/parley.hxx>

#include <cstdint>

namespace {

struct WithPtr {
    const char* p;
    std::uint32_t n;
};

struct Unregistered {
    const char* p;
    std::uint32_t n;
};

}  // namespace

template <>
struct parley::codec<WithPtr>
    : parley::struct_codec<WithPtr, &WithPtr::n> {};

static_assert(parley::detail::has_codec_v<WithPtr>);
static_assert(!parley::detail::has_codec_v<Unregistered>,
              "a pointer-carrying struct must not acquire a codec "
              "by default");

TEST(Regression002, PointerFieldNeverEncoded) {
    const char* a = "alpha";
    const char* b = "beta";
    const auto enc_a = parley::codec<WithPtr>::encode(WithPtr{a, 42});
    const auto enc_b = parley::codec<WithPtr>::encode(WithPtr{b, 42});
    // The encoding depends only on the listed field.
    EXPECT_EQ(enc_a, enc_b);

    const auto back =
        parley::codec<WithPtr>::decode(enc_a.data(), enc_a.size());
    ASSERT_TRUE(back.has_value());
    EXPECT_EQ(back.value().n, 42u);
}
