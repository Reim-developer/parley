#pragma once

// Session harness for the simulnetx chaos tests:
// network setup, TCP connection establishment, and the
// drive loop that interleaves virtual time with parley
// task progress.
//
// Harness pattern:
//
// - The network owns the virtual clock. Transport
//   completions fire only inside run_until/run_for, as
//   simulnetx events; a completion resumes the parley
//   coroutine that awaited it, still inside the event
//   handler. Handlers may send and schedule, but must
//   not call run_until recursively; the drive loop
//   below is the only caller.
// - Tasks are started with task::start(), which runs
//   each coroutine to its first suspension. The first
//   transport operation is issued from that suspension
//   point; simulnetx accepts sends outside run_until
//   and delivers them as events.
// - The drive loop advances virtual time in fixed
//   steps and checks task::done() between steps.
//   sync_wait is not usable here: it blocks the thread
//   and pumps nothing, while every completion needs
//   the virtual clock to advance.
// - A virtual deadline bounds every run. A task that
//   is not done at the deadline is a test failure
//   (a hang), reported with the virtual time reached.
// - Declaration order is lifetime order: the network
//   is declared first, sockets and tasks after it, so
//   tasks and transports are destroyed before the
//   network they reference. Destroying a task with a
//   pending operation is safe in this single-threaded
//   harness: the operation state marks itself dead and
//   a later completion resumes nothing.

#include <chrono>
#include <cstdint>
#include <optional>
#include <string>
#include <utility>

#include <parley/parley.hxx>
#include <simulnetx/network.hxx>
#include <simulnetx/tcp.hxx>

#include "sim_tcp_transport.hxx"

namespace parley_sim {

using namespace std::chrono_literals;

struct env {
    simulnetx::network net;
    simulnetx::node& a;
    simulnetx::node& b;

    env(std::uint64_t seed, simulnetx::link_config link)
        : net(seed), a(net.add_node("A")), b(net.add_node("B")) {
        net.link(a.id(), b.id(), link);
    }
};

// Advances virtual time in 5ms steps until pred holds
// or the deadline is reached. Returns pred().
template <class Pred>
bool drive_until(simulnetx::network& net, Pred pred,
                 std::chrono::nanoseconds deadline) {
    while (!pred() && net.now() < deadline) {
        net.run_for(5ms);
    }
    return pred();
}

// Establishes one TCP connection A -> B:9000 and
// returns {client, server} sockets. Returns nullopt
// when the handshake does not complete within 30s of
// virtual time.
inline std::optional<std::pair<simulnetx::tcp::socket,
                               simulnetx::tcp::socket>>
connect_pair(env& e) {
    simulnetx::tcp::acceptor acceptor(e.net, e.b);
    acceptor.bind(9000);
    acceptor.listen(8);

    std::optional<simulnetx::tcp::socket> accepted;
    std::error_code accept_ec{1, std::generic_category()};
    std::error_code connect_ec{1, std::generic_category()};
    acceptor.async_accept(
        [&accepted, &accept_ec](simulnetx::tcp::socket s,
                                std::error_code ec) {
            accepted = std::move(s);
            accept_ec = ec;
        });

    simulnetx::tcp::socket client(e.net, e.a);
    client.async_connect(simulnetx::tcp::endpoint{e.b.id(), 9000},
                         [&connect_ec](std::error_code ec) {
                             connect_ec = ec;
                         });

    const bool established = drive_until(
        e.net,
        [&] {
            return accepted.has_value() && !accept_ec && !connect_ec;
        },
        e.net.now() + 30s);
    if (!established) return std::nullopt;
    return std::pair{std::move(client), std::move(*accepted)};
}

// FNV-1a 64-bit hash of the full text trace. The trace
// text is deterministic for a fixed seed and scenario,
// so equal hashes across runs evidence identical event
// sequences, and different hashes evidence divergence.
inline std::uint64_t trace_hash(const simulnetx::network& net) {
    const std::string text = net.dump_trace();
    std::uint64_t hash = 1469598103934665603ull;
    for (const unsigned char c : text) {
        hash ^= c;
        hash *= 1099511628211ull;
    }
    return hash;
}

// Awaitable virtual-time sleep for test coroutines:
// suspends the coroutine and resumes it from a network
// timer event after the delay.
struct sim_sleep {
    simulnetx::network& net;
    std::chrono::nanoseconds delay;

    bool await_ready() const noexcept { return delay.count() <= 0; }
    void await_suspend(std::coroutine_handle<> h) {
        net.after(delay, [h] { h.resume(); });
    }
    void await_resume() const noexcept {}
};

}  // namespace parley_sim
