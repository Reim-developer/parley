// Protocol subtyping: the rule matrix, failure records,
// and payload wire-variance. Coercion and handshake tests
// live in test_handshake.cxx; fingerprint pins are below.

#include <cstdint>
#include <string>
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

using parley::detail::subtype_fail_kind;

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

}  // namespace

TEST(Subtyping, AssertSubtypeAcceptsValidPairs) {
    parley::assert_subtype<C2, C1>();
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
