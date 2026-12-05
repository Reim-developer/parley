// Runtime failure handling: a hostile or broken peer must
// produce clean error values, never undefined behavior or a
// hang. A scripted transport feeds crafted byte streams.

#include <parley/parley.hxx>

#include <cstdint>
#include <cstring>
#include <vector>

#include <gtest/gtest.h>

namespace {

// Transport that replays a fixed byte script, then reports
// peer-closed. send_bytes optionally fails. would_blocks
// makes that many recv calls report would_block first;
// chunk caps bytes per recv; would_block_after_chunk inserts
// a would_block between chunks.
struct scripted_transport {
    std::vector<std::uint8_t> incoming;
    std::size_t pos = 0;
    bool fail_sends = false;
    std::vector<std::uint8_t> sent;
    int would_blocks = 0;
    std::size_t chunk = 0;
    bool would_block_after_chunk = false;
    int send_calls = 0;

    scripted_transport() = default;
    explicit scripted_transport(std::vector<std::uint8_t> script)
        : incoming(std::move(script)) {}

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        if (fail_sends) return false;
        ++send_calls;
        sent.insert(sent.end(), data, data + size);
        return true;
    }

    parley::recv_outcome recv_bytes(std::uint8_t* data, std::size_t size) {
        if (would_blocks > 0) {
            --would_blocks;
            return {parley::recv_status::would_block, 0};
        }
        const std::size_t avail = incoming.size() - pos;
        std::size_t n = size < avail ? size : avail;
        if (chunk > 0 && n > chunk) n = chunk;
        if (n == 0) return {parley::recv_status::closed, 0};
        std::memcpy(data, incoming.data() + pos, n);
        pos += n;
        if (would_block_after_chunk) would_blocks = 1;
        return {parley::recv_status::bytes, n};
    }
};

std::vector<std::uint8_t> frame_of(const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out(4);
    parley::detail::store_le32(out.data(),
                               static_cast<std::uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

struct Msg { std::uint32_t n; };
struct Yes {};
struct No {};

}  // namespace

template <>
struct parley::codec<Msg> : parley::struct_codec<Msg, &Msg::n> {};

namespace {

using recv_proto = parley::recv<Msg>;

TEST(Errors, TruncatedPayload) {
    auto bytes = frame_of({1, 2, 3, 4});
    bytes.resize(bytes.size() - 2);  // cut the payload short
    parley::endpoint<recv_proto, scripted_transport> ep{
        scripted_transport{bytes}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::truncated_frame);
    EXPECT_EQ(r.error_info().code, parley::error::truncated_frame);
    EXPECT_EQ(r.error_info().expected, 4u);
    EXPECT_EQ(r.error_info().observed, 2u);
}

TEST(Errors, TruncatedHeader) {
    parley::endpoint<recv_proto, scripted_transport> ep{
        scripted_transport{{0x04, 0x00}}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::truncated_frame);
    EXPECT_EQ(r.error_info().expected, 4u);
    EXPECT_EQ(r.error_info().observed, 2u);
}

TEST(Errors, PeerClosedBetweenFrames) {
    parley::endpoint<recv_proto, scripted_transport> ep{
        scripted_transport{}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::peer_closed);
}

TEST(Errors, OversizedLengthPrefix) {
    std::vector<std::uint8_t> bytes(4);
    parley::detail::store_le32(bytes.data(), 0xffffffffu);
    parley::endpoint<recv_proto, scripted_transport, 1024> ep{
        scripted_transport{bytes}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::frame_too_large);
    EXPECT_EQ(r.error_info().expected, 1024u);
    EXPECT_EQ(r.error_info().observed, 0xffffffffu);
}

TEST(Errors, DecodeFailureOnGarbagePayload) {
    // Msg needs exactly 4 payload bytes; send 3.
    auto bytes = frame_of({9, 9, 9});
    parley::endpoint<recv_proto, scripted_transport> ep{
        scripted_transport{bytes}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::decode_failed);
    EXPECT_EQ(r.error_info().observed, 3u);
}

TEST(Errors, UnknownBranchLabelIsProtocolViolation) {
    using proto = parley::offer<parley::branch<Yes, parley::end>,
                                parley::branch<No, parley::end>>;
    std::vector<std::uint8_t> payload(4);
    parley::detail::store_le32(payload.data(), 7);  // no branch 7
    parley::endpoint<proto, scripted_transport> ep{
        scripted_transport{frame_of(payload)}};
    auto r = std::move(ep).offer();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_violation);
    EXPECT_EQ(r.error_info().expected, 2u);
    EXPECT_EQ(r.error_info().observed, 7u);
}

TEST(Errors, MalformedBranchFrameIsProtocolViolation) {
    using proto = parley::offer<parley::branch<Yes, parley::end>,
                                parley::branch<No, parley::end>>;
    parley::endpoint<proto, scripted_transport> ep{
        scripted_transport{frame_of({1, 2})}};  // label frame must be 4B
    auto r = std::move(ep).offer();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::protocol_violation);
    EXPECT_EQ(r.error_info().expected, 4u);
    EXPECT_EQ(r.error_info().observed, 2u);
}

TEST(Errors, SendTransportFailure) {
    scripted_transport t;
    t.fail_sends = true;
    parley::endpoint<parley::send<Msg>, scripted_transport> ep{std::move(t)};
    auto r = std::move(ep).send(Msg{1});
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::transport_error);
    // A failed send consumes the endpoint: stream state unknown.
    EXPECT_FALSE(ep.alive());
}

TEST(Errors, GarbageBytesDoNotHangOrCrash) {
    std::vector<std::uint8_t> garbage(64, 0xab);
    parley::endpoint<recv_proto, scripted_transport> ep{
        scripted_transport{garbage}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    // 0xabababab length prefix exceeds the default frame cap.
    EXPECT_EQ(r.error(), parley::error::frame_too_large);
}

TEST(Errors, CancelledErrorValue) {
    // cancelled is appended after would_block; existing
    // values are not renumbered.
    EXPECT_EQ(static_cast<int>(parley::error::would_block), 8);
    EXPECT_EQ(static_cast<int>(parley::error::cancelled), 9);
    EXPECT_STREQ(parley::to_string(parley::error::cancelled),
                 "cancelled");
    parley::result<int> r{parley::error::cancelled};
    EXPECT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::cancelled);
    EXPECT_EQ(r.error_info().code, parley::error::cancelled);
    EXPECT_EQ(r.error_info().expected, 0u);
    EXPECT_EQ(r.error_info().observed, 0u);
}

TEST(Errors, ErrorInfoFormatting) {
    EXPECT_STREQ(parley::to_string(parley::error::frame_too_large),
              "frame_too_large");
    EXPECT_EQ(parley::to_string(parley::error_info{
                  parley::error::frame_too_large, 1024, 5000}),
              "frame_too_large (expected 1024, observed 5000)");
    EXPECT_EQ(parley::to_string(parley::error_info{
                  parley::error::transport_error, 0, 0}),
              "transport_error");
    // Success carries a default error_info.
    parley::result<int> ok{3};
    EXPECT_EQ(ok.error(), parley::error::ok);
    EXPECT_EQ(ok.error_info().code, parley::error::ok);
}

TEST(Errors, ValidFrameAfterHostileLengthIsNotRead) {
    // The length check fires before payload bytes are read,
    // so a hostile peer cannot make us buffer unboundedly.
    std::vector<std::uint8_t> bytes(4);
    parley::detail::store_le32(bytes.data(), 5000);
    bytes.insert(bytes.end(), 5000, 0x00);
    parley::endpoint<recv_proto, scripted_transport, 1024> ep{
        scripted_transport{bytes}};
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::frame_too_large);
}

TEST(Errors, OneSendCallPerFrame) {
    // A frame (header + payload) is written with a single
    // send_bytes call, on both the fixed-size and the
    // buffered encode paths, and for branch selections.
    std::vector<std::uint8_t> wire;
    struct counting_transport {
        std::vector<std::uint8_t>* sink;
        int* calls;
        bool send_bytes(const std::uint8_t* data, std::size_t size) {
            ++*calls;
            sink->insert(sink->end(), data, data + size);
            return true;
        }
        parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t) {
            return {parley::recv_status::closed, 0};
        }
    };
    int calls = 0;
    {
        parley::endpoint<parley::send<std::string>, counting_transport> ep{
            counting_transport{&wire, &calls}};
        auto r = std::move(ep).send(std::string("payload"));
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(calls, 1);
        EXPECT_EQ(wire.size(), 11u);
    }
    {
        parley::endpoint<parley::send<std::uint32_t>, counting_transport> ep{
            counting_transport{&wire, &calls}};
        auto r = std::move(ep).send(std::uint32_t{7});
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(calls, 2);
    }
    {
        using proto = parley::select<parley::branch<Yes, parley::end>,
                                     parley::branch<No, parley::end>>;
        parley::endpoint<proto, counting_transport> ep{
            counting_transport{&wire, &calls}};
        auto r = std::move(ep).select(No{});
        ASSERT_TRUE(r.has_value());
        EXPECT_EQ(calls, 3);
    }
}

TEST(WouldBlock, RecvRetriesWithoutConsuming) {
    // Msg{n} encodes as one framed uint32 field: 8 bytes.
    auto bytes = frame_of(parley::codec<Msg>::encode(Msg{77}));
    scripted_transport t{bytes};
    t.would_blocks = 2;
    parley::endpoint<recv_proto, scripted_transport> ep{std::move(t)};

    auto r1 = std::move(ep).recv();
    ASSERT_FALSE(r1);
    EXPECT_EQ(r1.error(), parley::error::would_block);
    EXPECT_TRUE(ep.alive());

    auto r2 = std::move(ep).recv();
    ASSERT_FALSE(r2);
    EXPECT_EQ(r2.error(), parley::error::would_block);
    EXPECT_TRUE(ep.alive());

    auto r3 = std::move(ep).recv();
    ASSERT_TRUE(r3);
    EXPECT_EQ(r3.value().msg.n, 77u);
    EXPECT_FALSE(ep.alive());
}

TEST(WouldBlock, MidFrameResume) {
    // Bytes arrive two at a time with a would_block between
    // chunks: header and payload assembly must resume.
    auto bytes = frame_of(parley::codec<Msg>::encode(Msg{1234}));
    scripted_transport t{bytes};
    t.chunk = 2;
    t.would_block_after_chunk = true;
    parley::endpoint<recv_proto, scripted_transport> ep{std::move(t)};

    auto r = std::move(ep).recv();
    int retries = 0;
    while (!r && r.error() == parley::error::would_block) {
        EXPECT_TRUE(ep.alive());
        r = std::move(ep).recv();
        ++retries;
        ASSERT_LT(retries, 20);
    }
    ASSERT_TRUE(r);
    EXPECT_EQ(r.value().msg.n, 1234u);
    EXPECT_GT(retries, 0);
}

TEST(WouldBlock, OfferRetriesWithoutConsuming) {
    using proto = parley::offer<parley::branch<Yes, parley::end>,
                                parley::branch<No, parley::end>>;
    std::vector<std::uint8_t> payload(4);
    parley::detail::store_le32(payload.data(), 1);  // No
    scripted_transport t{frame_of(payload)};
    t.would_blocks = 1;
    parley::endpoint<proto, scripted_transport> ep{std::move(t)};

    auto r1 = std::move(ep).offer();
    ASSERT_FALSE(r1);
    EXPECT_EQ(r1.error(), parley::error::would_block);
    EXPECT_TRUE(ep.alive());

    auto r2 = std::move(ep).offer();
    ASSERT_TRUE(r2);
    EXPECT_TRUE((std::holds_alternative<parley::offered<
                     No, parley::endpoint<parley::end, scripted_transport>>>(
        r2.value())));
}

TEST(WouldBlock, FailureAfterWouldBlockStillConsumes) {
    // A would_block followed by a truncated frame: the real
    // failure consumes the endpoint as usual.
    auto bytes = frame_of(parley::codec<Msg>::encode(Msg{5}));
    bytes.resize(bytes.size() - 3);
    scripted_transport t{bytes};
    t.would_blocks = 1;
    parley::endpoint<recv_proto, scripted_transport> ep{std::move(t)};

    auto r1 = std::move(ep).recv();
    ASSERT_FALSE(r1);
    EXPECT_EQ(r1.error(), parley::error::would_block);
    EXPECT_TRUE(ep.alive());

    auto r2 = std::move(ep).recv();
    ASSERT_FALSE(r2);
    EXPECT_EQ(r2.error(), parley::error::truncated_frame);
    EXPECT_FALSE(ep.alive());
}

TEST(FrameValidation, LengthCheck) {
    EXPECT_TRUE(parley::detail::check_frame_length(8, 8));
    auto r = parley::detail::check_frame_length(9, 8);
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error_info().code, parley::error::frame_too_large);
    EXPECT_EQ(r.error_info().expected, 8u);
    EXPECT_EQ(r.error_info().observed, 9u);
}

TEST(FrameValidation, ClosedMapping) {
    auto clean = parley::detail::closed_frame_info(true, 4, 0);
    EXPECT_EQ(clean.code, parley::error::peer_closed);
    auto mid_header = parley::detail::closed_frame_info(true, 4, 2);
    EXPECT_EQ(mid_header.code, parley::error::truncated_frame);
    EXPECT_EQ(mid_header.expected, 4u);
    EXPECT_EQ(mid_header.observed, 2u);
    auto mid_payload = parley::detail::closed_frame_info(false, 10, 0);
    EXPECT_EQ(mid_payload.code, parley::error::truncated_frame);
    EXPECT_EQ(mid_payload.expected, 10u);
    EXPECT_EQ(mid_payload.observed, 0u);
}

TEST(FrameValidation, ByteCount) {
    EXPECT_TRUE(parley::detail::valid_byte_count(1, 4));
    EXPECT_TRUE(parley::detail::valid_byte_count(4, 4));
    EXPECT_FALSE(parley::detail::valid_byte_count(0, 4));
    EXPECT_FALSE(parley::detail::valid_byte_count(5, 4));
}

TEST(FrameValidation, IndexFrame) {
    std::uint8_t payload[4];
    parley::detail::store_le32(payload, 1);
    auto ok = parley::detail::validate_index_frame(payload, 4, 2);
    ASSERT_TRUE(ok);
    EXPECT_EQ(ok.value(), 1u);

    auto short_frame = parley::detail::validate_index_frame(payload, 2, 2);
    ASSERT_FALSE(short_frame);
    EXPECT_EQ(short_frame.error_info().code,
              parley::error::protocol_violation);
    EXPECT_EQ(short_frame.error_info().expected, 4u);
    EXPECT_EQ(short_frame.error_info().observed, 2u);

    parley::detail::store_le32(payload, 7);
    auto bad_index = parley::detail::validate_index_frame(payload, 4, 2);
    ASSERT_FALSE(bad_index);
    EXPECT_EQ(bad_index.error_info().expected, 2u);
    EXPECT_EQ(bad_index.error_info().observed, 7u);
}

TEST(FrameValidation, DecodeInfoFill) {
    auto filled = parley::detail::decode_failed_info(
        parley::error_info{parley::error::decode_failed, 0, 0}, 12);
    EXPECT_EQ(filled.observed, 12u);
    auto kept = parley::detail::decode_failed_info(
        parley::error_info{parley::error::decode_failed, 0, 3}, 12);
    EXPECT_EQ(kept.observed, 3u);
}

}  // namespace
