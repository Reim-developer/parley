// Regression 014: degenerate protocol shapes accepted
// as valid.
//
// Bug: is_protocol accepted a bare branch<L, C> as a
// protocol (branch is only meaningful inside
// select/offer) and accepted empty select<>/offer<>
// choices. An endpoint over a bare branch constructed
// and then failed with an uncurated template error on
// first use; an empty choice constructed and could
// only fail at runtime. The same gaps existed in the
// local and global validity traits.
//
// Failing behavior: the static_asserts below fail:
// the traits report these shapes as valid protocols.
//
// Fix: branch validity is checked through a dedicated
// branch trait used by select/offer, choices require
// at least one branch, and endpoint construction
// rejects branch-headed protocols with a curated
// diagnostic.
#include <parley/parley.hxx>

#include <gtest/gtest.h>

namespace {

struct L {};
struct A {};
struct B {};

}  // namespace

static_assert(!parley::detail::is_protocol_v<parley::branch<L, parley::end>>,
              "bare branch is not a protocol");
static_assert(!parley::detail::is_protocol_v<parley::select<>>,
              "empty select is not a protocol");
static_assert(!parley::detail::is_protocol_v<parley::offer<>>,
              "empty offer is not a protocol");
static_assert(parley::detail::is_protocol_v<
                  parley::select<parley::branch<L, parley::end>>>,
              "non-empty select remains valid");
static_assert(
    !parley::detail::is_local_protocol_v<parley::lbranch<L, parley::lend>>,
    "bare lbranch is not a local protocol");
static_assert(!parley::detail::is_local_protocol_v<
                  parley::lselect<parley::roles<A, B>>>,
              "empty lselect is not a local protocol");
static_assert(!parley::detail::is_global_body_v<
                  parley::gchoice<A>>,
              "empty gchoice is not a global body");

TEST(Regression014, DegenerateShapesRejected) {
    SUCCEED();
}
