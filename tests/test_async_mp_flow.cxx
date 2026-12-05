// Async multiparty flow chains over projected
// endpoints.
#include <parley/async.hxx>

#include <cstdint>
#include <type_traits>
#include <utility>

#include <gtest/gtest.h>

namespace {

struct MpClient {};
struct MpServer {};
struct MpLogger {};
struct MpAuth {
    std::uint32_t id;
};
struct MpWelcome {
    std::uint32_t id;
};
struct MpLog {
    std::uint32_t id;
};
struct MpQuery {};
struct MpQuit {};
struct MpLoop {};

}  // namespace

template <>
struct parley::codec<MpAuth> : parley::struct_codec<MpAuth, &MpAuth::id> {};
template <>
struct parley::codec<MpWelcome>
    : parley::struct_codec<MpWelcome, &MpWelcome::id> {};
template <>
struct parley::codec<MpLog> : parley::struct_codec<MpLog, &MpLog::id> {};

namespace {

using mp_proto = parley::global<
    parley::roles<MpClient, MpServer, MpLogger>,
    parley::gseq<
        parley::gmsg<MpClient, MpServer, MpAuth>,
        parley::gmsg<MpServer, MpClient, MpWelcome>,
        parley::grec<
            MpLoop,
            parley::gchoice<
                MpClient,
                parley::gbranch<MpQuery,
                                parley::gseq<parley::gmsg<MpClient, MpServer,
                                                          MpAuth>,
                                             parley::gmsg<MpServer, MpLogger,
                                                          MpLog>,
                                             parley::gvar<MpLoop>>>,
                parley::gbranch<MpQuit,
                                parley::gseq<parley::gmsg<MpClient, MpServer,
                                                          MpAuth>,
                                             parley::gmsg<MpServer, MpLogger,
                                                          MpLog>>>>>>>;

// Endpoint types at each protocol state. Successor and
// branch types come from the same traits the chain
// machinery uses, so the aliases track the library's
// own state transitions. Naming them once at namespace
// scope keeps generic-lambda deduction and lambda-scope
// aliases out of the deepest instantiations in the
// suite (both are known MSVC weak spots).
using mp_client_ep = parley::async_mp_endpoint<mp_proto, MpClient>;
using mp_server_ep = parley::async_mp_endpoint<mp_proto, MpServer>;
using mp_logger_ep = parley::async_mp_endpoint<mp_proto, MpLogger>;

using mp_server_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<mp_server_ep>;
using mp_server_choice_ep =
    parley::detail::co_mp_flow_next_ep<mp_server_after_auth_ep>;
using mp_server_query_ep =
    parley::detail::co_mp_flow_branch_ep<mp_server_choice_ep, MpQuery>;
using mp_server_quit_ep =
    parley::detail::co_mp_flow_branch_ep<mp_server_choice_ep, MpQuit>;
using mp_server_query_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<mp_server_query_ep>;
using mp_server_quit_after_auth_ep =
    parley::detail::co_mp_flow_next_ep<mp_server_quit_ep>;
using mp_server_end_ep =
    parley::detail::co_mp_flow_next_ep<mp_server_quit_after_auth_ep>;

using mp_logger_after_log_ep =
    parley::detail::co_mp_flow_next_ep<mp_logger_ep>;
using mp_logger_query_ep =
    parley::detail::co_mp_flow_branch_ep<mp_logger_after_log_ep, MpQuery>;
using mp_logger_quit_ep =
    parley::detail::co_mp_flow_branch_ep<mp_logger_after_log_ep, MpQuit>;

// The MpQuery branch continues each loop: after
// unfolding, its endpoint is the loop-entry endpoint.
static_assert(std::is_same_v<mp_logger_query_ep, mp_logger_ep>);
static_assert(std::is_same_v<
              parley::detail::co_mp_flow_next_ep<
                  mp_server_query_after_auth_ep>,
              mp_server_choice_ep>);

using mp_server_outcome = parley::loop_outcome<mp_server_choice_ep, void>;
using mp_logger_outcome =
    parley::loop_outcome<mp_logger_ep, std::uint32_t>;

// Server: welcome the client, then loop over queries,
// logging each exchange to the logger.
parley::task<parley::result<mp_server_choice_ep>> mp_server_welcome(
    parley::received<MpAuth, mp_server_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(MpClient{}, MpWelcome{rec.msg.id});
}

parley::task<parley::result<mp_server_choice_ep>> mp_server_log_query(
    parley::received<MpAuth, mp_server_query_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(MpLogger{}, MpLog{rec.msg.id});
}

parley::task<parley::result<mp_server_end_ep>> mp_server_log_quit(
    parley::received<MpAuth, mp_server_quit_after_auth_ep> rec) {
    co_return co_await parley::co_mp_flow(std::move(rec.next))
        .send_to(MpLogger{}, MpLog{rec.msg.id});
}

parley::task<parley::result<mp_server_outcome>> mp_server_on_query(
    mp_server_query_ep ep) {
    auto logged = co_await parley::co_mp_flow(std::move(ep))
                      .recv_then(MpClient{}, mp_server_log_query);
    if (!logged) co_return logged.error_info();
    co_return parley::again(std::move(logged).value());
}

parley::task<parley::result<mp_server_outcome>> mp_server_on_quit(
    mp_server_quit_ep ep) {
    auto logged = co_await parley::co_mp_flow(std::move(ep))
                      .recv_then(MpClient{}, mp_server_log_quit);
    if (!logged) co_return logged.error_info();
    co_return parley::done();
}

parley::task<parley::result<mp_server_outcome>> mp_server_loop_body(
    mp_server_choice_ep ep) {
    co_return co_await parley::co_mp_flow(std::move(ep)).match(
        parley::handler<MpQuery>(mp_server_on_query),
        parley::handler<MpQuit>(mp_server_on_quit));
}

parley::task<parley::result<void>> run_mp_server(mp_server_ep ep) {
    auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                        .recv_then(MpClient{}, mp_server_welcome);
    if (!welcomed) co_return welcomed.error_info();
    auto looped = co_await parley::co_loop(std::move(welcomed).value(),
                                           mp_server_loop_body);
    if (!looped) co_return looped.error_info();
    co_return parley::result<void>{};
}

// Logger: accumulate log ids until the quit branch.
parley::task<parley::result<mp_logger_outcome>> mp_logger_on_query(
    mp_logger_query_ep ep) {
    co_return parley::again(std::move(ep));
}

struct mp_logger_body {
    std::uint32_t total = 0;

    parley::task<parley::result<mp_logger_outcome>> operator()(
        mp_logger_ep ep) {
        // The logger's projection receives the log
        // entry first, then learns from the offer
        // whether the loop continues.
        auto log = co_await parley::co_mp_flow(std::move(ep))
                       .recv_from(MpServer{});
        if (!log) co_return log.error_info();
        total += log.value().msg.id;
        co_return co_await parley::co_mp_flow(std::move(log).value().next)
            .match(parley::handler<MpQuery>(mp_logger_on_query),
                   parley::handler<MpQuit>(
                       [this](mp_logger_quit_ep)
                           -> parley::task<
                               parley::result<mp_logger_outcome>> {
                           co_return parley::done(total);
                       }));
    }
};

parley::task<parley::result<std::uint32_t>> run_mp_logger(
    mp_logger_ep ep) {
    co_return co_await parley::co_loop(std::move(ep), mp_logger_body{});
}

// Client: authenticate, run one query round, then quit.
parley::task<parley::result<void>> run_mp_client(mp_client_ep ep) {
    auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                        .send_to(MpServer{}, MpAuth{7})
                        .recv_from(MpServer{});
    if (!welcomed) co_return welcomed.error_info();
    if (welcomed.value().msg.id != 7) {
        co_return parley::error::decode_failed;
    }
    auto queried = co_await parley::co_mp_flow(
                       std::move(welcomed).value().next)
                       .select(MpQuery{})
                       .send_to(MpServer{}, MpAuth{42});
    if (!queried) co_return queried.error_info();
    auto done = co_await parley::co_mp_flow(std::move(queried).value())
                    .select(MpQuit{})
                    .send_to(MpServer{}, MpAuth{1});
    if (!done) co_return done.error_info();
    co_return parley::result<void>{};
}

// Awaits a task that was already started, so sync_wait
// can drive it to completion.
template <class T>
parley::task<parley::result<T>> await_started(
    parley::task<parley::result<T>> t) {
    co_return co_await std::move(t);
}

TEST(AsyncMpFlow, ChainExchange) {
    auto [client_ep, server_ep, logger_ep] =
        parley::make_async_mp_session<mp_proto>();

    auto server_task = run_mp_server(std::move(server_ep));
    server_task.start();

    auto logger_task = run_mp_logger(std::move(logger_ep));
    logger_task.start();

    auto client_result =
        parley::sync_wait(run_mp_client(std::move(client_ep)));
    ASSERT_TRUE(client_result)
        << parley::to_string(client_result.error());
    ASSERT_TRUE(server_task.done());
    auto server_result =
        parley::sync_wait(await_started(std::move(server_task)));
    ASSERT_TRUE(server_result)
        << parley::to_string(server_result.error());
    ASSERT_TRUE(logger_task.done());
    auto logger_result =
        parley::sync_wait(await_started(std::move(logger_task)));
    ASSERT_TRUE(logger_result)
        << parley::to_string(logger_result.error());
    EXPECT_EQ(logger_result.value(), 43u);
}

}  // namespace
