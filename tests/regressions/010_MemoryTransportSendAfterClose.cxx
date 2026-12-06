// Regression 010: memory_transport send after close.
//
// Bug: send_bytes queued bytes and returned true even
// after close() marked this side closed, so a closed
// transport kept delivering to the peer. The async and
// multiparty in-memory transports already reject sends
// from a closed side.
//
// Failing behavior: send_bytes returns true after
// close() and the peer receives the bytes.
//
// Fix: send_bytes returns false when this side is
// closed, without queueing.
#include <parley/parley.hxx>

#include <gtest/gtest.h>

TEST(Regression010, SendAfterCloseFails) {
    auto [a, b] = parley::make_memory_pair();
    a.close();
    const std::uint8_t byte = 0x2a;
    EXPECT_FALSE(a.send_bytes(&byte, 1));
    std::uint8_t out = 0;
    const auto r = b.recv_bytes(&out, 1);
    EXPECT_EQ(r.status, parley::recv_status::closed);
    EXPECT_EQ(r.bytes, 0u);
}
