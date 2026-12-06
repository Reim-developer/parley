// Regression 007: frame length above the wire limit.
//
// Bug: check_frame_length compared the payload length
// only against MaxFrame. With MaxFrame above 2^32-1, a
// payload longer than the 4-byte wire length field
// passed the check and its length was truncated by
// the store_le32 cast, corrupting the frame stream.
//
// Failing behavior: a length of 2^32 with an unbounded
// MaxFrame is accepted.
//
// Fix: check_frame_length also enforces the wire
// limit 0xffffffff, reporting frame_too_large with
// expected = 0xffffffff.
#include <parley/framing.hxx>

#include <limits>

#include <gtest/gtest.h>

TEST(Regression007, LengthAboveWireLimitRejected) {
    const std::size_t above = std::size_t{0xffffffffu} + 1;
    auto r = parley::detail::check_frame_length(
        above, std::numeric_limits<std::size_t>::max());
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::frame_too_large);
    EXPECT_EQ(r.error_info().expected, 0xffffffffu);
    EXPECT_EQ(r.error_info().observed, 0xffffffffu);
}

TEST(Regression007, LengthAtWireLimitAccepted) {
    auto r = parley::detail::check_frame_length(
        std::size_t{0xffffffffu},
        std::numeric_limits<std::size_t>::max());
    EXPECT_TRUE(r);
}
