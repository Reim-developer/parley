// Multiparty subtyping: the mp_is_subtype relation,
// wire compatibility, failure records, and the local
// subtype rules they are built from.
#include <parley/parley.hxx>

#include <cstdint>
#include <type_traits>

#include <gtest/gtest.h>

namespace {

struct Client {};
struct Server {};
struct Logger {};
struct Auditor {};
struct Query {};
struct Quit {};
struct Ping {};
struct Loop {};

struct Auth {
    std::uint32_t id;
};
struct Welcome {
    std::uint32_t id;
};

enum class ReqKind : std::uint32_t { get = 1, put = 2, del = 3 };
enum class ByeCode : std::uint32_t { done = 7 };

using roles3 = parley::roles<Client, Server, Logger>;

// Generation 1: scalar payloads.
using g1 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// Generation 2: request/bye payloads refined to enums
// with the same underlying types (wire-equivalent).
using g2 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ReqKind>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ByeCode>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// Generation 2r: g2 with choice branches reordered.
// Subtype of g1, but not wire-compatible.
using g2r = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ByeCode>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ReqKind>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>>>>>;

// Auth direction swapped: the (sender, receiver) pair
// set changes, so the mapping check reports it.
using g4 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Server, Client, Auth>,
        parley::gmsg<Client, Server, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// The log message goes to Client instead of Logger. The
// pair set is unchanged (Server already sends to
// Client), so the per-role check must catch it.
using g5 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint8_t>>>>>>>;

// Response and log swapped in the Query branch. The
// pair set is unchanged; the Server's local check must
// catch the role order change.
using g6 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// An extra Logger->Server interaction at the head: the
// pair set changes.
using g7 = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Logger, Server, std::uint32_t>,
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// An extra Ping branch: a width change at an observed
// choice point, outside the relation.
using g_ping = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Ping,
                                parley::gseq<parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

// The Quit branch drops the Logger interaction: Logger
// cannot learn the choice, so the protocol is not
// projectable.
using g_no_quit_log = parley::global<
    roles3,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gend>>>>>>;

// A fourth role: the roles list differs.
using g_roles4 = parley::global<
    parley::roles<Client, Server, Logger, Auditor>,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>,
                                             parley::gmsg<Server, Client,
                                                          std::uint32_t>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          std::uint32_t>,
                                             parley::gmsg<Server, Logger,
                                                          std::uint8_t>>>>>>>;

}  // namespace

template <>
struct parley::codec<Auth> : parley::struct_codec<Auth, &Auth::id> {};
template <>
struct parley::codec<Welcome> : parley::struct_codec<Welcome, &Welcome::id> {};

namespace {

// --- the multiparty relation ------------------------------------------

static_assert(parley::mp_is_subtype_v<g1, g1>, "identity");
static_assert(parley::mp_is_subtype_v<g2, g1>, "g2 refines g1");
static_assert(parley::mp_wire_compatible_v<g2, g1>, "g2 wire-compat g1");
// Wire-equivalent payloads make the generations mutual
// subtypes.
static_assert(parley::mp_is_subtype_v<g1, g2>, "g1 refines g2");
static_assert(parley::mp_wire_compatible_v<g1, g2>, "g1 wire-compat g2");
// Branch reorder: subtype, not wire-compatible.
static_assert(parley::mp_is_subtype_v<g2r, g1>, "reorder is a subtype");
static_assert(!parley::mp_wire_compatible_v<g2r, g1>,
              "reorder is not wire-compatible");
static_assert(parley::mp_subtype_result<g2r, g1, true>::local_result::kind ==
                  parley::lsubtype_fail_kind::index_mismatch,
              "reorder reports index_mismatch");
static_assert(std::is_same_v<parley::mp_subtype_result<g2r, g1, true>::
                                 failed_role,
                             Client>,
              "reorder fails at the selector role");
// Mapping and per-role exclusions. The direction swap
// preserves the pair set {(Client, Server),
// (Server, Client)}; the per-role check catches it.
static_assert(parley::interaction_mapping_equal_v<g4, g1>,
              "direction swap preserves the pair set");
static_assert(parley::mp_subtype_result<g4, g1>::kind ==
                  parley::mp_subtype_fail_kind::role_subtype_failed,
              "direction swap reports role_subtype_failed");
static_assert(parley::mp_subtype_result<g4, g1>::local_result::kind ==
                  parley::lsubtype_fail_kind::head_mismatch,
              "direction swap reports head_mismatch");
static_assert(std::is_same_v<parley::mp_subtype_result<g4, g1>::failed_role,
                             Client>,
              "direction swap fails at the Client role");
static_assert(!parley::interaction_mapping_equal_v<g7, g1>,
              "extra interaction changes the mapping");
static_assert(parley::mp_subtype_result<g7, g1>::kind ==
                  parley::mp_subtype_fail_kind::mapping_mismatch,
              "extra interaction reports mapping_mismatch");
// The log reroute removes the (Server, Logger) pair.
static_assert(!parley::interaction_mapping_equal_v<g5, g1>,
              "log reroute changes the pair set");
static_assert(parley::mp_subtype_result<g5, g1>::kind ==
                  parley::mp_subtype_fail_kind::mapping_mismatch,
              "log reroute reports mapping_mismatch");
static_assert(parley::interaction_mapping_equal_v<g6, g1>,
              "order swap preserves the pair set");
static_assert(!parley::mp_is_subtype_v<g6, g1>, "order swap excluded");
static_assert(parley::mp_subtype_result<g6, g1>::local_result::kind ==
                  parley::lsubtype_fail_kind::role_mismatch,
              "order swap reports role_mismatch");
static_assert(std::is_same_v<parley::mp_subtype_result<g6, g1>::failed_role,
                             Server>,
              "order swap fails at the Server role");
// Width change: outside the relation.
static_assert(!parley::mp_is_subtype_v<g_ping, g1>,
              "added branch is not a refinement");
static_assert(!parley::mp_is_subtype_v<g1, g_ping>,
              "removed branch is not a refinement");
// Roles list and shape failures are records, not
// instantiation errors.
static_assert(parley::mp_subtype_result<g_roles4, g1>::kind ==
                  parley::mp_subtype_fail_kind::roles_mismatch,
              "fourth role reports roles_mismatch");
static_assert(parley::mp_subtype_result<int, g1>::kind ==
                  parley::mp_subtype_fail_kind::invalid_global,
              "non-global reports invalid_global");
// The dropped Quit log is caught at the Server role
// (its Quit continuation loses the log send) before the
// Logger projection is reached.
static_assert(parley::mp_subtype_result<g_no_quit_log, g1>::kind ==
                  parley::mp_subtype_fail_kind::role_subtype_failed,
              "dropped log reports role_subtype_failed");
static_assert(std::is_same_v<parley::mp_subtype_result<g_no_quit_log, g1>::
                                 failed_role,
                             Server>,
              "dropped log fails at the Server role");
// Against itself, the unprojectable Logger projection
// is the failure.
static_assert(parley::mp_subtype_result<g_no_quit_log, g_no_quit_log>::kind ==
                  parley::mp_subtype_fail_kind::projection_failed,
              "unprojectable reports projection_failed");
static_assert(std::is_same_v<parley::mp_subtype_result<g_no_quit_log,
                                                       g_no_quit_log>::
                                 failed_role,
                             Logger>,
              "projection failure names the Logger role");

// --- local rules --------------------------------------------------------

using parley::lbranch;
using parley::lend;
using parley::loffer;
using parley::lrecv;
using parley::lselect;
using parley::lsend;
using parley::lvar;

static_assert(parley::lis_subtype_v<lend, lend>, "lend identity");
static_assert(parley::lis_subtype_v<lsend<Server, bool>, lsend<Server, std::uint8_t>>,
              "bool send refines uint8 send");
static_assert(!parley::lis_subtype_v<lsend<Server, std::uint8_t>, lsend<Server, bool>>,
              "uint8 send does not refine bool send");
static_assert(parley::lsubtype_result_t<lsend<Server, std::uint8_t>,
                                        lsend<Server, bool>>::kind ==
                  parley::lsubtype_fail_kind::payload_mismatch,
              "payload direction reports payload_mismatch");
static_assert(parley::lis_subtype_v<lrecv<Server, std::uint8_t>, lrecv<Server, bool>>,
              "uint8 recv refines bool recv");
static_assert(parley::lsubtype_result_t<lsend<Server, bool>,
                                        lsend<Logger, bool>>::kind ==
                  parley::lsubtype_fail_kind::role_mismatch,
              "peer change reports role_mismatch");
static_assert(parley::lsubtype_result_t<lsend<Server, bool>,
                                        lrecv<Server, bool>>::kind ==
                  parley::lsubtype_fail_kind::head_mismatch,
              "operation change reports head_mismatch");
static_assert(parley::lis_subtype_v<
                  lselect<parley::roles<Server>, lbranch<Query>>,
                  lselect<parley::roles<Server>, lbranch<Query>,
                          lbranch<Quit>>>,
              "select narrows");
static_assert(parley::lsubtype_result_t<
                  lselect<parley::roles<Server>, lbranch<Query>,
                          lbranch<Quit>>,
                  lselect<parley::roles<Server>, lbranch<Query>>>::kind ==
                  parley::lsubtype_fail_kind::select_width_mismatch,
              "select widening reports select_width_mismatch");
static_assert(parley::lsubtype_result_t<
                  lselect<parley::roles<Server>, lbranch<Query>>,
                  lselect<parley::roles<Server, Logger>,
                          lbranch<Query>>>::kind ==
                  parley::lsubtype_fail_kind::recipients_mismatch,
              "recipients change reports recipients_mismatch");
static_assert(parley::lis_subtype_v<
                  loffer<Client, lbranch<Query>, lbranch<Quit>>,
                  loffer<Client, lbranch<Query>>>,
              "offer widens");
static_assert(parley::lsubtype_result_t<
                  loffer<Client, lbranch<Query>>,
                  loffer<Client, lbranch<Query>, lbranch<Quit>>>::kind ==
                  parley::lsubtype_fail_kind::offer_width_mismatch,
              "offer narrowing reports offer_width_mismatch");
static_assert(parley::lsubtype_result_t<lvar<Query>, lvar<Quit>>::kind ==
                  parley::lsubtype_fail_kind::var_mismatch,
              "variable change reports var_mismatch");
static_assert(parley::lis_subtype_v<lvar<Query>, lvar<Query>>,
              "identical variables match");
static_assert(!parley::lwire_compatible_v<
                  lselect<parley::roles<Server>, lbranch<Quit>,
                          lbranch<Query>>,
                  lselect<parley::roles<Server>, lbranch<Query>,
                          lbranch<Quit>>>,
              "reordered select is not wire-compatible");
static_assert(parley::lis_subtype_v<
                  lselect<parley::roles<Server>, lbranch<Quit>,
                          lbranch<Query>>,
                  lselect<parley::roles<Server>, lbranch<Query>,
                          lbranch<Quit>>>,
              "reordered select is a subtype");

}  // namespace

TEST(MpSubtyping, FailureRecords) {
    EXPECT_EQ((parley::mp_subtype_result<g2, g1>::kind),
              parley::mp_subtype_fail_kind::none);
    EXPECT_EQ((parley::mp_subtype_result<g_ping, g1>::kind),
              parley::mp_subtype_fail_kind::mapping_mismatch);
    EXPECT_EQ((parley::lsubtype_result_t<lend, lend>::kind),
              parley::lsubtype_fail_kind::none);
}

TEST(MpSubtyping, AssertFunctionsAcceptRefinements) {
    parley::assert_mp_subtype<g2, g1>();
    parley::assert_mp_wire_compatible<g2, g1>();
    parley::assert_mp_subtype<g2r, g1>();
    parley::assert_lsubtype<parley::project_t<g2, Server>,
                            parley::project_t<g1, Server>>();
    parley::assert_lwire_compatible<parley::project_t<g2, Client>,
                                    parley::project_t<g1, Client>>();
}
