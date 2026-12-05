// Deterministic chaos tests: parley async sessions
// over simulnetx TCP under seeded loss, reorder,
// jitter, node death, and cancellation.
//
// Every scenario runs the same shape: build a seeded
// network, establish one TCP connection, start two
// parley tasks over sim_tcp_transport endpoints, drive
// virtual time until both tasks finish or a deadline
// passes, then assert on results, virtual time, and
// the trace hash. The trace hash is FNV-1a over the
// simulnetx text trace; for a fixed seed and scenario
// it is identical across runs and compilers, so the
// pinned values below evidence that the seeded event
// sequence is unchanged. The determinism double-run
// assertions are the primary guard; the pinned hashes
// additionally detect silent changes in the event
// sequence.
//
// Endpoint types are named once at namespace scope via
// the chain machinery's successor traits, and every
// coroutine is a named function with explicit endpoint
// parameters. Generic coroutine lambdas and
// lambda-scope aliases are known MSVC weak spots in
// deep instantiations and are kept out of this TU.
#include <parley/async.hxx>

#include <chrono>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

#include "sim_harness.hxx"

namespace {

using namespace parley_sim;

struct outcome {
    bool ok = false;
    std::uint64_t hash = 0;
    std::int64_t virtual_ms = 0;
    std::size_t dropped = 0;
    std::size_t delivered = 0;
};

outcome finish_outcome(env& e, bool ok) {
    outcome o;
    o.ok = ok;
    o.hash = trace_hash(e.net);
    o.virtual_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(e.net.now())
            .count();
    o.dropped = static_cast<std::size_t>(e.net.dropped_count());
    o.delivered = static_cast<std::size_t>(e.net.delivered_count());
    return o;
}

// Extracts a finished task's result. An exception
// escaping the coroutine is a test failure and yields
// nullopt.
template <class T>
std::optional<T> take_result(parley::task<T>& task, const char* what) {
    try {
        return task.await_resume();
    } catch (const std::exception& ex) {
        ADD_FAILURE() << what << " threw: " << ex.what();
        return std::nullopt;
    }
}

// --- ping-pong protocol ------------------------------------

struct Loop {};
struct More {};
struct Stop {};
struct Ping {
    std::uint32_t n;
};
struct Pong {
    std::uint32_t n;
};

}  // namespace

template <>
struct parley::codec<Ping> : parley::struct_codec<Ping, &Ping::n> {};

template <>
struct parley::codec<Pong> : parley::struct_codec<Pong, &Pong::n> {};

namespace {

using ping_proto = parley::rec<
    Loop, parley::select<
              parley::branch<More, parley::seq<parley::send<Ping>,
                                               parley::recv<Pong>,
                                               parley::var<Loop>>>,
              parley::branch<Stop, parley::end>>>;

using ping_client_ep =
    parley::async_endpoint<ping_proto, sim_tcp_transport>;
using ping_server_ep =
    parley::async_endpoint<parley::dual_t<ping_proto>, sim_tcp_transport>;

using ping_server_more_ep =
    parley::detail::co_flow_branch_ep<ping_server_ep, More>;
using ping_server_stop_ep =
    parley::detail::co_flow_branch_ep<ping_server_ep, Stop>;
using ping_server_more_after_recv_ep =
    parley::detail::co_flow_next_ep<ping_server_more_ep>;
using ping_server_more_after_send_ep =
    parley::detail::co_flow_next_ep<ping_server_more_after_recv_ep>;

// The More branch continues the loop: after unfolding,
// its endpoint is the loop-entry endpoint.
static_assert(
    std::is_same_v<ping_server_more_after_send_ep, ping_server_ep>);

using ping_server_outcome =
    parley::loop_outcome<ping_server_ep, std::uint32_t>;

parley::task<parley::result<ping_server_more_after_send_ep>>
ping_server_reply(
    parley::received<Ping, ping_server_more_after_recv_ep> rec) {
    co_return co_await parley::co_flow(std::move(rec.next))
        .send(Pong{rec.msg.n * 10});
}

parley::task<parley::result<ping_server_outcome>> ping_server_on_more(
    ping_server_more_ep ep) {
    auto replied =
        co_await parley::co_flow(std::move(ep)).recv_then(ping_server_reply);
    if (!replied) co_return replied.error_info();
    co_return parley::again(std::move(replied).value());
}

parley::task<parley::result<ping_server_outcome>> ping_server_on_stop(
    ping_server_stop_ep) {
    co_return parley::done(std::uint32_t{0});
}

parley::task<parley::result<ping_server_outcome>> ping_server_loop_body(
    ping_server_ep ep) {
    co_return co_await parley::co_flow(std::move(ep)).match(
        parley::handler<More>(ping_server_on_more),
        parley::handler<Stop>(ping_server_on_stop));
}

parley::task<parley::result<std::uint32_t>> run_ping_server(
    ping_server_ep ep) {
    co_return co_await parley::co_loop(std::move(ep),
                                       ping_server_loop_body);
}

parley::task<parley::result<void>> run_ping_client(
    ping_client_ep ep, std::uint32_t rounds,
    std::vector<std::uint32_t>& pongs) {
    for (std::uint32_t i = 0; i < rounds; ++i) {
        auto pong = co_await parley::co_flow(std::move(ep))
                        .select(More{})
                        .send(Ping{i})
                        .recv();
        if (!pong) co_return pong.error_info();
        pongs.push_back(pong.value().msg.n);
        ep = std::move(pong).value().next;
    }
    auto stop = co_await parley::co_flow(std::move(ep)).select(Stop{});
    if (!stop) co_return stop.error_info();
    co_return parley::result<void>{};
}

outcome ping_pong_chaos(std::uint64_t seed) {
    env e(seed,
          simulnetx::link_config{.latency = 25ms,
                                 .jitter = 30ms,
                                 .loss_rate = 0.05,
                                 .dup_rate = 0.01,
                                 .reorder_rate = 0.20});
    auto sockets = connect_pair(e);
    EXPECT_TRUE(sockets.has_value()) << "ping_pong: connect";
    if (!sockets) return finish_outcome(e, false);

    std::vector<std::uint32_t> pongs;
    auto server = run_ping_server(
        ping_server_ep{sim_tcp_transport{std::move(sockets->second)}});
    auto client = run_ping_client(
        ping_client_ep{sim_tcp_transport{std::move(sockets->first)}},
        25, pongs);
    server.start();
    client.start();
    const bool done = drive_until(
        e.net, [&] { return server.done() && client.done(); },
        e.net.now() + 120s);
    EXPECT_TRUE(done) << "ping_pong: both tasks finish before deadline";
    if (!done) return finish_outcome(e, false);

    auto server_result = take_result(server, "ping_pong server");
    auto client_result = take_result(client, "ping_pong client");
    const bool ok = server_result && *server_result && client_result &&
                    *client_result;
    EXPECT_TRUE(ok) << "ping_pong: both results ok";
    bool values = pongs.size() == 25;
    for (std::uint32_t i = 0; values && i < 25; ++i) {
        values = pongs[i] == i * 10;
    }
    EXPECT_TRUE(values) << "ping_pong: pong values are ping*10 in order";
    return finish_outcome(e, ok && values);
}

TEST(AsyncSim, PingPongChaos) {
    const outcome o = ping_pong_chaos(42);
    ASSERT_TRUE(o.ok);
    EXPECT_EQ(o.hash, 0xec28e7f435a432bcull);
}

// --- file transfer protocol --------------------------------

struct Chunk {};
struct Finish {};
using blob = std::vector<std::uint8_t>;

using file_proto = parley::rec<
    Loop, parley::select<
              parley::branch<Chunk, parley::seq<parley::send<blob>,
                                                parley::var<Loop>>>,
              parley::branch<Finish, parley::send<std::uint32_t>>>>;

using file_sender_ep =
    parley::async_endpoint<file_proto, sim_tcp_transport>;
using file_receiver_ep =
    parley::async_endpoint<parley::dual_t<file_proto>, sim_tcp_transport>;

using file_receiver_chunk_ep =
    parley::detail::co_flow_branch_ep<file_receiver_ep, Chunk>;
using file_receiver_finish_ep =
    parley::detail::co_flow_branch_ep<file_receiver_ep, Finish>;
using file_receiver_chunk_after_recv_ep =
    parley::detail::co_flow_next_ep<file_receiver_chunk_ep>;
using file_receiver_finish_after_recv_ep =
    parley::detail::co_flow_next_ep<file_receiver_finish_ep>;

// The Chunk branch continues the loop: after unfolding,
// its endpoint is the loop-entry endpoint.
static_assert(
    std::is_same_v<file_receiver_chunk_after_recv_ep, file_receiver_ep>);

using file_receiver_outcome =
    parley::loop_outcome<file_receiver_ep, blob>;

std::uint32_t checksum(const blob& data) {
    std::uint32_t sum = 2166136261u;
    for (std::uint8_t b : data) {
        sum ^= b;
        sum *= 16777619u;
    }
    return sum;
}

blob make_payload(std::size_t size) {
    blob data(size);
    for (std::size_t i = 0; i < size; ++i) {
        data[i] = static_cast<std::uint8_t>((i * 131 + 7) & 0xff);
    }
    return data;
}

struct file_receiver_body {
    blob received;

    parley::result<file_receiver_chunk_after_recv_ep> append_chunk(
        parley::received<blob, file_receiver_chunk_after_recv_ep> chunk) {
        received.insert(received.end(), chunk.msg.begin(),
                        chunk.msg.end());
        return parley::result<file_receiver_chunk_after_recv_ep>(
            std::move(chunk.next));
    }

    parley::task<parley::result<file_receiver_outcome>> on_chunk(
        file_receiver_chunk_ep ep) {
        auto next = co_await parley::co_flow(std::move(ep))
                        .recv_then([this](parley::received<
                                          blob,
                                          file_receiver_chunk_after_recv_ep>
                                              chunk) {
                            return append_chunk(std::move(chunk));
                        });
        if (!next) co_return next.error_info();
        co_return parley::again(std::move(next).value());
    }

    parley::task<parley::result<file_receiver_outcome>> on_finish(
        file_receiver_finish_ep ep) {
        auto sum = co_await parley::co_flow(std::move(ep)).recv();
        if (!sum) co_return sum.error_info();
        if (sum.value().msg != checksum(received)) {
            co_return parley::error::decode_failed;
        }
        co_return parley::done(received);
    }

    parley::task<parley::result<file_receiver_outcome>> operator()(
        file_receiver_ep ep) {
        co_return co_await parley::co_flow(std::move(ep)).match(
            parley::handler<Chunk>(
                [this](file_receiver_chunk_ep branch) {
                    return on_chunk(std::move(branch));
                }),
            parley::handler<Finish>(
                [this](file_receiver_finish_ep branch) {
                    return on_finish(std::move(branch));
                }));
    }
};

parley::task<parley::result<blob>> run_file_receiver(
    file_receiver_ep ep) {
    co_return co_await parley::co_loop(std::move(ep),
                                       file_receiver_body{});
}

parley::task<parley::result<void>> run_file_sender(file_sender_ep ep,
                                                   blob data) {
    constexpr std::size_t kChunk = 8192;
    for (std::size_t at = 0; at < data.size(); at += kChunk) {
        const std::size_t n = std::min(kChunk, data.size() - at);
        auto sent = co_await parley::co_flow(std::move(ep))
                        .select(Chunk{})
                        .send(blob(data.begin() + at,
                                   data.begin() + at + n));
        if (!sent) co_return sent.error_info();
        ep = std::move(sent).value();
    }
    auto sent = co_await parley::co_flow(std::move(ep))
                    .select(Finish{})
                    .send(checksum(data));
    if (!sent) co_return sent.error_info();
    co_return parley::result<void>{};
}

outcome file_transfer_chaos(std::uint64_t seed) {
    env e(seed,
          simulnetx::link_config{.latency = 30ms,
                                 .jitter = 40ms,
                                 .loss_rate = 0.08,
                                 .dup_rate = 0.02,
                                 .reorder_rate = 0.25});
    auto sockets = connect_pair(e);
    EXPECT_TRUE(sockets.has_value()) << "file_transfer: connect";
    if (!sockets) return finish_outcome(e, false);

    const blob data = make_payload(256 * 1024);
    auto receiver = run_file_receiver(
        file_receiver_ep{sim_tcp_transport{std::move(sockets->second)}});
    auto sender = run_file_sender(
        file_sender_ep{sim_tcp_transport{std::move(sockets->first)}},
        data);
    receiver.start();
    sender.start();
    const bool done = drive_until(
        e.net, [&] { return receiver.done() && sender.done(); },
        e.net.now() + 300s);
    EXPECT_TRUE(done) << "file_transfer: both tasks finish before deadline";
    if (!done) return finish_outcome(e, false);

    auto received = take_result(receiver, "file_transfer receiver");
    auto sent = take_result(sender, "file_transfer sender");
    const bool ok = received && *received && sent && *sent;
    EXPECT_TRUE(ok) << "file_transfer: both results ok";
    const bool identical = ok && received->value() == data;
    EXPECT_TRUE(identical) << "file_transfer: payload byte-identical";
    outcome o = finish_outcome(e, identical);
    EXPECT_GT(o.dropped, 0u) << "file_transfer: chaos dropped segments";
    return o;
}

TEST(AsyncSim, FileTransferChaosDeterminism) {
    const outcome a = file_transfer_chaos(42);
    ASSERT_TRUE(a.ok);
    EXPECT_EQ(a.hash, 0xadde76ddd82e8e17ull);

    const outcome b = file_transfer_chaos(42);
    ASSERT_TRUE(b.ok);
    EXPECT_EQ(b.hash, a.hash)
        << "determinism: same seed, identical trace hash";
    EXPECT_EQ(b.virtual_ms, a.virtual_ms)
        << "determinism: same seed, identical virtual finish time";

    const outcome c = file_transfer_chaos(43);
    ASSERT_TRUE(c.ok);
    EXPECT_EQ(c.hash, 0xb73bb0ad22b5ebc9ull);
    EXPECT_NE(c.hash, a.hash)
        << "determinism: different seed, different trace hash";
    EXPECT_GT(a.dropped, 0u) << "determinism: chaos active in seed 42";
    EXPECT_GT(c.dropped, 0u) << "determinism: chaos active in seed 43";
}

// --- node death --------------------------------------------
//
// The receiver node crashes mid-transfer. The sender's
// pending write must fail with an error value once the
// TCP retransmission budget exhausts (bounded virtual
// time, no hang). The crashed receiver's pending read
// completes as closed, so its task also finishes with
// an error value.

outcome node_death(std::uint64_t seed) {
    env e(seed,
          simulnetx::link_config{.latency = 20ms,
                                 .jitter = 10ms,
                                 .loss_rate = 0.05,
                                 .reorder_rate = 0.10});
    auto sockets = connect_pair(e);
    EXPECT_TRUE(sockets.has_value()) << "node_death: connect";
    if (!sockets) return finish_outcome(e, false);

    const blob data = make_payload(256 * 1024);
    auto receiver = run_file_receiver(
        file_receiver_ep{sim_tcp_transport{std::move(sockets->second)}});
    auto sender = run_file_sender(
        file_sender_ep{sim_tcp_transport{std::move(sockets->first)}},
        data);
    receiver.start();
    sender.start();

    const auto crash_at = e.net.now() + 700ms;
    e.net.after(700ms, [&e] { e.net.crash(e.b.id()); });

    const bool done = drive_until(
        e.net, [&] { return receiver.done() && sender.done(); },
        e.net.now() + 60s);
    EXPECT_TRUE(done) << "node_death: both tasks finish (no hang)";
    if (!done) return finish_outcome(e, false);
    EXPECT_GT(e.net.now(), crash_at) << "node_death: finished after crash";
    EXPECT_LT(e.net.now(), crash_at + 20s)
        << "node_death: sender error within bounded virtual time";

    auto received = take_result(receiver, "node_death receiver");
    auto sent = take_result(sender, "node_death sender");
    const bool ok = received && sent;
    EXPECT_TRUE(ok && !*received)
        << "node_death: receiver result is an error";
    EXPECT_TRUE(ok && !*sent) << "node_death: sender result is an error";
    if (ok && !*sent) {
        EXPECT_EQ(sent->error(), parley::error::transport_error)
            << "node_death: sender error is transport_error";
    }
    if (ok && !*received) {
        const parley::error err = received->error();
        EXPECT_TRUE(err == parley::error::peer_closed ||
                    err == parley::error::truncated_frame ||
                    err == parley::error::transport_error)
            << "node_death: receiver error is closed/truncated/transport, "
               "got "
            << parley::to_string(err);
    }
    return finish_outcome(e, ok && !*received && !*sent);
}

TEST(AsyncSim, NodeDeath) {
    const outcome o = node_death(7);
    ASSERT_TRUE(o.ok);
    EXPECT_EQ(o.hash, 0xf9b70bad43b2d06aull);
}

// --- cancellation under latency ----------------------------
//
// The server delays its Pong by 2s of virtual time.
// The client cancels its pending co_recv at 1500ms
// into the receive: the operation returns
// error::cancelled at the cancel instant, the endpoint
// is consumed, and a further operation on it yields
// error::invalid_state.

struct cancel_observed {
    parley::error first = parley::error::ok;
    parley::error second = parley::error::ok;
    std::int64_t cancelled_at_ms = -1;
};

struct slow_server_body {
    simulnetx::network& net;

    parley::task<parley::result<std::uint32_t>> on_more(
        ping_server_more_ep ep) {
        auto ping = co_await parley::co_flow(std::move(ep)).recv();
        if (!ping) co_return ping.error_info();
        co_await sim_sleep{net, 2s};
        auto sent = co_await parley::co_flow(std::move(ping).value().next)
                        .send(Pong{ping.value().msg.n * 10});
        if (!sent) co_return sent.error_info();
        co_return std::uint32_t{1};
    }

    parley::task<parley::result<std::uint32_t>> on_stop(
        ping_server_stop_ep) {
        co_return std::uint32_t{0};
    }

    parley::task<parley::result<std::uint32_t>> run(ping_server_ep ep) {
        co_return co_await parley::co_flow(std::move(ep)).match(
            parley::handler<More>(
                [this](ping_server_more_ep branch) {
                    return on_more(std::move(branch));
                }),
            parley::handler<Stop>(
                [this](ping_server_stop_ep branch) {
                    return on_stop(std::move(branch));
                }));
    }
};

parley::task<parley::result<std::uint32_t>> run_slow_server(
    ping_server_ep ep, simulnetx::network& net) {
    slow_server_body body{net};
    co_return co_await body.run(std::move(ep));
}

parley::task<parley::result<void>> run_cancel_client(
    ping_client_ep ep, parley::cancellation_token token,
    simulnetx::network& net, cancel_observed& observed) {
    auto sent = co_await parley::co_flow(std::move(ep))
                    .select(More{})
                    .send(Ping{7});
    if (!sent) co_return sent.error_info();
    auto ep2 = std::move(sent).value();
    auto first = co_await std::move(ep2).co_recv(token);
    observed.first = first ? parley::error::ok : first.error();
    observed.cancelled_at_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(net.now())
            .count();
    auto second = co_await std::move(ep2).co_recv();
    observed.second = second ? parley::error::ok : second.error();
    co_return parley::result<void>{};
}

outcome cancellation(std::uint64_t seed) {
    env e(seed, simulnetx::link_config{.latency = 400ms});
    auto sockets = connect_pair(e);
    EXPECT_TRUE(sockets.has_value()) << "cancellation: connect";
    if (!sockets) return finish_outcome(e, false);

    parley::cancellation_source source;
    cancel_observed observed;
    auto server = run_slow_server(
        ping_server_ep{sim_tcp_transport{std::move(sockets->second)}},
        e.net);
    auto client = run_cancel_client(
        ping_client_ep{sim_tcp_transport{std::move(sockets->first)}},
        source.token(), e.net, observed);
    server.start();
    client.start();
    // Timeline (400ms one-way latency): handshake
    // completes at 1200ms, the Ping write completes at
    // 2800ms, the server's Pong would arrive at 4800ms.
    // Cancelling at 3000ms lands inside the pending
    // co_recv.
    const auto cancel_at = e.net.now() + 1800ms;
    e.net.after(1800ms, [&source] { source.cancel(); });

    const bool done = drive_until(
        e.net, [&] { return server.done() && client.done(); },
        e.net.now() + 60s);
    EXPECT_TRUE(done) << "cancellation: both tasks finish (no hang)";
    if (!done) return finish_outcome(e, false);

    auto client_result = take_result(client, "cancellation client");
    auto server_result = take_result(server, "cancellation server");
    EXPECT_TRUE(client_result && *client_result)
        << "cancellation: client task completes";
    EXPECT_EQ(observed.first, parley::error::cancelled)
        << "cancellation: pending co_recv returns cancelled";
    EXPECT_EQ(observed.second, parley::error::invalid_state)
        << "cancellation: consumed endpoint yields invalid_state";
    const std::int64_t cancel_ms =
        std::chrono::duration_cast<std::chrono::milliseconds>(cancel_at)
            .count();
    EXPECT_EQ(observed.cancelled_at_ms, cancel_ms)
        << "cancellation: completes at the cancel instant";
    return finish_outcome(
        e, observed.first == parley::error::cancelled &&
               observed.second == parley::error::invalid_state);
}

TEST(AsyncSim, CancellationUnderLatency) {
    const outcome o = cancellation(9);
    ASSERT_TRUE(o.ok);
    EXPECT_EQ(o.hash, 0xe28feece710aa1f8ull);
}

}  // namespace
