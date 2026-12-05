#pragma once

// parley async transport over simulnetx::tcp::socket.
//
// Contract mapping (parley async transport contract,
// parley/async.hxx):
//
// - async_send issues one simulnetx async_write. The
//   write completes when its bytes are ACKed by the
//   peer. done(true) reports a write that completed
//   without error and in full; any other outcome
//   reports done(false).
// - async_recv issues one simulnetx async_read_some.
//   A byte count maps to recv_status::bytes; EOF
//   (success with 0 bytes) and operation_canceled map
//   to recv_status::closed; any other error maps to
//   recv_status::error.
// - abort closes the socket. The pending read
//   completes with operation_canceled, reported as
//   closed; a pending write completes on ACK or on
//   teardown, as the socket contract specifies.
//
// simulnetx async_write and async_read_some throw
// synchronously when the operation cannot start (closed
// or unconnected socket, crashed node, a read already
// pending). The adapter converts a throw into the
// failure completion. A write is queued before its
// segments are sent, so a throw after queueing can
// still produce a later handler call; every completion
// therefore passes through a once-flag, and the first
// outcome wins. Completions fire exactly once, inside
// simulnetx run_until, never inline.
//
// Ownership: the transport owns the socket by value.
// parley moves transports between operation states;
// tcp::socket moves transfer the shared connection
// state, and a pending operation's handler and buffer
// live in parley's shared operation state, which
// outlives the completion. At most one read is pending
// at a time, as both contracts require.

#include <cstddef>
#include <cstdint>
#include <memory>
#include <span>
#include <system_error>
#include <utility>

#include <parley/parley.hxx>
#include <simulnetx/tcp.hxx>

namespace parley_sim {

class sim_tcp_transport {
public:
    explicit sim_tcp_transport(simulnetx::tcp::socket socket)
        : socket_(std::move(socket)) {}

    sim_tcp_transport(const sim_tcp_transport&) = delete;
    sim_tcp_transport& operator=(const sim_tcp_transport&) = delete;
    sim_tcp_transport(sim_tcp_transport&&) = default;
    sim_tcp_transport& operator=(sim_tcp_transport&&) = default;

    template <class F>
    void async_send(const std::uint8_t* data, std::size_t size, F&& done) {
        auto once = std::make_shared<once_flag>();
        auto fire = [once, done = std::forward<F>(done)](bool ok) mutable {
            if (once->claim()) done(ok);
        };
        try {
            socket_.async_write(
                std::span<const std::byte>(
                    reinterpret_cast<const std::byte*>(data), size),
                [fire, size](std::error_code ec, std::size_t written) mutable {
                    fire(!ec && written == size);
                });
        } catch (...) {
            fire(false);
        }
    }

    template <class F>
    void async_recv(std::uint8_t* data, std::size_t size, F&& done) {
        auto once = std::make_shared<once_flag>();
        auto fire = [once, done = std::forward<F>(done)](
                        parley::recv_outcome outcome) mutable {
            if (once->claim()) done(outcome);
        };
        try {
            socket_.async_read_some(
                std::span<std::byte>(
                    reinterpret_cast<std::byte*>(data), size),
                [fire](std::error_code ec, std::size_t read) mutable {
                    if (!ec && read > 0) {
                        fire(parley::recv_outcome{
                            parley::recv_status::bytes, read});
                    } else if (!ec ||
                               ec == std::make_error_code(
                                         std::errc::operation_canceled)) {
                        fire(parley::recv_outcome{
                            parley::recv_status::closed, 0});
                    } else {
                        fire(parley::recv_outcome{
                            parley::recv_status::error, 0});
                    }
                });
        } catch (...) {
            fire(parley::recv_outcome{parley::recv_status::error, 0});
        }
    }

    void abort() { socket_.close(); }

    bool is_open() const { return socket_.is_open(); }

private:
    // First caller wins; later calls are dropped. The
    // sim is single-threaded, so no atomic is required.
    struct once_flag {
        bool claimed = false;
        bool claim() {
            if (claimed) return false;
            claimed = true;
            return true;
        }
    };

    simulnetx::tcp::socket socket_;
};

}  // namespace parley_sim
