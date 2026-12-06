// Regression 011: multiparty hub channel for an
// out-of-range role.
//
// Bug: mp_memory_hub::channel(role) and
// async_mp_memory_hub::channel(role) accepted any
// role index. The channel then indexed the hub's
// per-role state with the out-of-range self index,
// reading and writing out of bounds.
//
// Failing behavior: operations on an invalid-role
// channel touch hub state out of bounds (undefined
// behavior) instead of failing closed.
//
// Fix: channel() returns a closed, hub-less channel
// for an out-of-range role; sends fail and receives
// report closed.
#include <parley/parley.hxx>

#include <gtest/gtest.h>

TEST(Regression011, SyncHubInvalidRoleFailsClosed) {
    parley::mp_memory_hub hub(2);
    auto channel = hub.channel(99);
    const std::uint8_t byte = 0x2a;
    EXPECT_FALSE(channel.send_to(0, &byte, 1));
    std::uint8_t out = 0;
    const auto r = channel.recv_from(0, &out, 1);
    EXPECT_EQ(r.status, parley::recv_status::closed);
    channel.close();
}

#if defined(PARLEY_DETAIL_ASYNC_AVAILABLE) && PARLEY_DETAIL_ASYNC_AVAILABLE

TEST(Regression011, AsyncHubInvalidRoleFailsClosed) {
    parley::async_mp_memory_hub hub(2);
    auto channel = hub.channel(99);
    const std::uint8_t byte = 0x2a;
    bool sent = true;
    channel.async_send_to(0, &byte, 1, [&](bool ok) { sent = ok; });
    EXPECT_FALSE(sent);
    std::uint8_t out = 0;
    parley::recv_outcome outcome{parley::recv_status::error, 0};
    channel.async_recv_from(
        0, &out, 1, [&](parley::recv_outcome o) { outcome = o; });
    EXPECT_EQ(outcome.status, parley::recv_status::closed);
    channel.close();
    channel.abort();
}

#endif
