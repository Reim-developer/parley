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

TEST(AsyncMpFlow, ChainExchange) {
    auto [client_ep, server_ep, logger_ep] =
        parley::make_async_mp_session<mp_proto>();

    auto server_task = [](auto ep) -> parley::task<parley::result<void>> {
        auto welcomed = co_await parley::co_mp_flow(std::move(ep))
                            .recv_then(MpClient{}, [](auto rec) {
                                return parley::co_mp_flow(
                                           std::move(rec.next))
                                    .send_to(MpClient{},
                                             MpWelcome{rec.msg.id});
                            });
        if (!welcomed) co_return welcomed.error_info();
        using at_choice = std::decay_t<decltype(welcomed.value())>;
        auto looped = co_await parley::co_loop(
            std::move(welcomed).value(),
            [](at_choice e) -> parley::task<parley::result<
                               parley::loop_outcome<at_choice, void>>> {
                co_return co_await parley::co_mp_flow(std::move(e)).match(
                    parley::handler<MpQuery>(
                        [](auto query_ep) -> parley::task<parley::result<
                                             parley::loop_outcome<
                                                 at_choice, void>>> {
                            auto logged =
                                co_await parley::co_mp_flow(
                                    std::move(query_ep))
                                    .recv_then(MpClient{}, [](auto rec) {
                                        return parley::co_mp_flow(
                                                   std::move(rec.next))
                                            .send_to(MpLogger{},
                                                     MpLog{rec.msg.id});
                                    });
                            if (!logged) co_return logged.error_info();
                            co_return parley::again(
                                std::move(logged).value());
                        }),
                    parley::handler<MpQuit>(
                        [](auto quit_ep) -> parley::task<parley::result<
                                            parley::loop_outcome<
                                                at_choice, void>>> {
                            auto logged =
                                co_await parley::co_mp_flow(
                                    std::move(quit_ep))
                                    .recv_then(MpClient{}, [](auto rec) {
                                        return parley::co_mp_flow(
                                                   std::move(rec.next))
                                            .send_to(MpLogger{},
                                                     MpLog{rec.msg.id});
                                    });
                            if (!logged) co_return logged.error_info();
                            co_return parley::done();
                        }));
            });
        if (!looped) co_return looped.error_info();
        co_return parley::result<void>{};
    }(std::move(server_ep));
    server_task.start();

    auto logger_task =
        [](auto ep) -> parley::task<parley::result<std::uint32_t>> {
        using ep_t = std::decay_t<decltype(ep)>;
        std::uint32_t total = 0;
        auto looped = co_await parley::co_loop(
            std::move(ep),
            [&total](ep_t e) -> parley::task<parley::result<
                                parley::loop_outcome<ep_t, std::uint32_t>>> {
                // The logger's projection receives the log
                // entry first, then learns from the offer
                // whether the loop continues.
                auto log = co_await parley::co_mp_flow(std::move(e))
                               .recv_from(MpServer{});
                if (!log) co_return log.error_info();
                total += log.value().msg.id;
                co_return co_await parley::co_mp_flow(
                                      std::move(log).value().next)
                    .match(parley::handler<MpQuery>(
                               [](auto query_ep)
                                   -> parley::task<parley::result<
                                       parley::loop_outcome<
                                           ep_t, std::uint32_t>>> {
                                   co_return parley::again(
                                       std::move(query_ep));
                               }),
                           parley::handler<MpQuit>(
                               [&total](auto)
                                   -> parley::task<parley::result<
                                       parley::loop_outcome<
                                           ep_t, std::uint32_t>>> {
                                   co_return parley::done(total);
                               }));
            });
        if (!looped) co_return looped.error_info();
        co_return looped.value();
    }(std::move(logger_ep));
    logger_task.start();

    auto client_task = [](auto ep) -> parley::task<parley::result<void>> {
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
    }(std::move(client_ep));

    auto client_result = parley::sync_wait(std::move(client_task));
    ASSERT_TRUE(client_result)
        << parley::to_string(client_result.error());
    ASSERT_TRUE(server_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<void>> t)
            -> parley::task<parley::result<void>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    ASSERT_TRUE(server_result)
        << parley::to_string(server_result.error());
    ASSERT_TRUE(logger_task.done());
    auto logger_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(logger_task)));
    ASSERT_TRUE(logger_result)
        << parley::to_string(logger_result.error());
    EXPECT_EQ(logger_result.value(), 43u);
}

}  // namespace
