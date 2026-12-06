// Protocol subtyping: the rule matrix, failure records,
// and payload wire-variance. Coercion and handshake tests
// live in test_handshake.cxx; fingerprint pins are below.

#include <cstdint>
#include <memory>
#include <mutex>
#include <string>
#include <thread>
#include <vector>

#include <gtest/gtest.h>
#include <parley/parley.hxx>

namespace {

struct Auth {};
struct Welcome {};
struct Denied {};
struct Query {};
struct Quit {};
struct Legacy {};
struct Extra {};
struct Loop {};
struct Loop2 {};
struct Ping {};
struct Pong {};
struct NumberedA {};
struct NumberedB {};

struct AuthMsg {
    std::string user;
};
struct Request {
    std::uint32_t n = 0;
};
struct Response {
    std::uint32_t n = 0;
};

}  // namespace

template <>
struct parley::codec<AuthMsg> : parley::struct_codec<AuthMsg, &AuthMsg::user> {
};
template <>
struct parley::codec<Request> : parley::struct_codec<Request, &Request::n> {};
template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::n> {};

template <>
struct parley::payload_tag<AuthMsg> : parley::field_tags<std::string> {};
template <>
struct parley::payload_tag<Request>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<Response>
    : parley::field_tags<std::uint32_t> {};

template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<Welcome> : std::integral_constant<std::uint64_t, 3> {};
template <>
struct parley::label_id<Denied> : std::integral_constant<std::uint64_t, 4> {};
template <>
struct parley::label_id<Legacy> : std::integral_constant<std::uint64_t, 5> {};
template <>
struct parley::label_id<Ping> : std::integral_constant<std::uint64_t, 6> {};
template <>
struct parley::label_id<Pong> : std::integral_constant<std::uint64_t, 7> {};
template <>
struct parley::label_id<Extra> : std::integral_constant<std::uint64_t, 8> {};
template <>
struct parley::label_id<NumberedA>
    : std::integral_constant<std::uint64_t, 9> {};
template <>
struct parley::label_id<NumberedB>
    : std::integral_constant<std::uint64_t, 10> {};

// User-asserted wire relation: std::string and
// std::vector<uint8_t> share the length-prefixed byte
// encoding and both decoders are total, so this test
// asserts the pair in both directions.
template <>
struct parley::payload_subtype<std::string, std::vector<std::uint8_t>>
    : std::true_type {};
template <>
struct parley::payload_subtype<std::vector<std::uint8_t>, std::string>
    : std::true_type {};

namespace {

using QueryLoop = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::send<Request, parley::recv<
                                        Response, parley::var<Loop>>>>,
              parley::branch<Quit, parley::end>>>;

// Client v1.
using C1 = parley::send<
    AuthMsg,
    parley::offer<parley::branch<Welcome, QueryLoop>,
                  parley::branch<Denied, parley::end>>>;

// Select subset, prefix-aligned (Query only).
using C2 = parley::send<
    AuthMsg,
    parley::offer<
        parley::branch<Welcome,
                       parley::rec<Loop, parley::select<parley::branch<
                                             Query, parley::send<
                                                        Request,
                                                        parley::recv<
                                                            Response,
                                                            parley::var<
                                                                Loop>>>>>>>,
        parley::branch<Denied, parley::end>>>;

// Select subset, not prefix-aligned (Quit only: index 0 vs 1).
using C2b = parley::send<
    AuthMsg,
    parley::offer<parley::branch<
                      Welcome, parley::select<parley::branch<Quit,
                                                             parley::end>>>,
                  parley::branch<Denied, parley::end>>>;

// Offer superset, prefix-aligned (Legacy appended).
using C3 = parley::send<
    AuthMsg,
    parley::offer<parley::branch<Welcome, QueryLoop>,
                  parley::branch<Denied, parley::end>,
                  parley::branch<Legacy, parley::end>>>;

// Offer superset, not prefix-aligned (Legacy first).
using C4 = parley::send<
    AuthMsg,
    parley::offer<parley::branch<Legacy, parley::end>,
                  parley::branch<Welcome, QueryLoop>,
                  parley::branch<Denied, parley::end>>>;

enum class Color : std::uint8_t { red, green };

using parley::is_subtype_v;
using parley::wire_compatible_v;

// --- rule matrix -----------------------------------------------------

static_assert(is_subtype_v<parley::end, parley::end>, "end <: end");
static_assert(is_subtype_v<C1, C1>, "reflexivity");
static_assert(is_subtype_v<C2, C1>, "select subset");
static_assert(is_subtype_v<C2b, C1>, "select subset (non-aligned)");
static_assert(is_subtype_v<C3, C1>, "offer superset");
static_assert(is_subtype_v<C4, C1>, "offer superset (non-aligned)");
static_assert(!is_subtype_v<C1, C2>, "select may not widen");
static_assert(!is_subtype_v<C1, C3>, "offer may not narrow");

static_assert(wire_compatible_v<C2, C1>, "prefix-aligned select");
static_assert(!wire_compatible_v<C2b, C1>, "index mismatch select");
static_assert(wire_compatible_v<C3, C1>, "prefix-aligned offer");
static_assert(!wire_compatible_v<C4, C1>, "index mismatch offer");
static_assert(wire_compatible_v<C1, C1>, "identity wire-compatible");

// Transitivity spot check through an intermediate protocol.
using C3n = parley::send<
    AuthMsg,
    parley::offer<
        parley::branch<Welcome,
                       parley::rec<Loop, parley::select<parley::branch<
                                             Query, parley::send<
                                                        Request,
                                                        parley::recv<
                                                            Response,
                                                            parley::var<
                                                                Loop>>>>>>>,
        parley::branch<Denied, parley::end>,
        parley::branch<Legacy, parley::end>>>;
static_assert(is_subtype_v<C3n, C3>, "C3n <: C3");
static_assert(is_subtype_v<C3n, C1>, "C3n <: C1 (transitivity)");

// Duality reverses the relation: P <: Q implies
// dual<Q> <: dual<P>.
static_assert(is_subtype_v<parley::dual_t<C1>, parley::dual_t<C2>>,
              "dual reverses subtyping");
static_assert(is_subtype_v<parley::dual_t<C1>, parley::dual_t<C3>>,
              "dual reverses subtyping (offer)");

// --- payload variance --------------------------------------------------

static_assert(is_subtype_v<parley::send<bool>, parley::send<std::uint8_t>>,
              "send<bool> <: send<uint8_t>");
static_assert(!is_subtype_v<parley::send<std::uint8_t>, parley::send<bool>>,
              "send<uint8_t> !<: send<bool>");
static_assert(is_subtype_v<parley::recv<std::uint8_t>, parley::recv<bool>>,
              "recv<uint8_t> <: recv<bool>");
static_assert(!is_subtype_v<parley::recv<bool>, parley::recv<std::uint8_t>>,
              "recv<bool> !<: recv<uint8_t>");
static_assert(is_subtype_v<parley::send<Color>, parley::send<std::uint8_t>>,
              "send<enum> <: send<underlying>");
static_assert(is_subtype_v<parley::recv<std::uint8_t>, parley::recv<Color>>,
              "recv<underlying> <: recv<enum>");
static_assert(!is_subtype_v<parley::send<std::int32_t>,
                            parley::send<std::uint32_t>>,
              "int32/uint32 not wire-subtypes by default");

// User-asserted payload relation (specializations above).
static_assert(
    is_subtype_v<parley::send<std::string>,
                 parley::send<std::vector<std::uint8_t>>>,
    "user-asserted string -> bytes");
static_assert(
    is_subtype_v<parley::recv<std::string>,
                 parley::recv<std::vector<std::uint8_t>>>,
    "user-asserted bytes -> string (contravariant recv)");

// seq sugar participates through expansion.
static_assert(is_subtype_v<parley::seq<parley::send<std::int32_t>,
                                       parley::recv<std::string>>,
                           parley::seq<parley::send<std::int32_t>,
                                       parley::recv<std::string>,
                                       parley::end>>,
              "seq expansion");

// --- recursion -----------------------------------------------------------

using LoopNarrow = parley::rec<
    Loop, parley::select<parley::branch<
              Ping, parley::send<Request, parley::var<Loop>>>>>;
using LoopWide = parley::rec<
    Loop, parley::select<
              parley::branch<Ping, parley::send<Request, parley::var<Loop>>>,
              parley::branch<Pong, parley::end>>>;
static_assert(is_subtype_v<LoopNarrow, LoopWide>,
              "coinductive recursion with select subset");
static_assert(!is_subtype_v<LoopWide, LoopNarrow>,
              "coinductive recursion rejects widening");
static_assert(wire_compatible_v<LoopNarrow, LoopWide>,
              "prefix-aligned inside rec");

// Alpha-renamed binders: the check is structural.
using LoopNarrow2 = parley::rec<
    Loop2, parley::select<parley::branch<
               Ping, parley::send<Request, parley::var<Loop2>>>>>;
static_assert(is_subtype_v<LoopNarrow2, LoopWide>,
              "alpha-renamed rec binder");

// Nested recursion with shadowing: the inner rec<Loop>
// shadows the outer one; the check must not confuse the
// two binders.
using Shadowed = parley::rec<
    Loop,
    parley::send<Request,
                 parley::rec<Loop, parley::select<parley::branch<
                                       Ping, parley::var<Loop>>>>>>;
using ShadowedWide = parley::rec<
    Loop,
    parley::send<Request,
                 parley::rec<Loop, parley::select<
                                       parley::branch<Ping, parley::var<Loop>>,
                                       parley::branch<Pong, parley::end>>>>>;
static_assert(is_subtype_v<Shadowed, ShadowedWide>,
              "shadowed binder, select subset");
static_assert(!is_subtype_v<ShadowedWide, Shadowed>,
              "shadowed binder rejects widening");

// Continuation mismatch inside a branch is found.
using ContNarrow = parley::select<parley::branch<
    Query, parley::send<bool, parley::end>>>;
using ContWide = parley::select<parley::branch<
    Query, parley::send<std::uint8_t, parley::end>>>;
static_assert(is_subtype_v<ContNarrow, ContWide>,
              "branch continuation payload variance");
static_assert(!is_subtype_v<ContWide, ContNarrow>,
              "branch continuation payload variance (reverse)");

// --- failure records -----------------------------------------------------

using parley::subtype_fail_kind;

static_assert(parley::subtype_result_t<
                  parley::offer<parley::branch<Welcome, parley::end>>,
                  parley::offer<parley::branch<Welcome, parley::end>,
                                parley::branch<Denied, parley::end>>>::kind ==
                  subtype_fail_kind::offer_missing_label,
              "offer_missing_label kind");
static_assert(std::is_same_v<parley::subtype_result_t<
                                 parley::offer<parley::branch<Welcome,
                                                              parley::end>>,
                                 parley::offer<parley::branch<Welcome,
                                                              parley::end>,
                                               parley::branch<Denied,
                                                              parley::end>>>::label,
                             Denied>,
              "offer_missing_label names the label");
static_assert(parley::subtype_result_t<
                  parley::select<parley::branch<Query, parley::end>,
                                 parley::branch<Extra, parley::end>>,
                  parley::select<parley::branch<Query, parley::end>>>::kind ==
                  subtype_fail_kind::select_extra_label,
              "select_extra_label kind");
static_assert(parley::subtype_result_t<parley::send<std::uint8_t>,
                                       parley::send<bool>>::kind ==
                  subtype_fail_kind::payload_mismatch,
              "payload_mismatch kind");
static_assert(parley::subtype_result_t<parley::send<std::int32_t>,
                                       parley::recv<std::int32_t>>::kind ==
                  subtype_fail_kind::head_mismatch,
              "head_mismatch kind");
static_assert(parley::subtype_result_t<C1, C1>::kind ==
                  subtype_fail_kind::none,
              "success record kind");

// --- fingerprints --------------------------------------------------------
//
// Pinned values: a change in the canonical encoding (or a
// compiler/platform drift) fails these asserts on every CI
// configuration.

using parley::protocol_fingerprint_v;

static_assert(protocol_fingerprint_v<parley::end> == 0xaf63bd4c8601b7dfull,
              "fingerprint pin: end");
static_assert(protocol_fingerprint_v<parley::send<std::int32_t>> ==
                  0x417a1f646119893aull,
              "fingerprint pin: send<int32_t>");
static_assert(protocol_fingerprint_v<C1> == 0x3efde939a0d085feull,
              "fingerprint pin: C1");
static_assert(protocol_fingerprint_v<parley::dual_t<C1>> ==
                  0x9721fd54a6597015ull,
              "fingerprint pin: dual<C1>");
static_assert(protocol_fingerprint_v<LoopWide> == 0x151bf59348641d09ull,
              "fingerprint pin: LoopWide");
static_assert(protocol_fingerprint_v<parley::select<
                  parley::branch<Query, parley::send<Request>>>> ==
                  0xc0fb4f629cdf5241ull,
              "fingerprint pin: select<Query>");
static_assert(protocol_fingerprint_v<parley::select<
                  parley::branch<Ping, parley::send<Request>>>> ==
                  0x97b012a3d28ad9f6ull,
              "fingerprint pin: select<Ping>");

// Directional: dual fingerprints differ, and duality is an
// involution at the fingerprint level.
static_assert(protocol_fingerprint_v<C1> !=
                  protocol_fingerprint_v<parley::dual_t<C1>>,
              "fingerprints are directional");
static_assert(protocol_fingerprint_v<parley::dual_t<parley::dual_t<C1>>> ==
                  protocol_fingerprint_v<C1>,
              "dual involution at fingerprint level");

// Alpha-renamed binders fingerprint equally (de Bruijn).
using LoopWide2 = parley::rec<
    Loop2, parley::select<
               parley::branch<Ping, parley::send<Request, parley::var<Loop2>>>,
               parley::branch<Pong, parley::end>>>;
static_assert(protocol_fingerprint_v<LoopWide2> ==
                  protocol_fingerprint_v<LoopWide>,
              "alpha-invariant fingerprints");

// seq fingerprints as its expansion.
static_assert(protocol_fingerprint_v<parley::seq<parley::send<std::int32_t>,
                                                 parley::recv<std::string>>> ==
                  protocol_fingerprint_v<parley::send<
                      std::int32_t, parley::recv<std::string, parley::end>>>,
              "seq fingerprints as its expansion");

// Payload tags distinguish encodings that must not be
// confused on the wire.
static_assert(parley::payload_tag_v<std::string> !=
                  parley::payload_tag_v<std::vector<std::uint8_t>>,
              "string and byte-vector tags differ");
static_assert(parley::payload_tag_v<std::int32_t> !=
                  parley::payload_tag_v<std::uint32_t>,
              "signed and unsigned tags differ");
static_assert(parley::payload_tag_v<char> ==
                  parley::payload_tag_v<signed char>,
              "char tag is signedness-independent");

// Documented limits, pinned so they cannot change silently:
// distinct enums with the same underlying type share a tag
// unless payload_tag is specialized. Branch labels are
// distinguished by their explicit label_id values;
// fingerprinting a label without one is a compile-time
// error (see the label_id_missing compile-fail case).
enum class OtherColor : std::uint8_t { a, b };
static_assert(parley::payload_tag_v<Color> ==
                  parley::payload_tag_v<OtherColor>,
              "same-underlying enums share a tag by default");

static_assert(protocol_fingerprint_v<parley::select<
                  parley::branch<NumberedA, parley::end>>> !=
                  protocol_fingerprint_v<parley::select<
                      parley::branch<NumberedB, parley::end>>>,
              "distinct label_id values distinguish labels");

}  // namespace

TEST(Subtyping, AssertSubtypeAcceptsValidPairs) {    parley::assert_subtype<C2, C1>();
    parley::assert_subtype<C3, C1>();
    parley::assert_wire_compatible<C2, C1>();
    parley::assert_wire_compatible<C3, C1>();
    SUCCEED();
}

TEST(Subtyping, WireCompatibilityIsStrictlyStronger) {
    EXPECT_TRUE((parley::is_subtype_v<C2b, C1>));
    EXPECT_FALSE((parley::wire_compatible_v<C2b, C1>));
    EXPECT_TRUE((parley::is_subtype_v<C4, C1>));
    EXPECT_FALSE((parley::wire_compatible_v<C4, C1>));
}

// --- coercion --------------------------------------------------------------

namespace {

// Records every byte the endpoint sends, over a memory
// transport.
struct recording_transport {
    parley::memory_transport inner;
    std::shared_ptr<std::vector<std::uint8_t>> sent;
    std::shared_ptr<std::mutex> sent_mutex;

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        {
            std::lock_guard<std::mutex> lock(*sent_mutex);
            sent->insert(sent->end(), data, data + size);
        }
        return inner.send_bytes(data, size);
    }
    parley::recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        return inner.recv_bytes(data, size);
    }
};

struct recorded_pair {
    recording_transport a;
    recording_transport b;
    std::shared_ptr<std::vector<std::uint8_t>> a_sent;
    std::shared_ptr<std::vector<std::uint8_t>> b_sent;
};

recorded_pair make_recorded_pair() {
    auto transports = parley::make_memory_pair();
    recorded_pair p;
    p.a_sent = std::make_shared<std::vector<std::uint8_t>>();
    p.b_sent = std::make_shared<std::vector<std::uint8_t>>();
    auto ma = std::make_shared<std::mutex>();
    auto mb = std::make_shared<std::mutex>();
    p.a = recording_transport{std::move(transports.first), p.a_sent, ma};
    p.b = recording_transport{std::move(transports.second), p.b_sent, mb};
    return p;
}

using rec_transport = recording_transport;
using server_ep = parley::endpoint<parley::dual_t<C1>, rec_transport>;

// Server speaking dual<C1>: recv Auth, select Welcome, then
// loop offer Query (recv Request, send Response+1) / Quit.
bool run_server(server_ep ep) {
    auto r1 = std::move(ep).recv();
    if (!r1) return false;
    auto ep2 = std::move(std::move(r1).value().next);
    auto r2 = std::move(ep2).select(Welcome{});
    if (!r2) return false;
    auto ep3 = std::move(r2).value();
    bool quit = false;
    while (!quit) {
        auto m = std::move(ep3).match(
            parley::handler<Query>([&](auto&& qep) {
                auto rq = std::move(qep).recv();
                if (!rq) return false;
                auto got = std::move(rq).value();
                auto rs = std::move(got.next).send(Response{got.msg.n + 1});
                if (!rs) return false;
                ep3 = std::move(rs).value();
                return true;
            }),
            parley::handler<Quit>([&](auto&&) {
                quit = true;
                return true;
            }));
        if (!m || !m.value()) return false;
    }
    return true;
}

// Client speaking C1 through a flow chain.
template <class EP>
bool run_client_flow(EP ep) {
    auto sent = parley::flow(std::move(ep)).send(AuthMsg{"reim"}).done();
    if (!sent) return false;
    auto m = std::move(sent).value().match(
        parley::handler<Welcome>([](auto&& wep) {
            auto step = parley::flow(std::move(wep))
                            .select(Query{})
                            .send(Request{7})
                            .recv();
            if (!step) return false;
            auto got = std::move(step).value();
            if (got.msg.n != 8) return false;
            auto done = parley::flow(std::move(got.next)).select(Quit{}).done();
            return done.has_value();
        }),
        parley::handler<Denied>([](auto&&) { return false; }));
    return m.has_value() && m.value();
}

// Runs one client session against a dual<C1> server and
// returns the client->server bytes. Mode 0: direct C1.
// Mode 1: coerce C3 -> C1 at session start. Mode 2: speak
// C2 through Auth/Welcome, coerce the loop state to C1's
// QueryLoop, then select Quit (unavailable under C2).
std::vector<std::uint8_t> run_client_session_bytes(int mode) {
    auto pair = make_recorded_pair();
    bool server_ok = false;
    std::thread server([&] {
        server_ok = run_server(server_ep(std::move(pair.b)));
    });
    bool ok = false;
    if (mode == 0) {
        ok = run_client_flow(
            parley::endpoint<C1, rec_transport>(std::move(pair.a)));
    } else if (mode == 1) {
        auto ep = parley::endpoint<C3, rec_transport>(std::move(pair.a));
        ok = run_client_flow(std::move(ep).template coerce<C1>());
    } else {
        auto ep = parley::endpoint<C2, rec_transport>(std::move(pair.a));
        auto r1 = std::move(ep).send(AuthMsg{"reim"});
        if (r1) {
            auto m = std::move(r1).value().match(
                parley::handler<Welcome>([](auto&& wep) {
                    auto coerced =
                        std::move(wep).template coerce<QueryLoop>();
                    auto step = parley::flow(std::move(coerced))
                                    .select(Query{})
                                    .send(Request{7})
                                    .recv();
                    if (!step) return false;
                    auto got = std::move(step).value();
                    if (got.msg.n != 8) return false;
                    auto done = parley::flow(std::move(got.next))
                                    .select(Quit{})
                                    .done();
                    return done.has_value();
                }),
                parley::handler<Denied>([](auto&&) { return false; }));
            ok = m.has_value() && m.value();
        }
    }
    server.join();
    if (!ok || !server_ok) return {};
    return *pair.a_sent;
}

}  // namespace

TEST(Coercion, SessionTrafficIsByteIdentical) {
    const auto direct = run_client_session_bytes(0);
    const auto at_start = run_client_session_bytes(1);
    const auto mid = run_client_session_bytes(2);
    ASSERT_FALSE(direct.empty());
    EXPECT_EQ(at_start, direct);
    EXPECT_EQ(mid, direct);
}

TEST(Coercion, IdentityCoercePreservesSession) {
    auto pair = make_recorded_pair();
    bool server_ok = false;
    std::thread server([&] {
        server_ok = run_server(server_ep(std::move(pair.b)));
    });
    auto ep = parley::endpoint<C1, rec_transport>(std::move(pair.a));
    const bool ok =
        run_client_flow(std::move(ep).template coerce<C1>());
    server.join();
    EXPECT_TRUE(ok);
    EXPECT_TRUE(server_ok);
}

TEST(Coercion, ConsumedEndpointStaysConsumed) {
    auto pair = make_recorded_pair();
    auto ep = parley::endpoint<C1, rec_transport>(std::move(pair.a));
    auto r1 = std::move(ep).send(AuthMsg{"reim"});
    ASSERT_TRUE(r1.has_value());
    // ep is consumed; coercing it yields a consumed endpoint.
    auto coerced = std::move(ep).template coerce<C1>();
    EXPECT_FALSE(coerced.alive());
    auto r2 = std::move(coerced).send(AuthMsg{"reim"});
    ASSERT_FALSE(r2.has_value());
    EXPECT_EQ(r2.error(), parley::error::invalid_state);
}

#if PARLEY_DETAIL_ASYNC_AVAILABLE

namespace {

using async_client_ep =
    parley::async_endpoint<C1, parley::async_memory_transport>;
using async_server_ep =
    parley::async_endpoint<parley::dual_t<C1>,
                           parley::async_memory_transport>;

parley::task<parley::result<void>> async_server(async_server_ep ep) {
    auto r1 = co_await std::move(ep).co_recv();
    if (!r1) co_return r1.error_info();
    auto r2 = co_await std::move(std::move(r1).value().next)
                  .co_select(Welcome{});
    if (!r2) co_return r2.error_info();
    auto ep3 = std::move(r2).value();
    auto m = co_await std::move(ep3).co_match(
        parley::handler<Query>([](auto&& qep) -> parley::task<
                                   parley::result<void>> {
            auto rq = co_await std::move(qep).co_recv();
            if (!rq) co_return rq.error_info();
            auto got = std::move(rq).value();
            auto rs = co_await std::move(got.next).co_send(
                Response{got.msg.n + 1});
            if (!rs) co_return rs.error_info();
            auto rq2 = co_await std::move(rs).value().co_offer();
            if (!rq2) co_return rq2.error_info();
            co_return parley::result<void>{};
        }),
        parley::handler<Quit>(
            [](auto&&) -> parley::task<parley::result<void>> {
                co_return parley::result<void>{};
            }));
    if (!m) co_return m.error_info();
    co_return parley::result<void>{};
}

parley::task<parley::result<std::uint32_t>> async_client(async_client_ep ep) {
    auto sent = co_await parley::co_flow(std::move(ep)).send(AuthMsg{"reim"});
    if (!sent) co_return sent.error_info();
    auto m = co_await std::move(sent).value().co_match(
        parley::handler<Welcome>([](auto&& wep) -> parley::task<
                                     parley::result<std::uint32_t>> {
            auto step = co_await parley::co_flow(std::move(wep))
                            .select(Query{})
                            .send(Request{7})
                            .recv();
            if (!step) co_return step.error_info();
            auto got = std::move(step).value();
            auto done = co_await parley::co_flow(std::move(got.next))
                            .select(Quit{});
            if (!done) co_return done.error_info();
            co_return got.msg.n;
        }),
        parley::handler<Denied>([](auto&&) -> parley::task<
                                    parley::result<std::uint32_t>> {
            co_return parley::error::protocol_violation;
        }));
    if (!m) co_return m.error_info();
    co_return std::move(m).value();
}

}  // namespace

TEST(Coercion, AsyncCoerceComposesWithFlow) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    auto server_task = async_server(async_server_ep(std::move(server_t)));
    server_task.start();
    auto client_ep =
        parley::async_endpoint<C3, parley::async_memory_transport>(
            std::move(client_t));
    auto coerced = std::move(client_ep).template coerce<C1>();
    auto client_result =
        parley::sync_wait(async_client(std::move(coerced)));
    ASSERT_TRUE(client_result.has_value());
    EXPECT_EQ(client_result.value(), 8u);
    ASSERT_TRUE(server_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<void>> t)
            -> parley::task<parley::result<void>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    EXPECT_TRUE(server_result.has_value());
}

TEST(Coercion, AsyncConsumedEndpointStaysConsumed) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    (void)server_t;
    auto ep = parley::async_endpoint<C1, parley::async_memory_transport>(
        std::move(client_t));
    auto moved = std::move(ep);
    auto coerced = std::move(ep).template coerce<C1>();
    EXPECT_FALSE(coerced.alive());
    auto task = async_client(std::move(coerced));
    auto result = parley::sync_wait(std::move(task));
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), parley::error::invalid_state);
    (void)moved;
}

#endif  // coroutines
