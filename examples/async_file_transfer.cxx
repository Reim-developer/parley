// Async file transfer over a user runtime: a small
// executor and a queued pipe transport defined here show
// the adapter pattern for the async transport contract
// (async_send/async_recv with exactly-once completions,
// here posted to the executor instead of running
// inline). The sender streams a buffer in chunks, the
// receiver reassembles it and verifies the checksum;
// both sides are protocol-typed endpoints, so a chunk
// sent out of order would not compile.

#include <parley/parley.hxx>

#include <cstdint>
#include <cstdio>
#include <cstring>
#include <deque>
#include <functional>
#include <memory>
#include <vector>

namespace {

// A minimal executor: a FIFO of completion callbacks.
struct executor {
    std::deque<std::function<void()>> queue;

    void post(std::function<void()> f) { queue.push_back(std::move(f)); }

    void run() {
        while (!queue.empty()) {
            auto f = std::move(queue.front());
            queue.pop_front();
            f();
        }
    }
};

struct pipe_state {
    executor* ex = nullptr;
    parley::detail::byte_queue inbox[2];
    bool closed[2] = {false, false};
    struct pending {
        std::uint8_t* buf = nullptr;
        std::size_t size = 0;
        std::function<void(parley::recv_outcome)> done;
        bool active = false;
    };
    pending pend[2];
};

// One end of the pipe. Completions are posted to the
// executor, so operations never complete inline inside
// async_send/async_recv.
struct pipe_end {
    std::shared_ptr<pipe_state> st;
    int side = 0;

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size, F&& done) {
        auto state = st;
        std::vector<std::uint8_t> bytes(data, data + size);
        state->ex->post([state, side = side, bytes = std::move(bytes)] {
            state->inbox[1 - side].push(bytes.data(), bytes.size());
            auto& p = state->pend[1 - side];
            if (p.active) {
                const std::size_t n =
                    state->inbox[1 - side].pop(p.buf, p.size);
                auto fire = std::move(p.done);
                p.active = false;
                fire(parley::recv_outcome{parley::recv_status::bytes, n});
            }
        });
        state->ex->post([done = std::forward<F>(done)]() mutable {
            done(true);
        });
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        if (!st->inbox[side].empty()) {
            const std::size_t n = st->inbox[side].pop(data, size);
            st->ex->post([done = std::forward<F>(done), n]() mutable {
                done(parley::recv_outcome{parley::recv_status::bytes, n});
            });
            return;
        }
        if (st->closed[1 - side]) {
            st->ex->post([done = std::forward<F>(done)]() mutable {
                done(parley::recv_outcome{parley::recv_status::closed, 0});
            });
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
            st->ex->post([fire = std::move(fire)]() mutable {
                fire(parley::recv_outcome{parley::recv_status::closed, 0});
            });
        }
    }
};

struct Loop {};
struct Chunk {};
struct Finish {};
using blob = std::vector<std::uint8_t>;

using proto = parley::rec<
    Loop, parley::select<
              parley::branch<Chunk, parley::seq<parley::send<blob>,
                                                parley::var<Loop>>>,
              parley::branch<Finish, parley::send<std::uint32_t>>>>;

using sender_ep = parley::async_endpoint<proto, pipe_end>;
using receiver_ep = parley::async_endpoint<parley::dual_t<proto>, pipe_end>;

std::uint32_t checksum(const blob& data) {
    std::uint32_t sum = 2166136261u;
    for (std::uint8_t b : data) {
        sum ^= b;
        sum *= 16777619u;
    }
    return sum;
}

parley::task<parley::result<blob>> run_receiver(receiver_ep ep) {
    blob received;
    auto looped = co_await parley::co_loop(
        std::move(ep),
        parley::co_body<blob>(
            [&received](auto&& ep)
                -> parley::task<parley::result<
                    parley::loop_outcome<receiver_ep, blob>>> {
                co_return co_await parley::co_flow(std::move(ep))
                    .match(parley::overloaded{
                        parley::handler<Chunk>(
                            [&received](auto&& o)
                                -> parley::task<parley::result<
                                    parley::loop_outcome<receiver_ep,
                                                         blob>>> {
                                auto next =
                                    co_await parley::co_flow(std::move(o))
                                        .recv_then([&received](auto chunk) {
                                            received.insert(
                                                received.end(),
                                                chunk.msg.begin(),
                                                chunk.msg.end());
                                            return parley::result<
                                                receiver_ep>(
                                                std::move(chunk.next));
                                        });
                                if (!next) co_return next.error_info();
                                co_return parley::again(
                                    std::move(next).value());
                            }),
                        parley::handler<Finish>(
                            [&received](auto&& o)
                                -> parley::task<parley::result<
                                    parley::loop_outcome<receiver_ep,
                                                         blob>>> {
                                auto sum = co_await parley::co_flow(
                                               std::move(o))
                                               .recv();
                                if (!sum) co_return sum.error_info();
                                if (sum.value().msg != checksum(received)) {
                                    co_return parley::error::
                                        decode_failed;
                                }
                                co_return parley::done(received);
                            })});
            }));
    if (!looped) co_return looped.error_info();
    co_return std::move(looped).value();
}

parley::task<parley::result<void>> run_sender(sender_ep ep, blob data) {
    constexpr std::size_t kChunk = 4096;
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

}  // namespace

int main() {
    blob data(100000);
    for (std::size_t i = 0; i < data.size(); ++i) {
        data[i] = static_cast<std::uint8_t>(i * 17 + 3);
    }

    executor ex;
    auto state = std::make_shared<pipe_state>();
    state->ex = &ex;
    auto receiver = run_receiver(receiver_ep{pipe_end{state, 0}});
    auto sender = run_sender(sender_ep{pipe_end{state, 1}}, data);
    ex.post([&] { receiver.start(); });
    ex.post([&] { sender.start(); });
    ex.run();

    if (!receiver.done() || !sender.done()) return 1;
    auto received = parley::sync_wait(
        [](parley::task<parley::result<blob>> t)
            -> parley::task<parley::result<blob>> {
            co_return co_await std::move(t);
        }(std::move(receiver)));
    if (!received) return 1;
    if (received.value() != data) return 1;
    std::printf("async_file_transfer ok: %zu bytes, checksum %u\n",
                received.value().size(), checksum(received.value()));
    return 0;
}
