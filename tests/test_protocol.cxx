// Protocol algebra: duality, seq expansion, unfolding, and
// recursion structure. Most checks are static_asserts; the
// runtime cases pin the same facts through observable
// behavior.

#include <parley/parley.hxx>

#include <type_traits>

#include <gtest/gtest.h>

namespace {

struct A {};
struct B {};
struct Loop {};

}  // namespace

template <>
struct parley::codec<A> : parley::struct_codec<A> {};

template <>
struct parley::codec<B> : parley::struct_codec<B> {};

namespace {
struct Inner {};
struct Yes {};
struct No {};

using parley::branch;
using parley::dual_t;
using parley::end;
using parley::offer;
using parley::rec;
using parley::recv;
using parley::select;
using parley::send;
using parley::seq;
using parley::var;

// Duality swaps direction and choice ownership.
static_assert(std::is_same_v<dual_t<send<A, recv<B>>>, recv<A, send<B>>>);
static_assert(std::is_same_v<dual_t<select<branch<Yes, send<A>>,
                                           branch<No, end>>>,
                             offer<branch<Yes, recv<A>>, branch<No, end>>>);
static_assert(std::is_same_v<dual_t<rec<Loop, send<A, var<Loop>>>>,
                             rec<Loop, recv<A, var<Loop>>>>);
static_assert(std::is_same_v<dual_t<end>, end>);

// Duality is an involution, including through choices and
// nested recursion.
using nested = rec<Loop,
                   offer<branch<Yes, rec<Inner, recv<A, send<B, var<Inner>>>>>,
                         branch<No, send<A, var<Loop>>>>>;
static_assert(std::is_same_v<dual_t<dual_t<nested>>, nested>);

// seq composes left-to-right and distributes into branches.
static_assert(
    std::is_same_v<seq<send<A>, recv<B>>, send<A, recv<B, end>>>);
static_assert(
    std::is_same_v<seq<select<branch<Yes, send<A>>, branch<No>>, recv<B>>,
                   select<branch<Yes, send<A, recv<B>>>,
                          branch<No, recv<B>>>>);
static_assert(std::is_same_v<seq<>, end>);

// Unfolding exposes the head action through rec layers.
using loop_proto = rec<Loop, send<A, recv<B, var<Loop>>>>;
static_assert(std::is_same_v<parley::detail::head_t<loop_proto>,
                             send<A, recv<B, loop_proto>>>);
static_assert(
    parley::detail::head_kind_v<loop_proto> ==
    parley::detail::head_kind::send);
static_assert(std::is_same_v<parley::detail::next_t<loop_proto>,
                             recv<B, loop_proto>>);

// Nested rec with shadowing: the inner Loop binds its own var.
using shadowed = rec<Loop, send<A, rec<Loop, recv<B, var<Loop>>>>>;
static_assert(std::is_same_v<parley::detail::next_t<shadowed>,
                             rec<Loop, recv<B, var<Loop>>>>);

// Branch lookup on an unfolded choice head.
using choice = rec<Loop, select<branch<Yes, send<A, var<Loop>>>,
                                branch<No, end>>>;
static_assert(parley::detail::branch_index_v<choice, Yes> == 0);
static_assert(parley::detail::branch_index_v<choice, No> == 1);
static_assert(parley::detail::branch_count_v<choice> == 2);
static_assert(
    std::is_same_v<parley::detail::branch_cont_t<choice, Yes>,
                   send<A, choice>>);

// Well-formedness traits.
static_assert(parley::detail::is_protocol_v<nested>);
static_assert(parley::detail::vars_bound_v<nested>);
static_assert(parley::detail::choices_distinct_v<nested>);
static_assert(!parley::detail::vars_bound_v<send<A, var<Loop>>>);
static_assert(!parley::detail::choices_distinct_v<
              select<branch<Yes, end>, branch<Yes, end>>>);
static_assert(!parley::detail::is_protocol_v<int>);

TEST(Protocol, DualEndpointsConnect) {
    auto [client, server] = parley::make_pair<send<A, recv<B>>>();
    auto c = std::move(client).send(A{});
    ASSERT_TRUE(c);
    auto s = std::move(server).recv();
    ASSERT_TRUE(s);
    auto s2 = std::move(s).value().second.send(B{});
    ASSERT_TRUE(s2);
    auto c2 = std::move(c).value().recv();
    ASSERT_TRUE(c2);
}

TEST(Protocol, ExplicitDualPairAccepted) {
    auto [client, server] =
        parley::make_pair<send<A>, recv<A>>();
    auto c = std::move(client).send(A{});
    ASSERT_TRUE(c);
    auto s = std::move(server).recv();
    ASSERT_TRUE(s);
}

}  // namespace
