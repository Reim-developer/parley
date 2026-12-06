// Hostile raw peers against asynchronous parley
// endpoints over real loopback TCP.
//
// The async endpoint runs over tcp_async_transport
// (thread-per-operation poll loop, abort() via socket
// shutdown). Cases mirror the synchronous suite and
// add the async-specific surface: cancellation of a
// pending receive against a silent peer and mid-frame,
// exactly-once completion accounting across abort, and
// terminal-state cleanliness after cancellation.

#include "tcp_test_support.hxx"

#include <chrono>
#include <cstdint>
#include <future>
#include <thread>
#include <vector>

#include <gtest/gtest.h>

namespace {

using namespace hostile;
using namespace std::chrono_literals;

constexpr auto kBound = 5000ms;

using async_recv_ep =
    parley::async_endpoint<recv_once, tcp_async_transport>;

// Waits for a task with a hard bound; a timeout is a
// hang and aborts the (per-test) process.
template <class T>
T wait_task(parley::task<T>&& task, const char* what) {
    auto fut = std::async(
        std::launch::async,
        [t = std::move(task)]() mutable {
            return parley::sync_wait(std::move(t));
        });
    if (fut.wait_for(kBound) != std::future_status::ready) {
        ADD_FAILURE() << "hang: " << what << " did not finish within "
                      << kBound.count() << " ms";
        std::abort();
    }
    return fut.get();
}

void expect_peer_finished(std::future<void>& peer) {
    ASSERT_EQ(peer.wait_for(kBound), std::future_status::ready)
        << "peer script did not finish";
    peer.get();
}

// Waits until pred() holds or the bound expires.
template <class Pred>
bool wait_until(Pred pred, std::chrono::milliseconds bound) {
    const auto deadline = clock::now() + bound;
    while (clock::now() < deadline) {
        if (pred()) return true;
        std::this_thread::sleep_for(5ms);
    }
    return pred();
}

struct async_recv_probe {
    parley::error err = parley::error::ok;
    parley::error_info info{};
    std::uint32_t n = 0;
    parley::error reuse_err = parley::error::ok;
    bool alive_after = true;
};

parley::task<async_recv_probe> probe_recv(async_recv_ep ep) {
    async_recv_probe probe;
    auto r = co_await std::move(ep).co_recv();
    probe.err = r.error();
    probe.info = r.error_info();
    if (r) probe.n = std::move(r).value().msg.n;
    probe.alive_after = ep.alive();
    auto reuse = co_await std::move(ep).co_recv();
    probe.reuse_err = reuse.error();
    co_return probe;
}

parley::task<async_recv_probe> probe_recv_token(
    async_recv_ep ep, parley::cancellation_token token) {
    async_recv_probe probe;
    auto r = co_await std::move(ep).co_recv(token);
    probe.err = r.error();
    probe.info = r.error_info();
    if (r) probe.n = std::move(r).value().msg.n;
    probe.alive_after = ep.alive();
    auto reuse = co_await std::move(ep).co_recv();
    probe.reuse_err = reuse.error();
    co_return probe;
}

struct async_twice_probe {
    bool first_ok = false;
    std::uint32_t first_n = 0;
    parley::error second_err = parley::error::ok;
    parley::error_info second_info{};
    parley::error reuse_err = parley::error::ok;
    bool alive_after = true;
};

parley::task<async_twice_probe> probe_recv_twice(
    parley::async_endpoint<recv_twice, tcp_async_transport> ep) {
    async_twice_probe probe;
    auto r1 = co_await std::move(ep).co_recv();
    probe.first_ok = static_cast<bool>(r1);
    if (!r1) {
        probe.second_err = r1.error();
        probe.second_info = r1.error_info();
        co_return probe;
    }
    probe.first_n = r1.value().msg.n;
    auto ep2 = std::move(r1).value().next;
    auto r2 = co_await std::move(ep2).co_recv();
    probe.second_err = r2.error();
    probe.second_info = r2.error_info();
    probe.alive_after = ep2.alive();
    auto reuse = co_await std::move(ep2).co_recv();
    probe.reuse_err = reuse.error();
    co_return probe;
}

}  // namespace

// ---- sanity ----

TEST(AsyncTcp, ParleyToParleyRoundTrip) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto server = [](
        parley::async_endpoint<parley::dual_t<ping_pong>,
                               tcp_async_transport> ep)
        -> parley::task<parley::error> {
        auto got = co_await std::move(ep).co_recv();
        if (!got) co_return got.error();
        if (got.value().msg.n != 7) {
            co_return parley::error::decode_failed;
        }
        auto sent =
            co_await std::move(got).value().next.co_send(Msg{8});
        co_return sent ? parley::error::ok : sent.error();
    }(parley::async_endpoint<parley::dual_t<ping_pong>,
                             tcp_async_transport>{
        tcp_async_transport{pair.peer_fd}});
    auto client = [](
        parley::async_endpoint<ping_pong, tcp_async_transport> ep)
        -> parley::task<parley::error> {
        auto sent = co_await std::move(ep).co_send(Msg{7});
        if (!sent) co_return sent.error();
        auto got = co_await std::move(sent).value().co_recv();
        if (!got) co_return got.error();
        co_return got.value().msg.n == 8 ? parley::error::ok
                                         : parley::error::decode_failed;
    }(parley::async_endpoint<ping_pong, tcp_async_transport>{
        tcp_async_transport{pair.endpoint_fd}});
    auto server_fut = std::async(
        std::launch::async, [t = std::move(server)]() mutable {
            return parley::sync_wait(std::move(t));
        });
    EXPECT_EQ(wait_task(std::move(client), "async client round trip"),
              parley::error::ok);
    ASSERT_EQ(server_fut.wait_for(kBound), std::future_status::ready);
    EXPECT_EQ(server_fut.get(), parley::error::ok);
}

TEST(AsyncTcp, RawValidFrameDecodes) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        ::close(fd);
    });
    auto probe = wait_task(
        probe_recv(async_recv_ep{tcp_async_transport{pair.endpoint_fd}}),
        "async raw valid frame");
    EXPECT_EQ(probe.err, parley::error::ok)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.n, 42u);
    EXPECT_FALSE(probe.alive_after);
    expect_peer_finished(peer);
}

// ---- case 1: RST mid-frame (async) ----

TEST(AsyncTcp, RstMidFrame) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        auto partial = msg_frame(1);
        partial.resize(7);
        EXPECT_TRUE(raw_send_all(fd, partial));
        std::this_thread::sleep_for(150ms);
        raw_rst_close(fd);
    });
    const auto t0 = clock::now();
    auto probe = wait_task(
        probe_recv(async_recv_ep{tcp_async_transport{pair.endpoint_fd}}),
        "async RST mid-frame");
    EXPECT_LT(elapsed_since(t0), 3000ms);
    EXPECT_EQ(probe.err, parley::error::transport_error)
        << parley::to_string(probe.info);
    EXPECT_FALSE(probe.alive_after);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- case 2: half-close (async) ----

TEST(AsyncTcp, HalfCloseMidFrame) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        auto partial = msg_frame(1);
        partial.resize(7);
        EXPECT_TRUE(raw_send_all(fd, partial));
        EXPECT_EQ(::shutdown(fd, SHUT_WR), 0);
        auto bytes = raw_read_to_eof(fd, 3000ms);
        EXPECT_TRUE(bytes.empty());
        ::close(fd);
    });
    auto probe = wait_task(
        probe_recv(async_recv_ep{tcp_async_transport{pair.endpoint_fd}}),
        "async half-close mid-frame");
    EXPECT_EQ(probe.err, parley::error::truncated_frame)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 8u);
    EXPECT_EQ(probe.info.observed, 3u);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(AsyncTcp, ValidFrameThenCleanClose) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        ::close(fd);
    });
    auto probe = wait_task(
        probe_recv_twice(
            parley::async_endpoint<recv_twice, tcp_async_transport>{
                tcp_async_transport{pair.endpoint_fd}}),
        "async valid then close");
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::peer_closed)
        << parley::to_string(probe.second_info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- case 3: slow peer (async) ----

TEST(AsyncTcp, SlowTrickleCompletes) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        const auto frame = msg_frame(9);
        for (const std::uint8_t byte : frame) {
            EXPECT_TRUE(raw_send_all(fd, &byte, 1));
            std::this_thread::sleep_for(15ms);
        }
        ::close(fd);
    });
    const auto t0 = clock::now();
    auto probe = wait_task(
        probe_recv(async_recv_ep{tcp_async_transport{pair.endpoint_fd}}),
        "async slow trickle");
    const auto elapsed = elapsed_since(t0);
    EXPECT_EQ(probe.err, parley::error::ok)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.n, 9u);
    EXPECT_GE(elapsed, 100ms);
    EXPECT_LT(elapsed, 4500ms);
    expect_peer_finished(peer);
}

// ---- case 4: garbage peer (async) ----

TEST(AsyncTcp, OversizedLengthPrefixRejectedBeforePayload) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, length_prefix(0xffffffffu)));
        // Hold the socket open: rejection must not wait
        // for payload bytes or a close.
        std::this_thread::sleep_for(1500ms);
        ::close(fd);
    });
    auto run = [](
        parley::async_endpoint<recv_once, tcp_async_transport, 64> ep)
        -> parley::task<async_recv_probe> {
        async_recv_probe probe;
        auto r = co_await std::move(ep).co_recv();
        probe.err = r.error();
        probe.info = r.error_info();
        probe.alive_after = ep.alive();
        auto reuse = co_await std::move(ep).co_recv();
        probe.reuse_err = reuse.error();
        co_return probe;
    }(parley::async_endpoint<recv_once, tcp_async_transport, 64>{
        tcp_async_transport{pair.endpoint_fd}});
    const auto t0 = clock::now();
    auto probe = wait_task(std::move(run), "async oversized prefix");
    EXPECT_LT(elapsed_since(t0), 1000ms);
    EXPECT_EQ(probe.err, parley::error::frame_too_large)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 64u);
    EXPECT_EQ(probe.info.observed, 0xffffffffu);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(AsyncTcp, GarbagePayloadDecodeFailed) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(
            fd, frame_of({0xff, 0xff, 0xff, 0x7f, 1, 2, 3, 4})));
        ::close(fd);
    });
    auto probe = wait_task(
        probe_recv(async_recv_ep{tcp_async_transport{pair.endpoint_fd}}),
        "async garbage payload");
    EXPECT_EQ(probe.err, parley::error::decode_failed)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.observed, 8u);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(AsyncTcp, TruncatedPayloadThenClose) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        auto partial = msg_frame(1);
        partial.resize(7);
        EXPECT_TRUE(raw_send_all(fd, partial));
        ::close(fd);
    });
    auto probe = wait_task(
        probe_recv(async_recv_ep{tcp_async_transport{pair.endpoint_fd}}),
        "async truncated payload");
    EXPECT_EQ(probe.err, parley::error::truncated_frame)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 8u);
    EXPECT_EQ(probe.info.observed, 3u);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(AsyncTcp, BranchIndexOutOfRange) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, index_frame(99)));
        ::close(fd);
    });
    auto run = [](
        parley::async_endpoint<offer_proto, tcp_async_transport> ep)
        -> parley::task<async_recv_probe> {
        async_recv_probe probe;
        auto r = co_await std::move(ep).co_offer();
        probe.err = r.error();
        probe.info = r.error_info();
        probe.alive_after = ep.alive();
        auto reuse = co_await std::move(ep).co_offer();
        probe.reuse_err = reuse.error();
        co_return probe;
    }(parley::async_endpoint<offer_proto, tcp_async_transport>{
        tcp_async_transport{pair.endpoint_fd}});
    auto probe = wait_task(std::move(run), "async branch index offer");
    EXPECT_EQ(probe.err, parley::error::protocol_violation)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.info.expected, 2u);
    EXPECT_EQ(probe.info.observed, 99u);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- case 5: silent peer + async cancellation ----

TEST(AsyncTcp, SilentPeerCancellation) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    tcp_async_transport transport{pair.endpoint_fd};
    auto state = transport.state();
    parley::cancellation_source source;
    auto fut = std::async(
        std::launch::async,
        [t = probe_recv_token(async_recv_ep{std::move(transport)},
                              source.token())]() mutable {
            return parley::sync_wait(std::move(t));
        });
    // The peer connects and says nothing. Give the
    // receive time to pend, then cancel.
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        std::this_thread::sleep_for(2500ms);
        ::close(fd);
    });
    std::this_thread::sleep_for(250ms);
    const auto t0 = clock::now();
    source.cancel();
    ASSERT_EQ(fut.wait_for(kBound), std::future_status::ready)
        << "cancelled receive did not complete";
    auto probe = fut.get();
    EXPECT_LT(elapsed_since(t0), 2000ms);
    EXPECT_EQ(probe.err, parley::error::cancelled)
        << parley::to_string(probe.info);
    EXPECT_FALSE(probe.alive_after);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    // Cancellation reached the transport: abort() ran,
    // and the pending receive completion still ran
    // exactly once (parley drops it; the transport
    // contract requires it to fire).
    EXPECT_TRUE(wait_until(
        [&] { return state->recv_completions.load() >= 1; }, 1000ms));
    EXPECT_GE(state->abort_calls.load(), 1);
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(state->recv_completions.load(), 1)
        << "receive completion fired more than once";
    expect_peer_finished(peer);
}

TEST(AsyncTcp, CancelMidFrame) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    tcp_async_transport transport{pair.endpoint_fd};
    auto state = transport.state();
    parley::cancellation_source source;
    auto fut = std::async(
        std::launch::async,
        [t = probe_recv_token(async_recv_ep{std::move(transport)},
                              source.token())]() mutable {
            return parley::sync_wait(std::move(t));
        });
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        const std::vector<std::uint8_t> partial = {0x08, 0x00};
        EXPECT_TRUE(raw_send_all(fd, partial));
        std::this_thread::sleep_for(2500ms);
        ::close(fd);
    });
    std::this_thread::sleep_for(250ms);
    source.cancel();
    ASSERT_EQ(fut.wait_for(kBound), std::future_status::ready)
        << "mid-frame cancelled receive did not complete";
    auto probe = fut.get();
    EXPECT_EQ(probe.err, parley::error::cancelled)
        << parley::to_string(probe.info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    EXPECT_TRUE(wait_until(
        [&] { return state->recv_completions.load() >= 1; }, 1000ms));
    // The abort completion may still be in flight when
    // the first completion is observed (the partial
    // header completed once with bytes; the follow-up
    // receive completes once after abort). Wait for the
    // count to settle, then require it to stay settled:
    // every issued receive completes exactly once and
    // no completion fires after the operation is over.
    int completions = state->recv_completions.load();
    const auto settle_deadline = clock::now() + 2000ms;
    while (clock::now() < settle_deadline) {
        std::this_thread::sleep_for(100ms);
        const int now = state->recv_completions.load();
        if (now == completions &&
            state->abort_calls.load() >= 1) {
            break;
        }
        completions = now;
    }
    EXPECT_GE(state->abort_calls.load(), 1);
    std::this_thread::sleep_for(150ms);
    EXPECT_EQ(state->recv_completions.load(), completions)
        << "receive completion count grew after cancellation";
    expect_peer_finished(peer);
}

TEST(AsyncTcp, CancelSecondRecvAfterValidFrame) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    parley::cancellation_source source;
    auto run = [](parley::async_endpoint<recv_twice,
                                         tcp_async_transport> ep,
                  parley::cancellation_token token)
        -> parley::task<async_twice_probe> {
        async_twice_probe probe;
        auto r1 = co_await std::move(ep).co_recv();
        probe.first_ok = static_cast<bool>(r1);
        if (!r1) {
            probe.second_err = r1.error();
            co_return probe;
        }
        probe.first_n = r1.value().msg.n;
        auto ep2 = std::move(r1).value().next;
        auto r2 = co_await std::move(ep2).co_recv(token);
        probe.second_err = r2.error();
        probe.alive_after = ep2.alive();
        auto reuse = co_await std::move(ep2).co_recv();
        probe.reuse_err = reuse.error();
        co_return probe;
    }(parley::async_endpoint<recv_twice, tcp_async_transport>{
          tcp_async_transport{pair.endpoint_fd}},
      source.token());
    auto fut = std::async(
        std::launch::async, [t = std::move(run)]() mutable {
            return parley::sync_wait(std::move(t));
        });
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        std::this_thread::sleep_for(2500ms);
        ::close(fd);
    });
    std::this_thread::sleep_for(300ms);
    source.cancel();
    ASSERT_EQ(fut.wait_for(kBound), std::future_status::ready);
    auto probe = fut.get();
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::cancelled);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- case 6: valid frame, then garbage (async) ----

TEST(AsyncTcp, ValidFrameThenOversizedPrefix) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        std::this_thread::sleep_for(50ms);
        EXPECT_TRUE(raw_send_all(fd, length_prefix(0xffffffffu)));
        ::close(fd);
    });
    auto probe = wait_task(
        probe_recv_twice(
            parley::async_endpoint<recv_twice, tcp_async_transport>{
                tcp_async_transport{pair.endpoint_fd}}),
        "async valid then oversized");
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::frame_too_large)
        << parley::to_string(probe.second_info);
    EXPECT_EQ(probe.second_info.observed, 0xffffffffu);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

TEST(AsyncTcp, ValidFrameThenRst) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        EXPECT_TRUE(raw_send_all(fd, msg_frame(42)));
        std::this_thread::sleep_for(150ms);
        raw_rst_close(fd);
    });
    auto probe = wait_task(
        probe_recv_twice(
            parley::async_endpoint<recv_twice, tcp_async_transport>{
                tcp_async_transport{pair.endpoint_fd}}),
        "async valid then RST");
    ASSERT_TRUE(probe.first_ok);
    EXPECT_EQ(probe.first_n, 42u);
    EXPECT_EQ(probe.second_err, parley::error::transport_error)
        << parley::to_string(probe.second_info);
    EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    expect_peer_finished(peer);
}

// ---- send side (async) ----

TEST(AsyncTcp, SendAfterPeerRst) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        raw_rst_close(fd);
    });
    expect_peer_finished(peer);
    std::this_thread::sleep_for(150ms);
    struct send_probe {
        int sends_attempted = 0;
        parley::error err = parley::error::ok;
        parley::error reuse_err = parley::error::ok;
    };
    auto run = [](parley::async_endpoint<send_four,
                                         tcp_async_transport> ep)
        -> parley::task<send_probe> {
        send_probe probe;
        auto r1 = co_await std::move(ep).co_send(Msg{1});
        probe.sends_attempted = 1;
        if (!r1) {
            probe.err = r1.error();
            auto reuse = co_await std::move(ep).co_send(Msg{1});
            probe.reuse_err = reuse.error();
            co_return probe;
        }
        auto ep2 = std::move(r1).value();
        auto r2 = co_await std::move(ep2).co_send(Msg{2});
        probe.sends_attempted = 2;
        if (!r2) {
            probe.err = r2.error();
            auto reuse = co_await std::move(ep2).co_send(Msg{2});
            probe.reuse_err = reuse.error();
            co_return probe;
        }
        auto ep3 = std::move(r2).value();
        auto r3 = co_await std::move(ep3).co_send(Msg{3});
        probe.sends_attempted = 3;
        if (!r3) {
            probe.err = r3.error();
            auto reuse = co_await std::move(ep3).co_send(Msg{3});
            probe.reuse_err = reuse.error();
            co_return probe;
        }
        auto ep4 = std::move(r3).value();
        auto r4 = co_await std::move(ep4).co_send(Msg{4});
        probe.sends_attempted = 4;
        probe.err = r4.error();
        co_return probe;
    }(parley::async_endpoint<send_four, tcp_async_transport>{
        tcp_async_transport{pair.endpoint_fd}});
    auto probe = wait_task(std::move(run), "async send after RST");
    EXPECT_EQ(probe.err, parley::error::transport_error)
        << "sends attempted: " << probe.sends_attempted;
    if (probe.sends_attempted < 4) {
        EXPECT_EQ(probe.reuse_err, parley::error::invalid_state);
    }
}

// ---- async handshake over real sockets (bonus) ----

TEST(AsyncTcp, HandshakeGarbageHello) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        // Drain the endpoint's hello first so close()
        // sends FIN, not RST (see raw_read_exact).
        EXPECT_TRUE(raw_read_exact(fd, 22, 3000ms));
        const std::vector<std::uint8_t> garbage(32, 0xab);
        EXPECT_TRUE(raw_send_all(fd, garbage));
        ::close(fd);
    });
    auto run = [](tcp_async_transport transport)
        -> parley::task<parley::error> {
        auto r = co_await parley::co_handshake<send_once>(
            std::move(transport));
        co_return r ? parley::error::ok : r.error();
    }(tcp_async_transport{pair.endpoint_fd});
    EXPECT_EQ(wait_task(std::move(run), "async garbage hello"),
              parley::error::protocol_mismatch);
    expect_peer_finished(peer);
}

TEST(AsyncTcp, HandshakeSilentPeerCancellation) {
    auto pair = loopback_pair();
    ASSERT_GE(pair.endpoint_fd, 0);
    parley::cancellation_source source;
    auto run = [](tcp_async_transport transport,
                  parley::cancellation_token token)
        -> parley::task<parley::error> {
        auto r = co_await parley::co_handshake<send_once>(
            std::move(transport), token);
        co_return r ? parley::error::ok : r.error();
    }(tcp_async_transport{pair.endpoint_fd}, source.token());
    auto fut = std::async(
        std::launch::async, [t = std::move(run)]() mutable {
            return parley::sync_wait(std::move(t));
        });
    auto peer = std::async(std::launch::async, [fd = pair.peer_fd] {
        std::this_thread::sleep_for(2500ms);
        ::close(fd);
    });
    std::this_thread::sleep_for(250ms);
    source.cancel();
    ASSERT_EQ(fut.wait_for(kBound), std::future_status::ready)
        << "cancelled handshake did not complete";
    EXPECT_EQ(fut.get(), parley::error::cancelled);
    expect_peer_finished(peer);
}
