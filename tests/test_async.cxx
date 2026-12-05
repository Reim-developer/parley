// Async endpoints: coroutine operations over async
// transports. See docs/api.md for the async transport
// contract these tests exercise.
#include <parley/async.hxx>
#include <parley/memory_transport.hxx>

#include <cstdint>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <mutex>
#include <thread>
#include <utility>
#include <vector>

#include <gtest/gtest.h>

namespace {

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

using client_proto = parley::rec<
    Loop, parley::select<
              parley::branch<More, parley::seq<parley::send<Ping>,
                                               parley::recv<Pong>,
                                               parley::var<Loop>>>,
              parley::branch<Stop, parley::end>>>;

using client_ep =
    parley::async_endpoint<client_proto, parley::async_memory_transport>;
using server_ep = parley::async_endpoint<parley::dual_t<client_proto>,
                                         parley::async_memory_transport>;
using sync_server_ep =
    parley::endpoint<parley::dual_t<client_proto>, parley::memory_transport>;
using sync_server_outcome = parley::loop_outcome<sync_server_ep, int>;

parley::task<parley::result<std::uint32_t>> run_server(server_ep ep) {
    std::uint32_t served = 0;
    while (true) {
        auto offered = co_await std::move(ep).co_offer();
        if (!offered) co_return offered.error_info();
        bool stop = false;
        auto handled = co_await std::visit(
            [&](auto&& alt) -> parley::task<parley::result<void>> {
                using Alt = std::decay_t<decltype(alt)>;
                if constexpr (std::is_same_v<typename Alt::label, More>) {
                    auto ping = co_await std::move(alt.endpoint).co_recv();
                    if (!ping) co_return ping.error_info();
                    auto pong = co_await std::move(ping)
                                    .value()
                                    .next.co_send(
                                        Pong{ping.value().msg.n + 1});
                    if (!pong) co_return pong.error_info();
                    ++served;
                    ep = std::move(pong).value();
                    co_return parley::result<void>{};
                } else {
                    stop = true;
                    co_return parley::result<void>{};
                }
            },
            std::move(offered).value());
        if (!handled) co_return handled.error_info();
        if (stop) co_return served;
    }
}

parley::task<parley::result<std::uint32_t>> run_client(client_ep ep,
                                                       std::uint32_t rounds) {
    for (std::uint32_t i = 0; i < rounds; ++i) {
        auto more = co_await std::move(ep).co_select(More{});
        if (!more) co_return more.error_info();
        auto sent = co_await std::move(more).value().co_send(Ping{i});
        if (!sent) co_return sent.error_info();
        auto pong = co_await std::move(sent).value().co_recv();
        if (!pong) co_return pong.error_info();
        if (pong.value().msg.n != i + 1) {
            co_return parley::error::decode_failed;
        }
        ep = std::move(pong).value().next;
    }
    auto stop = co_await std::move(ep).co_select(Stop{});
    if (!stop) co_return stop.error_info();
    co_return rounds;
}

TEST(AsyncEndpoint, PingPongOverMemoryPair) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    auto server_task = run_server(std::move(server));
    server_task.start();
    auto client_result =
        parley::sync_wait(run_client(std::move(client), 1000));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 1000u);
    ASSERT_TRUE(server_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    ASSERT_TRUE(server_result) << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 1000u);
}

TEST(AsyncEndpoint, DeadEndpointYieldsInvalidState) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    (void)server;
    client_ep moved = std::move(client);
    EXPECT_FALSE(client.alive());
    EXPECT_TRUE(moved.alive());
    auto check = [](client_ep ep) -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_select(More{});
        co_return r ? parley::error::ok : r.error();
    };
    EXPECT_EQ(parley::sync_wait(check(std::move(client))),
              parley::error::invalid_state);
}

TEST(AsyncEndpoint, SingleSendRecv) {
    using proto = parley::send<Ping, parley::recv<Pong>>;
    auto [b, a] = parley::async_memory_pair<proto>();
    auto peer = [](parley::async_endpoint<parley::dual_t<proto>,
                                          parley::async_memory_transport>
                       ep) -> parley::task<parley::result<std::uint32_t>> {
        auto got = co_await std::move(ep).co_recv();
        if (!got) co_return got.error_info();
        auto sent = co_await std::move(got)
                        .value()
                        .next.co_send(Pong{got.value().msg.n * 2});
        if (!sent) co_return sent.error_info();
        co_return got.value().msg.n;
    };
    auto peer_task = peer(std::move(b));
    peer_task.start();
    auto mine = [](parley::async_endpoint<proto,
                                          parley::async_memory_transport>
                       ep) -> parley::task<parley::result<std::uint32_t>> {
        auto sent = co_await std::move(ep).co_send(Ping{21});
        if (!sent) co_return sent.error_info();
        auto got = co_await std::move(sent).value().co_recv();
        if (!got) co_return got.error_info();
        co_return got.value().msg.n;
    };
    auto r = parley::sync_wait(mine(std::move(a)));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    EXPECT_EQ(r.value(), 42u);
    EXPECT_TRUE(peer_task.done());
}

TEST(AsyncMatchLoop, CoLoopWithCoMatch) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    auto server_task = [](server_ep ep)
        -> parley::task<parley::result<std::uint32_t>> {
        co_return co_await parley::co_loop(
            std::move(ep),
            parley::co_body<std::uint32_t>([](auto&& ep)
                                               -> parley::task<
                                                   parley::result<
                                                       parley::loop_outcome<
                                                           server_ep,
                                                           std::uint32_t>>> {
                co_return co_await std::move(ep).co_match(
                    parley::overloaded{
                        parley::handler<More>(
                            [](auto&& o)
                                -> parley::task<parley::result<
                                    parley::loop_outcome<server_ep,
                                                         std::uint32_t>>> {
                                auto ping =
                                    co_await std::move(o).co_recv();
                                if (!ping) co_return ping.error_info();
                                auto pong = co_await std::move(ping)
                                                .value()
                                                .next.co_send(Pong{
                                                    ping.value().msg.n + 1});
                                if (!pong) co_return pong.error_info();
                                co_return parley::again(
                                    std::move(pong).value());
                            }),
                        parley::handler<Stop>([](auto&&) {
                            return parley::done(std::uint32_t{77});
                        })});
            }));
    }(std::move(server));
    server_task.start();
    auto client_result =
        parley::sync_wait(run_client(std::move(client), 1000));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 1000u);
    ASSERT_TRUE(server_task.done());
    auto server_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(server_task)));
    ASSERT_TRUE(server_result) << parley::to_string(server_result.error());
    EXPECT_EQ(server_result.value(), 77u);
}

TEST(AsyncMatchLoop, CoMatchGenericVisitorAndFlatten) {
    using proto = parley::offer<
        parley::branch<More, parley::recv<Ping>>,
        parley::branch<Stop, parley::end>>;
    auto [b, a] = parley::async_memory_pair<parley::dual_t<proto>>();
    // a: dual of proto = select<...>; b: proto (offer side).
    auto server = [](parley::async_endpoint<proto,
                                            parley::async_memory_transport>
                         ep) -> parley::task<parley::result<int>> {
        co_return co_await std::move(ep).co_match([](auto&& alt)
                                                      -> parley::task<
                                                          parley::result<
                                                              int>> {
            using Alt = std::decay_t<decltype(alt)>;
            if constexpr (std::is_same_v<typename Alt::label, More>) {
                auto ping = co_await std::move(alt.endpoint).co_recv();
                if (!ping) co_return ping.error_info();
                co_return static_cast<int>(ping.value().msg.n);
            } else {
                co_return -1;
            }
        });
    }(std::move(b));
    server.start();
    auto client = [](parley::async_endpoint<parley::dual_t<proto>,
                                            parley::async_memory_transport>
                         ep) -> parley::task<parley::result<void>> {
        auto sel = co_await std::move(ep).co_select(More{});
        if (!sel) co_return sel.error_info();
        auto sent = co_await std::move(sel).value().co_send(Ping{5});
        if (!sent) co_return sent.error_info();
        co_return parley::result<void>{};
    }(std::move(a));
    auto r = parley::sync_wait(std::move(client));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    ASSERT_TRUE(server.done());
}

TEST(AsyncMatchLoop, CoMatchVoidHandlers) {
    using proto = parley::offer<
        parley::branch<More, parley::recv<Ping>>,
        parley::branch<Stop, parley::end>>;
    auto [b, a] = parley::async_memory_pair<parley::dual_t<proto>>();
    int seen = 0;
    // Named lambda: a coroutine lambda's captures must
    // outlive the task it creates.
    auto server_fn = [&seen](parley::async_endpoint<
                             proto, parley::async_memory_transport> ep)
        -> parley::task<parley::result<void>> {
        co_return co_await std::move(ep).co_match(parley::overloaded{
            parley::handler<More>(
                [&seen](auto&& o) -> parley::task<void> {
                    auto ping = co_await std::move(o).co_recv();
                    if (ping) seen = static_cast<int>(ping.value().msg.n);
                    co_return;
                }),
            parley::handler<Stop>([&seen](auto&&) { seen = -1; })});
    };
    auto server = server_fn(std::move(b));
    server.start();
    auto client = [](parley::async_endpoint<parley::dual_t<proto>,
                                            parley::async_memory_transport>
                         ep) -> parley::task<parley::result<void>> {
        auto sel = co_await std::move(ep).co_select(More{});
        if (!sel) co_return sel.error_info();
        auto sent = co_await std::move(sel).value().co_send(Ping{9});
        if (!sent) co_return sent.error_info();
        co_return parley::result<void>{};
    }(std::move(a));
    auto r = parley::sync_wait(std::move(client));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    EXPECT_TRUE(server.done());
    EXPECT_EQ(seen, 9);
}

TEST(AsyncEndpoint, StoredAwaitableCanBeMoved) {
    using proto = parley::send<Ping, parley::recv<Pong>>;
    auto [b, a] = parley::async_memory_pair<proto>();
    auto peer = [](parley::async_endpoint<parley::dual_t<proto>,
                                          parley::async_memory_transport>
                       ep) -> parley::task<parley::result<void>> {
        auto got = co_await std::move(ep).co_recv();
        if (!got) co_return got.error_info();
        auto sent = co_await std::move(got)
                        .value()
                        .next.co_send(Pong{got.value().msg.n + 1});
        if (!sent) co_return sent.error_info();
        co_return parley::result<void>{};
    }(std::move(b));
    peer.start();
    auto mine = [](parley::async_endpoint<proto,
                                          parley::async_memory_transport>
                       ep) -> parley::task<parley::result<std::uint32_t>> {
        auto send_op = std::move(ep).co_send(Ping{41});
        auto moved_op = std::move(send_op);
        auto sent = co_await std::move(moved_op);
        if (!sent) co_return sent.error_info();
        auto got = co_await std::move(sent).value().co_recv();
        if (!got) co_return got.error_info();
        co_return got.value().msg.n;
    }(std::move(a));
    auto r = parley::sync_wait(std::move(mine));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    EXPECT_EQ(r.value(), 42u);
    EXPECT_TRUE(peer.done());
}

TEST(AsyncTask, SyncWaitRethrows) {
    auto boom = []() -> parley::task<int> {
        throw std::runtime_error("boom");
        co_return 0;
    };
    EXPECT_THROW(parley::sync_wait(boom()), std::runtime_error);
}

TEST(AsyncCancellation, TokenBasics) {
    parley::cancellation_token empty;
    EXPECT_FALSE(empty.cancelled());
    parley::cancellation_source source;
    auto token = source.token();
    EXPECT_FALSE(token.cancelled());
    int calls = 0;
    {
        parley::cancellation_registration reg(token, [&] { ++calls; });
        source.cancel();
        EXPECT_EQ(calls, 1);
        source.cancel();
        EXPECT_EQ(calls, 1);
    }
    EXPECT_TRUE(token.cancelled());
    // Registering after cancel invokes immediately.
    parley::cancellation_registration late(token, [&] { ++calls; });
    EXPECT_EQ(calls, 2);
}

// --- test transports -----------------------------------------

struct test_executor {
    std::deque<std::function<void()>> queue;
    std::mutex mutex;

    void post(std::function<void()> f) {
        std::lock_guard<std::mutex> lock(mutex);
        queue.push_back(std::move(f));
    }
    bool run_one() {
        std::function<void()> f;
        {
            std::lock_guard<std::mutex> lock(mutex);
            if (queue.empty()) return false;
            f = std::move(queue.front());
            queue.pop_front();
        }
        f();
        return true;
    }
    void run() {
        while (run_one()) {
        }
    }
};

// Pipe whose completions are always posted to an
// executor, never inline.
struct queued_pipe_state {
    test_executor* ex = nullptr;
    std::mutex mutex;
    parley::detail::byte_queue inbox[2];
    bool closed[2] = {false, false};
    struct pending {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(parley::recv_outcome)> done;
        bool active = false;
    };
    pending pend[2];
    std::atomic<int> recv_issued{0};
    std::atomic<int> recv_completions{0};
};

struct queued_end {
    std::shared_ptr<queued_pipe_state> st;
    int side = 0;

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size, F&& done) {
        auto state = st;
        std::vector<std::uint8_t> bytes(data, data + size);
        state->ex->post([state, side = side, bytes = std::move(bytes)] {
            std::function<void(parley::recv_outcome)> fire;
            parley::recv_outcome outcome{parley::recv_status::error, 0};
            {
                std::lock_guard<std::mutex> lock(state->mutex);
                state->inbox[1 - side].push(bytes.data(), bytes.size());
                auto& p = state->pend[1 - side];
                if (p.active) {
                    const std::size_t n =
                        state->inbox[1 - side].pop(p.buf, p.size);
                    outcome = parley::recv_outcome{
                        parley::recv_status::bytes, n};
                    fire = std::move(p.done);
                    p.active = false;
                }
            }
            if (fire) {
                ++state->recv_completions;
                fire(outcome);
            }
        });
        state->ex->post([done = std::forward<F>(done)]() mutable {
            done(true);
        });
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        ++st->recv_issued;
        auto state = st;
        std::function<void(parley::recv_outcome)> fire;
        parley::recv_outcome outcome{parley::recv_status::error, 0};
        bool complete_now = false;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (!state->inbox[side].empty()) {
                const std::size_t n = state->inbox[side].pop(data, size);
                outcome = parley::recv_outcome{parley::recv_status::bytes,
                                               n};
                complete_now = true;
            } else if (state->closed[1 - side]) {
                outcome = parley::recv_outcome{parley::recv_status::closed,
                                               0};
                complete_now = true;
            } else {
                state->pend[side].buf = data;
                state->pend[side].size = size;
                state->pend[side].done = std::forward<F>(done);
                state->pend[side].active = true;
            }
        }
        if (complete_now) {
            state->ex->post(
                [state, done = std::forward<F>(done), outcome]() mutable {
                    ++state->recv_completions;
                    done(outcome);
                });
        }
        (void)fire;
    }

    void abort() {
        auto state = st;
        std::function<void(parley::recv_outcome)> fire;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            if (state->pend[side].active) {
                fire = std::move(state->pend[side].done);
                state->pend[side].active = false;
            }
        }
        if (fire) {
            state->ex->post([state, fire = std::move(fire)]() mutable {
                ++state->recv_completions;
                fire(parley::recv_outcome{parley::recv_status::closed, 0});
            });
        }
    }

    void close() {
        auto state = st;
        std::function<void(parley::recv_outcome)> fire;
        {
            std::lock_guard<std::mutex> lock(state->mutex);
            state->closed[side] = true;
            auto& p = state->pend[1 - side];
            if (p.active && state->inbox[1 - side].empty()) {
                fire = std::move(p.done);
                p.active = false;
            }
        }
        if (fire) {
            state->ex->post([state, fire = std::move(fire)]() mutable {
                ++state->recv_completions;
                fire(parley::recv_outcome{parley::recv_status::closed, 0});
            });
        }
    }
};

std::pair<queued_end, queued_end> make_queued_pipe(test_executor& ex) {
    auto st = std::make_shared<queued_pipe_state>();
    st->ex = &ex;
    return {queued_end{st, 0}, queued_end{st, 1}};
}

// Inline transport delivering at most `chunk` bytes per
// receive completion.
struct dribble_state {
    parley::detail::byte_queue inbox[2];
    bool closed[2] = {false, false};
    struct pending {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(parley::recv_outcome)> done;
        bool active = false;
    };
    pending pend[2];
    std::size_t chunk = 1;
};

struct dribble_end {
    std::shared_ptr<dribble_state> st;
    int side = 0;

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size, F&& done) {
        st->inbox[1 - side].push(data, size);
        done(true);
        auto& p = st->pend[1 - side];
        if (p.active && !st->inbox[1 - side].empty()) {
            const std::size_t n =
                st->inbox[1 - side].pop(p.buf, std::min(p.size, st->chunk));
            auto fire = std::move(p.done);
            p.active = false;
            fire(parley::recv_outcome{parley::recv_status::bytes, n});
        }
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        if (!st->inbox[side].empty()) {
            const std::size_t n =
                st->inbox[side].pop(data, std::min(size, st->chunk));
            done(parley::recv_outcome{parley::recv_status::bytes, n});
            return;
        }
        if (st->closed[1 - side]) {
            done(parley::recv_outcome{parley::recv_status::closed, 0});
            return;
        }
        st->pend[side].buf = data;
        st->pend[side].size = size;
        st->pend[side].done = std::forward<F>(done);
        st->pend[side].active = true;
    }

    void abort() {
        auto& p = st->pend[side];
        if (p.active) {
            auto fire = std::move(p.done);
            p.active = false;
            fire(parley::recv_outcome{parley::recv_status::closed, 0});
        }
    }
};

// Single-ended scripted transport: receives deliver the
// script inline, then closed; sends are recorded.
struct scripted_transport {
    std::vector<std::uint8_t> script;
    std::size_t pos = 0;
    std::vector<std::uint8_t> sent;
    int send_calls = 0;
    bool would_block_once = false;

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size, F&& done) {
        ++send_calls;
        sent.insert(sent.end(), data, data + size);
        done(true);
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        if (would_block_once) {
            would_block_once = false;
            done(parley::recv_outcome{parley::recv_status::would_block, 0});
            return;
        }
        if (pos >= script.size()) {
            done(parley::recv_outcome{parley::recv_status::closed, 0});
            return;
        }
        const std::size_t take =
            std::min(size, script.size() - pos);
        std::memcpy(data, script.data() + pos, take);
        pos += take;
        done(parley::recv_outcome{parley::recv_status::bytes, take});
    }

    void abort() {}
};

std::vector<std::uint8_t> frame_of(
    const std::vector<std::uint8_t>& payload) {
    std::vector<std::uint8_t> out(4 + payload.size());
    parley::detail::store_le32(
        out.data(), static_cast<std::uint32_t>(payload.size()));
    if (!payload.empty()) {
        std::memcpy(out.data() + 4, payload.data(), payload.size());
    }
    return out;
}

std::vector<std::uint8_t> index_frame(std::uint32_t index) {
    std::vector<std::uint8_t> payload(4);
    parley::detail::store_le32(payload.data(), index);
    return frame_of(payload);
}

// scripted_transport behind a shared_ptr so tests can
// observe sends after the endpoint consumed it.
struct shared_scripted {
    std::shared_ptr<scripted_transport> inner;
    template <class F>
    void async_send(const std::uint8_t* d, std::size_t n, F&& done) {
        inner->async_send(d, n, std::forward<F>(done));
    }
    template <class F>
    void async_recv(std::uint8_t* d, std::size_t n, F&& done) {
        inner->async_recv(d, n, std::forward<F>(done));
    }
    void abort() { inner->abort(); }
};

TEST(AsyncQueued, PingPongThroughExecutor) {
    test_executor ex;
    auto [a, b] = make_queued_pipe(ex);
    using q_client = parley::async_endpoint<client_proto, queued_end>;
    using q_server =
        parley::async_endpoint<parley::dual_t<client_proto>, queued_end>;
    auto server = [](q_server ep)
        -> parley::task<parley::result<std::uint32_t>> {
        co_return co_await parley::co_loop(
            std::move(ep),
            parley::co_body<std::uint32_t>(
                [](auto&& ep)
                    -> parley::task<parley::result<parley::loop_outcome<
                        q_server, std::uint32_t>>> {
                    co_return co_await std::move(ep).co_match(
                        parley::overloaded{
                            parley::handler<More>(
                                [](auto&& o)
                                    -> parley::task<parley::result<
                                        parley::loop_outcome<
                                            q_server, std::uint32_t>>> {
                                    auto ping =
                                        co_await std::move(o).co_recv();
                                    if (!ping)
                                        co_return ping.error_info();
                                    auto pong = co_await std::move(ping)
                                                    .value()
                                                    .next.co_send(Pong{
                                                        ping.value()
                                                                .msg.n +
                                                            1});
                                    if (!pong)
                                        co_return pong.error_info();
                                    co_return parley::again(
                                        std::move(pong).value());
                                }),
                            parley::handler<Stop>([](auto&&) {
                                return parley::done(std::uint32_t{9});
                            })});
                }));
    }(q_server{std::move(a)});
    auto client = [](q_client ep)
        -> parley::task<parley::result<std::uint32_t>> {
        for (std::uint32_t i = 0; i < 200; ++i) {
            auto more = co_await std::move(ep).co_select(More{});
            if (!more) co_return more.error_info();
            auto sent = co_await std::move(more).value().co_send(Ping{i});
            if (!sent) co_return sent.error_info();
            auto pong = co_await std::move(sent).value().co_recv();
            if (!pong) co_return pong.error_info();
            if (pong.value().msg.n != i + 1) {
                co_return parley::error::decode_failed;
            }
            ep = std::move(pong).value().next;
        }
        auto stop = co_await std::move(ep).co_select(Stop{});
        if (!stop) co_return stop.error_info();
        co_return std::uint32_t{200};
    }(q_client{std::move(b)});
    ex.post([&] { server.start(); });
    ex.post([&] { client.start(); });
    ex.run();
    ASSERT_TRUE(server.done());
    ASSERT_TRUE(client.done());
    auto client_result = parley::sync_wait(
        [](parley::task<parley::result<std::uint32_t>> t)
            -> parley::task<parley::result<std::uint32_t>> {
            co_return co_await std::move(t);
        }(std::move(client)));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 200u);
}

TEST(AsyncInline, HundredThousandRounds) {
    auto [server, client] = parley::async_memory_pair<client_proto>();
    auto server_task = run_server(std::move(server));
    server_task.start();
    auto client_result =
        parley::sync_wait(run_client(std::move(client), 100000));
    ASSERT_TRUE(client_result) << parley::to_string(client_result.error());
    EXPECT_EQ(client_result.value(), 100000u);
    ASSERT_TRUE(server_task.done());
}

TEST(AsyncDribble, LargeFrameOneByteAtATime) {
    using blob = std::vector<std::uint8_t>;
    using proto = parley::send<blob, parley::recv<blob>>;
    auto st = std::make_shared<dribble_state>();
    st->chunk = 1;
    auto peer = [](parley::async_endpoint<parley::dual_t<proto>,
                                          dribble_end>
                       ep) -> parley::task<parley::result<std::size_t>> {
        auto got = co_await std::move(ep).co_recv();
        if (!got) co_return got.error_info();
        auto sent = co_await std::move(got)
                        .value()
                        .next.co_send(got.value().msg);
        if (!sent) co_return sent.error_info();
        co_return got.value().msg.size();
    }(parley::async_endpoint<parley::dual_t<proto>, dribble_end>{
        dribble_end{st, 0}});
    peer.start();
    blob payload(65536);
    for (std::size_t i = 0; i < payload.size(); ++i) {
        payload[i] = static_cast<std::uint8_t>(i * 31 + 7);
    }
    auto mine = [](parley::async_endpoint<proto, dribble_end> ep, blob data)
        -> parley::task<parley::result<blob>> {
        auto sent = co_await std::move(ep).co_send(data);
        if (!sent) co_return sent.error_info();
        auto got = co_await std::move(sent).value().co_recv();
        if (!got) co_return got.error_info();
        co_return std::move(got).value().msg;
    }(parley::async_endpoint<proto, dribble_end>{dribble_end{st, 1}},
      payload);
    auto r = parley::sync_wait(std::move(mine));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    EXPECT_EQ(r.value(), payload);
    EXPECT_TRUE(peer.done());
}

TEST(AsyncHostile, OversizedLength) {
    using proto = parley::recv<Ping>;
    scripted_transport t;
    t.script = frame_of(std::vector<std::uint8_t>(5000, 0));
    auto run = [](parley::async_endpoint<proto, scripted_transport, 1024>
                      ep) -> parley::task<parley::error_info> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error_info{} : r.error_info();
    }(parley::async_endpoint<proto, scripted_transport, 1024>{
        std::move(t)});
    auto info = parley::sync_wait(std::move(run));
    EXPECT_EQ(info.code, parley::error::frame_too_large);
    EXPECT_EQ(info.expected, 1024u);
    EXPECT_EQ(info.observed, 5000u);
}

TEST(AsyncHostile, BranchIndexOutOfRange) {
    using proto = parley::offer<parley::branch<More, parley::end>,
                                parley::branch<Stop, parley::end>>;
    scripted_transport t;
    t.script = index_frame(9);
    auto run = [](parley::async_endpoint<proto, scripted_transport> ep)
        -> parley::task<parley::error_info> {
        auto r = co_await std::move(ep).co_offer();
        co_return r ? parley::error_info{} : r.error_info();
    }(parley::async_endpoint<proto, scripted_transport>{std::move(t)});
    auto info = parley::sync_wait(std::move(run));
    EXPECT_EQ(info.code, parley::error::protocol_violation);
    EXPECT_EQ(info.expected, 2u);
    EXPECT_EQ(info.observed, 9u);
}

TEST(AsyncHostile, ShortIndexFrame) {
    using proto = parley::offer<parley::branch<More, parley::end>,
                                parley::branch<Stop, parley::end>>;
    scripted_transport t;
    t.script = frame_of(std::vector<std::uint8_t>{1, 2, 3});
    auto run = [](parley::async_endpoint<proto, scripted_transport> ep)
        -> parley::task<parley::error_info> {
        auto r = co_await std::move(ep).co_offer();
        co_return r ? parley::error_info{} : r.error_info();
    }(parley::async_endpoint<proto, scripted_transport>{std::move(t)});
    auto info = parley::sync_wait(std::move(run));
    EXPECT_EQ(info.code, parley::error::protocol_violation);
    EXPECT_EQ(info.expected, 4u);
    EXPECT_EQ(info.observed, 3u);
}

TEST(AsyncHostile, CloseMidPayload) {
    using proto = parley::recv<Ping>;
    scripted_transport t;
    auto full = frame_of(std::vector<std::uint8_t>(10, 0xAB));
    full.resize(4 + 4);  // header promises 10, only 4 arrive
    t.script = full;
    auto run = [](parley::async_endpoint<proto, scripted_transport> ep)
        -> parley::task<parley::error_info> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error_info{} : r.error_info();
    }(parley::async_endpoint<proto, scripted_transport>{std::move(t)});
    auto info = parley::sync_wait(std::move(run));
    EXPECT_EQ(info.code, parley::error::truncated_frame);
    EXPECT_EQ(info.expected, 10u);
    EXPECT_EQ(info.observed, 4u);
}

TEST(AsyncHostile, CloseAtFrameStart) {
    using proto = parley::recv<Ping>;
    scripted_transport t;
    auto run = [](parley::async_endpoint<proto, scripted_transport> ep)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<proto, scripted_transport>{std::move(t)});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::peer_closed);
}

TEST(AsyncHostile, GarbagePayload) {
    using proto = parley::recv<Ping>;
    scripted_transport t;
    t.script = frame_of(std::vector<std::uint8_t>{0x01, 0x02});
    auto run = [](parley::async_endpoint<proto, scripted_transport> ep)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<proto, scripted_transport>{std::move(t)});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::decode_failed);
}

TEST(AsyncHostile, WouldBlockCompletionIsTransportError) {
    using proto = parley::recv<Ping>;
    scripted_transport t;
    t.would_block_once = true;
    auto run = [](parley::async_endpoint<proto, scripted_transport> ep)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_recv();
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<proto, scripted_transport>{std::move(t)});
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::transport_error);
}

TEST(AsyncHostile, SenderFrameTooLarge) {
    using blob = std::vector<std::uint8_t>;
    using proto = parley::send<blob>;
    scripted_transport t;
    auto run = [](parley::async_endpoint<proto, scripted_transport, 8> ep)
        -> parley::task<parley::error_info> {
        auto r = co_await std::move(ep).co_send(blob(100, 0x55));
        co_return r ? parley::error_info{} : r.error_info();
    }(parley::async_endpoint<proto, scripted_transport, 8>{std::move(t)});
    auto info = parley::sync_wait(std::move(run));
    EXPECT_EQ(info.code, parley::error::frame_too_large);
    EXPECT_EQ(info.expected, 8u);
    EXPECT_GT(info.observed, 8u);
}

TEST(AsyncWire, FrameBytesMatchSync) {
    struct recording_state {
        std::vector<std::uint8_t> sent;
    };
    struct recording_sync {
        std::shared_ptr<recording_state> st;
        bool send_bytes(const std::uint8_t* data, std::size_t size) {
            st->sent.insert(st->sent.end(), data, data + size);
            return true;
        }
        parley::recv_outcome recv_bytes(std::uint8_t*, std::size_t) {
            return {parley::recv_status::closed, 0};
        }
    };
    using proto = parley::select<
        parley::branch<More, parley::send<Ping>>,
        parley::branch<Stop, parley::end>>;
    auto sync_state = std::make_shared<recording_state>();
    {
        parley::endpoint<proto, recording_sync> ep{
            recording_sync{sync_state}};
        auto sel = std::move(ep).select(More{});
        ASSERT_TRUE(sel);
        auto sent = std::move(sel).value().send(Ping{0x01020304u});
        ASSERT_TRUE(sent);
    }
    scripted_transport async_t;
    auto run = [](parley::async_endpoint<proto, scripted_transport> ep)
        -> parley::task<parley::result<void>> {
        auto sel = co_await std::move(ep).co_select(More{});
        if (!sel) co_return sel.error_info();
        auto sent =
            co_await std::move(sel).value().co_send(Ping{0x01020304u});
        if (!sent) co_return sent.error_info();
        co_return parley::result<void>{};
    };
    // The scripted transport is moved into the endpoint;
    // observe bytes through a shared copy instead.
    auto shared = std::make_shared<scripted_transport>();
    auto run2 = [](parley::async_endpoint<proto, shared_scripted> ep)
        -> parley::task<parley::result<void>> {
        auto sel = co_await std::move(ep).co_select(More{});
        if (!sel) co_return sel.error_info();
        auto sent =
            co_await std::move(sel).value().co_send(Ping{0x01020304u});
        if (!sent) co_return sent.error_info();
        co_return parley::result<void>{};
    }(parley::async_endpoint<proto, shared_scripted>{
        shared_scripted{shared}});
    (void)run;
    auto r = parley::sync_wait(std::move(run2));
    ASSERT_TRUE(r) << parley::to_string(r.error());
    EXPECT_EQ(shared->sent, sync_state->sent);
    EXPECT_FALSE(shared->sent.empty());
}

TEST(AsyncCancel, PreCancelledToken) {
    using proto = parley::send<Ping>;
    auto shared = std::make_shared<scripted_transport>();
    parley::cancellation_source source;
    source.cancel();
    auto run = [](parley::async_endpoint<proto, shared_scripted> ep,
                  parley::cancellation_token token)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_send(Ping{1}, token);
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<proto, shared_scripted>{
          shared_scripted{shared}},
      source.token());
    EXPECT_EQ(parley::sync_wait(std::move(run)),
              parley::error::cancelled);
    EXPECT_EQ(shared->send_calls, 0);
}

TEST(AsyncCancel, CancelWhilePending) {
    test_executor ex;
    auto [a, b] = make_queued_pipe(ex);
    (void)b;
    parley::cancellation_source source;
    auto server = [](parley::async_endpoint<parley::dual_t<client_proto>,
                                            queued_end>
                         ep,
                     parley::cancellation_token token)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_offer(token);
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<parley::dual_t<client_proto>, queued_end>{
          std::move(a)},
      source.token());
    server.start();
    ex.run();
    EXPECT_FALSE(server.done());
    source.cancel();
    ex.run();
    ASSERT_TRUE(server.done());
    auto err = parley::sync_wait(
        [](parley::task<parley::error> t) -> parley::task<parley::error> {
            co_return co_await std::move(t);
        }(std::move(server)));
    EXPECT_EQ(err, parley::error::cancelled);
}

TEST(AsyncCancel, CompletionAfterCancelIsIgnored) {
    test_executor ex;
    auto [a, b] = make_queued_pipe(ex);
    parley::cancellation_source source;
    auto server = [](parley::async_endpoint<parley::dual_t<client_proto>,
                                            queued_end>
                         ep,
                     parley::cancellation_token token)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_offer(token);
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<parley::dual_t<client_proto>, queued_end>{
          std::move(a)},
      source.token());
    server.start();
    ex.run();
    source.cancel();
    // The peer's frame arrives after cancellation; its
    // completion must not resume the finished operation.
    auto client = [](parley::async_endpoint<client_proto, queued_end> ep)
        -> parley::task<parley::result<void>> {
        auto sel = co_await std::move(ep).co_select(Stop{});
        if (!sel) co_return sel.error_info();
        co_return parley::result<void>{};
    }(parley::async_endpoint<client_proto, queued_end>{std::move(b)});
    client.start();
    ex.run();
    ASSERT_TRUE(server.done());
    auto err = parley::sync_wait(
        [](parley::task<parley::error> t) -> parley::task<parley::error> {
            co_return co_await std::move(t);
        }(std::move(server)));
    EXPECT_EQ(err, parley::error::cancelled);
}

TEST(AsyncCancel, CancelFromAnotherThread) {
    test_executor ex;
    auto [a, b] = make_queued_pipe(ex);
    (void)b;
    parley::cancellation_source source;
    auto server = [](parley::async_endpoint<parley::dual_t<client_proto>,
                                            queued_end>
                         ep,
                     parley::cancellation_token token)
        -> parley::task<parley::error> {
        auto r = co_await std::move(ep).co_offer(token);
        co_return r ? parley::error::ok : r.error();
    }(parley::async_endpoint<parley::dual_t<client_proto>, queued_end>{
          std::move(a)},
      source.token());
    server.start();
    std::thread worker([&] {
        while (!server.done()) {
            if (!ex.run_one()) std::this_thread::yield();
        }
    });
    std::thread canceller([&] { source.cancel(); });
    canceller.join();
    worker.join();
    auto err = parley::sync_wait(
        [](parley::task<parley::error> t) -> parley::task<parley::error> {
            co_return co_await std::move(t);
        }(std::move(server)));
    EXPECT_EQ(err, parley::error::cancelled);
}

TEST(AsyncLifetime, DestroyTaskWhilePending) {
    test_executor ex;
    auto [a, b] = make_queued_pipe(ex);
    auto state = a.st;
    {
        auto server = [](parley::async_endpoint<
                             parley::dual_t<client_proto>, queued_end>
                             ep) -> parley::task<parley::error> {
            auto r = co_await std::move(ep).co_offer();
            co_return r ? parley::error::ok : r.error();
        }(parley::async_endpoint<parley::dual_t<client_proto>, queued_end>{
            std::move(a)});
        server.start();
        ex.run();
        EXPECT_FALSE(server.done());
        // Destroy the suspended task; its frame and the
        // awaitable go away while the receive is pending.
    }
    auto client = [](parley::async_endpoint<client_proto, queued_end> ep)
        -> parley::task<parley::result<void>> {
        auto sel = co_await std::move(ep).co_select(Stop{});
        if (!sel) co_return sel.error_info();
        co_return parley::result<void>{};
    }(parley::async_endpoint<client_proto, queued_end>{std::move(b)});
    client.start();
    ex.run();
    // The pending completions fired (frame header, then
    // payload) and did not resume the destroyed frame.
    EXPECT_EQ(state->recv_completions.load(), 2);
    EXPECT_TRUE(client.done());
}

TEST(AsyncEquivalence, SyncAndAsyncTranscriptsMatch) {
    // Deterministic session script: 200 rounds of
    // (branch, value) choices from a fixed seed.
    struct step {
        bool more;
        std::uint32_t value;
    };
    std::vector<step> script;
    std::uint32_t rng = 0x9e3779b9u;
    auto next_rand = [&] {
        rng ^= rng << 13;
        rng ^= rng >> 17;
        rng ^= rng << 5;
        return rng;
    };
    for (int i = 0; i < 200; ++i) {
        script.push_back(step{next_rand() % 5 != 0, next_rand() % 1000});
    }
    script.push_back(step{false, 0});

    // Synchronous run.
    std::vector<std::uint32_t> sync_transcript;
    {
        auto [client, server] = parley::make_pair<client_proto>();
        std::thread server_thread(
            [server = std::move(server), &sync_transcript]() mutable {
                auto r = parley::loop(
                    std::move(server),
                    [&sync_transcript](auto&& ep)
                        -> parley::result<sync_server_outcome> {
                        return std::move(ep).match(parley::overloaded{
                            parley::handler<More>(
                                [&sync_transcript](auto&& o)
                                    -> parley::result<
                                        sync_server_outcome> {
                                    auto ping = std::move(o).recv();
                                    if (!ping) return ping.error_info();
                                    sync_transcript.push_back(
                                        ping.value().msg.n);
                                    auto pong =
                                        std::move(ping)
                                            .value()
                                            .next.send(Pong{
                                                ping.value().msg.n + 1});
                                    if (!pong) return pong.error_info();
                                    return parley::again(
                                        std::move(pong).value());
                                }),
                            parley::handler<Stop>([](auto&&) {
                                return parley::done(0);
                            })});
                    });
                EXPECT_TRUE(r) << parley::to_string(r.error());
            });
        auto ep = std::move(client);
        for (const auto& s : script) {
            if (!s.more) {
                auto stop = std::move(ep).select(Stop{});
                ASSERT_TRUE(stop);
                break;
            }
            auto more = std::move(ep).select(More{});
            ASSERT_TRUE(more);
            auto sent = std::move(more).value().send(Ping{s.value});
            ASSERT_TRUE(sent);
            auto pong = std::move(sent).value().recv();
            ASSERT_TRUE(pong);
            EXPECT_EQ(pong.value().msg.n, s.value + 1);
            ep = std::move(pong).value().next;
        }
        server_thread.join();
    }

    // Async run over the same script.
    std::vector<std::uint32_t> async_transcript;
    {
        auto [server, client] = parley::async_memory_pair<client_proto>();
        // Named lambdas: coroutine captures must outlive
        // the tasks they create.
        auto server_fn = [&async_transcript](server_ep ep)
            -> parley::task<parley::result<int>> {
            co_return co_await parley::co_loop(
                std::move(ep),
                parley::co_body<int>(
                    [&async_transcript](auto&& ep)
                        -> parley::task<parley::result<
                            parley::loop_outcome<server_ep, int>>> {
                        co_return co_await std::move(ep).co_match(
                            parley::overloaded{
                                parley::handler<More>(
                                    [&async_transcript](auto&& o)
                                        -> parley::task<parley::result<
                                            parley::loop_outcome<server_ep,
                                                                 int>>> {
                                        auto ping = co_await std::move(o)
                                                        .co_recv();
                                        if (!ping)
                                            co_return ping.error_info();
                                        async_transcript.push_back(
                                            ping.value().msg.n);
                                        auto pong =
                                            co_await std::move(ping)
                                                .value()
                                                .next.co_send(Pong{
                                                    ping.value().msg.n +
                                                    1});
                                        if (!pong)
                                            co_return pong.error_info();
                                        co_return parley::again(
                                            std::move(pong).value());
                                    }),
                                parley::handler<Stop>([](auto&&) {
                                    return parley::done(0);
                                })});
                    }));
        };
        auto server_task = server_fn(std::move(server));
        server_task.start();
        auto client_fn = [&script](client_ep ep)
            -> parley::task<parley::result<void>> {
            for (const auto& s : script) {
                if (!s.more) {
                    auto stop = co_await std::move(ep).co_select(Stop{});
                    if (!stop) co_return stop.error_info();
                    co_return parley::result<void>{};
                }
                auto more = co_await std::move(ep).co_select(More{});
                if (!more) co_return more.error_info();
                auto sent =
                    co_await std::move(more).value().co_send(Ping{s.value});
                if (!sent) co_return sent.error_info();
                auto pong = co_await std::move(sent).value().co_recv();
                if (!pong) co_return pong.error_info();
                if (pong.value().msg.n != s.value + 1) {
                    co_return parley::error::decode_failed;
                }
                ep = std::move(pong).value().next;
            }
            co_return parley::result<void>{};
        };
        auto client_task = client_fn(std::move(client));
        auto r = parley::sync_wait(std::move(client_task));
        ASSERT_TRUE(r) << parley::to_string(r.error());
        EXPECT_TRUE(server_task.done());
    }

    EXPECT_EQ(async_transcript, sync_transcript);
    EXPECT_FALSE(sync_transcript.empty());
}

}  // namespace
