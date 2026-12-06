// Async version handshake: exact match, version skew,
// mismatch, hostile hellos, and cancellation.

#include <array>
#include <cstdint>
#include <string>

#include <gtest/gtest.h>
#include <parley/parley.hxx>

namespace {

struct Welcome {};
struct Denied {};
struct Query {};
struct Quit {};
struct Legacy {};
struct Loop {};

struct AuthMsg {
    std::string user;
};
struct Request {
    std::uint32_t n = 0;
};
struct Response {
    std::uint32_t n = 0;
};

}  // namespace

template <>
struct parley::codec<AuthMsg> : parley::struct_codec<AuthMsg, &AuthMsg::user> {
};
template <>
struct parley::codec<Request> : parley::struct_codec<Request, &Request::n> {};
template <>
struct parley::codec<Response>
    : parley::struct_codec<Response, &Response::n> {};

template <>
struct parley::payload_tag<AuthMsg> : parley::field_tags<std::string> {};
template <>
struct parley::payload_tag<Request>
    : parley::field_tags<std::uint32_t> {};
template <>
struct parley::payload_tag<Response>
    : parley::field_tags<std::uint32_t> {};

template <>
struct parley::label_id<Welcome> : std::integral_constant<std::uint64_t, 3> {};
template <>
struct parley::label_id<Denied> : std::integral_constant<std::uint64_t, 4> {};
template <>
struct parley::label_id<Query> : std::integral_constant<std::uint64_t, 1> {};
template <>
struct parley::label_id<Quit> : std::integral_constant<std::uint64_t, 2> {};
template <>
struct parley::label_id<Legacy> : std::integral_constant<std::uint64_t, 5> {};

namespace {

using QueryLoop = parley::rec<
    Loop, parley::select<
              parley::branch<Query, parley::send<Request, parley::recv<
                                        Response, parley::var<Loop>>>>,
              parley::branch<Quit, parley::end>>>;

using C1 = parley::send<
    AuthMsg,
    parley::offer<parley::branch<Welcome, QueryLoop>,
                  parley::branch<Denied, parley::end>>>;

using C2 = parley::send<
    AuthMsg,
    parley::offer<parley::branch<Welcome, QueryLoop>,
                  parley::branch<Denied, parley::end>,
                  parley::branch<Legacy, parley::end>>>;

using Other = parley::send<Request>;

using transport_type = parley::async_memory_transport;
using client_ep = parley::async_endpoint<C1, transport_type>;
using server_ep = parley::async_endpoint<parley::dual_t<C1>, transport_type>;
using client2_ep = parley::async_endpoint<C2, transport_type>;

parley::task<parley::result<void>> run_server(server_ep ep) {
    auto r1 = co_await std::move(ep).co_recv();
    if (!r1) co_return r1.error_info();
    auto r2 = co_await std::move(std::move(r1).value().next)
                  .co_select(Welcome{});
    if (!r2) co_return r2.error_info();
    auto m = co_await std::move(r2).value().co_match(
        parley::handler<Query>([](auto&& qep) -> parley::task<
                                   parley::result<void>> {
            auto rq = co_await std::move(qep).co_recv();
            if (!rq) co_return rq.error_info();
            auto got = std::move(rq).value();
            auto rs = co_await std::move(got.next).co_send(
                Response{got.msg.n + 1});
            if (!rs) co_return rs.error_info();
            auto rq2 = co_await std::move(rs).value().co_offer();
            if (!rq2) co_return rq2.error_info();
            co_return parley::result<void>{};
        }),
        parley::handler<Quit>(
            [](auto&&) -> parley::task<parley::result<void>> {
                co_return parley::result<void>{};
            }));
    if (!m) co_return m.error_info();
    co_return parley::result<void>{};
}

parley::task<parley::result<std::uint32_t>> run_client(client_ep ep) {
    auto sent = co_await parley::co_flow(std::move(ep)).send(AuthMsg{"reim"});
    if (!sent) co_return sent.error_info();
    auto m = co_await std::move(sent).value().co_match(
        parley::handler<Welcome>([](auto&& wep) -> parley::task<
                                     parley::result<std::uint32_t>> {
            auto step = co_await parley::co_flow(std::move(wep))
                            .select(Query{})
                            .send(Request{7})
                            .recv();
            if (!step) co_return step.error_info();
            auto got = std::move(step).value();
            auto done = co_await parley::co_flow(std::move(got.next))
                            .select(Quit{});
            if (!done) co_return done.error_info();
            co_return got.msg.n;
        }),
        parley::handler<Denied>([](auto&&) -> parley::task<
                                    parley::result<std::uint32_t>> {
            co_return parley::error::protocol_violation;
        }));
    if (!m) co_return m.error_info();
    co_return std::move(m).value();
}

parley::task<parley::result<std::uint32_t>> run_client2(client2_ep ep) {
    auto sent = co_await parley::co_flow(std::move(ep)).send(AuthMsg{"reim"});
    if (!sent) co_return sent.error_info();
    auto m = co_await std::move(sent).value().co_match(
        parley::handler<Welcome>([](auto&& wep) -> parley::task<
                                     parley::result<std::uint32_t>> {
            auto step = co_await parley::co_flow(std::move(wep))
                            .select(Query{})
                            .send(Request{7})
                            .recv();
            if (!step) co_return step.error_info();
            auto got = std::move(step).value();
            auto done = co_await parley::co_flow(std::move(got.next))
                            .select(Quit{});
            if (!done) co_return done.error_info();
            co_return got.msg.n;
        }),
        parley::handler<Denied>([](auto&&) -> parley::task<
                                    parley::result<std::uint32_t>> {
            co_return parley::error::protocol_violation;
        }),
        parley::handler<Legacy>([](auto&&) -> parley::task<
                                    parley::result<std::uint32_t>> {
            co_return parley::error::protocol_violation;
        }));
    if (!m) co_return m.error_info();
    co_return std::move(m).value();
}

template <class T>
auto await_task(parley::task<T> t) -> parley::task<T> {
    co_return co_await std::move(t);
}

parley::task<parley::result<void>> hs_server_task(transport_type t) {
    auto ep =
        co_await parley::co_handshake<parley::dual_t<C1>>(std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_server(std::move(ep).value());
}

parley::task<parley::result<std::uint32_t>> hs_client_task(
    transport_type t) {
    auto ep = co_await parley::co_handshake<C1>(std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_client(std::move(ep).value());
}

parley::task<parley::result<std::uint32_t>> hs_client2_task(
    transport_type t) {
    auto ep = co_await parley::co_handshake<C2>(std::move(t));
    if (!ep) co_return ep.error_info();
    co_return co_await run_client2(std::move(ep).value());
}

parley::task<parley::result<void>> hs_other_server_task(
    transport_type t) {
    auto ep =
        co_await parley::co_handshake<parley::dual_t<Other>>(std::move(t));
    if (!ep) co_return ep.error_info();
    co_return parley::result<void>{};
}

parley::task<parley::result<void>> hs_handshake_only_client(
    transport_type t) {
    auto ep = co_await parley::co_handshake<C1>(std::move(t));
    if (!ep) co_return ep.error_info();
    co_return parley::result<void>{};
}

parley::task<parley::result<void>> hs_handshake_client_token(
    transport_type t, parley::cancellation_token token) {
    auto ep = co_await parley::co_handshake<C1>(std::move(t), token);
    if (!ep) co_return ep.error_info();
    co_return parley::result<void>{};
}

}  // namespace

template <>
struct parley::predecessor<C2> {
    using type = C1;
};
template <>
struct parley::predecessor<parley::dual_t<C2>> {
    using type = parley::dual_t<C1>;
};

TEST(AsyncHandshake, ExactMatchRunsSession) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    auto server_task = hs_server_task(std::move(server_t));
    server_task.start();
    auto client_task = hs_client_task(std::move(client_t));
    auto client_result = parley::sync_wait(std::move(client_task));
    ASSERT_TRUE(client_result.has_value())
        << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 8u);
    ASSERT_TRUE(server_task.done());
    auto server_result =
        parley::sync_wait(await_task(std::move(server_task)));
    EXPECT_TRUE(server_result.has_value());
}

TEST(AsyncHandshake, NewerClientOlderServer) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    auto server_task = hs_server_task(std::move(server_t));
    server_task.start();
    auto client_task = hs_client2_task(std::move(client_t));
    auto client_result = parley::sync_wait(std::move(client_task));
    ASSERT_TRUE(client_result.has_value())
        << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 8u);
    ASSERT_TRUE(server_task.done());
    auto server_result =
        parley::sync_wait(await_task(std::move(server_task)));
    EXPECT_TRUE(server_result.has_value());
}

TEST(AsyncHandshake, MismatchFailsBothSides) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    auto server_task = hs_other_server_task(std::move(server_t));
    server_task.start();
    auto client_task = hs_handshake_only_client(std::move(client_t));
    auto client_result = parley::sync_wait(std::move(client_task));
    ASSERT_FALSE(client_result.has_value());
    EXPECT_EQ(client_result.error(), parley::error::protocol_mismatch);
    ASSERT_TRUE(server_task.done());
    auto server_result =
        parley::sync_wait(await_task(std::move(server_task)));
    ASSERT_FALSE(server_result.has_value());
    EXPECT_EQ(server_result.error(), parley::error::protocol_mismatch);
}

TEST(AsyncHandshake, BadMagicIsProtocolMismatch) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    std::array<std::uint8_t, 22> junk{};
    junk.fill(0xab);
    server_t.async_send(junk.data(), junk.size(), [](bool) {});
    auto client_task = hs_handshake_only_client(std::move(client_t));
    auto result = parley::sync_wait(std::move(client_task));
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), parley::error::protocol_mismatch);
    (void)server_t;
}

TEST(AsyncHandshake, TruncatedHelloIsTruncatedFrame) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    std::array<std::uint8_t, 10> partial{};
    partial[0] = 'P';
    partial[1] = 'R';
    partial[2] = 'L';
    partial[3] = 'Y';
    server_t.async_send(partial.data(), partial.size(), [](bool) {});
    // Destroying the transport closes the channel toward
    // the peer mid-hello.
    server_t = transport_type{};
    auto client_task = hs_handshake_only_client(std::move(client_t));
    auto result = parley::sync_wait(std::move(client_task));
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), parley::error::truncated_frame);
    EXPECT_EQ(result.error_info().expected, 22u);
    EXPECT_EQ(result.error_info().observed, 10u);
}

TEST(AsyncHandshake, CancellationBeforeHelloCompletes) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    parley::cancellation_source source;
    auto client_task =
        hs_handshake_client_token(std::move(client_t), source.token());
    client_task.start();
    // The peer never sends a hello; cancellation finishes
    // the handshake.
    source.cancel();
    ASSERT_TRUE(client_task.done());
    auto result = parley::sync_wait(await_task(std::move(client_task)));
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), parley::error::cancelled);
    (void)server_t;
}

TEST(AsyncHandshake, PreCancelledTokenFailsImmediately) {
    auto [server_t, client_t] = parley::make_async_memory_pair();
    parley::cancellation_source source;
    source.cancel();
    auto client_task =
        hs_handshake_client_token(std::move(client_t), source.token());
    auto result = parley::sync_wait(std::move(client_task));
    ASSERT_FALSE(result.has_value());
    EXPECT_EQ(result.error(), parley::error::cancelled);
    (void)server_t;
}

namespace {

using server2_ep =
    parley::async_endpoint<parley::dual_t<C2>, transport_type>;

parley::task<parley::result<void>> run_server2(server2_ep ep) {
    auto r1 = co_await std::move(ep).co_recv();
    if (!r1) co_return r1.error_info();
    auto r2 = co_await std::move(std::move(r1).value().next)
                  .co_select(Legacy{});
    if (!r2) co_return r2.error_info();
    co_return parley::result<void>{};
}

parley::task<parley::result<int>> negotiated_server_task(
    transport_type t) {
    auto ep = co_await parley::co_negotiated_handshake<parley::dual_t<C2>>(
        std::move(t));
    if (!ep) co_return ep.error_info();
    const int gen =
        ep.value().generation() ==
                parley::negotiated_generation::current
            ? 2
            : 1;
    auto served = co_await std::move(ep).value().co_dispatch(
        [](auto&& endpoint) -> parley::task<parley::result<void>> {
            using ep_t = std::decay_t<decltype(endpoint)>;
            if constexpr (std::is_same_v<typename ep_t::protocol,
                                         parley::dual_t<C2>>) {
                co_return co_await run_server2(std::move(endpoint));
            } else {
                co_return co_await run_server(std::move(endpoint));
            }
        });
    if (!served) co_return served.error_info();
    co_return gen;
}

parley::task<parley::result<std::uint32_t>> legacy_client_task(
    transport_type t) {
    auto ep = co_await parley::co_handshake<C2>(std::move(t));
    if (!ep) co_return ep.error_info();
    auto sent = co_await parley::co_flow(std::move(ep).value())
                    .send(AuthMsg{"reim"});
    if (!sent) co_return sent.error_info();
    auto m = co_await std::move(sent).value().co_match(
        parley::handler<Welcome>([](auto&&) -> parley::task<
                                     parley::result<std::uint32_t>> {
            co_return parley::error::protocol_violation;
        }),
        parley::handler<Denied>([](auto&&) -> parley::task<
                                    parley::result<std::uint32_t>> {
            co_return parley::error::protocol_violation;
        }),
        parley::handler<Legacy>([](auto&&) -> parley::task<
                                    parley::result<std::uint32_t>> {
            co_return 42u;
        }));
    if (!m) co_return m.error_info();
    co_return std::move(m).value();
}

}  // namespace

TEST(AsyncHandshake, NegotiatedServesPredecessor) {
    auto pair = parley::make_async_memory_pair();
    auto server_task = negotiated_server_task(std::move(pair.first));
    server_task.start();
    auto client_result =
        parley::sync_wait(hs_client_task(std::move(pair.second)));
    ASSERT_TRUE(client_result)
        << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 8u);
    ASSERT_TRUE(server_task.done());
    auto server_result =
        parley::sync_wait(await_task(std::move(server_task)));
    ASSERT_TRUE(server_result)
        << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 1);
}

TEST(AsyncHandshake, NegotiatedServesCurrent) {
    auto pair = parley::make_async_memory_pair();
    auto server_task = negotiated_server_task(std::move(pair.first));
    server_task.start();
    auto client_result =
        parley::sync_wait(legacy_client_task(std::move(pair.second)));
    ASSERT_TRUE(client_result)
        << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 42u);
    ASSERT_TRUE(server_task.done());
    auto server_result =
        parley::sync_wait(await_task(std::move(server_task)));
    ASSERT_TRUE(server_result)
        << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 2);
}
