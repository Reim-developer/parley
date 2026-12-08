// Regression 024: recursive codec decode had no depth
// budget, so a hostile payload overflowed the stack.
//
// Bug: struct_codec and codec<std::vector<T>> decode
// recursively for recursive message types (struct Node
// { std::vector<Node> children; }), one pair of decode
// frames per payload nesting level. A 16 MiB frame
// carries roughly 1.3M nesting levels at ~12 bytes per
// level, so decode recursed until the stack overflowed
// instead of returning error::decode_failed; the
// destruction of a deeply nested accepted value
// recursed the same way. stability.md guarantees
// hostile peers produce error values, never crashes.
//
// Failing behavior: decoding the deeply nested payload
// below crashes with a stack overflow (AddressSanitizer
// reports stack-overflow) instead of returning
// decode_failed.
//
// Fix: the built-in composite codecs (struct_codec,
// vector, optional, array, pair, tuple) count decode
// nesting depth and reject payloads nested deeper than
// 128 composite levels with decode_failed. The bound
// also caps the nesting of any accepted value, so
// recursive destruction of an accepted value stays
// shallow.
#include <parley/parley.hxx>

#include <cstdint>
#include <cstddef>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct Node {
    std::vector<Node> children;
};

void store_le32(std::uint8_t* out, std::uint32_t v) {
    for (int i = 0; i < 4; ++i) {
        out[i] = static_cast<std::uint8_t>((v >> (8 * i)) & 0xff);
    }
}

// Builds the nested payload back to front in linear
// time: each level prepends 12 header bytes (outer field
// length, vector count 1, inner field length).
std::vector<std::uint8_t> nested_payload(std::size_t levels) {
    std::vector<std::uint8_t> payload(8 + 12 * levels);
    std::size_t pos = payload.size() - 8;
    // Innermost Node: children = [] (field of 4 bytes:
    // count 0).
    store_le32(payload.data() + pos, 4);
    store_le32(payload.data() + pos + 4, 0);
    std::size_t inner_size = 8;
    for (std::size_t i = 0; i < levels; ++i) {
        pos -= 12;
        store_le32(payload.data() + pos,
                   static_cast<std::uint32_t>(inner_size + 8));
        store_le32(payload.data() + pos + 4, 1);
        store_le32(payload.data() + pos + 8,
                   static_cast<std::uint32_t>(inner_size));
        inner_size += 12;
    }
    return payload;
}

std::size_t depth_of(const Node& node) {
    std::size_t depth = 1;
    const Node* at = &node;
    while (!at->children.empty()) {
        at = &at->children.front();
        ++depth;
    }
    return depth;
}

}  // namespace

namespace parley {
template <>
struct codec<Node> : struct_codec<Node, &Node::children> {};
}  // namespace parley

TEST(Regression024, DeeplyNestedPayloadRejectedNotCrash) {
    const auto payload = nested_payload(200000);
    auto decoded =
        parley::codec<Node>::decode(payload.data(), payload.size());
    ASSERT_FALSE(decoded.has_value());
    EXPECT_EQ(decoded.error(), parley::error::decode_failed);
}

TEST(Regression024, ModerateNestingDecodesAndDestroys) {
    const auto payload = nested_payload(32);
    auto decoded =
        parley::codec<Node>::decode(payload.data(), payload.size());
    ASSERT_TRUE(decoded.has_value())
        << parley::to_string(decoded.error());
    EXPECT_EQ(depth_of(decoded.value()), 33u);
    // decoded destructs here; the accepted depth is far
    // below any stack limit.
}

TEST(Regression024, DepthBudgetBoundary) {
    // Each Node level costs two composite decode levels
    // (struct_codec plus vector), so 63 wrap levels (64
    // Nodes, 128 composite levels) is the deepest
    // accepted payload and 64 wrap levels is rejected.
    const auto at_limit = nested_payload(63);
    auto accepted =
        parley::codec<Node>::decode(at_limit.data(), at_limit.size());
    ASSERT_TRUE(accepted.has_value())
        << parley::to_string(accepted.error());
    EXPECT_EQ(depth_of(accepted.value()), 64u);

    const auto past_limit = nested_payload(64);
    auto rejected = parley::codec<Node>::decode(past_limit.data(),
                                                past_limit.size());
    ASSERT_FALSE(rejected.has_value());
    EXPECT_EQ(rejected.error(), parley::error::decode_failed);
}
