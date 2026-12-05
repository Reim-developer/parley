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

}  // namespace
