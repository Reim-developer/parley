// Deterministic multiparty chaos tests: a three-role
// parley session over a simulnetx TCP mesh under
// seeded per-link loss, reorder, and jitter, plus a
// node-death scenario. Trace hashes are FNV-1a over
// the simulnetx text trace, pinned per scenario; the
// determinism double-run assertions are the primary
// guard.
//
// Endpoint types are named once at namespace scope via
// the chain machinery's successor traits, and every
// coroutine is a named function with explicit endpoint
// parameters (MSVC discipline for deep instantiations).
#include <parley/async.hxx>

#include <chrono>
#include <cstdint>
#include <optional>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

#include "sim_harness.hxx"

namespace {

using namespace parley_sim;

struct SimClient {};
struct SimServer {};
struct SimLogger {};
struct SimLoop {};
struct SimQuery {};
struct SimQuit {};

struct SimAuth {
    std::uint32_t id;
};
struct SimWelcome {
    std::uint32_t id;
};
struct SimLog {
    std::uint32_t id;
};

}  // namespace

template <>
struct parley::codec<SimAuth> : parley::struct_codec<SimAuth, &SimAuth::id> {};

template <>
struct parley::codec<SimWelcome>
    : parley::struct_codec<SimWelcome, &SimWelcome::id> {};

template <>
struct parley::codec<SimLog> : parley::struct_codec<SimLog, &SimLog::id> {};

namespace {

using sim_proto = parley::global<
    parley::roles<SimClient, SimServer, SimLogger>,
    parley::gseq<
        parley::gmsg<SimClient, SimServer, SimAuth>,
        parley::gmsg<SimServer, SimClient, SimWelcome>,
        parley::grec<
            SimLoop,
            parley::gchoice<
                SimClient,
                parley::gbranch<SimQuery,
                                parley::gseq<parley::gmsg<SimClient,
                                                          SimServer,
                                                          SimAuth>,
                                             parley::gmsg<SimServer,
                                                          SimLogger,
                                                          SimLog>,
                                             parley::gvar<SimLoop>>>,
                parley::gbranch<SimQuit,
                                parley::gseq<parley::gmsg<SimClient,
                                                          SimServer,
                                                          SimAuth>,
                                             parley::gmsg<SimServer,
                                                          SimLogger,
                                                          SimLog>>>>>>>;

using sim_client_ep =
    parley::async_mp_endpoint<sim_proto, SimClient, sim_mp_transport>;
using sim_server_ep =
    parley::async_mp_endpoint<sim_proto, SimServer, sim_mp_transport>;
using sim_logger_ep =
    parley::async_mp_endpoint<sim_proto, SimLogger, sim_mp_transport>;

using sim_client_choice_ep =
    parley::detail::co_mp_flow_next_ep<
        parley::detail::co_mp_flow_next_ep<sim_client_ep>>;
using sim_client_query_ep =
    parley::detail::co_mp_flow_branch_ep<sim_client_choice_ep, SimQuery>;
using sim_client_after_query_ep =
    parley::detail::co_mp_flow_next_ep<sim_client_query_ep>;

using sim_server_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_ep>;
using sim_server_choice_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_after_auth_ep>;
using sim_server_query_ep =
    parley::detail::co_mp_flow_branch_ep<sim_server_choice_ep, SimQuery>;
using sim_server_quit_ep =
    parley::detail::co_mp_flow_branch_ep<sim_server_choice_ep, SimQuit>;
using sim_server_query_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_query_ep>;
using sim_server_quit_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_quit_ep>;
using sim_server_end_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_quit_after_auth_ep>;

using sim_logger_after_log_ep =
    parley::detail::co_mp_flow_next_ep<sim_logger_ep>;
using sim_logger_query_ep =
    parley::detail::co_mp_flow_branch_ep<sim_logger_after_log_ep,
                                         SimQuery>;
using sim_logger_quit_ep =
    parley::detail::co_mp_flow_branch_ep<sim_logger_after_log_ep,
                                         SimQuit>;

static_assert(std::is_same_v<sim_client_after_query_ep,
                             sim_client_choice_ep>);
static_assert(std::is_same_v<sim_logger_query_ep, sim_logger_ep>);
static_assert(std::is_same_v<
              parley::detail::co_mp_flow_next_ep<
                  sim_server_query_after_auth_ep>,
              sim_server_choice_ep>);

using sim_server_outcome =
    parley::loop_outcome<sim_server_choice_ep, void>;
using sim_logger_outcome =
    parley::loop_outcome<sim_logger_ep, std::uint32_t>;

struct sim_outcome {
    bool ok = false;
    std::uint64_t hash = 0;
    std::size_t dropped = 0;
    parley::error client_error = parley::error::ok;
    parley::error server_error = parley::error::ok;
    parley::error logger_error = parley::error::ok;
    std::uint32_t logger_total = 0;
};

sim_outcome finish_mp_outcome(mp_env& e, bool ok) {
    sim_outcome o;
    o.ok = ok;
    o.hash = trace_hash(e.net);
    o.dropped = static_cast<std::size_t>(e.net.dropped_count());
    return o;
}

template <class T>
std::optional<T> take_result(parley::task<T>& task, const char* what) {
    try {
        return task.await_resume();
    } catch (const std::exception& ex) {
        ADD_FAILURE() << what << " threw: " << ex.what();
        return std::nullopt;
    }
}

// --- role tasks -----------------------------------------

parley::task<parley::result<sim_server_choice_ep>> sim_server_welcome(
    parley::received<SimAuth, sim_server_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(SimClient{}, SimWelcome{rec.msg.id});
}

parley::task<parley::result<sim_server_choice_ep>> sim_server_log_query(
    parley::received<SimAuth, sim_server_query_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(SimLogger{}, SimLog{rec.msg.id});
}

parley::task<parley::result<sim_server_end_ep>> sim_server_log_quit(
    parley::received<SimAuth, sim_server_quit_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(SimLogger{}, SimLog{rec.msg.id});
}

parley::task<parley::result<sim_server_outcome>> sim_server_on_query(
    sim_server_query_ep ep) {
    auto logged = co_await parley::co_mp_flow(std::move(ep))
                      .recv_then(SimClient{}, sim_server_log_query);
    if (!logged) co_return logged.error_info();
    co_return parley::again(std::move(logged).value());
}

parley::task<parley::result<sim_server_outcome>> sim_server_on_quit(
    sim_server_quit_ep ep) {
    auto logged = co_await parley::co_mp_flow(std::move(ep))
                      .recv_then(SimClient{}, sim_server_log_quit);
    if (!logged) co_return logged.error_info();
    co_return parley::done();
}

parley::task<parley::result<sim_server_outcome>> sim_server_loop_body(
    sim_server_choice_ep ep) {
    co_return co_await parley::co_mp_flow(std::move(ep)).match(
        parley::handler<SimQuery>(sim_server_on_query),
        parley::handler<SimQuit>(sim_server_on_quit));
}

parley::task<parley::result<void>> run_sim_server(sim_server_ep ep) {
    auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                        .recv_then(SimClient{}, sim_server_welcome);
    if (!welcomed) co_return welcomed.error_info();
    auto looped = co_await parley::co_loop(std::move(welcomed).value(),
                                           sim_server_loop_body);
    if (!looped) co_return looped.error_info();
    co_return parley::result<void>{};
}

parley::task<parley::result<sim_logger_outcome>> sim_logger_on_query(
    sim_logger_query_ep ep) {
    co_return parley::again(std::move(ep));
}

struct sim_logger_body {
    std::uint32_t total = 0;

    parley::task<parley::result<sim_logger_outcome>> operator()(
        sim_logger_ep ep) {
        auto log = co_await parley::co_mp_flow(std::move(ep))
                       .recv_from(SimServer{});
        if (!log) co_return log.error_info();
        total += log.value().msg.id;
        co_return co_await parley::co_mp_flow(std::move(log).value().next)
            .match(parley::handler<SimQuery>(sim_logger_on_query),
                   parley::handler<SimQuit>(
                       [this](sim_logger_quit_ep)
                           -> parley::task<
                               parley::result<sim_logger_outcome>> {
                           co_return parley::done(total);
                       }));
    }
};

parley::task<parley::result<std::uint32_t>> run_sim_logger(
    sim_logger_ep ep) {
    co_return co_await parley::co_loop(std::move(ep), sim_logger_body{});
}

parley::task<parley::result<void>> run_sim_client(sim_client_ep ep,
                                                  std::uint32_t rounds) {
    auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                        .send_to(SimServer{}, SimAuth{7})
                        .recv_from(SimServer{});
    if (!welcomed) co_return welcomed.error_info();
    if (welcomed.value().msg.id != 7) {
        co_return parley::error::decode_failed;
    }
    sim_client_choice_ep current = std::move(welcomed).value().next;
    for (std::uint32_t i = 0; i < rounds; ++i) {
        auto queried = co_await parley::co_mp_flow(std::move(current))
                           .select(SimQuery{})
                           .send_to(SimServer{}, SimAuth{100 + i});
        if (!queried) co_return queried.error_info();
        current = std::move(queried).value();
    }
    auto done = co_await parley::co_mp_flow(std::move(current))
                    .select(SimQuit{})
                    .send_to(SimServer{}, SimAuth{1});
    if (!done) co_return done.error_info();
    co_return parley::result<void>{};
}

// --- scenarios ------------------------------------------

sim_outcome mp_chaos(std::uint64_t seed, std::uint32_t rounds) {
    mp_env e(seed,
             simulnetx::link_config{.latency = 15ms,
                                    .jitter = 8ms,
                                    .loss_rate = 0.08,
                                    .reorder_rate = 0.15},
             simulnetx::link_config{.latency = 25ms,
                                    .jitter = 5ms,
                                    .loss_rate = 0.03,
                                    .reorder_rate = 0.05},
             simulnetx::link_config{.latency = 10ms,
                                    .jitter = 12ms,
                                    .loss_rate = 0.12,
                                    .reorder_rate = 0.20});
    auto transports = connect_mesh(e);
    EXPECT_TRUE(transports.has_value()) << "mp_chaos: mesh";
    if (!transports) return finish_mp_outcome(e, false);

    auto client = run_sim_client(
        sim_client_ep{std::move((*transports)[0])}, rounds);
    auto server = run_sim_server(
        sim_server_ep{std::move((*transports)[1])});
    auto logger = run_sim_logger(
        sim_logger_ep{std::move((*transports)[2])});
    client.start();
    server.start();
    logger.start();

    const bool done = drive_until(
        e.net,
        [&] {
            return client.done() && server.done() && logger.done();
        },
        e.net.now() + 120s);
    EXPECT_TRUE(done) << "mp_chaos: all tasks finish (no hang)";
    if (!done) return finish_mp_outcome(e, false);

    auto client_r = take_result(client, "mp_chaos client");
    auto server_r = take_result(server, "mp_chaos server");
    auto logger_r = take_result(logger, "mp_chaos logger");
    const bool ok = client_r && server_r && logger_r;
    EXPECT_TRUE(ok && *client_r) << "mp_chaos: client ok";
    EXPECT_TRUE(ok && *server_r) << "mp_chaos: server ok";
    EXPECT_TRUE(ok && *logger_r) << "mp_chaos: logger ok";
    sim_outcome o = finish_mp_outcome(
        e, ok && *client_r && *server_r && *logger_r);
    if (ok && *logger_r) o.logger_total = logger_r->value();
    return o;
}

TEST(AsyncSimMp, ChaosDeterminism) {
    const sim_outcome a = mp_chaos(42, 6);
    ASSERT_TRUE(a.ok);
    EXPECT_GT(a.dropped, 0u) << "mp chaos: loss active";
    // Logger total: query ids 100..105 plus quit id 1.
    EXPECT_EQ(a.logger_total, 100u + 101u + 102u + 103u + 104u + 105u + 1u);
    const sim_outcome b = mp_chaos(42, 6);
    ASSERT_TRUE(b.ok);
    EXPECT_EQ(a.hash, b.hash)
        << "mp chaos: same seed, same trace hash";
    EXPECT_EQ(a.hash, 0x5b167fd4ec4c6123ull) << "mp chaos: pinned hash";
    const sim_outcome c = mp_chaos(43, 6);
    ASSERT_TRUE(c.ok);
    EXPECT_NE(c.hash, a.hash)
        << "mp chaos: different seed, different trace hash";
}

// The logger node crashes mid-session. The server's
// next send_to the logger must fail with an error
// value in bounded virtual time; the client and
// server tasks must finish, not hang. The crashed
// logger's own task observes its pending read as
// closed and finishes with an error.
sim_outcome mp_node_death(std::uint64_t seed) {
    mp_env e(seed,
             simulnetx::link_config{.latency = 15ms,
                                    .jitter = 5ms,
                                    .loss_rate = 0.02,
                                    .reorder_rate = 0.05},
             simulnetx::link_config{.latency = 20ms,
                                    .jitter = 5ms,
                                    .loss_rate = 0.02,
                                    .reorder_rate = 0.05},
             simulnetx::link_config{.latency = 10ms,
                                    .jitter = 5ms,
                                    .loss_rate = 0.02,
                                    .reorder_rate = 0.05});
    auto transports = connect_mesh(e);
    EXPECT_TRUE(transports.has_value()) << "mp_node_death: mesh";
    if (!transports) return finish_mp_outcome(e, false);

    auto client = run_sim_client(
        sim_client_ep{std::move((*transports)[0])}, 40);
    auto server = run_sim_server(
        sim_server_ep{std::move((*transports)[1])});
    auto logger = run_sim_logger(
        sim_logger_ep{std::move((*transports)[2])});
    client.start();
    server.start();
    logger.start();

    const auto crash_at = e.net.now() + 900ms;
    e.net.after(900ms, [&e] { e.net.crash(e.c.id()); });

    const bool done = drive_until(
        e.net,
        [&] {
            return client.done() && server.done() && logger.done();
        },
        e.net.now() + 120s);
    EXPECT_TRUE(done) << "mp_node_death: all tasks finish (no hang)";
    if (!done) return finish_mp_outcome(e, false);
    EXPECT_LT(e.net.now(), crash_at + 60s)
        << "mp_node_death: errors within bounded virtual time";

    auto client_r = take_result(client, "mp_node_death client");
    auto server_r = take_result(server, "mp_node_death server");
    auto logger_r = take_result(logger, "mp_node_death logger");
    const bool ok = client_r && server_r && logger_r;
    sim_outcome o = finish_mp_outcome(e, ok);
    if (ok) {
        o.client_error =
            *client_r ? parley::error::ok : client_r->error();
        o.server_error =
            *server_r ? parley::error::ok : server_r->error();
        o.logger_error =
            *logger_r ? parley::error::ok : logger_r->error();
    }
    EXPECT_TRUE(ok && !*server_r)
        << "mp_node_death: server result is an error";
    EXPECT_TRUE(ok && !*logger_r)
        << "mp_node_death: logger result is an error";
    if (ok && !*server_r) {
        const parley::error err = server_r->error();
        EXPECT_TRUE(err == parley::error::transport_error ||
                    err == parley::error::peer_closed)
            << "mp_node_death: server error is transport/closed, got "
            << parley::to_string(err);
    }
    o.ok = ok && !*server_r && !*logger_r;
    return o;
}

TEST(AsyncSimMp, NodeDeath) {
    const sim_outcome o = mp_node_death(7);
    ASSERT_TRUE(o.ok);
    EXPECT_EQ(o.hash, 0x4825668d5eea8ceaull)
        << "mp_node_death: pinned hash";
}

}  // namespace
