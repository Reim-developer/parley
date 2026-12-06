// Hostile-peer hardening: crafted byte streams,
// lying transports, and handshake abuse must produce
// clean error values with accurate context, and an
// endpoint consumed by an error must stay consumed.
//
// Transport contract boundary pinned here: a transport
// must report byte counts truthfully. parley validates
// every reported count (1..requested) and every status
// value; a transport that reports success for bytes it
// never delivered is indistinguishable from a silent
// peer and violates the transport contract — the
// receiving side then observes peer_closed or
// truncated_frame when the channel closes.

#include <parley/parley.hxx>

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct scripted_transport {
    std::vector<std::uint8_t> incoming;
    std::size_t pos = 0;
    bool fail_sends = false;
    std::vector<std::uint8_t> sent;
    std::size_t chunk = 0;

    scripted_transport() = default;
    explicit scripted_transport(std::vector<std::uint8_t> script)
        : incoming(std::move(script)) {}

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        if (fail_sends) return false;
        sent.insert(sent.end(), data, data + size);
        return true;
    }

    parley::recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        const std::size_t avail = incoming.size() - pos;
        std::size_t n = size < avail ? size : avail;
        if (chunk > 0 && n > chunk) n = chunk;
        if (n == 0) return {parley::recv_status::closed, 0};
        std::memcpy(data, incoming.data() + pos, n);
        pos += n;
        return {parley::recv_status::bytes, n};
    }
};

// Reports more bytes than requested: a contract
// violation parley must reject, never trust.
struct overcount_transport {
    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }
    parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t size) {
        return {parley::recv_status::bytes, size + 1};
    }
};

// Reports the bytes status with a zero count.
struct zero_count_transport {
    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }
    parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t) {
        return {parley::recv_status::bytes, 0};
    }
};

// Reports send success but delivers nothing.
struct blackhole_transport {
    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }
    parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t) {
        return {parley::recv_status::closed, 0};
    }
};

std::vector<std::uint8_t> frame_of(
    const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out(4);
    parley::detail::store_le32(
        out.data(), static_cast<std::uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

std::vector<std::uint8_t> index_frame(std::uint32_t index) {
    std::vector<std::uint8_t> payload(4);
    parley::detail::store_le32(payload.data(), index);
    return frame_of(payload);
}

struct Msg {
    std::uint32_t n;
};
struct Yes {};
struct No {};

using recv_proto = parley::recv<Msg>;
using offer_proto =
    parley::offer<parley::branch<Yes, parley::recv<Msg>>,
                  parley::branch<No, parley::end>>;

}  // namespace

template <>
struct parley::codec<Msg> : parley::struct_codec<Msg, &Msg::n> {};

template <>
struct parley::payload_tag<Msg> : parley::field_tags<std::uint32_t> {};

namespace {

TEST(Hostile, TruncationAtEveryBoundary) {
    // A valid frame: 4-byte header + 8-byte payload
    // (4-byte field prefix + 4-byte value).
    auto full = frame_of({4, 0, 0, 0, 7, 0, 0, 0});
    ASSERT_EQ(full.size(), 12u);
    for (std::size_t cut = 0; cut < full.size(); ++cut) {
        std::vector<std::uint8_t> bytes(full.begin(),
                                        full.begin() + cut);
        parley::endpoint<recv_proto, scripted_transport> ep{
            scripted_transport{bytes}};
        auto r = std::move(ep).recv();
        ASSERT_FALSE(r) << "cut=" << cut;
        if (cut == 0) {
            EXPECT_EQ(r.error(), parley::error::peer_closed)
                << "cut=" << cut;
        } else if (cut < 4) {
            EXPECT_EQ(r.error(), parley::error::truncated_frame)
                << "cut=" << cut;
            EXPECT_EQ(r.error_info().expected, 4u) << "cut=" << cut;
            EXPECT_EQ(r.error_info().observed, cut) << "cut=" << cut;
        } else {
            EXPECT_EQ(r.error(), parley::error::truncated_frame)
                << "cut=" << cut;
            EXPECT_EQ(r.error_info().expected, 8u) << "cut=" << cut;
            EXPECT_EQ(r.error_info().observed, cut - 4)
                << "cut=" << cut;
        }
    }
}

TEST(Hostile, BranchIndexOutOfRange) {
    parley::endpoint<offer_proto, scripted_transport> ep{
        scripted_transport{index_frame(99)}};
    bool called = false;
    auto r = std::move(ep).match(
        parley::handler<Yes>([&](auto&&) { called = true; }),
        parley::handler<No>([&](auto&&) { called = true; }));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_violation);
    EXPECT_EQ(r.error_info().expected, 2u);
    EXPECT_EQ(r.error_info().observed, 99u);
    EXPECT_FALSE(called);
}

TEST(Hostile, BranchFrameWrongSize) {
    parley::endpoint<offer_proto, scripted_transport> ep{
        scripted_transport{frame_of({1, 2, 3})}};
    auto r = std::move(ep).match(
        parley::handler<Yes>([](auto&&) {}),
        parley::handler<No>([](auto&&) {}));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_violation);
    EXPECT_EQ(r.error_info().expected, 4u);
    EXPECT_EQ(r.error_info().observed, 3u);
}

TEST(Hostile, LabelPayloadTypeConfusion) {
    // Peer selects Yes, then sends a payload whose
    // field shape cannot decode as Msg.
    auto bytes = index_frame(0);
    auto bad = frame_of({3, 0, 0, 0, 1, 2, 3});
    bytes.insert(bytes.end(), bad.begin(), bad.end());
    parley::endpoint<offer_proto, scripted_transport> ep{
        scripted_transport{bytes}};
    auto r = std::move(ep).match(
        parley::handler<Yes>([](auto&& next) {
            auto got = std::move(next).recv();
            EXPECT_FALSE(got);
            EXPECT_EQ(got.error(), parley::error::decode_failed);
        }),
        parley::handler<No>(
            [](auto&&) { FAIL() << "wrong branch"; }));
    EXPECT_TRUE(r);
}

TEST(Hostile, OvercountTransportRejected) {
    parley::endpoint<recv_proto, overcount_transport> ep{
        overcount_transport{}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::transport_error);
}

TEST(Hostile, ZeroCountBytesRejected) {
    parley::endpoint<recv_proto, zero_count_transport> ep{
        zero_count_transport{}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::transport_error);
}

TEST(Hostile, BlackholeSendIsTrustedPerContract) {
    // The transport claims delivery; parley cannot
    // distinguish this from a silent peer. The send
    // succeeds and the receiving side observes the
    // close. Lying about delivery violates the
    // transport contract (see file header).
    parley::endpoint<parley::send<Msg>, blackhole_transport> ep{
        blackhole_transport{}};
    auto r = std::move(ep).send(Msg{1});
    EXPECT_TRUE(r);
}

TEST(Hostile, ReuseAfterEveryErrorClass) {
    // peer_closed
    {
        parley::endpoint<recv_proto, scripted_transport> ep{
            scripted_transport{}};
        auto r1 = std::move(ep).recv();
        ASSERT_EQ(r1.error(), parley::error::peer_closed);
        auto r2 = std::move(ep).recv();
        EXPECT_EQ(r2.error(), parley::error::invalid_state);
    }
    // truncated_frame
    {
        parley::endpoint<recv_proto, scripted_transport> ep{
            scripted_transport{{0x08, 0x00}}};
        auto r1 = std::move(ep).recv();
        ASSERT_EQ(r1.error(), parley::error::truncated_frame);
        auto r2 = std::move(ep).recv();
        EXPECT_EQ(r2.error(), parley::error::invalid_state);
    }
    // frame_too_large
    {
        std::vector<std::uint8_t> bytes(4);
        parley::detail::store_le32(bytes.data(), 0xffffffffu);
        parley::endpoint<recv_proto, scripted_transport, 64> ep{
            scripted_transport{bytes}};
        auto r1 = std::move(ep).recv();
        ASSERT_EQ(r1.error(), parley::error::frame_too_large);
        auto r2 = std::move(ep).recv();
        EXPECT_EQ(r2.error(), parley::error::invalid_state);
    }
    // decode_failed
    {
        parley::endpoint<recv_proto, scripted_transport> ep{
            scripted_transport{frame_of({3, 0, 0, 0, 1, 2, 3})}};
        auto r1 = std::move(ep).recv();
        ASSERT_EQ(r1.error(), parley::error::decode_failed);
        auto r2 = std::move(ep).recv();
        EXPECT_EQ(r2.error(), parley::error::invalid_state);
    }
    // transport_error on send
    {
        scripted_transport t;
        t.fail_sends = true;
        parley::endpoint<parley::send<Msg>, scripted_transport> ep{
            std::move(t)};
        auto r1 = std::move(ep).send(Msg{1});
        ASSERT_EQ(r1.error(), parley::error::transport_error);
        auto r2 = std::move(ep).send(Msg{1});
        EXPECT_EQ(r2.error(), parley::error::invalid_state);
    }
    // protocol_violation
    {
        parley::endpoint<offer_proto, scripted_transport> ep{
            scripted_transport{index_frame(7)}};
        auto r1 = std::move(ep).match(
            parley::handler<Yes>([](auto&&) {}),
            parley::handler<No>([](auto&&) {}));
        ASSERT_EQ(r1.error(), parley::error::protocol_violation);
        auto r2 = std::move(ep).match(
            parley::handler<Yes>([](auto&&) {}),
            parley::handler<No>([](auto&&) {}));
        EXPECT_EQ(r2.error(), parley::error::invalid_state);
    }
}

// ---- handshake abuse ----

using hs_proto = parley::send<Msg>;

std::vector<std::uint8_t> hello_bytes(std::uint64_t fp,
                                      std::uint64_t compat = 0,
                                      std::uint16_t version = 1) {
    parley::detail::hello h;
    h.version = version;
    h.fingerprint = fp;
    h.compat = compat;
    const auto arr = parley::detail::encode_hello(h);
    return {arr.begin(), arr.end()};
}

std::uint64_t dual_fp() {
    return parley::protocol_fingerprint_v<
        parley::dual_t<hs_proto>>;
}

TEST(HostileHandshake, BadMagic) {
    auto bytes = hello_bytes(dual_fp());
    bytes[0] = 'X';
    scripted_transport t{bytes};
    auto r = parley::handshake<hs_proto>(t);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_mismatch);
}

TEST(HostileHandshake, VersionIsInformational) {
    // Documented contract: acceptance is
    // fingerprint-based; the version field is carried
    // for diagnostics and does not gate acceptance.
    for (std::uint16_t v : {std::uint16_t{0}, std::uint16_t{0xffff},
                            std::uint16_t{0x0400}}) {
        scripted_transport t{hello_bytes(dual_fp(), 0, v)};
        auto r = parley::handshake<hs_proto>(t);
        EXPECT_TRUE(r) << "version=" << v;
    }
    // Extreme versions do not rescue a wrong
    // fingerprint.
    scripted_transport t{hello_bytes(0x1234, 0, 0xffff)};
    auto r = parley::handshake<hs_proto>(t);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_mismatch);
}

TEST(HostileHandshake, SelfFingerprintIsNotDual) {
    const auto self_fp = parley::protocol_fingerprint_v<hs_proto>;
    ASSERT_NE(self_fp, dual_fp());
    scripted_transport t{hello_bytes(self_fp)};
    auto r = parley::handshake<hs_proto>(t);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_mismatch);
}

TEST(HostileHandshake, CompatGarbageWithWrongFingerprint) {
    scripted_transport t{hello_bytes(0xdeadbeefcafe1234ull,
                                     0x0123456789abcdefull)};
    auto r = parley::handshake<hs_proto>(t);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_mismatch);
}

TEST(HostileHandshake, HelloSplitAcrossPartialReads) {
    scripted_transport t{hello_bytes(dual_fp())};
    t.chunk = 1;
    auto r = parley::handshake<hs_proto>(t);
    ASSERT_TRUE(r);
    auto sent = std::move(r).value().send(Msg{3});
    EXPECT_TRUE(sent);
}

TEST(HostileHandshake, HelloThenImmediateClose) {
    auto bytes = hello_bytes(dual_fp());
    bytes.resize(10);
    scripted_transport t{bytes};
    auto r = parley::handshake<hs_proto>(t);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::truncated_frame);
    EXPECT_EQ(r.error_info().expected, 22u);
    EXPECT_EQ(r.error_info().observed, 10u);
}

TEST(HostileHandshake, ImmediateClose) {
    scripted_transport t;
    auto r = parley::handshake<hs_proto>(t);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::peer_closed);
}

// ---- codec adversarial payloads ----

TEST(HostileCodec, NestedVectorHugeInnerCount) {
    // Outer count 1, inner count huge, no payload.
    std::vector<std::uint8_t> payload = {1, 0, 0, 0, 0xff, 0xff,
                                         0x3f, 0x00};
    auto r = parley::codec<std::vector<std::vector<std::uint32_t>>>::
        decode(payload.data(), payload.size());
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::decode_failed);
}

TEST(HostileCodec, OptionalInvalidTag) {
    std::vector<std::uint8_t> payload = {0x02, 0, 0, 0, 0};
    auto r = parley::codec<std::optional<std::uint32_t>>::decode(
        payload.data(), payload.size());
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::decode_failed);
}

TEST(HostileCodec, OptionalTagWithoutPayload) {
    std::vector<std::uint8_t> payload = {0x01, 0x04, 0x00};
    auto r = parley::codec<std::optional<std::uint32_t>>::decode(
        payload.data(), payload.size());
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::decode_failed);
}

TEST(HostileCodec, StringFieldLengthExceedsPayload) {
    // String codecs are raw bytes; the field length
    // prefix is validated by the field reader. A field
    // declaring more bytes than remain must fail.
    struct named {
        std::string text;
    };
    struct named_codec : parley::struct_codec<named, &named::text> {};
    std::vector<std::uint8_t> payload = {0xff, 0xff, 0xff, 0x7f,
                                         'a', 'b'};
    auto r = named_codec::decode(payload.data(), payload.size());
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::decode_failed);
}

TEST(HostileCodec, EnumOutOfRangeByteDecodesToUnnamedValue) {
    // Documented design: enum codecs decode the
    // underlying bytes without enumerator validation.
    // Applications that require named values validate
    // after decode.
    enum class shade : std::uint8_t { light = 1, dark = 2 };
    std::vector<std::uint8_t> payload = {0x7f};
    auto r = parley::codec<shade>::decode(payload.data(),
                                          payload.size());
    ASSERT_TRUE(r);
    EXPECT_EQ(static_cast<std::uint8_t>(r.value()), 0x7f);
}

// ---- multiparty hostile peers ----

struct role_a {};
struct role_b {};
struct role_c {};

using mp_global = parley::global<
    parley::roles<role_a, role_b, role_c>,
    parley::gchoice<
        role_a,
        parley::gbranch<Yes,
                         parley::gmsg<role_a, role_b, Msg>>,
        parley::gbranch<No, parley::gend>>>;

using b_endpoint = parley::mp_endpoint<mp_global, role_b>;

TEST(HostileMp, BranchIndexOutOfRange) {
    parley::mp_memory_hub hub{3};
    auto a_raw = hub.channel(0);
    auto bytes = index_frame(42);
    ASSERT_TRUE(a_raw.send_to(1, bytes.data(), bytes.size()));

    b_endpoint b_ep{hub.channel(1)};
    auto r = std::move(b_ep).match(
        parley::handler<Yes>([](auto&&) { FAIL() << "called"; }),
        parley::handler<No>([](auto&&) { FAIL() << "called"; }));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_violation);
    EXPECT_EQ(r.error_info().expected, 2u);
    EXPECT_EQ(r.error_info().observed, 42u);
}

TEST(HostileMp, TruncatedFrame) {
    parley::mp_memory_hub hub{3};
    auto a_raw = hub.channel(0);
    std::vector<std::uint8_t> partial = {0x04, 0x00, 0x00};
    ASSERT_TRUE(a_raw.send_to(1, partial.data(), partial.size()));
    a_raw.close();

    b_endpoint b_ep{hub.channel(1)};
    auto r = std::move(b_ep).match(
        parley::handler<Yes>([](auto&&) { FAIL() << "called"; }),
        parley::handler<No>([](auto&&) { FAIL() << "called"; }));
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::truncated_frame);
}

TEST(HostileMp, PayloadTypeConfusion) {
    parley::mp_memory_hub hub{3};
    auto a_raw = hub.channel(0);
    auto bytes = index_frame(0);
    auto bad = frame_of({3, 0, 0, 0, 1, 2, 3});
    bytes.insert(bytes.end(), bad.begin(), bad.end());
    ASSERT_TRUE(a_raw.send_to(1, bytes.data(), bytes.size()));

    b_endpoint b_ep{hub.channel(1)};
    auto r = std::move(b_ep).match(
        parley::handler<Yes>([](auto&& next) {
            auto got =
                std::move(next).template recv_from<role_a>();
            EXPECT_FALSE(got);
            EXPECT_EQ(got.error(), parley::error::decode_failed);
        }),
        parley::handler<No>(
            [](auto&&) { FAIL() << "wrong branch"; }));
    EXPECT_TRUE(r);
}

}  // namespace
