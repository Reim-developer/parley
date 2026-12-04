// Local protocol algebra: head analysis, unfolding, and
// lseq composition.
#include <parley/local.hxx>

#include <cstdint>
#include <type_traits>

#include <gtest/gtest.h>

namespace {

struct Client {};
struct Server {};
struct Logger {};
struct Loop {};
struct Query {};
struct Quit {};

struct Auth {
    std::uint32_t id;
};
struct Welcome {
    std::uint32_t session;
};
struct Request {
    std::uint32_t n;
};
struct Response {
    std::uint32_t n;
};

using parley::lbranch;
using parley::lend;
using parley::loffer;
using parley::lrec;
using parley::lrecv;
using parley::lselect;
using parley::lsend;
using parley::lseq;
using parley::lvar;
using parley::roles;
using namespace parley::detail;

// Server's view of the auth/log protocol, written by hand.
using server_local = lseq<
    lrecv<Client, Auth>, lsend<Client, Welcome>,
    lrec<Loop, loffer<Client,
                      lbranch<Query,
                              lseq<lrecv<Client, Request>,
                                   lsend<Logger, Response>,
                                   lsend<Client, Response>,
                                   lvar<Loop>>>,
                      lbranch<Quit, lend>>>>;

// Head analysis through the recursion.
static_assert(lhead_kind_v<server_local> == lhead_kind::recv);
static_assert(std::is_same_v<lhead_role_t<server_local>, Client>);
static_assert(std::is_same_v<lhead_msg_t<server_local>, Auth>);
static_assert(lhead_kind_v<lnext_t<server_local>> == lhead_kind::send);
static_assert(std::is_same_v<lhead_role_t<lnext_t<server_local>>, Client>);

using loop_state = lnext_t<lnext_t<server_local>>;
static_assert(lhead_kind_v<loop_state> == lhead_kind::offer);
static_assert(std::is_same_v<lhead_role_t<loop_state>, Client>);
static_assert(lbranch_count_v<loop_state> == 2);
static_assert(lbranch_index_v<loop_state, Query> == 0);
static_assert(lbranch_index_v<loop_state, Quit> == 1);
static_assert(lbranch_index_v<loop_state, Auth> ==
              static_cast<std::size_t>(-1));

// Branch continuations loop back to the loop state.
using after_query = lbranch_cont_t<loop_state, Query>;
static_assert(lhead_kind_v<after_query> == lhead_kind::recv);
using round_end =
    lnext_t<lnext_t<lnext_t<after_query>>>;  // var<Loop> substituted
static_assert(std::is_same_v<round_end, decltype(loop_state{})> ||
              lhead_kind_v<round_end> == lhead_kind::offer);

// Select recipients are carried in the type.
using client_loop =
    lselect<roles<Server>, lbranch<Query, lend>, lbranch<Quit, lend>>;
static_assert(std::is_same_v<lselect_recipients_t<client_loop>,
                             roles<Server>>);

// lseq composition.
static_assert(std::is_same_v<lseq<lsend<Server, Auth>,
                                  lrecv<Server, Welcome>>,
                             lsend<Server, Auth, lrecv<Server, Welcome>>>);
static_assert(std::is_same_v<lseq<>, lend>);

static_assert(is_local_protocol_v<server_local>);
static_assert(lvars_bound_v<server_local>);
static_assert(lchoices_distinct_v<server_local>);

TEST(Local, HeadAnalysis) { EXPECT_TRUE(true); }

}  // namespace
