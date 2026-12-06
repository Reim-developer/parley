// Async multiparty endpoints over the in-memory async
// hub. Protocol mirrors tests/test_mp.cxx.
#include <parley/async.hxx>

#include <cstdint>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

struct Client {};
struct Server {};
struct Logger {};

struct Auth {
    std::uint32_t id;
};
struct Welcome {
    std::uint32_t id;
};
struct Query {};
struct Quit {};
struct Request {
    std::uint32_t n;
};
struct Response {
    std::uint32_t n;
};
struct Bye {
    std::uint32_t n;
};
struct LogEntry {
    std::uint32_t n;
};

struct Loop {};

using auth_log = parley::global<
    parley::roles<Client, Server, Logger>,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          Request>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>,
                                             parley::gmsg<Server, Client,
                                                          Response>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          Bye>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>>>>>>>;

// Generation 2: query/bye payloads refined to enums
// with the same underlying types as Request/Bye fields
// (wire-equivalent through the struct codec field).
enum class ReqKind : std::uint32_t { get = 1, put = 2, del = 3 };
enum class ByeCode : std::uint32_t { done = 3 };

using auth_log_v2 = parley::global<
    parley::roles<Client, Server, Logger>,
    parley::gseq<
        parley::gmsg<Client, Server, Auth>,
        parley::gmsg<Server, Client, Welcome>,
        parley::grec<
            Loop,
            parley::gchoice<
                Client,
                parley::gbranch<Query,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ReqKind>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>,
                                             parley::gmsg<Server, Client,
                                                          Response>,
                                             parley::gvar<Loop>>>,
                parley::gbranch<Quit,
                                parley::gseq<parley::gmsg<Client, Server,
                                                          ByeCode>,
                                             parley::gmsg<Server, Logger,
                                                          LogEntry>>>>>>>;

}  // namespace

namespace parley {
template <>
struct codec<Auth> : struct_codec<Auth, &Auth::id> {};
template <>
struct codec<Welcome> : struct_codec<Welcome, &Welcome::id> {};
template <>
struct codec<Request> : struct_codec<Request, &Request::n> {};
template <>
struct codec<Response> : struct_codec<Response, &Response::n> {};
template <>
struct codec<Bye> : struct_codec<Bye, &Bye::n> {};
template <>
struct codec<LogEntry> : struct_codec<LogEntry, &LogEntry::n> {};
// Request/Bye encode as their single uint32 field, so
// the enum refinements are wire-equivalent.
template <>
struct payload_subtype<ReqKind, Request> : std::true_type {};
template <>
struct payload_subtype<Request, ReqKind> : std::true_type {};
template <>
struct payload_subtype<ByeCode, Bye> : std::true_type {};
template <>
struct payload_subtype<Bye, ByeCode> : std::true_type {};
}  // namespace parley

namespace {

using client_ep = parley::async_mp_endpoint<auth_log, Client>;
using server_ep = parley::async_mp_endpoint<auth_log, Server>;
using logger_ep = parley::async_mp_endpoint<auth_log, Logger>;

parley::task<parley::result<int>> run_client(client_ep ep) {
    auto sent = co_await std::move(ep).co_send_to(Server{}, Auth{7});
    if (!sent) co_return sent.error_info();
    auto welcomed =
        co_await std::move(sent).value().co_recv_from(Server{});
    if (!welcomed) co_return welcomed.error_info();
    if (welcomed.value().msg.id != 7) {
        co_return parley::error::decode_failed;
    }
    int queries = 0;
    auto looped = co_await parley::co_loop(
        std::move(welcomed).value().next,
        [&queries](auto&& at_select)
            -> parley::task<parley::result<parley::loop_outcome<
                std::decay_t<decltype(at_select)>, int>>> {
            using ep_t = std::decay_t<decltype(at_select)>;
            if (queries == 3) {
                auto q = co_await std::move(at_select).co_select(Quit{});
                if (!q) co_return q.error_info();
                auto bye =
                    co_await std::move(q).value().co_send_to(Server{},
                                                             Bye{3});
                if (!bye) co_return bye.error_info();
                co_return parley::done(queries);
            }
            ++queries;
            auto q = co_await std::move(at_select).co_select(Query{});
            if (!q) co_return q.error_info();
            auto req = co_await std::move(q).value().co_send_to(
                Server{}, Request{static_cast<std::uint32_t>(queries)});
            if (!req) co_return req.error_info();
            auto resp =
                co_await std::move(req).value().co_recv_from(Server{});
            if (!resp) co_return resp.error_info();
            if (resp.value().msg.n !=
                static_cast<std::uint32_t>(queries)) {
                co_return parley::error::decode_failed;
            }
            co_return parley::again<ep_t>(std::move(resp).value().next);
        });
    if (!looped) co_return looped.error_info();
    co_return std::move(looped).value();
}

parley::task<parley::result<int>> run_server(server_ep ep) {
    auto auth = co_await std::move(ep).co_recv_from(Client{});
    if (!auth) co_return auth.error_info();
    auto welcomed = co_await std::move(auth)
                        .value()
                        .next.co_send_to(Client{},
                                         Welcome{auth.value().msg.id});
    if (!welcomed) co_return welcomed.error_info();
    int served = 0;
    auto looped = co_await parley::co_loop(
        std::move(welcomed).value(),
        parley::co_body<int>(
            [&served](auto&& ep)
                -> parley::task<parley::result<
                    parley::loop_outcome<std::decay_t<decltype(ep)>, int>>> {
                using ep_t = std::decay_t<decltype(ep)>;
                co_return co_await std::move(ep).co_match(
                    parley::overloaded{
                        parley::handler<Query>(
                            [&served](auto&& o)
                                -> parley::task<parley::result<
                                    parley::loop_outcome<ep_t, int>>> {
                                auto req = co_await std::move(o)
                                               .co_recv_from(Client{});
                                if (!req) co_return req.error_info();
                                ++served;
                                auto logged = co_await std::move(req)
                                                  .value()
                                                  .next.co_send_to(
                                                      Logger{},
                                                      LogEntry{req.value()
                                                                   .msg.n});
                                if (!logged) co_return logged.error_info();
                                auto resp = co_await std::move(logged)
                                                .value()
                                                .co_send_to(
                                                    Client{},
                                                    Response{req.value()
                                                                 .msg.n});
                                if (!resp) co_return resp.error_info();
                                co_return parley::again(
                                    std::move(resp).value());
                            }),
                        parley::handler<Quit>(
                            [&served](auto&& o)
                                -> parley::task<parley::result<
                                    parley::loop_outcome<ep_t, int>>> {
                                auto bye = co_await std::move(o)
                                               .co_recv_from(Client{});
                                if (!bye) co_return bye.error_info();
                                auto logged = co_await std::move(bye)
                                                  .value()
                                                  .next.co_send_to(
                                                      Logger{},
                                                      LogEntry{bye.value()
                                                                   .msg.n});
                                if (!logged) co_return logged.error_info();
                                co_return parley::done(served);
                            })});
            }));
    if (!looped) co_return looped.error_info();
    co_return std::move(looped).value();
}

parley::task<parley::result<std::vector<std::uint32_t>>> run_logger(
    logger_ep ep) {
    std::vector<std::uint32_t> entries;
    auto looped = co_await parley::co_loop(
        std::move(ep),
        [&entries](auto&& at_recv)
            -> parley::task<parley::result<parley::loop_outcome<
                std::decay_t<decltype(at_recv)>,
                std::vector<std::uint32_t>>>> {
            using ep_t = std::decay_t<decltype(at_recv)>;
            auto entry = co_await std::move(at_recv).co_recv_from(Server{});
            if (!entry) co_return entry.error_info();
            entries.push_back(entry.value().msg.n);
            co_return co_await std::move(entry).value().next.co_match(
                parley::overloaded{
                    parley::handler<Query>(
                        [](auto&& o)
                            -> parley::task<parley::result<
                                parley::loop_outcome<
                                    ep_t, std::vector<std::uint32_t>>>> {
                            co_return parley::again(std::move(o));
                        }),
                    parley::handler<Quit>(
                        [&entries](auto&&)
                            -> parley::task<parley::result<
                                parley::loop_outcome<
                                    ep_t, std::vector<std::uint32_t>>>> {
                            co_return parley::done(entries);
                        })});
        });
    if (!looped) co_return looped.error_info();
    co_return std::move(looped).value();
}

TEST(AsyncMp, AuthLogSession) {
    auto [client, server, logger] =
        parley::make_async_mp_session<auth_log>();
    auto server_task = run_server(std::move(server));
    auto logger_task = run_logger(std::move(logger));
    server_task.start();
    logger_task.start();
    auto client_result =
        parley::sync_wait(run_client(std::move(client)));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 3);
    ASSERT_TRUE(server_task.done());
    ASSERT_TRUE(logger_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<int>> t)
            -> parley::task<parley::result<int>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    ASSERT_TRUE(server_result) << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 3);
    auto logger_result = parley::sync_wait(
        [](parley::task<parley::result<std::vector<std::uint32_t>>> t)
            -> parley::task<parley::result<std::vector<std::uint32_t>>> {
            co_return co_await std::move(t);
        }(std::move(logger_task)));
    ASSERT_TRUE(logger_result) << parley::to_string(logger_result.error());
    EXPECT_EQ(logger_result.value(),
              (std::vector<std::uint32_t>{1, 2, 3, 3}));
}

TEST(AsyncMp, CoercedSession) {
    // A v2 client and logger coerced to auth_log at
    // session start run the v1 drivers unchanged.
    auto [client, server, logger] =
        parley::make_async_mp_session<auth_log_v2>();
    auto server_task =
        run_server(std::move(server).coerce<auth_log>());
    auto logger_task =
        run_logger(std::move(logger).coerce<auth_log>());
    server_task.start();
    logger_task.start();
    auto client_result = parley::sync_wait(
        run_client(std::move(client).coerce<auth_log>()));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 3);
    ASSERT_TRUE(server_task.done());
    ASSERT_TRUE(logger_task.done());
}

TEST(AsyncMp, CancelledReceive) {
    auto [client, server, logger] =
        parley::make_async_mp_session<auth_log>();
    (void)client;
    (void)logger;
    parley::cancellation_source source;
    source.cancel();
    auto run = [](server_ep ep, parley::cancellation_token token)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_recv_from(Client{}, token);
        co_return r ? parley::error::ok : r.error();
    }(std::move(server), source.token());
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::cancelled);
}

TEST(AsyncMp, DeadEndpointYieldsInvalidState) {
    auto [client, server, logger] =
        parley::make_async_mp_session<auth_log>();
    (void)server;
    (void)logger;
    client_ep moved = std::move(client);
    EXPECT_FALSE(client.alive());
    EXPECT_TRUE(moved.alive());
    auto run = [](client_ep ep) -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_send_to(Server{}, Auth{1});
        co_return r ? parley::error::ok : r.error();
    }(std::move(client));
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::invalid_state);
}

}  // namespace
