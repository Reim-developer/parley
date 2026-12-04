#include <parley/mp_endpoint.hxx>

#include <gtest/gtest.h>

#include <cstdint>
#include <thread>
#include <utility>
#include <vector>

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
}  // namespace parley

namespace {

using client_ep = parley::mp_endpoint<auth_log, Client>;
using server_ep = parley::mp_endpoint<auth_log, Server>;
using logger_ep = parley::mp_endpoint<auth_log, Logger>;

parley::result<int> run_client(client_ep ep) {
    auto sent = std::move(ep).template send_to<Server>(Auth{7});
    if (!sent) return sent.error_info();
    auto welcomed = std::move(sent).value().template recv_from<Server>();
    if (!welcomed) return welcomed.error_info();
    if (welcomed.value().msg.id != 7) return parley::error::decode_failed;
    int queries = 0;
    auto looped = parley::loop(
        std::move(welcomed).value().next,
        [&queries](auto&& at_select)
            -> parley::result<
                parley::loop_outcome<std::decay_t<decltype(at_select)>,
                                     int>> {
            using ep_t = std::decay_t<decltype(at_select)>;
            if (queries == 3) {
                auto q = std::move(at_select).template select<Quit>();
                if (!q) return q.error_info();
                auto bye = std::move(q).value().template send_to<Server>(Bye{3});
                if (!bye) return bye.error_info();
                return parley::done(queries);
            }
            ++queries;
            auto q = std::move(at_select).template select<Query>();
            if (!q) return q.error_info();
            auto req = std::move(q).value().template send_to<Server>(
                Request{static_cast<std::uint32_t>(queries)});
            if (!req) return req.error_info();
            auto resp = std::move(req).value().template recv_from<Server>();
            if (!resp) return resp.error_info();
            if (resp.value().msg.n != static_cast<std::uint32_t>(queries)) {
                return parley::error::decode_failed;
            }
            return parley::again<ep_t>(std::move(resp).value().next);
        });
    if (!looped) return looped.error_info();
    return std::move(looped).value();
}

parley::result<int> run_server(server_ep ep) {
    auto auth = std::move(ep).template recv_from<Client>();
    if (!auth) return auth.error_info();
    auto welcomed = std::move(auth).value().next.template send_to<Client>(
        Welcome{auth.value().msg.id});
    if (!welcomed) return welcomed.error_info();
    int served = 0;
    auto looped = parley::loop(
        std::move(welcomed).value(),
        [&served](auto&& at_offer)
            -> parley::result<
                parley::loop_outcome<std::decay_t<decltype(at_offer)>,
                                     int>> {
            using ep_t = std::decay_t<decltype(at_offer)>;
            return std::move(at_offer).match(
                parley::handler<Query>([&](auto&& ep)
                                           -> parley::result<
                                               parley::loop_outcome<ep_t,
                                                                    int>> {
                    auto req = std::move(ep)
                                   .template recv_from<Client>();
                    if (!req) return req.error_info();
                    ++served;
                    auto logged = std::move(req)
                                      .value()
                                      .next.template send_to<Logger>(
                                          LogEntry{req.value().msg.n});
                    if (!logged) return logged.error_info();
                    auto resp = std::move(logged)
                                    .value()
                                    .template send_to<Client>(
                                        Response{req.value().msg.n});
                    if (!resp) return resp.error_info();
                    return parley::again<ep_t>(std::move(resp).value());
                }),
                parley::handler<Quit>([&](auto&& ep)
                                          -> parley::result<
                                              parley::loop_outcome<ep_t,
                                                                   int>> {
                    auto bye = std::move(ep)
                                   .template recv_from<Client>();
                    if (!bye) return bye.error_info();
                    auto logged = std::move(bye)
                                      .value()
                                      .next.template send_to<Logger>(
                                          LogEntry{bye.value().msg.n});
                    if (!logged) return logged.error_info();
                    return parley::done(served);
                }));
        });
    if (!looped) return looped.error_info();
    return std::move(looped).value();
}

parley::result<int> run_logger(logger_ep ep) {
    int entries = 0;
    auto looped = parley::loop(
        std::move(ep),
        [&entries](auto&& at_recv)
            -> parley::result<
                parley::loop_outcome<std::decay_t<decltype(at_recv)>,
                                     int>> {
            using ep_t = std::decay_t<decltype(at_recv)>;
            auto entry = std::move(at_recv).template recv_from<Server>();
            if (!entry) return entry.error_info();
            ++entries;
            return std::move(entry).value().next.match(
                parley::handler<Query>(
                    [&](auto&& ep)
                        -> parley::result<
                            parley::loop_outcome<ep_t, int>> {
                        return parley::again<ep_t>(
                            std::move(ep));
                    }),
                parley::handler<Quit>(
                    [&](auto&&)
                        -> parley::result<
                            parley::loop_outcome<ep_t, int>> {
                        return parley::done(entries);
                    }));
        });
    if (!looped) return looped.error_info();
    return std::move(looped).value();
}

}  // namespace

TEST(MpSession, ThreePartyAuthLog) {
    auto session = parley::make_mp_session<auth_log>();
    parley::result<int> client_r = parley::error::invalid_state;
    parley::result<int> server_r = parley::error::invalid_state;
    parley::result<int> logger_r = parley::error::invalid_state;
    std::thread t_client([&] {
        client_r = run_client(std::move(std::get<0>(session)));
    });
    std::thread t_server([&] {
        server_r = run_server(std::move(std::get<1>(session)));
    });
    std::thread t_logger([&] {
        logger_r = run_logger(std::move(std::get<2>(session)));
    });
    t_client.join();
    t_server.join();
    t_logger.join();
    ASSERT_TRUE(client_r) << parley::to_string(client_r.error());
    ASSERT_TRUE(server_r) << parley::to_string(server_r.error());
    ASSERT_TRUE(logger_r) << parley::to_string(logger_r.error());
    EXPECT_EQ(client_r.value(), 3);
    EXPECT_EQ(server_r.value(), 3);
    EXPECT_EQ(logger_r.value(), 4);  // 3 queries + quit
}

TEST(MpHub, ChannelsArePairwise) {
    parley::mp_memory_hub hub(3);
    auto c0 = hub.channel(0);
    auto c1 = hub.channel(1);
    auto c2 = hub.channel(2);
    c1.set_blocking(false);
    c2.set_blocking(false);
    const std::uint8_t msg[] = {1, 2, 3};
    ASSERT_TRUE(c0.send_to(1, msg, 3));
    std::uint8_t buf[3] = {};
    auto got = c1.recv_from(0, buf, 3);
    ASSERT_EQ(got.status, parley::recv_status::bytes);
    EXPECT_EQ(got.bytes, 3u);
    EXPECT_EQ(buf[2], 3);
    // Nothing was sent to role 2.
    auto none = c2.recv_from(0, buf, 3);
    EXPECT_EQ(none.status, parley::recv_status::would_block);
    // Closed peer reports closed once drained.
    c0.close();
    auto closed = c1.recv_from(0, buf, 3);
    EXPECT_EQ(closed.status, parley::recv_status::closed);
}

// Scripted multiparty transport for hostile-peer tests.
struct scripted_mp {
    std::vector<std::uint8_t> inbox;
    std::size_t pos = 0;
    int would_blocks = 0;
    std::size_t fail_send_role = static_cast<std::size_t>(-1);
    std::vector<std::pair<std::size_t, std::vector<std::uint8_t>>> sent;

    bool send_to(std::size_t role, const std::uint8_t* data,
                 std::size_t size) {
        if (role == fail_send_role) return false;
        sent.emplace_back(role, std::vector<std::uint8_t>(data, data + size));
        return true;
    }

    parley::recv_outcome recv_from(std::size_t, std::uint8_t* data,
                                   std::size_t size) {
        if (would_blocks > 0) {
            --would_blocks;
            return {parley::recv_status::would_block, 0};
        }
        if (pos >= inbox.size()) return {parley::recv_status::closed, 0};
        std::size_t n = std::min(size, inbox.size() - pos);
        std::memcpy(data, inbox.data() + pos, n);
        pos += n;
        return {parley::recv_status::bytes, n};
    }
};

using scripted_server = parley::mp_endpoint<auth_log, Server, scripted_mp>;

std::vector<std::uint8_t> frame_of(std::vector<std::uint8_t> payload) {
    std::vector<std::uint8_t> out(4);
    parley::detail::store_le32(out.data(),
                               static_cast<std::uint32_t>(payload.size()));
    out.insert(out.end(), payload.begin(), payload.end());
    return out;
}

TEST(MpHostile, BranchIndexOutOfRange) {
    scripted_mp t;
    // Auth frame (id=1), then a selection frame with index 9.
    auto auth = frame_of({4, 0, 0, 0, 1, 0, 0, 0});
    auto sel = frame_of({9, 0, 0, 0});
    t.inbox.insert(t.inbox.end(), auth.begin(), auth.end());
    t.inbox.insert(t.inbox.end(), sel.begin(), sel.end());
    scripted_server ep(std::move(t));
    auto a = std::move(ep).template recv_from<Client>();
    ASSERT_TRUE(a);
    auto w = std::move(a).value().next.template send_to<Client>(Welcome{1});
    ASSERT_TRUE(w);
    auto offered = std::move(w).value().offer();
    ASSERT_FALSE(offered);
    EXPECT_EQ(offered.error(), parley::error::protocol_violation);
    EXPECT_EQ(offered.error_info().expected, 2u);
    EXPECT_EQ(offered.error_info().observed, 9u);
}

TEST(MpHostile, TruncatedFrame) {
    scripted_mp t;
    t.inbox = {8, 0, 0, 0, 1, 2};  // declares 8, sends 2, closes
    scripted_server ep(std::move(t));
    auto a = std::move(ep).template recv_from<Client>();
    ASSERT_FALSE(a);
    EXPECT_EQ(a.error(), parley::error::truncated_frame);
    EXPECT_EQ(a.error_info().expected, 8u);
    EXPECT_EQ(a.error_info().observed, 2u);
}

TEST(MpHostile, GarbagePayload) {
    scripted_mp t;
    t.inbox = frame_of({1, 2, 3});  // not a valid Auth encoding
    scripted_server ep(std::move(t));
    auto a = std::move(ep).template recv_from<Client>();
    ASSERT_FALSE(a);
    EXPECT_EQ(a.error(), parley::error::decode_failed);
    EXPECT_EQ(a.error_info().observed, 3u);
}

TEST(MpHostile, WouldBlockDoesNotConsume) {
    scripted_mp t;
    t.would_blocks = 2;
    t.inbox = frame_of({4, 0, 0, 0, 5, 0, 0, 0});
    scripted_server ep(std::move(t));
    auto a1 = std::move(ep).template recv_from<Client>();
    ASSERT_FALSE(a1);
    EXPECT_EQ(a1.error(), parley::error::would_block);
    EXPECT_TRUE(ep.alive());
    auto a2 = std::move(ep).template recv_from<Client>();
    ASSERT_FALSE(a2);
    EXPECT_EQ(a2.error(), parley::error::would_block);
    auto a3 = std::move(ep).template recv_from<Client>();
    ASSERT_TRUE(a3);
    EXPECT_EQ(a3.value().msg.id, 5u);
}

TEST(MpHostile, SelectStopsAtFailedRecipient) {
    using scripted_client = parley::mp_endpoint<auth_log, Client, scripted_mp>;
    scripted_mp t;
    // Welcome frame for the client's recv.
    t.inbox = frame_of({4, 0, 0, 0, 7, 0, 0, 0});
    t.fail_send_role = 2;  // Logger
    scripted_client ep(std::move(t));
    auto s = std::move(ep).template send_to<Server>(Auth{7});
    ASSERT_TRUE(s);
    auto w = std::move(s).value().template recv_from<Server>();
    ASSERT_TRUE(w);
    auto sel = std::move(w).value().next.template select<Query>();
    ASSERT_FALSE(sel);
    EXPECT_EQ(sel.error(), parley::error::transport_error);
}

TEST(MpHostile, BytesOnWrongChannelAreNotRead) {
    parley::mp_memory_hub hub(3);
    auto raw_client = hub.channel(0);
    auto raw_logger = hub.channel(2);
    auto server_channel = hub.channel(1);
    server_channel.set_blocking(false);
    server_ep ep(std::move(server_channel));
    // A valid Auth frame arrives, but on Logger's channel.
    auto auth = frame_of({4, 0, 0, 0, 9, 0, 0, 0});
    ASSERT_TRUE(raw_logger.send_to(1, auth.data(), auth.size()));
    auto a1 = std::move(ep).template recv_from<Client>();
    ASSERT_FALSE(a1);
    EXPECT_EQ(a1.error(), parley::error::would_block);
    // The same frame on Client's channel is accepted.
    ASSERT_TRUE(raw_client.send_to(1, auth.data(), auth.size()));
    auto a2 = std::move(ep).template recv_from<Client>();
    ASSERT_TRUE(a2);
    EXPECT_EQ(a2.value().msg.id, 9u);
}

TEST(Multiparty, ValueFormRoleArguments) {
    struct A {};
    struct B {};
    using G = parley::global<parley::roles<A, B>,
                              parley::gmsg<A, B, Request>>;
    auto [a, b] = parley::make_mp_session<G>();
    auto sent = std::move(a).send_to(B{}, Request{5});
    ASSERT_TRUE(sent.has_value());
    auto got = std::move(b).recv_from(A{});
    ASSERT_TRUE(got.has_value());
    EXPECT_EQ(got.value().msg.n, 5u);
}
