// Hostile raw peers against synchronous parley
// endpoints over real loopback TCP.
//
// Every case drives a parley endpoint on one end of a
// loopback socket pair while a scripted raw peer (plain
// POSIX calls, no parley code) misbehaves on the other
// end: RST mid-frame, half-close, byte trickle and
// stall, garbage bytes, oversized length prefixes,
// truncated payloads, and valid-then-garbage streams.
// Each case asserts the surfaced parley::error (with
// error_info context where deterministic), a bounded
// completion time (no hang), and terminal-state
// cleanliness: reuse of the consumed endpoint returns
// error::invalid_state.

#include "tcp_test_support.hxx"

#include <chrono>
#include <cstdint>
#include <future>
#include <memory>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace hostile;
using namespace std::chrono_literals;

constexpr auto kBound = 5000ms;   // per-operation hang bound
constexpr auto kIdle = 2000ms;    // transport idle timeout

struct recv_probe {
    bool ok = false;
    parley::error err = parley::error::ok;
    parley::error_info info{};
    std::uint32_t n = 0;
    parley::error reuse_err = parley::error::ok;
    bool alive_after = true;
};

// One recv on a fresh endpoint, then a reuse attempt on
// the consumed endpoint. Runs on the caller's thread;
// wrap with run_bounded for the hang assertion.
recv_probe probe_recv_once(int fd, std::chrono::milliseconds idle,
                           const std::shared_ptr<sync_stats>& stats) {
    parley::endpoint<recv_once, tcp_sync_transport> ep{
        tcp_sync_transport{fd, idle, stats}};
    recv_probe probe;
    auto r = std::move(ep).recv();
    probe.ok = static_cast<bool>(r);
    probe.err = r.error();
    probe.info = r.error_info();
    if (r) probe.n = std::move(r).value().msg.n;
    probe.alive_after = ep.alive();
    auto reuse = std::move(ep).recv();
    probe.reuse_err = reuse.error();
    return probe;
}

struct recv_twice_probe {
    bool first_ok = false;
    std::uint32_t first_n = 0;
    parley::error second_err = parley::error::ok;
    parley::error_info second_info{};
    std::uint32_t second_n = 0;
    parley::error reuse_err = parley::error::ok;
    bool alive_after = true;
};

recv_twice_probe probe_recv_twice(
    int fd, std::chrono::milliseconds idle,
    const std::shared_ptr<sync_stats>& stats) {
    parley::endpoint<recv_twice, tcp_sync_transport> ep{
        tcp_sync_transport{fd, idle, stats}};
    recv_twice_probe probe;
    auto r1 = std::move(ep).recv();
    probe.first_ok = static_cast<bool>(r1);
    if (!r1) {
        probe.second_err = r1.error();
        probe.second_info = r1.error_info();
        return probe;
    }
    probe.first_n = r1.value().msg.n;
    auto ep2 = std::move(r1).value().next;
    auto r2 = std::move(ep2).recv();
    probe.second_err = r2.error();
    probe.second_info = r2.error_info();
    if (r2) probe.second_n = std::move(r2).value().msg.n;
    probe.alive_after = ep2.alive();
    auto reuse = std::move(ep2).recv();
    probe.reuse_err = reuse.error();
    return probe;
}

void expect_peer_finished(std::future<void>& peer) {
    ASSERT_EQ(peer.wait_for(kBound), std::future_status::ready)
        << "peer script did not finish";
    peer.get();
}

}  // namespace

// ---- sanity: the transports and wire helpers agree ----

TEST(SyncTcp, ParleyToParleyRoundTrip) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        parley::endpoint<parley::dual_t<ping_pong>, tcp_sync_transport>
            ep{tcp_sync_transport{fd, kIdle}};
        auto got = std::move(ep).recv();
        ASSERT_TRUE(got);
        EXPECT_EQ(got.value().msg.n, 7u);
        auto sent =
            std::move(got).value().next.send(Msg{8});
        EXPECT_TRUE(sent);
    });
    auto result = run_bounded(
        [fd = pair.endpoint_fd] {
            parley::endpoint<ping_pong, tcp_sync_transport> ep{
                tcp_sync_transport{fd, kIdle}};
            auto sent = std::move(ep).send(Msg{7});
            if (!sent) return parley::error::transport_error;
            auto got = std::move(sent).value().recv();
            if (!got) return got.error();
            return got.value().msg.n == 8 ? parley::error::ok
                                          : parley::error::decode_failed;
        },
        kBound, "parley-to-parley round trip");
    EXPECT_EQ(result, parley::error::ok);
    expect_peer_finished(peer);
}

TEST(SyncTcp, RawValidFrameDecodes) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "raw valid frame recv");
    ASSERT_TRUE(probe.ok) << parley::to_string(probe.info);
    EXPECT_EQ(probe.n, 42u);
    EXPECT_FALSE(probe.alive_after);
    expect_peer_finished(peer);
}

TEST(SyncTcp, SendProducesExactWireFrame) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        auto bytes = raw_read_to_eof(fd, 3000ms);
        EXPECT_EQ(bytes, msg_frame(5));
        ::close(fd);
    });
    auto result = run_bounded(
        [fd = pair.endpoint_fd] {
            parley::endpoint<send_once, tcp_sync_transport> ep{
                tcp_sync_transport{fd, kIdle}};
            auto sent = std::move(ep).send(Msg{5});
            return sent ? parley::error::ok : sent.error();
        },
        kBound, "send wire frame");
    EXPECT_EQ(result, parley::error::ok);
    expect_peer_finished(peer);
}

// ---- case 1: RST mid-frame ----

TEST(SyncTcp, RstMidFrame) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        // Header promises 8 payload bytes; 3 arrive.
        auto partial = msg_frame(1);
        partial.resize(7);
        EXPECT_TRUE(raw_send_all(fd, partial));
        // Let the endpoint consume the partial frame and
        // block on the remainder before the RST lands.
        std::this_thread::sleep_for(150ms);
        raw_rst_close(fd);
    });
    const auto t0 = clock::now();
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "RST mid-frame recv");
    const auto elapsed = elapsed_since(t0);
    // The RST turns the blocked recv into ECONNRESET,
    // which the transport reports as an error outcome:
    // parley surfaces transport_error, not a truncation
    // (a truncation requires a clean FIN).
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::transport_error)
        << parley::to_string(probe.info);
    EXPECT_LT(elapsed, 3000ms);
    EXPECT_FALSE(probe.alive_after);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, RstBeforeAnyByte) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        std::this_thread::sleep_for(100ms);
        raw_rst_close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "RST before any byte recv");
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::transport_error)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, SendAfterPeerRst) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        raw_rst_close(fd);
    });
    expect_peer_finished(peer);
    // Let the RST land before sending.
    std::this_thread::sleep_for(150ms);
    struct send_probe {
        int sends_attempted = 0;
        parley::error err = parley::error::ok;
        parley::error reuse_err = parley::error::ok;
    };
    auto probe = run_bounded(
        [fd = pair.endpoint_fd] {
            send_probe p;
            parley::endpoint<send_four, tcp_sync_transport> ep{
                tcp_sync_transport{fd, kIdle}};
            auto r1 = std::move(ep).send(Msg{1});
            p.sends_attempted = 1;
            if (!r1) {
                p.err = r1.error();
                auto reuse = std::move(ep).send(Msg{1});
                p.reuse_err = reuse.error();
                return p;
            }
            auto ep2 = std::move(r1).value();
            auto r2 = std::move(ep2).send(Msg{2});
            p.sends_attempted = 2;
            if (!r2) {
                p.err = r2.error();
                auto reuse = std::move(ep2).send(Msg{2});
                p.reuse_err = reuse.error();
                return p;
            }
            auto ep3 = std::move(r2).value();
            auto r3 = std::move(ep3).send(Msg{3});
            p.sends_attempted = 3;
            if (!r3) {
                p.err = r3.error();
                auto reuse = std::move(ep3).send(Msg{3});
                p.reuse_err = reuse.error();
                return p;
            }
            auto ep4 = std::move(r3).value();
            auto r4 = std::move(ep4).send(Msg{4});
            p.sends_attempted = 4;
            p.err = r4.error();
            return p;
        },
        kBound, "send after peer RST");
    EXPECT_EQ(probe.err, parley::error::transport_error)
        << "sends attempted: " << probe.sends_attempted;
    EXPECT_GE(probe.sends_attempted, 1);
    EXPECT_LE(probe.sends_attempted, 4);
    if (probe.sends_attempted < 4) {
        EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    }
}

// ---- case 2: half-close ----

TEST(SyncTcp, HalfCloseMidFrame) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        auto partial = msg_frame(1);
        partial.resize(7);  // header + 3 of 8 payload bytes
        EXPECT_TRUE(raw_send_all(fd, partial));
        EXPECT_EQ(::shutdown(fd, SHUT_WR), 0);
        // The peer keeps reading: the endpoint sends
        // nothing, and its transport closes when the
        // endpoint is destroyed, so the peer observes a
        // clean EOF.
        auto bytes = raw_read_to_eof(fd, 3000ms);
        EXPECT_TRUE(bytes.empty());
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "half-close mid-frame recv");
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::truncated_frame)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 8u);
    EXPECT_EQ(probe.info.observed, 3u);
    EXPECT_FALSE(probe.alive_after);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, HalfCloseBetweenFrames) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_EQ(::shutdown(fd, SHUT_WR), 0);
        auto bytes = raw_read_to_eof(fd, 3000ms);
        EXPECT_TRUE(bytes.empty());
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "half-close between frames recv");
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::peer_closed)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, HalfCloseMidHeader) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        const std::vector<std::uint8_t> partial = {0x08, 0x00};
        EXPECT_TRUE(raw_send_all(fd, partial));
        EXPECT_EQ(::shutdown(fd, SHUT_WR), 0);
        auto bytes = raw_read_to_eof(fd, 3000ms);
        EXPECT_TRUE(bytes.empty());
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "half-close mid-header recv");
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::truncated_frame)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 4u);
    EXPECT_EQ(probe.info.observed, 2u);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- case 3: slow peer ----

TEST(SyncTcp, SlowTrickleCompletes) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        const auto frame = msg_frame(9);
        for (const std::uint8_t byte : frame) {
            EXPECT_TRUE(raw_send_all(fd, &byte, 1));
            std::this_thread::sleep_for(15ms);
        }
        ::close(fd);
    });
    const auto t0 = clock::now();
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "slow trickle recv");
    const auto elapsed = elapsed_since(t0);
    ASSERT_TRUE(probe.ok) << parley::to_string(probe.info);
    EXPECT_EQ(probe.n, 9u);
    // 12 bytes at 15 ms: the endpoint waited for the
    // trickle and still finished far inside the bound.
    EXPECT_GE(elapsed, 100ms);
    EXPECT_LT(elapsed, 4500ms);
    EXPECT_EQ(stats->recv_timeouts.load(), 0);
    expect_peer_finished(peer);
}

TEST(SyncTcp, SlowStallTimesOut) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        const std::vector<std::uint8_t> partial = {0x08, 0x00};
        EXPECT_TRUE(raw_send_all(fd, partial));
        // Stall far beyond the transport idle timeout.
        std::this_thread::sleep_for(2500ms);
        ::close(fd);
    });
    const auto t0 = clock::now();
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, 600ms, stats); },
        kBound, "slow stall recv");
    const auto elapsed = elapsed_since(t0);
    // The synchronous contract has no timeout error:
    // the transport's idle timeout surfaces as
    // transport_error. The bound is the assertion that
    // matters here: no hang against a stalled peer.
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::transport_error)
        << parley::to_string(probe.info);
    EXPECT_GE(elapsed, 500ms);
    EXPECT_LT(elapsed, 2000ms);
    EXPECT_GE(stats->recv_timeouts.load(), 1);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, SilentPeerTimesOut) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        std::this_thread::sleep_for(2500ms);
        ::close(fd);
    });
    const auto t0 = clock::now();
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, 600ms, stats); },
        kBound, "silent peer recv");
    const auto elapsed = elapsed_since(t0);
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::transport_error)
        << parley::to_string(probe.info);
    EXPECT_GE(elapsed, 500ms);
    EXPECT_LT(elapsed, 2000ms);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- case 4: garbage peer ----

TEST(SyncTcp, GarbagePayloadDecodeFailed) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        // Valid length (8), payload whose field length
        // (0x7fffffff) cannot decode as Msg.
        const auto frame =
            frame_of({0xff, 0xff, 0xff, 0x7f, 1, 2, 3, 4});
        EXPECT_TRUE(raw_send_all(fd, frame));
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "garbage payload recv");
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::decode_failed)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.observed, 8u);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, RandomBytesThenClose) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    // Deterministic pseudo-random stream (LCG).
    std::vector<std::uint8_t> garbage(64);
    std::uint32_t state = 0x12345678u;
    for (auto& byte : garbage) {
        state = state * 1664525u + 1013904223u;
        byte = static_cast<std::uint8_t>(state >> 24);
    }
    auto peer = std::async(
        std::launch::async, [fd = pair.peer_fd, garbage] {
            EXPECT_TRUE(raw_send_all(fd, garbage));
            ::close(fd);
        });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "random bytes recv");
    // The first four random bytes decide which hostile
    // rule fires; every outcome is a clean error, never
    // a success, a hang, or a crash.
    EXPECT_FALSE(probe.ok);
    EXPECT_TRUE(probe.err == parley::error::frame_too_large ||
                probe.err == parley::error::truncated_frame ||
                probe.err == parley::error::decode_failed)
        << parley::to_string(probe.info);
    EXPECT_FALSE(probe.alive_after);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, OversizedLengthPrefixRejectedBeforePayload) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, length_prefix(0xffffffffu)));
        // Keep the socket open well past the endpoint's
        // decision point: rejection must not wait for
        // payload bytes or a close.
        std::this_thread::sleep_for(1500ms);
        ::close(fd);
    });
    const auto t0 = clock::now();
    auto probe = run_bounded(
        [&] {
            parley::endpoint<recv_once, tcp_sync_transport, 64> ep{
                tcp_sync_transport{pair.endpoint_fd, kIdle, stats}};
            recv_probe p;
            auto r = std::move(ep).recv();
            p.ok = static_cast<bool>(r);
            p.err = r.error();
            p.info = r.error_info();
            p.alive_after = ep.alive();
            auto reuse = std::move(ep).recv();
            p.reuse_err = reuse.error();
            return p;
        },
        kBound, "oversized prefix recv");
    const auto elapsed = elapsed_since(t0);
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::frame_too_large)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 64u);
    EXPECT_EQ(probe.info.observed, 0xffffffffu);
    EXPECT_LT(elapsed, 1000ms);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, OversizedLengthPrefixDefaultLimit) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    constexpr std::uint32_t kTooBig = 16u * 1024u * 1024u + 1u;
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, length_prefix(kTooBig)));
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "default-limit oversized recv");
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::frame_too_large)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 16u * 1024u * 1024u);
    EXPECT_EQ(probe.info.observed, kTooBig);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, ValidPrefixTruncatedPayloadThenClose) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        auto partial = msg_frame(1);
        partial.resize(7);
        EXPECT_TRUE(raw_send_all(fd, partial));
        ::close(fd);  // clean FIN mid-frame
    });
    auto probe = run_bounded(
        [&] { return probe_recv_once(pair.endpoint_fd, kIdle, stats); },
        kBound, "truncated payload recv");
    EXPECT_FALSE(probe.ok);
    EXPECT_EQ(probe.err, parley::error::truncated_frame)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 8u);
    EXPECT_EQ(probe.info.observed, 3u);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, BranchIndexOutOfRange) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, index_frame(99)));
        ::close(fd);
    });
    struct offer_probe {
        parley::error err = parley::error::ok;
        parley::error_info info{};
        parley::error reuse_err = parley::error::ok;
        bool handler_called = false;
    };
    auto probe = run_bounded(
        [&] {
            offer_probe p;
            parley::endpoint<offer_proto, tcp_sync_transport> ep{
                tcp_sync_transport{pair.endpoint_fd, kIdle, stats}};
            auto r = std::move(ep).match(
                parley::handler<Yes>(
                    [&](auto&&) { p.handler_called = true; }),
                parley::handler<No>(
                    [&](auto&&) { p.handler_called = true; }));
            p.err = r.error();
            p.info = r.error_info();
            auto reuse = std::move(ep).match(
                parley::handler<Yes>([](auto&&) {}),
                parley::handler<No>([](auto&&) {}));
            p.reuse_err = reuse.error();
            return p;
        },
        kBound, "branch index offer");
    EXPECT_EQ(probe.err, parley::error::protocol_violation)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 2u);
    EXPECT_EQ(probe.info.observed, 99u);
    EXPECT_FALSE(probe.handler_called);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- case 6: valid frame, then garbage ----

TEST(SyncTcp, ValidFrameThenOversizedPrefix) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        std::this_thread::sleep_for(50ms);
        EXPECT_TRUE(raw_send_all(fd, length_prefix(0xffffffffu)));
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_twice(pair.endpoint_fd, kIdle, stats); },
        kBound, "valid then oversized recv");
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::frame_too_large)
        << parley::to_string(probe.second_info);
    EXPECT_EQ(probe.second_info.observed, 0xffffffffu);
    EXPECT_FALSE(probe.alive_after);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, ValidFrameThenGarbagePayload) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        std::this_thread::sleep_for(50ms);
        EXPECT_TRUE(raw_send_all(
            fd, frame_of({0xff, 0xff, 0xff, 0x7f, 1, 2, 3, 4})));
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_twice(pair.endpoint_fd, kIdle, stats); },
        kBound, "valid then garbage payload recv");
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::decode_failed)
        << parley::to_string(probe.second_info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, ValidFrameThenCleanClose) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        ::close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_twice(pair.endpoint_fd, kIdle, stats); },
        kBound, "valid then close recv");
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::peer_closed)
        << parley::to_string(probe.second_info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(SyncTcp, ValidFrameThenRst) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto stats = std::make_shared<sync_stats>();
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        std::this_thread::sleep_for(150ms);
        raw_rst_close(fd);
    });
    auto probe = run_bounded(
        [&] { return probe_recv_twice(pair.endpoint_fd, kIdle, stats); },
        kBound, "valid then RST recv");
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::transport_error)
        << parley::to_string(probe.second_info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- handshake over real sockets (bonus) ----

namespace {

using hs_proto = parley::send<Msg>;

// Valid hello bytes for the dual of hs_proto, built
// with the same detail helper parley's own hostile
// tests use; the public API has no hello constructor.
std::vector<std::uint8_t> valid_hello_bytes() {
    parley::detail::hello h;
    h.version = 1;
    h.fingerprint =
        parley::protocol_fingerprint_v<parley::dual_t<hs_proto>>;
    const auto arr = parley::detail::encode_hello(h);
    return {arr.begin(), arr.end()};
}

}  // namespace

TEST(SyncTcp, HandshakeGarbageHello) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        // Drain the endpoint's hello first so close()
        // sends FIN, not RST (see raw_read_exact).
        EXPECT_TRUE(raw_read_exact(fd, 22, 3000ms));
        const std::vector<std::uint8_t> garbage(22, 0xab);
        EXPECT_TRUE(raw_send_all(fd, garbage));
        ::close(fd);
    });
    auto result = run_bounded(
        [fd = pair.endpoint_fd] {
            auto r = parley::handshake<hs_proto>(
                tcp_sync_transport{fd, kIdle});
            return r ? parley::error::ok : r.error();
        },
        kBound, "garbage hello handshake");
    EXPECT_EQ(result, parley::error::protocol_mismatch);
    expect_peer_finished(peer);
}

TEST(SyncTcp, HandshakePartialHelloThenClose) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_read_exact(fd, 22, 3000ms));
        auto hello = valid_hello_bytes();
        hello.resize(10);
        EXPECT_TRUE(raw_send_all(fd, hello));
        ::close(fd);
    });
    struct hs_probe {
        parley::error err = parley::error::ok;
        parley::error_info info{};
    };
    auto probe = run_bounded(
        [fd = pair.endpoint_fd] {
            hs_probe p;
            auto r = parley::handshake<hs_proto>(
                tcp_sync_transport{fd, kIdle});
            p.err = r.error();
            p.info = r.error_info();
            return p;
        },
        kBound, "partial hello handshake");
    EXPECT_EQ(probe.err, parley::error::truncated_frame)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 22u);
    EXPECT_EQ(probe.info.observed, 10u);
    expect_peer_finished(peer);
}

TEST(SyncTcp, HandshakeSilentPeerTimesOut) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        std::this_thread::sleep_for(2500ms);
        ::close(fd);
    });
    const auto t0 = clock::now();
    auto result = run_bounded(
        [fd = pair.endpoint_fd] {
            auto r = parley::handshake<hs_proto>(
                tcp_sync_transport{fd, 600ms});
            return r ? parley::error::ok : r.error();
        },
        kBound, "silent peer handshake");
    const auto elapsed = elapsed_since(t0);
    EXPECT_EQ(result, parley::error::transport_error);
    EXPECT_GE(elapsed, 500ms);
    EXPECT_LT(elapsed, 2000ms);
    expect_peer_finished(peer);
}

TEST(SyncTcp, HandshakeThenSessionOverTcp) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        auto ep = parley::handshake<parley::dual_t<ping_pong>>(
            tcp_sync_transport{fd, kIdle});
        ASSERT_TRUE(ep);
        auto got = std::move(ep).value().recv();
        ASSERT_TRUE(got);
        EXPECT_EQ(got.value().msg.n, 3u);
        auto sent = std::move(got).value().next.send(Msg{4});
        EXPECT_TRUE(sent);
    });
    auto result = run_bounded(
        [fd = pair.endpoint_fd] {
            auto ep = parley::handshake<ping_pong>(
                tcp_sync_transport{fd, kIdle});
            if (!ep) return ep.error();
            auto sent = std::move(ep).value().send(Msg{3});
            if (!sent) return sent.error();
            auto got = std::move(sent).value().recv();
            if (!got) return got.error();
            return got.value().msg.n == 4 ? parley::error::ok
                                          : parley::error::decode_failed;
        },
        kBound, "handshake session over TCP");
    EXPECT_EQ(result, parley::error::ok);
    expect_peer_finished(peer);
}
