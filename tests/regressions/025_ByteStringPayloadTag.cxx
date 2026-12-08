// Regression 025: payload_tag<std::vector<std::uint8_t>>
// collided with payload_tag<std::vector<char>>.
//
// Bug: detail::arithmetic_tag assigns kind 5 to char,
// signed char, and unsigned char alike, and the generic
// payload_tag<std::vector<T>> mixes only the element
// tag. std::vector<std::uint8_t> therefore shared a tag
// with std::vector<char> although their wire encodings
// differ: vector<uint8_t> encodes as raw bytes, while
// vector<char> encodes as a count followed by framed
// elements. Two protocols differing only in that
// payload shared a fingerprint, so the handshake
// accepted a peer whose encoding it could not read.
//
// Failing behavior: the static_asserts below fail
// (equal tags, equal fingerprints), and a handshake
// against a peer speaking the vector<char> protocol
// succeeds instead of returning
// error::protocol_mismatch.
//
// Fix: payload_tag<std::vector<std::uint8_t>> has a
// distinct tag. Fingerprints of protocols using
// vector<uint8_t> payloads change; the previous values
// were spec-defined-wrong (they claimed two different
// encodings were one), so the change is a patch-level
// bug fix under stability.md.
#include <parley/parley.hxx>

#include <array>
#include <cstdint>
#include <cstddef>
#include <vector>

#include <gtest/gtest.h>

namespace {

using bytes_proto = parley::send<std::vector<std::uint8_t>>;
using chars_proto = parley::send<std::vector<char>>;

static_assert(parley::payload_tag_v<std::vector<std::uint8_t>> !=
                  parley::payload_tag_v<std::vector<char>>,
              "byte-string and char-vector tags differ");
static_assert(parley::payload_tag_v<std::vector<std::uint8_t>> !=
                  parley::payload_tag_v<std::vector<signed char>>,
              "byte-string and signed-char-vector tags differ");
static_assert(parley::protocol_fingerprint_v<bytes_proto> !=
                  parley::protocol_fingerprint_v<chars_proto>,
              "protocol fingerprints differ");

std::array<std::uint8_t, 22> hello_bytes(std::uint64_t fp) {
    std::array<std::uint8_t, 22> out{};
    out[0] = 'P';
    out[1] = 'R';
    out[2] = 'L';
    out[3] = 'Y';
    out[4] = 0x01;
    out[5] = 0x00;
    for (int i = 0; i < 8; ++i) {
        out[6 + static_cast<std::size_t>(i)] =
            static_cast<std::uint8_t>((fp >> (8 * i)) & 0xff);
    }
    return out;
}

struct scripted_transport {
    std::vector<std::uint8_t> inbound;
    std::size_t pos = 0;

    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }

    parley::recv_outcome recv_bytes(std::uint8_t* data,
                                    std::size_t size) {
        if (pos >= inbound.size()) {
            return {parley::recv_status::closed, 0};
        }
        const std::size_t n =
            size < inbound.size() - pos ? size : inbound.size() - pos;
        for (std::size_t i = 0; i < n; ++i) data[i] = inbound[pos + i];
        pos += n;
        return {parley::recv_status::bytes, n};
    }
};

}  // namespace

TEST(Regression025, CharVectorPeerRejectedByBytesProtocol) {
    // The peer hello carries the fingerprint of the dual
    // of chars_proto (recv<vector<char>>); a bytes_proto
    // endpoint must not accept it as its dual.
    const auto hello = hello_bytes(
        parley::protocol_fingerprint_v<parley::recv<std::vector<char>>>);
    scripted_transport t{{hello.begin(), hello.end()}};
    auto ep = parley::handshake<bytes_proto>(t);
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::protocol_mismatch);
}

TEST(Regression025, BytesPeerAcceptedByBytesProtocol) {
    const auto hello = hello_bytes(parley::protocol_fingerprint_v<
                                   parley::recv<std::vector<std::uint8_t>>>);
    scripted_transport t{{hello.begin(), hello.end()}};
    auto ep = parley::handshake<bytes_proto>(t);
    ASSERT_TRUE(ep.has_value()) << parley::to_string(ep.error());
}
