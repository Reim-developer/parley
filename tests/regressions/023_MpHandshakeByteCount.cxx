// Regression 023: the synchronous multiparty handshake
// accepted out-of-range receive byte counts.
//
// Bug: mp_exchange_hello accumulated got += out.bytes
// for every recv_status::bytes outcome without the
// valid_byte_count validation that read_exact and the
// async handshake apply. A transport reporting
// {bytes, 0} made the loop spin forever (got never
// advanced); a transport reporting more bytes than
// requested pushed got past the hello size and the
// handshake parsed a hello out of a buffer the
// transport had not filled to that extent.
// stability.md guarantees that out-of-range byte counts
// yield error::transport_error.
//
// Failing behavior: the zero-count transport below is
// polled without bound (the handshake never returns on
// its own), and the overcount transport's valid-looking
// hello is accepted even though its byte count lied.
//
// Fix: mp_exchange_hello validates each outcome with
// valid_byte_count(out.bytes, remaining) and returns
// error::transport_error on violation, matching
// read_exact.
#include <parley/parley.hxx>

#include <array>
#include <cstdint>
#include <cstddef>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct Client {};
struct Server {};
struct Logger {};

using roles3 = parley::roles<Client, Server, Logger>;

using g = parley::global<roles3, parley::gmsg<Client, Server,
                                              std::uint32_t>>;

std::array<std::uint8_t, 32> hello_bytes(std::uint64_t global_fp,
                                         std::uint16_t role_index,
                                         std::uint64_t local_fp) {
    std::array<std::uint8_t, 32> out{};
    out[0] = 'P';
    out[1] = 'R';
    out[2] = 'L';
    out[3] = 'Y';
    out[4] = 0x01;
    out[5] = 0x80;
    auto store64 = [&](std::size_t off, std::uint64_t v) {
        for (int i = 0; i < 8; ++i) {
            out[off + static_cast<std::size_t>(i)] =
                static_cast<std::uint8_t>(v & 0xff);
            v >>= 8;
        }
    };
    store64(6, global_fp);
    out[22] = static_cast<std::uint8_t>(role_index & 0xff);
    out[23] = static_cast<std::uint8_t>((role_index >> 8) & 0xff);
    store64(24, local_fp);
    return out;
}

std::array<std::uint8_t, 32> server_hello() {
    return hello_bytes(
        parley::global_fingerprint_v<g>, 1,
        parley::local_fingerprint_v<parley::project_t<g, Server>,
                                    roles3>);
}

// Reports {bytes, 0} forever. The call cap turns the
// unfixed infinite loop into a bounded, observable
// failure: unfixed code polls until the cap, fixed
// code rejects the first outcome.
struct zero_count_channel {
    std::size_t* recv_calls = nullptr;

    bool send_to(std::size_t, const std::uint8_t*, std::size_t) {
        return true;
    }

    parley::recv_outcome recv_from(std::size_t, std::uint8_t*,
                                   std::size_t) {
        ++*recv_calls;
        if (*recv_calls > 100000) {
            return {parley::recv_status::error, 0};
        }
        return {parley::recv_status::bytes, 0};
    }
};

// Writes a valid Server hello but reports one byte
// more than requested.
struct overcount_channel {
    bool send_to(std::size_t, const std::uint8_t*, std::size_t) {
        return true;
    }

    parley::recv_outcome recv_from(std::size_t peer, std::uint8_t* data,
                                   std::size_t size) {
        if (peer != 1) return {parley::recv_status::closed, 0};
        const auto hello = server_hello();
        const std::size_t n =
            size < hello.size() ? size : hello.size();
        for (std::size_t i = 0; i < n; ++i) data[i] = hello[i];
        return {parley::recv_status::bytes, size + 1};
    }
};

}  // namespace

TEST(Regression023, ZeroByteCountRejectedImmediately) {
    std::size_t recv_calls = 0;
    zero_count_channel ch{&recv_calls};
    auto ep = parley::mp_handshake<g, Client>(ch);
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::transport_error);
    EXPECT_EQ(recv_calls, 1u);
}

TEST(Regression023, OvercountByteCountRejected) {
    auto ep = parley::mp_handshake<g, Client>(overcount_channel{});
    ASSERT_FALSE(ep.has_value());
    EXPECT_EQ(ep.error(), parley::error::transport_error);
}
