// Regression 009: invalid recv_status from a transport.
//
// Bug: read_exact switched on recv_status without a
// default case. A transport reporting an out-of-range
// status (a contract violation, reachable through a
// cast or a buggy adapter) fell through the switch
// and looped, consuming the next outcome instead of
// failing the operation.
//
// Failing behavior: the invalid status is ignored and
// the following closed outcome decides the error.
//
// Fix: an unrecognized status returns
// error::transport_error immediately.
#include <parley/parley.hxx>

#include <gtest/gtest.h>

namespace {

struct invalid_status_transport {
    int calls = 0;

    bool send_bytes(const std::uint8_t*, std::size_t) { return true; }

    parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t) {
        ++calls;
        if (calls == 1) {
            return {static_cast<parley::recv_status>(99), 0};
        }
        return {parley::recv_status::closed, 0};
    }
};

}  // namespace

TEST(Regression009, InvalidStatusIsTransportError) {
    invalid_status_transport transport;
    parley::endpoint<parley::recv<std::uint32_t>,
                     invalid_status_transport>
        ep(transport);
    auto r = std::move(ep).recv();
    ASSERT_FALSE(r);
    EXPECT_EQ(r.error(), parley::error::transport_error);
}
