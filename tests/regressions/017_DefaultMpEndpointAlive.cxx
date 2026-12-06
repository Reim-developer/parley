// Regression 017: default-constructed multiparty
// endpoints reported alive.
//
// Bug: mp_endpoint and async_mp_endpoint default
// constructors left the alive flag set, so a
// default-constructed endpoint (no session, no channel)
// reported alive() == true and operations attempted
// transport I/O instead of returning
// error::invalid_state. Binary endpoints have no
// default constructor; moved-from endpoints report
// alive() == false.
// Fix: the default constructors clear the alive flag.
#include <parley/parley.hxx>
#if defined(__cpp_coroutines) && __cpp_coroutines >= 201902L
#include <parley/async.hxx>
#endif

#include <gtest/gtest.h>

namespace {

struct A {};
struct B {};

using g = parley::global<parley::roles<A, B>,
                          parley::gmsg<A, B, std::uint32_t>>;

}  // namespace

TEST(Regression017, DefaultMpEndpointIsNotAlive) {
    parley::mp_endpoint<g, A> ep;
    EXPECT_FALSE(ep.alive());
    auto sent = std::move(ep).send_to(B{}, std::uint32_t{1});
    ASSERT_FALSE(sent.has_value());
    EXPECT_EQ(sent.error(), parley::error::invalid_state);
}

#if defined(__cpp_coroutines) && __cpp_coroutines >= 201902L
TEST(Regression017, DefaultAsyncMpEndpointIsNotAlive) {
    parley::async_mp_endpoint<g, A> ep;
    EXPECT_FALSE(ep.alive());
}
#endif
