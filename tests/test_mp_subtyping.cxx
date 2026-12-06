// Multiparty subtyping: the mp_is_subtype relation,
// wire compatibility, failure records, and the local
// subtype rules they are built from.
#include <parley/parley.hxx>

#include <cstdint>
#include <map>
#include <memory>
#include <mutex>
#include <thread>
#include <type_traits>
#include <utility>
#include <vector>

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
template <>
struct parley::payload_tag<Auth> : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<Welcome> : parley::field_tags<std::uint32_t> {};
template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<Ping> : std::integral_constant<std::uint64_t, 3> {};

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

// --- coercion sessions --------------------------------------------------

namespace {

// A transport wrapping mp_channel that records every
// byte sent, keyed by (sender role index, peer index).
struct recording_channel {
    parley::mp_channel inner;
    std::size_t self = 0;
    std::shared_ptr<std::mutex> mutex;
    std::shared_ptr<std::map<std::pair<std::size_t, std::size_t>,
                             std::vector<std::uint8_t>>>
        traffic;

    bool send_to(std::size_t peer, const std::uint8_t* data,
                 std::size_t size) {
        {
            std::lock_guard<std::mutex> lock(*mutex);
            auto& bytes = (*traffic)[{self, peer}];
            bytes.insert(bytes.end(), data, data + size);
        }
        return inner.send_to(peer, data, size);
    }

    parley::recv_outcome recv_from(std::size_t peer, std::uint8_t* data,
                                   std::size_t size) {
        return inner.recv_from(peer, data, size);
    }
};

struct recorded_session {
    bool client_ok = false;
    bool server_ok = false;
    bool logger_ok = false;
    std::map<std::pair<std::size_t, std::size_t>, std::vector<std::uint8_t>>
        traffic;
};

template <class G, class Req, class Bye>
bool run_client(parley::mp_endpoint<G, Client, recording_channel> ep,
                Req req, Bye bye) {
    auto sent = std::move(ep).send_to(Server{}, Auth{7});
    if (!sent) return false;
    auto welcome = std::move(sent).value().recv_from(Server{});
    if (!welcome || welcome.value().msg.id != 9) return false;
    auto sel = std::move(welcome).value().next.select(Query{});
    if (!sel) return false;
    auto req_sent = std::move(sel).value().send_to(Server{}, req);
    if (!req_sent) return false;
    auto resp = std::move(req_sent).value().recv_from(Server{});
    if (!resp || resp.value().msg != 42u) return false;
    auto quit = std::move(resp).value().next.select(Quit{});
    if (!quit) return false;
    auto bye_sent = std::move(quit).value().send_to(Server{}, bye);
    return bye_sent.has_value();
}

template <class G>
bool run_server(parley::mp_endpoint<G, Server, recording_channel> ep) {
    auto auth = std::move(ep).recv_from(Client{});
    if (!auth || auth.value().msg.id != 7) return false;
    auto sent = std::move(auth).value().next.send_to(Client{}, Welcome{9});
    if (!sent) return false;
    auto m = std::move(sent).value().match(
        parley::handler<Query>([](auto&& branch_ep) {
            auto req = std::move(branch_ep).template recv_from<Client>();
            if (!req) return false;
            auto logged = std::move(req).value().next.send_to(
                Logger{}, std::uint8_t{1});
            if (!logged) return false;
            auto resp = std::move(logged).value().send_to(
                Client{}, std::uint32_t{42});
            if (!resp) return false;
            auto m2 = std::move(resp).value().match(
                parley::handler<Query>([](auto&&) { return false; }),
                parley::handler<Quit>([](auto&& quit_ep) {
                    auto bye =
                        std::move(quit_ep).template recv_from<Client>();
                    if (!bye) return false;
                    auto logged2 = std::move(bye).value().next.send_to(
                        Logger{}, std::uint8_t{2});
                    return logged2.has_value();
                }));
            return m2.has_value() && m2.value();
        }),
        parley::handler<Quit>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

template <class G>
bool run_logger(parley::mp_endpoint<G, Logger, recording_channel> ep) {
    // The Logger projection receives the log before the
    // selection offer: lrec<Loop, lrecv<Server, u8,
    // loffer<Client, Query: lvar, Quit: lend>>>.
    auto first = std::move(ep).recv_from(Server{});
    if (!first || first.value().msg != std::uint8_t{1}) return false;
    auto m = std::move(first).value().next.match(
        parley::handler<Query>([](auto&& branch_ep) {
            auto second =
                std::move(branch_ep).template recv_from<Server>();
            if (!second || second.value().msg != std::uint8_t{2}) {
                return false;
            }
            auto m2 = std::move(second).value().next.match(
                parley::handler<Query>([](auto&&) { return false; }),
                parley::handler<Quit>([](auto&&) { return true; }));
            return m2.has_value() && m2.value();
        }),
        parley::handler<Quit>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

struct session_harness {
    parley::mp_memory_hub hub{3};
    std::shared_ptr<std::mutex> mutex = std::make_shared<std::mutex>();
    std::shared_ptr<std::map<std::pair<std::size_t, std::size_t>,
                             std::vector<std::uint8_t>>>
        traffic = std::make_shared<std::map<
            std::pair<std::size_t, std::size_t>, std::vector<std::uint8_t>>>();

    recording_channel channel(std::size_t self) {
        recording_channel ch;
        ch.inner = hub.channel(self);
        ch.self = self;
        ch.mutex = mutex;
        ch.traffic = traffic;
        return ch;
    }

    recorded_session finish(bool client_ok, bool server_ok, bool logger_ok) {
        recorded_session out;
        out.client_ok = client_ok;
        out.server_ok = server_ok;
        out.logger_ok = logger_ok;
        out.traffic = *traffic;
        return out;
    }
};

recorded_session run_pure_g1() {
    session_harness h;
    bool server_ok = false;
    bool logger_ok = false;
    std::thread server_thread([&] {
        server_ok = run_server<g1>(
            parley::mp_endpoint<g1, Server, recording_channel>(
                h.channel(1)));
    });
    std::thread logger_thread([&] {
        logger_ok = run_logger<g1>(
            parley::mp_endpoint<g1, Logger, recording_channel>(
                h.channel(2)));
    });
    const bool client_ok = run_client<g1>(
        parley::mp_endpoint<g1, Client, recording_channel>(h.channel(0)),
        std::uint32_t{2}, std::uint32_t{7});
    server_thread.join();
    logger_thread.join();
    return h.finish(client_ok, server_ok, logger_ok);
}

recorded_session run_coerced() {
    session_harness h;
    bool server_ok = false;
    bool logger_ok = false;
    std::thread server_thread([&] {
        server_ok = run_server<g1>(
            parley::mp_endpoint<g1, Server, recording_channel>(
                h.channel(1)));
    });
    std::thread logger_thread([&] {
        parley::mp_endpoint<g2, Logger, recording_channel> ep(h.channel(2));
        logger_ok = run_logger<g1>(std::move(ep).coerce<g1>());
    });
    parley::mp_endpoint<g2, Client, recording_channel> client_ep(
        h.channel(0));
    const bool client_ok = run_client<g1>(
        std::move(client_ep).coerce<g1>(), std::uint32_t{2},
        std::uint32_t{7});
    server_thread.join();
    logger_thread.join();
    return h.finish(client_ok, server_ok, logger_ok);
}

// Native mixed generation: the g2 client and logger run
// their own local protocols (enum payloads) against the
// g1 server. Wire compatibility makes the traffic
// byte-identical to pure g1.
recorded_session run_native_mixed() {
    session_harness h;
    bool server_ok = false;
    bool logger_ok = false;
    std::thread server_thread([&] {
        server_ok = run_server<g1>(
            parley::mp_endpoint<g1, Server, recording_channel>(
                h.channel(1)));
    });
    std::thread logger_thread([&] {
        logger_ok = run_logger<g2>(
            parley::mp_endpoint<g2, Logger, recording_channel>(
                h.channel(2)));
    });
    const bool client_ok = run_client<g2>(
        parley::mp_endpoint<g2, Client, recording_channel>(h.channel(0)),
        ReqKind::put, ByeCode::done);
    server_thread.join();
    logger_thread.join();
    return h.finish(client_ok, server_ok, logger_ok);
}

}  // namespace

TEST(MpSubtyping, CoercedSessionTrafficMatchesPureV1) {
    const auto pure = run_pure_g1();
    ASSERT_TRUE(pure.client_ok);
    ASSERT_TRUE(pure.server_ok);
    ASSERT_TRUE(pure.logger_ok);

    const auto coerced = run_coerced();
    ASSERT_TRUE(coerced.client_ok);
    ASSERT_TRUE(coerced.server_ok);
    ASSERT_TRUE(coerced.logger_ok);
    EXPECT_EQ(coerced.traffic, pure.traffic);
}

TEST(MpSubtyping, NativeMixedSessionTrafficMatchesPureV1) {
    const auto pure = run_pure_g1();
    ASSERT_TRUE(pure.client_ok);
    ASSERT_TRUE(pure.server_ok);
    ASSERT_TRUE(pure.logger_ok);

    const auto mixed = run_native_mixed();
    ASSERT_TRUE(mixed.client_ok);
    ASSERT_TRUE(mixed.server_ok);
    ASSERT_TRUE(mixed.logger_ok);
    EXPECT_EQ(mixed.traffic, pure.traffic);
}

TEST(MpSubtyping, CoercePreservesAliveFlag) {
    auto [client, server, logger] = parley::make_mp_session<g2>();
    parley::mp_endpoint<g2, Client> dead;
    auto coerced_dead = std::move(dead).coerce<g1>();
    EXPECT_FALSE(coerced_dead.alive());
    auto coerced = std::move(server).coerce<g1>();
    EXPECT_TRUE(coerced.alive());
    (void)client;
    (void)logger;
}

TEST(MpSubtyping, CoerceLocalMidSession) {
    auto [client, server, logger] = parley::make_mp_session<g1>();
    auto sent = std::move(client).send_to(Server{}, Auth{3});
    ASSERT_TRUE(sent.has_value());
    using next_local = typename decltype(sent)::value_type::local_protocol;
    auto replaced =
        std::move(sent).value().template coerce_local<next_local>();
    EXPECT_TRUE(replaced.alive());
    (void)server;
    (void)logger;
}

// --- fingerprints -------------------------------------------------------

namespace {

// g1 with renamed roles and recursion label: role
// identity is positional and rec labels use de Bruijn
// indices, so the fingerprint is unchanged.
struct PeerA {};
struct PeerB {};
struct PeerC {};
struct Again {};

using g1_renamed = parley::global<
    parley::roles<PeerA, PeerB, PeerC>,
    parley::gseq<
        parley::gmsg<PeerA, PeerB, Auth>,
        parley::gmsg<PeerB, PeerA, Welcome>,
        parley::grec<
            Again,
            parley::gchoice<
                PeerA,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<PeerA, PeerB,
                                                          std::uint32_t>,
                                             parley::gmsg<PeerB, PeerC,
                                                          std::uint8_t>,
                                             parley::gmsg<PeerB, PeerA,
                                                          std::uint32_t>,
                                             parley::gvar<Again>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<PeerA, PeerB,
                                                          std::uint32_t>,
                                             parley::gmsg<PeerB, PeerC,
                                                          std::uint8_t>>>>>>>;

}  // namespace

TEST(MpFingerprint, PinnedValues) {
    // Pinned: identical under gcc and clang. Values
    // reflect the explicit label ids above (Query 1,
    // Quit 2, Ping 3).
    EXPECT_EQ(parley::global_fingerprint_v<g1>, 0xfd61dea5a9dabee5ull);
    EXPECT_EQ(parley::global_fingerprint_v<g2>, 0xff6577261aa306dbull);
    EXPECT_EQ((parley::local_fingerprint_v<parley::project_t<g1, Client>,
                                           roles3>),
              0x9b583fab7ad409efull);
    EXPECT_EQ((parley::local_fingerprint_v<parley::project_t<g1, Server>,
                                           roles3>),
              0x0d910b07138cb264ull);
    EXPECT_EQ((parley::local_fingerprint_v<parley::project_t<g1, Logger>,
                                           roles3>),
              0x6449243d2ae20e08ull);
}

TEST(MpFingerprint, GenerationsDifferWhereProjectionsDiffer) {
    EXPECT_NE(parley::global_fingerprint_v<g1>,
              parley::global_fingerprint_v<g2>);
    // The Logger projection is identical in both
    // generations, so its local fingerprint is too.
    EXPECT_EQ((parley::local_fingerprint_v<parley::project_t<g1, Logger>,
                                           roles3>),
              (parley::local_fingerprint_v<parley::project_t<g2, Logger>,
                                           roles3>));
    EXPECT_NE((parley::local_fingerprint_v<parley::project_t<g1, Client>,
                                           roles3>),
              (parley::local_fingerprint_v<parley::project_t<g2, Client>,
                                           roles3>));
}

TEST(MpFingerprint, PositionalIdentity) {
    EXPECT_EQ(parley::global_fingerprint_v<g1_renamed>,
              parley::global_fingerprint_v<g1>);
}

TEST(MpFingerprint, BranchOrderMatters) {
    EXPECT_NE(parley::global_fingerprint_v<g2r>,
              parley::global_fingerprint_v<g2>);
}
