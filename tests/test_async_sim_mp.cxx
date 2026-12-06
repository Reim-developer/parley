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
    int server_gen = 0;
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


// --- mixed generations ----------------------------------
//
// Generation 2 refines the query/quit payloads to
// dedicated structs with the same field framing
// (wire-equivalent). Generation 3 adds a Ping
// branch (width evolution, served by negotiation).
// Generation X is unrelated (16-bit payloads).

struct SimPing {};

struct SimReq {
    std::uint32_t n;
};
struct SimBye {
    std::uint32_t n;
};

using sim_proto_v2 = parley::global<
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
                                                          SimReq>,
                                             parley::gmsg<SimServer,
                                                          SimLogger,
                                                          SimLog>,
                                             parley::gvar<SimLoop>>>,
                parley::gbranch<SimQuit,
                                parley::gseq<parley::gmsg<SimClient,
                                                          SimServer,
                                                          SimBye>,
                                             parley::gmsg<SimServer,
                                                          SimLogger,
                                                          SimLog>>>>>>>;

using sim_proto_v3 = parley::global<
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
                                                          SimLog>>>,
                parley::gbranch<SimPing,
                                parley::gseq<parley::gmsg<SimClient,
                                                          SimServer,
                                                          SimAuth>,
                                             parley::gmsg<SimServer,
                                                          SimLogger,
                                                          SimLog>,
                                             parley::gvar<SimLoop>>>>>>>;

using sim_proto_x = parley::global<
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
                                                          std::uint16_t>,
                                             parley::gmsg<SimServer,
                                                          SimLogger,
                                                          SimLog>,
                                             parley::gvar<SimLoop>>>,
                parley::gbranch<SimQuit,
                                parley::gseq<parley::gmsg<SimClient,
                                                          SimServer,
                                                          std::uint16_t>,
                                             parley::gmsg<SimServer,
                                                          SimLogger,
                                                          SimLog>>>>>>>;

using sim_client_v2_ep =
    parley::async_mp_endpoint<sim_proto_v2, SimClient, sim_mp_transport>;
using sim_server_v2_ep =
    parley::async_mp_endpoint<sim_proto_v2, SimServer, sim_mp_transport>;
using sim_logger_v2_ep =
    parley::async_mp_endpoint<sim_proto_v2, SimLogger, sim_mp_transport>;

using sim_client_v2_choice_ep =
    parley::detail::co_mp_flow_next_ep<
        parley::detail::co_mp_flow_next_ep<sim_client_v2_ep>>;

using sim_server_v2_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v2_ep>;
using sim_server_v2_choice_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v2_after_auth_ep>;
using sim_server_v2_query_ep =
    parley::detail::co_mp_flow_branch_ep<sim_server_v2_choice_ep,
                                         SimQuery>;
using sim_server_v2_quit_ep =
    parley::detail::co_mp_flow_branch_ep<sim_server_v2_choice_ep,
                                         SimQuit>;
using sim_server_v2_query_after_req_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v2_query_ep>;
using sim_server_v2_quit_after_req_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v2_quit_ep>;
using sim_server_v2_end_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v2_quit_after_req_ep>;

using sim_logger_v2_after_log_ep =
    parley::detail::co_mp_flow_next_ep<sim_logger_v2_ep>;
using sim_logger_v2_query_ep =
    parley::detail::co_mp_flow_branch_ep<sim_logger_v2_after_log_ep,
                                         SimQuery>;
using sim_logger_v2_quit_ep =
    parley::detail::co_mp_flow_branch_ep<sim_logger_v2_after_log_ep,
                                         SimQuit>;

using sim_server_v2_outcome =
    parley::loop_outcome<sim_server_v2_choice_ep, void>;
using sim_logger_v2_outcome =
    parley::loop_outcome<sim_logger_v2_ep, std::uint32_t>;

using sim_client_v3_ep =
    parley::async_mp_endpoint<sim_proto_v3, SimClient, sim_mp_transport>;
using sim_server_v3_ep =
    parley::async_mp_endpoint<sim_proto_v3, SimServer, sim_mp_transport>;
using sim_logger_v3_ep =
    parley::async_mp_endpoint<sim_proto_v3, SimLogger, sim_mp_transport>;

using sim_client_v3_choice_ep =
    parley::detail::co_mp_flow_next_ep<
        parley::detail::co_mp_flow_next_ep<sim_client_v3_ep>>;

using sim_server_v3_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v3_ep>;
using sim_server_v3_choice_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v3_after_auth_ep>;
using sim_server_v3_query_ep =
    parley::detail::co_mp_flow_branch_ep<sim_server_v3_choice_ep,
                                         SimQuery>;
using sim_server_v3_quit_ep =
    parley::detail::co_mp_flow_branch_ep<sim_server_v3_choice_ep,
                                         SimQuit>;
using sim_server_v3_ping_ep =
    parley::detail::co_mp_flow_branch_ep<sim_server_v3_choice_ep,
                                         SimPing>;
using sim_server_v3_query_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v3_query_ep>;
using sim_server_v3_quit_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v3_quit_ep>;
using sim_server_v3_ping_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v3_ping_ep>;
using sim_server_v3_end_ep =
    parley::detail::co_mp_flow_next_ep<sim_server_v3_quit_after_auth_ep>;

using sim_logger_v3_after_log_ep =
    parley::detail::co_mp_flow_next_ep<sim_logger_v3_ep>;
using sim_logger_v3_query_ep =
    parley::detail::co_mp_flow_branch_ep<sim_logger_v3_after_log_ep,
                                         SimQuery>;
using sim_logger_v3_quit_ep =
    parley::detail::co_mp_flow_branch_ep<sim_logger_v3_after_log_ep,
                                         SimQuit>;
using sim_logger_v3_ping_ep =
    parley::detail::co_mp_flow_branch_ep<sim_logger_v3_after_log_ep,
                                         SimPing>;

using sim_server_v3_outcome =
    parley::loop_outcome<sim_server_v3_choice_ep, void>;
using sim_logger_v3_outcome =
    parley::loop_outcome<sim_logger_v3_ep, std::uint32_t>;


}  // namespace

template <>
struct parley::payload_tag<SimAuth> : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<SimWelcome>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<SimLog> : parley::field_tags<std::uint32_t> {};
template <>
struct parley::codec<SimReq> : parley::struct_codec<SimReq, &SimReq::n> {};
template <>
struct parley::codec<SimBye> : parley::struct_codec<SimBye, &SimBye::n> {};
template <>
struct parley::payload_tag<SimReq> : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<SimBye> : parley::field_tags<std::uint32_t> {};
template <>
struct parley::label_id<SimQuery>
    : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<SimQuit>
    : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<SimPing>
    : std::integral_constant<std::uint64_t, 3> {};
template <>
struct parley::payload_subtype<SimReq, SimAuth> : std::true_type {};
template <>
struct parley::payload_subtype<SimAuth, SimReq> : std::true_type {};
template <>
struct parley::payload_subtype<SimBye, SimAuth> : std::true_type {};
template <>
struct parley::payload_subtype<SimAuth, SimBye> : std::true_type {};
template <>
struct parley::global_predecessor<sim_proto_v2> {
    using type = sim_proto;
};
template <>
struct parley::global_predecessor<sim_proto_v3> {
    using type = sim_proto;
};

namespace {

// --- generation 2 role tasks ----------------------------

parley::task<parley::result<sim_logger_v2_outcome>>
sim_logger_v2_on_query(sim_logger_v2_query_ep ep) {
    co_return parley::again(std::move(ep));
}

struct sim_logger_v2_body {
    std::uint32_t total = 0;

    parley::task<parley::result<sim_logger_v2_outcome>> operator()(
        sim_logger_v2_ep ep) {
        auto log = co_await parley::co_mp_flow(std::move(ep))
                       .recv_from(SimServer{});
        if (!log) co_return log.error_info();
        total += log.value().msg.id;
        co_return co_await parley::co_mp_flow(std::move(log).value().next)
            .match(parley::handler<SimQuery>(sim_logger_v2_on_query),
                   parley::handler<SimQuit>(
                       [this](sim_logger_v2_quit_ep)
                           -> parley::task<
                               parley::result<sim_logger_v2_outcome>> {
                           co_return parley::done(total);
                       }));
    }
};

parley::task<parley::result<std::uint32_t>> run_sim_logger_v2(
    sim_logger_v2_ep ep) {
    co_return co_await parley::co_loop(std::move(ep),
                                       sim_logger_v2_body{});
}

parley::task<parley::result<void>> run_sim_client_v2(
    sim_client_v2_ep ep, std::uint32_t rounds) {
    auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                        .send_to(SimServer{}, SimAuth{7})
                        .recv_from(SimServer{});
    if (!welcomed) co_return welcomed.error_info();
    if (welcomed.value().msg.id != 7) {
        co_return parley::error::decode_failed;
    }
    sim_client_v2_choice_ep current = std::move(welcomed).value().next;
    for (std::uint32_t i = 0; i < rounds; ++i) {
        auto queried = co_await parley::co_mp_flow(std::move(current))
                           .select(SimQuery{})
                           .send_to(SimServer{},
                                    SimReq{100 + i});
        if (!queried) co_return queried.error_info();
        current = std::move(queried).value();
    }
    auto done = co_await parley::co_mp_flow(std::move(current))
                    .select(SimQuit{})
                    .send_to(SimServer{}, SimBye{1});
    if (!done) co_return done.error_info();
    co_return parley::result<void>{};
}

// --- generation 3 role tasks ----------------------------

parley::task<parley::result<sim_server_v3_choice_ep>>
sim_server_v3_welcome(
    parley::received<SimAuth, sim_server_v3_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(SimClient{}, SimWelcome{rec.msg.id});
}

parley::task<parley::result<sim_server_v3_choice_ep>>
sim_server_v3_log_query(
    parley::received<SimAuth, sim_server_v3_query_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(SimLogger{}, SimLog{rec.msg.id});
}

parley::task<parley::result<sim_server_v3_end_ep>> sim_server_v3_log_quit(
    parley::received<SimAuth, sim_server_v3_quit_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(SimLogger{}, SimLog{rec.msg.id});
}

parley::task<parley::result<sim_server_v3_choice_ep>>
sim_server_v3_log_ping(
    parley::received<SimAuth, sim_server_v3_ping_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(SimLogger{}, SimLog{rec.msg.id});
}

parley::task<parley::result<sim_server_v3_outcome>>
sim_server_v3_on_query(sim_server_v3_query_ep ep) {
    auto logged = co_await parley::co_mp_flow(std::move(ep))
                      .recv_then(SimClient{}, sim_server_v3_log_query);
    if (!logged) co_return logged.error_info();
    co_return parley::again(std::move(logged).value());
}

parley::task<parley::result<sim_server_v3_outcome>>
sim_server_v3_on_quit(sim_server_v3_quit_ep ep) {
    auto logged = co_await parley::co_mp_flow(std::move(ep))
                      .recv_then(SimClient{}, sim_server_v3_log_quit);
    if (!logged) co_return logged.error_info();
    co_return parley::done();
}

parley::task<parley::result<sim_server_v3_outcome>>
sim_server_v3_on_ping(sim_server_v3_ping_ep ep) {
    auto logged = co_await parley::co_mp_flow(std::move(ep))
                      .recv_then(SimClient{}, sim_server_v3_log_ping);
    if (!logged) co_return logged.error_info();
    co_return parley::again(std::move(logged).value());
}

parley::task<parley::result<sim_server_v3_outcome>>
sim_server_v3_loop_body(sim_server_v3_choice_ep ep) {
    co_return co_await parley::co_mp_flow(std::move(ep)).match(
        parley::handler<SimQuery>(sim_server_v3_on_query),
        parley::handler<SimQuit>(sim_server_v3_on_quit),
        parley::handler<SimPing>(sim_server_v3_on_ping));
}

parley::task<parley::result<void>> run_sim_server_v3(
    sim_server_v3_ep ep) {
    auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                        .recv_then(SimClient{}, sim_server_v3_welcome);
    if (!welcomed) co_return welcomed.error_info();
    auto looped = co_await parley::co_loop(std::move(welcomed).value(),
                                           sim_server_v3_loop_body);
    if (!looped) co_return looped.error_info();
    co_return parley::result<void>{};
}

parley::task<parley::result<sim_logger_v3_outcome>>
sim_logger_v3_on_query(sim_logger_v3_query_ep ep) {
    co_return parley::again(std::move(ep));
}

parley::task<parley::result<sim_logger_v3_outcome>>
sim_logger_v3_on_ping(sim_logger_v3_ping_ep ep) {
    co_return parley::again(std::move(ep));
}

struct sim_logger_v3_body {
    std::uint32_t total = 0;

    parley::task<parley::result<sim_logger_v3_outcome>> operator()(
        sim_logger_v3_ep ep) {
        auto log = co_await parley::co_mp_flow(std::move(ep))
                       .recv_from(SimServer{});
        if (!log) co_return log.error_info();
        total += log.value().msg.id;
        co_return co_await parley::co_mp_flow(std::move(log).value().next)
            .match(parley::handler<SimQuery>(sim_logger_v3_on_query),
                   parley::handler<SimQuit>(
                       [this](sim_logger_v3_quit_ep)
                           -> parley::task<
                               parley::result<sim_logger_v3_outcome>> {
                           co_return parley::done(total);
                       }),
                   parley::handler<SimPing>(sim_logger_v3_on_ping));
    }
};

parley::task<parley::result<std::uint32_t>> run_sim_logger_v3(
    sim_logger_v3_ep ep) {
    co_return co_await parley::co_loop(std::move(ep),
                                       sim_logger_v3_body{});
}

parley::task<parley::result<void>> run_sim_client_v3(
    sim_client_v3_ep ep, std::uint32_t rounds) {
    auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                        .send_to(SimServer{}, SimAuth{7})
                        .recv_from(SimServer{});
    if (!welcomed) co_return welcomed.error_info();
    if (welcomed.value().msg.id != 7) {
        co_return parley::error::decode_failed;
    }
    sim_client_v3_choice_ep current = std::move(welcomed).value().next;
    auto pinged = co_await parley::co_mp_flow(std::move(current))
                      .select(SimPing{})
                      .send_to(SimServer{}, SimAuth{50});
    if (!pinged) co_return pinged.error_info();
    current = std::move(pinged).value();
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

// --- handshake task wrappers ----------------------------

parley::task<parley::result<void>> hs_sim_client(sim_mp_transport t,
                                                 std::uint32_t rounds) {
    auto ep = co_await parley::co_mp_handshake<sim_proto, SimClient>(
        std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_sim_client(std::move(ep).value(), rounds);
}

parley::task<parley::result<void>> hs_sim_server(sim_mp_transport t) {
    auto ep = co_await parley::co_mp_handshake<sim_proto, SimServer>(
        std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_sim_server(std::move(ep).value());
}

parley::task<parley::result<std::uint32_t>> hs_sim_logger(
    sim_mp_transport t) {
    auto ep = co_await parley::co_mp_handshake<sim_proto, SimLogger>(
        std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_sim_logger(std::move(ep).value());
}

parley::task<parley::result<void>> hs_sim_client_v2(sim_mp_transport t,
                                                    std::uint32_t rounds) {
    auto ep = co_await parley::co_mp_handshake<sim_proto_v2, SimClient>(
        std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_sim_client_v2(std::move(ep).value(), rounds);
}

parley::task<parley::result<std::uint32_t>> hs_sim_logger_v2(
    sim_mp_transport t) {
    auto ep = co_await parley::co_mp_handshake<sim_proto_v2, SimLogger>(
        std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_sim_logger_v2(std::move(ep).value());
}

parley::task<parley::result<void>> hs_sim_client_x(sim_mp_transport t) {
    auto ep = co_await parley::co_mp_handshake<sim_proto_x, SimClient>(
        std::move(t));
    if (!ep) co_return ep.error_info();
    co_return parley::result<void>{};
}

struct sim_negotiated_server_visitor {
    parley::task<parley::result<void>> operator()(sim_server_ep ep) {
        co_return co_await run_sim_server(std::move(ep));
    }
    parley::task<parley::result<void>> operator()(sim_server_v3_ep ep) {
        co_return co_await run_sim_server_v3(std::move(ep));
    }
};

parley::task<parley::result<int>> hs_sim_server_negotiated(
    sim_mp_transport t) {
    auto ep =
        co_await parley::co_mp_negotiated_handshake<sim_proto_v3,
                                                    SimServer>(
            std::move(t));
    if (!ep) co_return ep.error_info();
    const int gen =
        ep.value().generation() ==
                parley::negotiated_generation::current
            ? 3
            : 1;
    auto served = co_await std::move(ep).value().co_dispatch(
        sim_negotiated_server_visitor{});
    if (!served) co_return served.error_info();
    co_return gen;
}

struct sim_negotiated_client_visitor {
    std::uint32_t rounds = 0;
    parley::task<parley::result<void>> operator()(sim_client_ep ep) {
        co_return co_await run_sim_client(std::move(ep), rounds);
    }
    parley::task<parley::result<void>> operator()(sim_client_v3_ep ep) {
        co_return co_await run_sim_client_v3(std::move(ep), rounds);
    }
};

parley::task<parley::result<void>> hs_sim_client_negotiated(
    sim_mp_transport t, std::uint32_t rounds) {
    auto ep =
        co_await parley::co_mp_negotiated_handshake<sim_proto_v3,
                                                    SimClient>(
            std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await std::move(ep).value().co_dispatch(
        sim_negotiated_client_visitor{rounds});
}

struct sim_negotiated_logger_visitor {
    parley::task<parley::result<std::uint32_t>> operator()(
        sim_logger_ep ep) {
        co_return co_await run_sim_logger(std::move(ep));
    }
    parley::task<parley::result<std::uint32_t>> operator()(
        sim_logger_v3_ep ep) {
        co_return co_await run_sim_logger_v3(std::move(ep));
    }
};

parley::task<parley::result<std::uint32_t>> hs_sim_logger_negotiated(
    sim_mp_transport t) {
    auto ep =
        co_await parley::co_mp_negotiated_handshake<sim_proto_v3,
                                                    SimLogger>(
            std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await std::move(ep).value().co_dispatch(
        sim_negotiated_logger_visitor{});
}

// --- mixed-generation scenarios -------------------------

std::array<simulnetx::link_config, 3> chaos_links() {
    return {simulnetx::link_config{.latency = 15ms,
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
                                   .reorder_rate = 0.20}};
}

template <class ClientTask, class ServerTask, class LoggerTask>
sim_outcome run_mixed_scenario(mp_env& e, ClientTask& client,
                               ServerTask& server, LoggerTask& logger,
                               const char* name) {
    client.start();
    server.start();
    logger.start();
    const bool done = drive_until(
        e.net,
        [&] {
            return client.done() && server.done() && logger.done();
        },
        e.net.now() + 120s);
    EXPECT_TRUE(done) << name << ": all tasks finish (no hang)";
    if (!done) return finish_mp_outcome(e, false);
    auto client_r = take_result(client, name);
    auto server_r = take_result(server, name);
    auto logger_r = take_result(logger, name);
    const bool ok = client_r && server_r && logger_r;
    sim_outcome o = finish_mp_outcome(e, ok);
    if (ok) {
        o.client_error =
            *client_r ? parley::error::ok : client_r->error();
        o.server_error =
            *server_r ? parley::error::ok : server_r->error();
        o.logger_error =
            *logger_r ? parley::error::ok : logger_r->error();
        if (*logger_r) o.logger_total = logger_r->value();
        o.ok = static_cast<bool>(*client_r) &&
               static_cast<bool>(*server_r) &&
               static_cast<bool>(*logger_r);
    }
    return o;
}

sim_outcome mp_mixed_skew(std::uint64_t seed, std::uint32_t rounds) {
    const auto links = chaos_links();
    mp_env e(seed, links[0], links[1], links[2]);
    auto transports = connect_mesh(e);
    EXPECT_TRUE(transports.has_value()) << "mp_mixed_skew: mesh";
    if (!transports) return finish_mp_outcome(e, false);
    auto client = hs_sim_client_v2(std::move((*transports)[0]), rounds);
    auto server = hs_sim_server(std::move((*transports)[1]));
    auto logger = hs_sim_logger_v2(std::move((*transports)[2]));
    return run_mixed_scenario(e, client, server, logger, "mp_mixed_skew");
}

sim_outcome mp_negotiated(std::uint64_t seed, std::uint32_t rounds,
                          bool all_v3) {
    const auto links = chaos_links();
    mp_env e(seed, links[0], links[1], links[2]);
    auto transports = connect_mesh(e);
    EXPECT_TRUE(transports.has_value()) << "mp_negotiated: mesh";
    if (!transports) return finish_mp_outcome(e, false);
    auto server = hs_sim_server_negotiated(std::move((*transports)[1]));
    sim_outcome o;
    if (all_v3) {
        auto client =
            hs_sim_client_negotiated(std::move((*transports)[0]), rounds);
        auto logger =
            hs_sim_logger_negotiated(std::move((*transports)[2]));
        o = run_mixed_scenario(e, client, server, logger,
                               "mp_negotiated");
    } else {
        auto client = hs_sim_client(std::move((*transports)[0]), rounds);
        auto logger = hs_sim_logger(std::move((*transports)[2]));
        o = run_mixed_scenario(e, client, server, logger,
                               "mp_negotiated");
    }
    return o;
}

sim_outcome mp_incompatible(std::uint64_t seed) {
    const auto links = chaos_links();
    mp_env e(seed, links[0], links[1], links[2]);
    auto transports = connect_mesh(e);
    EXPECT_TRUE(transports.has_value()) << "mp_incompatible: mesh";
    if (!transports) return finish_mp_outcome(e, false);
    auto client = hs_sim_client_x(std::move((*transports)[0]));
    auto server = hs_sim_server(std::move((*transports)[1]));
    auto logger = hs_sim_logger(std::move((*transports)[2]));
    return run_mixed_scenario(e, client, server, logger,
                              "mp_incompatible");
}

TEST(AsyncSimMp, MixedSkewChaos) {
    const sim_outcome a = mp_mixed_skew(42, 6);
    ASSERT_TRUE(a.ok) << "mixed skew: session completes (client "
                      << parley::to_string(a.client_error) << ", server "
                      << parley::to_string(a.server_error) << ", logger "
                      << parley::to_string(a.logger_error) << ")";
    EXPECT_GT(a.dropped, 0u) << "mixed skew: loss active";
    // Same logger total as pure v1: shared-branch
    // traffic is byte-identical (query ids 100..105,
    // quit id 1).
    EXPECT_EQ(a.logger_total, 100u + 101u + 102u + 103u + 104u + 105u + 1u);
    const sim_outcome b = mp_mixed_skew(42, 6);
    ASSERT_TRUE(b.ok);
    EXPECT_EQ(a.hash, b.hash) << "mixed skew: deterministic";
    EXPECT_EQ(a.hash, 0x8e2de0e0b93705d0ull) << "mixed skew: pinned hash";
}

TEST(AsyncSimMp, NegotiatedPredecessorChaos) {
    const sim_outcome a = mp_negotiated(42, 6, false);
    ASSERT_TRUE(a.ok) << "negotiated predecessor: session completes";
    EXPECT_EQ(a.logger_total, 100u + 101u + 102u + 103u + 104u + 105u + 1u);
    const sim_outcome b = mp_negotiated(42, 6, false);
    ASSERT_TRUE(b.ok);
    EXPECT_EQ(a.hash, b.hash) << "negotiated predecessor: deterministic";
    EXPECT_EQ(a.hash, 0x8e2de0e0b93705d0ull)
        << "negotiated predecessor: pinned hash";
}

TEST(AsyncSimMp, NegotiatedCurrentChaos) {
    const sim_outcome a = mp_negotiated(42, 6, true);
    ASSERT_TRUE(a.ok) << "negotiated current: session completes";
    // Ping id 50 plus query ids 100..105 and quit id 1.
    EXPECT_EQ(a.logger_total,
              50u + 100u + 101u + 102u + 103u + 104u + 105u + 1u);
    const sim_outcome b = mp_negotiated(42, 6, true);
    ASSERT_TRUE(b.ok);
    EXPECT_EQ(a.hash, b.hash) << "negotiated current: deterministic";
    EXPECT_EQ(a.hash, 0x86cd9ebcb0256b14ull)
        << "negotiated current: pinned hash";
}

TEST(AsyncSimMp, IncompatibleMixRejected) {
    const sim_outcome o = mp_incompatible(42);
    EXPECT_FALSE(o.ok) << "incompatible: session rejected";
    EXPECT_EQ(o.client_error, parley::error::protocol_mismatch);
    EXPECT_EQ(o.server_error, parley::error::protocol_mismatch);
    EXPECT_NE(o.logger_error, parley::error::ok);
    EXPECT_EQ(o.logger_total, 0u) << "incompatible: no session bytes";
    EXPECT_EQ(o.hash, 0x3029344a1b205ca5ull)
        << "incompatible: pinned hash";
}

}  // namespace
