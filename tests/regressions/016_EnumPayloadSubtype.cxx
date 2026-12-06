// Regression 016: enum payload subtyping was
// one-directional.
//
// Bug: payload_subtype<E, underlying_type_t<E>> held for
// enums, but the reverse direction
// payload_subtype<underlying_type_t<E>, E> did not,
// although the enum codec accepts any underlying value on
// decode. A protocol generation refining an integral
// payload to an enum with the same underlying type was
// therefore rejected as a subtype on the receive side,
// and users had to specialize payload_subtype by hand to
// assert a wire property the library already guarantees.
//
// Failing behavior: the static_asserts below fail on the
// unfixed code (payload_subtype_v<std::uint32_t, Kind> is
// false), and a uint32_t sender cannot pair with a Kind
// receiver through subtyping.
//
// Fix: payload_subtype holds in both directions between
// an enum and its underlying type.
#include <parley/parley.hxx>

#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

namespace {

enum class Kind : std::uint32_t { get = 1, put = 2 };
enum class Mode : std::uint8_t { on = 1, off = 2 };

static_assert(parley::payload_subtype_v<Kind, std::uint32_t>,
              "enum encodes as its underlying type");
static_assert(parley::payload_subtype_v<std::uint32_t, Kind>,
              "enum codec decodes any underlying value");
static_assert(parley::payload_subtype_v<Mode, std::uint8_t>,
              "enum encodes as its underlying type");
static_assert(parley::payload_subtype_v<std::uint8_t, Mode>,
              "enum codec decodes any underlying value");
static_assert(!parley::payload_subtype_v<Kind, Mode>,
              "distinct enums are not wire subtypes");
static_assert(!parley::payload_subtype_v<std::uint32_t, Mode>,
              "width mismatch is not a wire subtype");

// Receive-side refinement: a Kind receiver accepts a
// uint32_t sender, including values outside the
// enumerator set.
using recv_kind = parley::recv<Kind, parley::end>;
using recv_u32 = parley::recv<std::uint32_t, parley::end>;
static_assert(parley::is_subtype_v<recv_kind, recv_u32>,
              "Kind receiver refines uint32_t receiver");
static_assert(parley::is_subtype_v<recv_u32, recv_kind>,
              "uint32_t receiver refines Kind receiver");

}  // namespace

TEST(Regression016, EnumReceiverAcceptsUnderlyingValues) {
    auto [sender_t, receiver_t] = parley::make_memory_pair();
    bool receiver_ok = false;
    std::thread receiver([&] {
        parley::endpoint<recv_kind, parley::memory_transport> ep(
            std::move(receiver_t));
        auto got = std::move(ep).recv();
        receiver_ok =
            got.has_value() &&
            static_cast<std::uint32_t>(got.value().msg) == 99u;
    });
    parley::endpoint<parley::send<std::uint32_t, parley::end>,
                     parley::memory_transport>
        ep(std::move(sender_t));
    auto sent = std::move(ep).send(std::uint32_t{99});
    receiver.join();
    EXPECT_TRUE(sent.has_value());
    EXPECT_TRUE(receiver_ok);
}
