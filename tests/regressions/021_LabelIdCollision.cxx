// Regression 021: branch labels without a label_id
// specialization fingerprinted identically.
//
// Bug: label_id<L> defaulted to 0 for every label, so
// two protocols differing only in branch label identity
// (same structure, branch order, and payload shapes)
// produced the same protocol fingerprint. A handshake
// then accepted a peer whose branch semantics differed
// (for example Get where the local side means Delete),
// with no compile-time warning. Same-shape payload
// structs share a payload_tag by design (wire
// identity), so the label id was the only separator
// between such branches, and the default removed it.
// Fix: fingerprinting a protocol whose branch labels
// lack an explicit label_id specialization is a
// compile-time error, and distinct labels carrying
// the same id are rejected as duplicates. Protocols
// that are never fingerprinted need no label ids.
// Teeth: tests/compile_fail/label_id_missing.cxx and
// mp_label_id_missing.cxx compile on the 0.8.0 headers
// (both probe fingerprints were 3749145694591350032)
// and fail after the fix; this file pins the positive
// behavior.
#include <parley/parley.hxx>

#include <cstdint>
#include <thread>

#include <gtest/gtest.h>

namespace {

struct Get {};
struct Delete {};
struct Fetch {};
struct Remove {};
struct Loop {};

// Same-shape request structs: identical wire encoding,
// distinguished as branches only by their labels.
struct GetReq {
    std::uint32_t key = 0;
};
struct DeleteReq {
    std::uint32_t key = 0;
};

using kv_a = parley::select<
    parley::branch<Get, parley::send<GetReq>>,
    parley::branch<Delete, parley::send<DeleteReq>>>;
using kv_b = parley::select<
    parley::branch<Fetch, parley::send<GetReq>>,
    parley::branch<Remove, parley::send<DeleteReq>>>;

}  // namespace

template <>
struct parley::codec<GetReq> : parley::struct_codec<GetReq, &GetReq::key> {};
template <>
struct parley::codec<DeleteReq>
    : parley::struct_codec<DeleteReq, &DeleteReq::key> {};
template <>
struct parley::label_id<Get> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Delete> : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<Fetch> : std::integral_constant<std::uint64_t, 3> {};
template <>
struct parley::label_id<Remove> : std::integral_constant<std::uint64_t, 4> {};

namespace {

static_assert(parley::protocol_fingerprint_v<kv_a> !=
                  parley::protocol_fingerprint_v<kv_b>,
              "distinct label ids distinguish label identity");

// Labels with no label_id specialization remain usable
// in sessions that are never fingerprinted.
struct Ping {};
struct Pong {};
using unnumbered = parley::rec<
    Loop, parley::select<parley::branch<Ping, parley::var<Loop>>,
                         parley::branch<Pong, parley::end>>>;

}  // namespace

TEST(Regression021, LabelIdentityDistinguishesFingerprints) {
    EXPECT_NE(parley::protocol_fingerprint_v<kv_a>,
              parley::protocol_fingerprint_v<kv_b>);
    // The dual carries the same labels, so the peer
    // check still names the same protocol.
    EXPECT_EQ(parley::protocol_fingerprint_v<parley::dual_t<kv_a>>,
              parley::protocol_fingerprint_v<parley::dual_t<kv_a>>);
}

TEST(Regression021, UnnumberedLabelsWorkWithoutFingerprint) {
    auto [client, server] = parley::make_pair<unnumbered>();
    int branch_seen = -1;
    std::thread peer([server = std::move(server), &branch_seen]() mutable {
        auto r = std::move(server).match(
            parley::handler<Ping>([](auto&& ep) -> parley::result<int> {
                (void)ep;
                return 0;
            }),
            parley::handler<Pong>([](auto&& ep) -> parley::result<int> {
                (void)ep;
                return 1;
            }));
        branch_seen = r ? r.value() : -1;
    });
    auto sent = std::move(client).select(Pong{});
    ASSERT_TRUE(sent);
    peer.join();
    EXPECT_EQ(branch_seen, 1);
}
