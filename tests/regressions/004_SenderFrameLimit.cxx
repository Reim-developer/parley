// Regression 004: send did not check the frame size limit on
// the sending side. An endpoint with MaxFrame = 8 sent a
// 100-byte payload successfully; the peer then rejected the
// frame and the stream desynchronized. write_frame also
// truncated payload sizes above 4 GiB into the 32-bit length
// prefix. Fix: the sender checks the encoded size against
// MaxFrame before writing anything, and write_frame rejects
// sizes that do not fit the length prefix.
#include <gtest/gtest.h>
#include <parley/parley.hxx>

#include <cstdint>
#include <string>
#include <vector>

namespace {

struct recording_transport {
    std::vector<std::uint8_t>* sink = nullptr;

    bool send_bytes(const std::uint8_t* data, std::size_t size) {
        sink->insert(sink->end(), data, data + size);
        return true;
    }
    parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t) {
        return {parley::recv_status::closed, 0};
    }
};

}  // namespace

TEST(Regression004, OversizedSendRejectedBeforeWriting) {
    std::vector<std::uint8_t> wire;
    parley::endpoint<parley::send<std::string>, recording_transport, 8> ep{
        recording_transport{&wire}};
    auto r = std::move(ep).send(std::string(100, 'x'));
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error(), parley::error::frame_too_large);
    EXPECT_EQ(r.error_info().expected, 8u);
    EXPECT_EQ(r.error_info().observed, 100u);
    // Nothing was written: the stream stays in phase.
    EXPECT_TRUE(wire.empty());
}

TEST(Regression004, FixedMessageOverLimitRejected) {
    std::vector<std::uint8_t> wire;
    parley::endpoint<parley::send<std::uint64_t>, recording_transport, 4> ep{
        recording_transport{&wire}};
    auto r = std::move(ep).send(std::uint64_t{1});
    ASSERT_FALSE(r.has_value());
    EXPECT_EQ(r.error(), parley::error::frame_too_large);
    EXPECT_EQ(r.error_info().expected, 4u);
    EXPECT_EQ(r.error_info().observed, 8u);
    EXPECT_TRUE(wire.empty());
}

TEST(Regression004, SendAtLimitSucceeds) {
    std::vector<std::uint8_t> wire;
    parley::endpoint<parley::send<std::string>, recording_transport, 8> ep{
        recording_transport{&wire}};
    auto r = std::move(ep).send(std::string(8, 'x'));
    ASSERT_TRUE(r.has_value());
    EXPECT_EQ(wire.size(), 12u);  // 4-byte header + 8-byte payload
}
